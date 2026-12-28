/*
 * sp_load_sti.c - .sti instrument reader, versions 0x200 and 0x101 (lot L1).
 *
 * Spec: specs_pub/engine_sti.md 2-9 and engine_load.md 2.3/4.
 * Body order after the 0x130-byte header: nLayer layers, nFX fx records,
 * nSample zone records. Version 0x200 is the runtime image; 0x101 records
 * are converted to the 0x200 runtime layout (engine_sti 8).
 * No sample data lives in the .sti: the PCM comes from the .stw.
 */
#include "sp_load_formats.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define STI_MAGIC   0x53543149u   /* bytes "I1TS" */
#define STI_SYNC    0x53796e63u   /* foreign container, byte-swapped "Sync" */
#define STI_HDR     0x130

#define L200_SZ     0x164
#define L101_SZ     0x100
#define Z200_SZ     0x28
#define Z101_SZ     0x20

static float f32(const uint8_t *p) { return sp_u2f(sp_le32(p)); }

/* ---- layers ----------------------------------------------------------- */

static void set_zidx(sp_layer_t *l, const uint8_t *c0, const uint8_t *c1)
{
    int ch, i;
    for (ch = 0; ch < SP_LAYER_CH; ch++)
        for (i = 0; i < SP_SPLITS; i++) {
            const uint8_t *src = ch ? c1 : c0;
            /* gate: ch < number of channels, slot outside the gate = 0;
             * a negative value is copied raw */
            l->zidx[ch][i] = (uint32_t)ch < l->nch ? (int32_t)sp_le32(src + 4 * i) : 0;
        }
}

static void layer_v200(sp_layer_t *l, const uint8_t *r)
{
    int ch, i;
    l->w0 = sp_le32(r);
    l->w4 = sp_le32(r + 4);
    for (ch = 0; ch < SP_LAYER_CH; ch++)
        for (i = 0; i < SP_SPLITS; i++) {
            l->vel_hi[ch][i] = sp_le32(r + 0x08 + 0x20 * ch + 4 * i);
            l->split_gain_db[ch][i] = f32(r + 0xcc + 0x20 * ch + 4 * i);
            l->root[ch][i] = sp_le32(r + 0x10c + 0x20 * ch + 4 * i);
        }
    l->nch = sp_le32(r + 0x48);
    if (l->nch > SP_LAYER_CH)
        l->nch = SP_LAYER_CH;
    set_zidx(l, r + 0x4c, r + 0x6c);
    l->layer_gain[0] = f32(r + 0x14c);
    l->layer_gain[1] = f32(r + 0x150);
    l->keytrack[0] = f32(r + 0x154);
    l->keytrack[1] = f32(r + 0x158);
    l->pan = f32(r + 0x15c);
    l->fx_index = sp_le32(r + 0x160);
}

static void layer_v101(sp_layer_t *l, const uint8_t *r)
{
    int ch, i;
    uint32_t root = sp_le32(r + 0xf8);    /* one root key, copied to all slots */
    l->w0 = sp_le32(r);
    l->w4 = sp_le32(r + 4);
    for (ch = 0; ch < SP_LAYER_CH; ch++)
        for (i = 0; i < SP_SPLITS; i++) {
            l->vel_hi[ch][i] = sp_le32(r + 0x08 + 4 * i);   /* ch1 = copy of ch0 */
            l->split_gain_db[ch][i] = f32(r + 0xac + 0x20 * ch + 4 * i);
            l->root[ch][i] = root;
        }
    l->nch = sp_le32(r + 0x28);
    if (l->nch > SP_LAYER_CH)
        l->nch = SP_LAYER_CH;
    set_zidx(l, r + 0x2c, r + 0x4c);
    l->layer_gain[0] = f32(r + 0xec);
    l->layer_gain[1] = f32(r + 0xf0);
    l->keytrack[0] = l->keytrack[1] = 1.0f;
    l->pan = f32(r + 0xf4);
    l->fx_index = sp_le32(r + 0xfc);
}

/* ---- fx records ------------------------------------------------------- */

static int src_in(uint32_t v, const uint32_t *set, int n)
{
    int i;
    for (i = 0; i < n; i++)
        if (v == set[i])
            return 1;
    return 0;
}

