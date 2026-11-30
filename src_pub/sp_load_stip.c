/*
 * sp_load_stip.c - .stip edit preset reader (lot L1).
 *
 * Spec: specs_pub/engine_stip.md 2-6.
 *   magic[4] (ignored), then chunks: tag[4] size u32 LE payload[size].
 *   RPSU: u32 0xfffffffe, u32 time, then (index u32, value u32) pairs.
 *         Pair #0 / #1 values = the instrument ids (.sth +0x0a / +0x0e).
 *   IVTS: 16-byte version marker (direct numbering).
 *   PMCC: CC map, not used for rendering.
 * Unknown chunks are skipped; a size running past the end stops the parse.
 * File indices are absolute and consecutive (first index 2, or 129/122
 * with IVTS). [MESURE, SampleTank 2 library] k = index - first index
 * (the two ids are k 0 and 1): slots then read (on, type, 8 knobs) at
 * k = 0x2c + 12 s as in engine_stip 4.1.
 * [INFERE, measured] files without IVTS (old 40-field zones from 0x55)
 * carry their slots 7 parameters earlier, at k = 0x25 + 12 s, s = 0..3.
 * Slot type -> effect id: engine_stip 10.1. Zone parameters: engine_stip
 * 4.2 (zone = (k-0x68)/47, r = (k-0x68)%47, value = raw / 10^dec[r],
 * dec[] from 10.2), written into the FX record of the layer.
 */
#include "sp_load_formats.h"

#include <stdlib.h>
#include <math.h>

#define STIP_MAX_BYTES  (8u << 20)
#define STIP_SLOT_BASE  0x2c     /* insert slot s: k = 0x2c + 12 s          */
#define STIP_SLOT_STEP  12
#define STIP_ZONE_BASE  0x68     /* first zone parameter                    */
#define STIP_NSLOTS     5        /* slots that fit below the zone block     */
#define STIP_OLD_SLOT   0x19     /* files without IVTS: 0x2c - 0x13 (engine_stip 2) */
#define STIP_OLD_NSLOTS 5
#define STIP_TYPE_ENV   7        /* envelope filter registry entry          */
#define STIP_ZSTRIDE    47
#define STIP_OLD_BASE   0x55     /* files without IVTS: 40-field zones      */
#define STIP_OLD_STRIDE 40

/* engine_stip 10.1: registry index -> effect id (0 = no effect). */
static const uint32_t k_reg[34] = {
    0,     0x4c4, 0x4c9, 0x4c5, 0x4e6, 0x4b4, 0x4b3, 0x4b3,
    0x4e3, 0x4cb, 0x4bb, 0x4c8, 0x4ed, 0x4bc, 0x4bd, 0x4ba,
    0x4e2, 0x4b6, 0x4b5, 0x4ca, 0x4b9, 0x4b2, 0x4b7, 0x4ee,
    0x4ec, 0x4e8, 0x4e4, 0x4e5, 0x4e7, 0x4c7, 0x4eb, 0x4e9,
    0x4b8, 0x4ef
};

/* engine_stip 10.2: decimals of zone parameter r (0..0x2b). */
static const uint8_t k_dec[0x2c] = {
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 0,
    0, 1, 1, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0
};

static int parse_mem(const uint8_t *d, size_t n, sp_stip_t *s, int ids_only)
{
    size_t pos = 4;
    memset(s, 0, sizeof *s);
    if (n < 4)
        return -1;
    while (pos + 8 <= n) {
        const uint8_t *tag = d + pos;
        uint32_t sz = sp_le32(d + pos + 4);
        const uint8_t *pl = d + pos + 8;
        if (sz > n - pos - 8)
            break;                                  /* overflow: stop */
        if (memcmp(tag, "IVTS", 4) == 0) {
            s->has_ivts = 1;
        } else if (memcmp(tag, "RPSU", 4) == 0 && !s->ok && sz >= 8 + 16) {
            uint32_t np = (sz - 8) / 8, i;
            const uint8_t *pr = pl + 8;
            uint32_t base = sp_le32(pr);
            s->sound_id[0] = sp_le32(pr + 4);
            s->sound_id[1] = sp_le32(pr + 12);
            s->ok = 1;
            if (!ids_only && np > 2) {
                s->pair = malloc((size_t)(np - 2) * sizeof *s->pair);
                if (!s->pair)
                    return -2;
                for (i = 2; i < np; i++) {
                    s->pair[i - 2][0] = sp_le32(pr + 8 * i) - base;
                    s->pair[i - 2][1] = sp_le32(pr + 8 * i + 4);
                }
                s->npair = np - 2;
            }
        }
        pos += 8 + (size_t)sz;
    }
    return s->ok ? 0 : -1;
}