/* Standard modulation rows inserted in every record (engine_voice 16.1):
 * (source, destination, offset), second source = mul = mode = 0. For a
 * v0x101 record the list is in v0x101 numbering (renumbered afterwards). */
#define SP_STD_ROWS 24
static const struct { uint32_t s, d; float off; } k_std[SP_STD_ROWS] = {
    {5, 4, 0}, {5, 0, 0}, {5, 1, 0}, {6, 0, 0}, {6, 1, 0}, {1, 3, 0}, {1, 4, 0},
    {1, 0, 0}, {1, 1, 0}, {1, 24, 0}, {1, 7, 0}, {1, 5, 0}, {2, 3, 0}, {2, 0, 0},
    {2, 1, 0}, {2, 4, 0}, {3, 3, 0}, {3, 0, 0}, {3, 1, 0}, {3, 4, 0}, {3, 8, 0},
    {0xffff, 0xffff, 0.0f}, {0xffff, 0xffff, 200.0f}, {0xffff, 0xffff, 100.0f}
};

/* Inserts the 24 standard rows at [na, na+24) of a runtime image holding
 * x->nent rows (engine_voice 16.1) [PROUVE]: the note-on rows [na, ns) move
 * up by 24, an applied row i < na whose (source, destination) matches a
 * standard row is moved into it (old row -> dead line), then +0xa8 = na+24
 * and +0xac = ns+24. The array is grown, never cut. [INFERE] a standard row
 * already filled by an earlier applied row keeps it; the later one stays. */
static int insert_std(sp_fx_record_t *x)
{
    uint32_t na, ns, j, k, nw, *w;
    uint32_t *o = x->w;
    uint8_t taken[SP_STD_ROWS] = {0};
    if (x->nwords < SP_FXR_HDR_WORDS)
        return 0;
    ns = o[SP_FXR_END_W];
    na = o[SP_FXR_FIRST_W];
    if (ns > x->nent) ns = x->nent;
    if (na > ns) na = ns;
    nw = x->nwords + SP_STD_ROWS * SP_FXR_ENT_WORDS;
    w = calloc(nw, 4);
    if (!w)
        return -2;
    memcpy(w, o, (SP_FXR_HDR_WORDS + SP_FXR_ENT_WORDS * na) * 4);
    for (k = 0; k < SP_STD_ROWS; k++) {
        uint32_t *e = &w[SP_FXR_HDR_WORDS + SP_FXR_ENT_WORDS * (na + k)];
        e[0] = k_std[k].s;
        e[1] = k_std[k].d;
        e[2] = sp_f2u(k_std[k].off);
    }
    memcpy(&w[SP_FXR_HDR_WORDS + SP_FXR_ENT_WORDS * (na + SP_STD_ROWS)],
           &o[SP_FXR_HDR_WORDS + SP_FXR_ENT_WORDS * na],
           (x->nwords - SP_FXR_HDR_WORDS - SP_FXR_ENT_WORDS * na) * 4);
    for (j = 0; j < na; j++) {
        uint32_t *e = &w[SP_FXR_HDR_WORDS + SP_FXR_ENT_WORDS * j];
        for (k = 0; k < SP_STD_ROWS - 3; k++) {
            uint32_t *t = &w[SP_FXR_HDR_WORDS + SP_FXR_ENT_WORDS * (na + k)];
            if (e[0] != k_std[k].s || e[1] != k_std[k].d)
                continue;
            if (taken[k])
                break;                              /* already taken */
            taken[k] = 1;
            memcpy(t, e, SP_FXR_ENT_WORDS * 4);
            memset(e, 0, SP_FXR_ENT_WORDS * 4);
            e[0] = e[1] = 0xffff;
            break;
        }
    }
    w[SP_FXR_FIRST_W] = na + SP_STD_ROWS;
    w[SP_FXR_END_W] = ns + SP_STD_ROWS;
    free(o);
    x->w = w;
    x->nwords = nw;
    x->nent += SP_STD_ROWS;
    return 0;
}

/* v0x200: copy the record words as they are. */
static int fxrec_v200(sp_fx_record_t *x, const uint8_t *r, size_t avail, size_t *used)
{
    uint32_t nent, i, nw;
    if (avail < 0xc8)
        return -1;
    nent = sp_le32(r + 0xac);
    if (nent > (avail - 0xc8) / 0x18)
        return -1;
    *used = 0xc8 + (size_t)nent * 0x18;
    nw = (uint32_t)(*used / 4);
    x->w = malloc((size_t)nw * 4);
    if (!x->w)
        return -2;
    for (i = 0; i < nw; i++)
        x->w[i] = sp_le32(r + 4 * i);
    x->nwords = nw;
    x->nent = nent + 1;           /* standard entry + nent modulation entries */
    x->from_v101 = 0;
    return insert_std(x);
}

/* v0x101 -> runtime 0x200 image (engine_sti 8).
 * [INFERE] disk words +0x28.. are shifted by 0x30 bytes in the runtime image:
 * flags +0x68 -> +0x98, bounds +0x78/+0x7c -> +0xa8/+0xac, entries +0x80 ->
 * +0xb0 and play-mode words +0x28/+0x2c -> +0x58/+0x5c all share that shift.
 * Not done here: the half-offset fold of some sources into the record base,
 * which needs a destination table absent from the public spec. */
/* Half-offset fold after the v0x101 reindexing (engine_sti 15).
 * Applied to entry e whose source e[0] is outside {0,5,6,7,14,0xffff};
 * d = renumbered destination. Returns how many times the channel-0 gain
 * of the layers using this record must be halved (d 27/28). */
static void wmul(uint32_t *w, uint32_t word, double div)
{
    w[word] = sp_f2u((float)((double)sp_u2f(w[word]) / div));
}
static void wsub(uint32_t *w, uint32_t word, float h)
{
    w[word] = sp_f2u(sp_u2f(w[word]) - h);
}
static uint32_t fold_half_offset(sp_fx_record_t *x, uint32_t nent)
{
    static const uint32_t skip_src[] = {0, 5, 6, 7, 14, 0xffff};
    uint32_t *w = x->w, j, halve = 0;
    float acc0 = 0.0f, acc1 = 0.0f;
    int flag2 = (w[SP_FXR_FLAGS_W] & 2u) != 0;

    for (j = 0; j < nent; j++) {
        uint32_t *e = &w[SP_FXR_HDR_WORDS + SP_FXR_ENT_WORDS * j];
        uint32_t d = e[1];
        float h;
        if (src_in(e[0], skip_src, 6) || d > 28)
            continue;
        /* [INFERE] "skip source 2" read as: entries whose source is 2 */
        if (flag2 && e[0] == 2 && (d <= 7 || d == 27 || d == 28))
            continue;
        if (d == 3 || (d >= 8 && d <= 15))
            continue;                               /* nothing, e[2] kept */
        h = sp_u2f(e[2]) * 0.5f;
        if (d == 27 || d == 28) {
            e[2] = sp_f2u(h);
            e[4] = sp_f2u(sp_u2f(e[4]) * 0.5f);
            halve++;
            continue;
        }
        e[2] = sp_f2u(h);
        switch (d) {
        case 0: acc0 -= h; break;
        case 1: acc1 -= h; break;
        case 2: wsub(w, 0x08 / 4, h); break;
        case 4: wmul(w, 0x4c / 4, pow(2.0, h)); break;
        case 5: wsub(w, 0x50 / 4, h); break;
        case 6: wmul(w, 0x8c / 4, pow(10.0, h)); break;
        case 7: wmul(w, 0x94 / 4, pow(10.0, h)); break;
        case 26: wmul(w, 0x90 / 4, pow(10.0, h)); break;
        default: /* 16..25: +0x60..+0x84 */
            wmul(w, (0x60 + 4 * (d - 16)) / 4, pow(10.0, h));
            break;
        }
        if (d != 17)
            e[4] = sp_f2u(sp_u2f(e[4]) * 0.5f);
    }
    w[0] = sp_f2u(sp_u2f(w[0]) + acc0);
    w[1] = sp_f2u(sp_u2f(w[1]) + (acc1 - acc0));
    return halve;
}