int sp_stip_parse(const char *path, sp_stip_t *s)
{
    size_t n = 0;
    uint8_t *d = sp_read_file(path, STIP_MAX_BYTES, &n);
    int r;
    memset(s, 0, sizeof *s);
    if (!d)
        return -1;
    r = parse_mem(d, n, s, 0);
    free(d);
    return r;
}

int sp_stip_ids(const char *path, uint32_t id[2])
{
    sp_stip_t s;
    size_t n = 0;
    uint8_t *d = sp_read_file(path, STIP_MAX_BYTES, &n);
    int r;
    if (!d)
        return -1;
    r = parse_mem(d, n, &s, 1);
    free(d);
    if (r)
        return r;
    id[0] = s.sound_id[0];
    id[1] = s.sound_id[1];
    return 0;
}

void sp_stip_free(sp_stip_t *s)
{
    if (!s)
        return;
    free(s->pair);
    s->pair = NULL;
    s->npair = 0;
}

/* ---- zone parameters -------------------------------------------------- */
static void wf(sp_fx_record_t *x, uint32_t off, float v)
{
    if (x && off / 4 < x->nwords)
        x->w[off / 4] = sp_f2u(v);
}
static void wu(sp_fx_record_t *x, uint32_t off, uint32_t v)
{
    if (x && off / 4 < x->nwords)
        x->w[off / 4] = v;
}

/* Offset of standard row k (engine_voice 16.1 point 6): the rows sit at
 * [+0xa8 - 24, +0xa8); written only when that window starts with (5,4)
 * (engine_stip 4.2) [PROUVE]. */
static void wstd(sp_fx_record_t *x, uint32_t k, float v)
{
    uint32_t na, b;
    if (!x || x->nwords <= SP_FXR_FIRST_W)
        return;
    na = x->w[SP_FXR_FIRST_W];
    if (na < 24 || na > x->nent)
        return;
    b = SP_FXR_HDR_WORDS + SP_FXR_ENT_WORDS * (na - 24);
    if (b + SP_FXR_ENT_WORDS * 24 > x->nwords || x->w[b] != 5 || x->w[b + 1] != 4)
        return;
    x->w[b + SP_FXR_ENT_WORDS * k + 2] = sp_f2u(v);
}

/* Writes zone parameter r of unit q into FX record q (engine_stip 4.2,
 * [PROUVE]); integer fields (play mode, filter type and
 * slope, LFO shape) are stored as u32, the others as f32.
 * Standard rows: offsets of the rows inserted by the loader. [INFERE] the
 * pitch rows (destinations 0/1) take the value x 1/12 (law stated for r
 * 0xb/0xc only), the others the value as is (except r 0x26 x 0.2).
 * Tuning r 0x1a (semitones) / r 0x1b (cents) is applied per record after
 * the loop in sp_stip_apply. Not applied (kept raw in stip_param): velocity
 * curve. */