static int fxrec_v101(sp_fx_record_t *x, const uint8_t *r, size_t avail, size_t *used,
                      uint32_t *halve)
{
    static const uint32_t keep_mul[] = {0, 6, 7, 14};
    uint32_t nent, i, nw, j;
    if (avail < 0x98)
        return -1;
    nent = sp_le32(r + 0x7c);
    if (nent > (avail - 0x98) / 0x18)
        return -1;
    *used = 0x98 + (size_t)nent * 0x18;
    nw = (uint32_t)((0xc8 + (size_t)nent * 0x18) / 4);
    x->w = calloc(nw, 4);
    if (!x->w)
        return -2;
    /* v0x101 file -> runtime [PROUVE, confirmed by the spec owner]:
     * file +0x00..+0x14 as is; file +0x18..+0x70 -> runtime +0x48..+0xa0;
     * file +0x78/+0x7c -> +0xa8/+0xac; entries file +0x80 -> +0xb0.
     * Runtime +0x18..+0x2c, +0x38/+0x3c and +0xa4 = 0, +0x30/+0x34 = 0x1e,
     * +0x40/+0x44 = 1000. */
    for (i = 0; i < 0x18 / 4; i++)
        x->w[i] = sp_le32(r + 4 * i);
    for (i = 0x18 / 4; i < (uint32_t)(*used / 4); i++)
        x->w[i + 0x30 / 4] = sp_le32(r + 4 * i);
    x->w[0x28 / 4] = x->w[0x2c / 4] = 0;                /* runtime play mode = 0 */
    x->w[0x30 / 4] = x->w[0x34 / 4] = 0x1e;
    x->w[0x38 / 4] = x->w[0x3c / 4] = 0;
    x->w[0x40 / 4] = x->w[0x44 / 4] = 1000;
    x->w[0xa4 / 4] = 0;                                 /* file +0x74 is not copied */
    x->nwords = nw;
    x->nent = nent + 1;
    i = (uint32_t)insert_std(x);                        /* 24 standard rows, 16.1 */
    if (i)
        return (int)i;
    for (j = 0; j < x->nent; j++) {                     /* all rows, standard incl. */
        uint32_t *e = &x->w[SP_FXR_HDR_WORDS + SP_FXR_ENT_WORDS * j];
        if (e[1] >= 12 && e[1] < 0xffff)                /* destination renumbering */
            e[1] += 4;
        if (!src_in(e[3], keep_mul, 4)) {
            float mul = sp_u2f(e[4]) * 0.5f;
            e[4] = sp_f2u(mul);
            e[2] = sp_f2u(sp_u2f(e[2]) - mul);
        }
    }
    /* The fold covers the stored entries only, up to the exclusive end +0xac
     * (engine_sti 7: nEnt counts every stored entry). The 0x18 bytes after
     * them are not an entry and must not reach fx +0x00/+0x04. */
    j = x->w[SP_FXR_END_W];
    *halve = fold_half_offset(x, j < x->nent ? j : x->nent);
    x->from_v101 = 1;
    return 0;
}

/* ---- zones ------------------------------------------------------------ */

static void zone_read(sp_zone_t *z, const uint8_t *r, int v200)
{
    z->codec = sp_le32(r);
    z->ch = sp_le32(r + 4);
    z->rate = sp_le32(r + 8);
    if (z->rate < 4000u) z->rate = 4000u;     /* damaged header */
    if (z->rate > 192000u) z->rate = 192000u;
    z->blk = sp_le32(r + 0x0c);
    z->frames = sp_le32(r + 0x10);
    z->loop_start = sp_le32(r + 0x14);
    z->tune = v200 ? f32(r + 0x18) : 0.0f;    /* fine tune did not exist in 0x101 */
    z->goff = v200 ? f32(r + 0x1c) : 0.0f;
    if (z->loop_start != SP_NO_LOOP && z->loop_start >= z->frames)
        z->loop_start = SP_NO_LOOP;           /* never seen in the library */
    z->status = SP_ZONE_OK;
    z->pcm = NULL;
}

/* ---- entry ------------------------------------------------------------ */