static void zone_param(sp_preset_t *p, uint32_t q, uint32_t r, uint32_t raw)
{
    sp_fx_record_t *x;
    uint32_t i;
    float v;
    int32_t iv = (int32_t)raw;

    /* engine_stip 4.2: unit q targets FX record q (one writer per record);
     * every layer whose fx_index is q shares the values. Units q >= nfx and
     * fields without a setter are ignored. [PROUVE] */
    if (q >= p->nfxrec || r >= 0x2c)
        return;
    x = &p->fxrec[q];
    v = (float)((double)iv / pow(10.0, k_dec[r]));
    switch (r) {
    case 0: case 1: case 2: case 4: wf(x, 0x60 + 4 * r, v * 0.001f); break;
    case 3:    wf(x, 0x6c, v * 0.01f); break;
    case 5:    wf(x, 0x48, v); break;
    case 6: case 7: case 8: case 0xa:
               wf(x, 0x74 + 4 * (r - 6), v * 0.001f); break;
    case 9:    wf(x, 0x80, v * 0.01f); break;
    case 0xb:  wstd(x, 0, v); break;
    case 0xc:  wstd(x, 1, v / 12.0f); break;
    case 0x11: wstd(x, 12, v); break;
    case 0x12: wstd(x, 13, v / 12.0f); wstd(x, 14, v / 12.0f); break;
    case 0x13: wstd(x, 15, v); break;
    case 0x1c: wstd(x, 3, v / 12.0f); wstd(x, 4, v / 12.0f); break;
    case 0x22: wstd(x, 5, v); break;
    case 0x23: wstd(x, 6, v); break;
    case 0x24: wstd(x, 7, v / 12.0f); wstd(x, 8, v / 12.0f); break;
    case 0x25: wstd(x, 11, v); break;
    case 0x26: wstd(x, 10, v * 0.2f); break;
    case 0x27: wstd(x, 9, v); break;
    case 0x28: wstd(x, 21, v); break;
    case 0x2a: wstd(x, 22, v); break;
    case 0x2b: wstd(x, 23, v); break;
    case 0xd:  wu(x, 0x88, (uint32_t)iv); break;
    case 0xe:  wf(x, 0x8c, v); break;
    case 0xf:  wf(x, 0x94, v * 0.01f); break;
    case 0x10: wf(x, 0x90, v * 0.001f); break;
    case 0x14:
        if (x && SP_FXR_FLAGS_W < x->nwords)
            x->w[SP_FXR_FLAGS_W] = (x->w[SP_FXR_FLAGS_W] & ~1u) | (iv ? 1u : 0u);
        break;
    case 0x15: wf(x, 0x4c, raw == 0x55f1 ? 60000.0f : v); break;
    case 0x16: wf(x, 0x50, v); break;
    case 0x17: wu(x, 0x58, (uint32_t)iv); break;
    case 0x18: wu(x, 0x5c, iv >= 0 && iv < 31 ? 1u << iv : 1u); break;
    case 0x19: wu(x, 0x28, (uint32_t)iv); wu(x, 0x2c, (uint32_t)iv); break;
    /* +0x30..+0x44 are i32 fields: the PS-TS preparer reads int(+0x38) and
     * int(+0x40) (engine_psts.md 2) and the v0x101 conversion stores the
     * integers 0x1e and 1000 there (engine_sti.md 8) [PROUVE]. Writing them
     * as floats gave tempo ~1e9 and formant ~-1e8 (grain step stuck at 4). */
    case 0x1d: wu(x, 0x40, (uint32_t)(int32_t)lrintf(v * 10.0f)); wu(x, 0x44, (uint32_t)(int32_t)lrintf(v * 10.0f)); break;
    case 0x1e: wu(x, 0x30, (uint32_t)(int32_t)lrintf(v)); wu(x, 0x34, (uint32_t)(int32_t)lrintf(v)); break;
    case 0x1f: wu(x, 0x38, (uint32_t)(int32_t)lrintf(v * 10.0f)); wu(x, 0x3c, (uint32_t)(int32_t)lrintf(v * 10.0f)); break;
    case 0x29:
        v *= 1.0f / 127.0f;
        v = v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
        for (i = 0; i < p->nlayer; i++)  /* layers sharing record q [INFERE] */
            if (p->layers[i].fx_index == q)
                p->layers[i].pan = v;
        break;
    default:   break;
    }
}

/* Choice knobs. A .stip keeps the knob position 0..127 where an .sth keeps
 * the choice number: the position v selects choice
 * trunc((count - 1 + 0.999999) * v / 127). For the filter mode the choice is
 * then a code (6/12/24 dB in bits 0-2, LP/BP/HP in bits 3-4). Knob numbers
 * are those after sp_slot_from_file. */
static const struct { uint16_t id; uint8_t j, n; } k_choice[] = {
    {0x4b2, 1, 5}, {0x4b3, 4, 9}, {0x4b4, 0, 4}, {0x4b8, 0, 50}, {0x4c4, 4, 2},
    {0x4c5, 4, 2}, {0x4e4, 0, 5}, {0x4e5, 0, 9}, {0x4e5, 1, 2}, {0x4e5, 2, 2},
    {0x4e5, 3, 2}, {0x4e8, 0, 7},
};
static const uint8_t k_filtcode[9] = {1, 9, 17, 2, 10, 18, 4, 12, 20};

/* Delay time with tempo sync, per division 1/16t .. 1/1 (value / 30 beats). */
static const float k_divtime[9] = {5.0f, 7.5f, 10.0f, 15.0f, 20.0f, 30.0f, 40.0f, 60.0f, 120.0f};

static void stip_choices(sp_fx_slot_t *o)
{
    size_t i;
    for (i = 0; i < sizeof k_choice / sizeof k_choice[0]; i++) {
        float v;
        int x;
        if (k_choice[i].id != o->effect_id)
            continue;
        v = o->raw[k_choice[i].j];
        v = v < 0.0f ? 0.0f : (v > 127.0f ? 127.0f : v);
        x = (int)((k_choice[i].n - 1 + 0.999999) * v / 127.0);
        if (x > k_choice[i].n - 1)
            x = k_choice[i].n - 1;
        o->raw[k_choice[i].j] = o->effect_id == 0x4b3u ? (float)k_filtcode[x] : (float)x;
    }
}

void sp_stip_apply(const sp_stip_t *s, sp_preset_t *p)
{
    uint32_t vals[STIP_NSLOTS][12];
    uint32_t i, nzp = 0;
    int nsl = s && s->has_ivts ? STIP_NSLOTS : STIP_OLD_NSLOTS;
    int k, j;
    uint8_t *tset = NULL;
    int32_t *tst = NULL, *tct = NULL;

    if (!s || !s->ok)
        return;                         /* instrument stays as loaded */
    for (k = 0; k < STIP_NSLOTS; k++) {
        vals[k][0] = 0;                 /* off */
        vals[k][1] = 0;                 /* registry type */
        for (j = 2; j < 10; j++)
            vals[k][j] = 64;            /* knob default */
        vals[k][10] = 0;                /* tempo sync off */
        vals[k][11] = 8;                /* sync division */
    }
    for (i = 0; i < s->npair; i++) {
        uint32_t idx = s->pair[i][0];
        uint32_t zbase = s->has_ivts ? STIP_ZONE_BASE : STIP_OLD_BASE;
        uint32_t sbase = s->has_ivts ? STIP_SLOT_BASE : STIP_OLD_SLOT;
        if (idx >= sbase && idx < zbase) {
            uint32_t rel = idx - sbase, sl = rel / STIP_SLOT_STEP,
                     f = rel % STIP_SLOT_STEP;
            if (sl < (uint32_t)nsl && f < 12)
                vals[sl][f] = s->pair[i][1];
        } else if (idx >= zbase) {
            uint32_t rel = idx - zbase;
            uint32_t st = s->has_ivts ? STIP_ZSTRIDE : STIP_OLD_STRIDE;
            uint32_t q = rel / st, r = rel % st;
            if ((r == 0x1a || r == 0x1b) && q < p->nfxrec) {
                if (!tset) {
                    tset = calloc(p->nfxrec, 1);
                    tst = calloc(p->nfxrec, sizeof *tst);
                    tct = calloc(p->nfxrec, sizeof *tct);
                }
                if (tset && tst && tct) {
                    if (r == 0x1a) { tset[q] |= 1; tst[q] = (int32_t)s->pair[i][1]; }
                    else           { tset[q] |= 2; tct[q] = (int32_t)s->pair[i][1]; }
                }
            }
            zone_param(p, q, r, s->pair[i][1]);
            nzp++;
        }
    }
    /* Tuning (engine_stip 4.2): r 0x1a = semitones, r 0x1b = cents; fx
     * +0x00 = (cents x 0.01 + semitones) x 0.083333336f (octaves), written
     * only when unit q has both parameters, into FX record q. +0x04 is never
     * written: the voice adds it on channel 1 (engine_voice 4.1). */
    if (tset && tst && tct)
        for (i = 0; i < p->nfxrec; i++) {
            if (tset[i] != 3)
                continue;
            wf(&p->fxrec[i], 0x00,
               ((float)tct[i] * 0.01f + (float)tst[i]) * 0.083333336f);
        }
    free(tset); free(tst); free(tct);
    /* insert slots replace the .sth ones */
    p->nslots = nsl;
    for (k = 0; k < SP_MAX_SLOTS; k++) {
        sp_fx_slot_t *o = &p->slots[k];
        memset(o, 0, sizeof *o);
        if (k >= nsl)
            continue;
        o->present = vals[k][0] != 0;
        o->reg_type = (int32_t)vals[k][1];
        /* registry index -> effect id, engine_stip 10.1 */
        if (vals[k][1] >= 34) {
            o->present = 0;             /* unknown type: slot ignored */
            o->effect_id = SP_FX_ID_UNSET;
        } else {
            /* type 0 keeps id 0 (slot 0: EQ/COMP, resolved by the chain) */
            o->effect_id = k_reg[vals[k][1]];
        }
        o->mode = vals[k][1] == STIP_TYPE_ENV ? 4u : 0u; /* bit 2: env filter */
        o->nraw = SP_SLOT_KNOBS;
        for (j = 0; j < SP_SLOT_KNOBS; j++)
            o->raw[j] = (float)vals[k][2 + j];
        sp_slot_from_file(o);
        stip_choices(o);
        /* fields 10 / 11: tempo sync switch and division (1/16t .. 1/1);
         * mapped for the delay only, whose time knob then is unused */
        if (o->effect_id == 0x4b4u && vals[k][10] == 1) {
            o->mode |= 1u;
            if (vals[k][11] <= 8)
                o->raw[2] = k_divtime[vals[k][11]];
        }
        o->source = SP_SLOT_SRC_STIP;
    }
    /* zone parameters are also kept raw for the editor */
    p->stip_ivts = s->has_ivts;
    free(p->stip_param);
    p->stip_param = NULL;
    p->nstip_param = 0;
    if (nzp) {
        p->stip_param = malloc((size_t)nzp * sizeof *p->stip_param);
        if (p->stip_param)
            for (i = 0; i < s->npair; i++)
                if (s->pair[i][0] >= (s->has_ivts ? STIP_ZONE_BASE : STIP_OLD_BASE)) {
                    p->stip_param[p->nstip_param][0] = s->pair[i][0];
                    p->stip_param[p->nstip_param][1] = s->pair[i][1];
                    p->nstip_param++;
                }
    }
}