int sp_load_sti(const char *path, sp_preset_t *p)
{
    size_t size = 0, pos, used;
    uint8_t *d = sp_read_file(path, 0, &size);
    uint32_t magic, ver, nsample, nfx, nlayer, body, i;
    int v200, err = SP_ERR_NONE;
    uint64_t off = 0;

    if (!d)
        return SP_ERR_NOFILE;
    if (size < 4) {
        free(d);
        return SP_ERR_BADMAGIC;
    }
    magic = sp_le32(d);
    if (magic == STI_SYNC || sp_rd32(d, 1) == STI_SYNC) {
        free(d);
        return SP_ERR_FOREIGN;
    }
    if (size < STI_HDR || magic != STI_MAGIC) {
        free(d);
        return SP_ERR_BADMAGIC;
    }
    ver = sp_le32(d + 4);
    if (ver != 0x200 && ver != 0x101) {
        free(d);
        return SP_ERR_BADMAGIC;
    }
    v200 = ver == 0x200;
    nsample = sp_le32(d + 0x88);
    nfx = sp_le32(d + 0x8c);
    nlayer = sp_le32(d + 0x90);
    body = sp_le32(d + 0x98);
    if ((uint64_t)STI_HDR + body != size)
        fprintf(stderr, "[samplepanzer] %s: body size %u, file %lu\n", path, body,
                (unsigned long)size);
    if (nlayer > 4096 || nfx > 4096 || nsample > 65536) {
        free(d);
        return SP_ERR_TRUNC;
    }

    p->sti_version = ver;
    for (i = 0; i < SP_NOTES; i++)
        p->keymap[i] = (int8_t)d[0x9c + i];
    p->clfo_shape = sp_le32(d + 0x11c);
    p->clfo_hz = f32(d + 0x120);
    p->clfo_depth = f32(d + 0x124);
    if (!(p->clfo_depth > 0.0f)) p->clfo_depth = 0.0f;   /* NaN, <= 0 */
    if (p->clfo_depth > 1.0f) p->clfo_depth = 1.0f;
    p->glide_ms = f32(d + 0x12c);
    if (!(p->glide_ms > 0.0f) || p->glide_ms > 1e6f) p->glide_ms = 0.0f;   /* NaN, <= 0 */
    p->vmode_bits = sp_le32(d + 0x128) & 7u;
    p->layers = calloc(nlayer ? nlayer : 1, sizeof *p->layers);
    p->fxrec = calloc(nfx ? nfx : 1, sizeof *p->fxrec);
    p->zones = calloc(nsample ? nsample : 1, sizeof *p->zones);
    if (!p->layers || !p->fxrec || !p->zones) {
        free(d);
        return SP_ERR_NOMEM;
    }

    pos = STI_HDR;
    for (i = 0; i < nlayer; i++) {
        size_t lsz = v200 ? L200_SZ : L101_SZ;
        if (pos + lsz > size) { err = SP_ERR_TRUNC; goto out; }
        if (v200) layer_v200(&p->layers[i], d + pos);
        else      layer_v101(&p->layers[i], d + pos);
        pos += lsz;
        p->nlayer = i + 1;
    }
    for (i = 0; i < nfx; i++) {
        uint32_t halve = 0;
        int r = v200 ? fxrec_v200(&p->fxrec[i], d + pos, size - pos, &used)
                     : fxrec_v101(&p->fxrec[i], d + pos, size - pos, &used, &halve);
        p->nfxrec = i + 1;   /* before the checks: sp_preset_free frees a partial record */
        if (r == -2) { err = SP_ERR_NOMEM; goto out; }
        if (r) { err = SP_ERR_TRUNC; goto out; }
        pos += used;
        /* d 27/28 fold: halve the channel-0 gain of the layers of record i */
        for (; halve; halve--) {
            uint32_t l;
            for (l = 0; l < p->nlayer; l++)
                if (p->layers[l].fx_index == i)
                    p->layers[l].layer_gain[0] *= 0.5f;
        }
    }
    for (i = 0; i < nsample; i++) {
        size_t zsz = v200 ? Z200_SZ : Z101_SZ;
        if (pos + zsz > size) { err = SP_ERR_TRUNC; goto out; }
        zone_read(&p->zones[i], d + pos, v200);
        p->zones[i].stw_offset = off;     /* sum of the previous blocks */
        off += p->zones[i].blk;
        pos += zsz;
        p->nzone = i + 1;
    }
    /* layers pointing at a missing fx record are clamped by the reader side */
    for (i = 0; i < p->nlayer; i++)
        if (p->layers[i].fx_index >= p->nfxrec)
            p->layers[i].fx_index = 0;
out:
    free(d);
    return err;
}
