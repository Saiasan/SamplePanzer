/* fmt_sf2.c - SoundFont 2 reader (see fmt_region.h). Written from the
 * public SoundFont 2.04 specification: RIFF sfbk, sdta (smpl, sm24), pdta
 * (phdr pbag pmod pgen inst ibag imod igen shdr). A preset becomes regions:
 * instrument generators (defaults < global zone < local zone) plus the
 * preset generators (global < local), added; key and velocity ranges
 * intersected; units converted to the region model. Default modulators:
 * velocity to attenuation (FMT_VEL_SF2) and mod wheel to vibrato (50
 * cents); the velocity to filter modulator is not applied [choice];
 * other modulators are counted in fmt_inst_t.unknown. Compressed samples
 * (SF3) and ROM samples are not played. */
#define _FILE_OFFSET_BITS 64
#include "fmt_region.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#ifdef _WIN32
#define seek64(f, o) _fseeki64((f), (__int64)(o), SEEK_SET)
#else
#define seek64(f, o) fseeko((f), (off_t)(o), SEEK_SET)
#endif

enum {
    G_START = 0, G_END = 1, G_LSTART = 2, G_LEND = 3, G_START_C = 4,
    G_MODLFO_PITCH = 5, G_VIBLFO_PITCH = 6, G_MODENV_PITCH = 7, G_FC = 8, G_Q = 9,
    G_MODLFO_FC = 10, G_MODENV_FC = 11, G_END_C = 12, G_MODLFO_VOL = 13,
    G_CHORUS = 15, G_REVERB = 16, G_PAN = 17,
    G_MODLFO_DELAY = 21, G_MODLFO_FREQ = 22, G_VIBLFO_DELAY = 23, G_VIBLFO_FREQ = 24,
    G_MODENV_DELAY = 25, G_MODENV_ATTACK, G_MODENV_HOLD, G_MODENV_DECAY, G_MODENV_SUSTAIN, G_MODENV_RELEASE,
    G_MODENV_KEYHOLD = 31, G_MODENV_KEYDECAY = 32,
    G_VOLENV_DELAY = 33, G_VOLENV_ATTACK, G_VOLENV_HOLD, G_VOLENV_DECAY, G_VOLENV_SUSTAIN, G_VOLENV_RELEASE,
    G_VOLENV_KEYHOLD = 39, G_VOLENV_KEYDECAY = 40,
    G_INSTRUMENT = 41, G_KEYRANGE = 43, G_VELRANGE = 44, G_LSTART_C = 45, G_KEYNUM = 46, G_VELOCITY = 47,
    G_ATTEN = 48, G_LEND_C = 50, G_COARSE = 51, G_FINE = 52, G_SAMPLE = 53, G_MODES = 54,
    G_SCALE = 56, G_EXCL = 57, G_ROOT = 58, G_N = 61
};

typedef struct { uint16_t bag; char name[21]; uint16_t prog, bank; } phdr_t;
typedef struct { uint16_t gen, mod; } bag_t;
typedef struct { uint16_t op; int16_t amt; } gen_t;
typedef struct { char name[21]; uint16_t bag; } ihdr_t;
typedef struct { char name[21]; uint32_t start, end, lstart, lend, rate; uint8_t pitch; int8_t corr; uint16_t link, type; } shdr_t;

typedef struct {
    FILE *f;
    uint64_t smpl_off, smpl_size, sm24_off;
    phdr_t *ph; int nph;
    bag_t *pb; int npb;
    gen_t *pg; int npg;
    int npm;
    ihdr_t *ih; int nih;
    bag_t *ib; int nib;
    gen_t *ig; int nig;
    int nim;
    shdr_t *sh; int nsh;
} sf2_t;

static uint32_t le32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const unsigned char *p) { return (uint16_t)(p[0] | p[1] << 8); }

static void sf2_free(sf2_t *s)
{
    if (s->f) fclose(s->f);
    free(s->ph); free(s->pb); free(s->pg); free(s->ih); free(s->ib); free(s->ig); free(s->sh);
    memset(s, 0, sizeof *s);
}

static unsigned char *chunk(FILE *f, uint64_t off, uint32_t size)
{
    unsigned char *b = malloc(size ? size : 1);
    if (!b) return NULL;
    if (seek64(f, off) || fread(b, 1, size, f) != size) { free(b); return NULL; }
    return b;
}

static void name20(char *d, const unsigned char *p)
{
    memcpy(d, p, 20);
    d[20] = 0;
}

/* pdta sub-chunk tag, record size */
static int pdta_chunk(sf2_t *s, const char *tag, const unsigned char *b, uint32_t size)
{
    int n, k;
#define CNT(rec) do { if (size % (rec)) return -1; n = (int)(size / (rec)); } while (0)
    if (!memcmp(tag, "phdr", 4)) {
        CNT(38);
        if ((s->ph = calloc((size_t)n + 1, sizeof *s->ph)) == NULL) return -1;
        for (k = 0; k < n; k++) {
            name20(s->ph[k].name, b + 38 * k);
            s->ph[k].prog = le16(b + 38 * k + 20);
            s->ph[k].bank = le16(b + 38 * k + 22);
            s->ph[k].bag = le16(b + 38 * k + 24);
        }
        s->nph = n;
    } else if (!memcmp(tag, "pbag", 4) || !memcmp(tag, "ibag", 4)) {
        bag_t *v;
        CNT(4);
        if ((v = calloc((size_t)n + 1, sizeof *v)) == NULL) return -1;
        for (k = 0; k < n; k++) { v[k].gen = le16(b + 4 * k); v[k].mod = le16(b + 4 * k + 2); }
        if (tag[0] == 'p') { free(s->pb); s->pb = v; s->npb = n; } else { free(s->ib); s->ib = v; s->nib = n; }
    } else if (!memcmp(tag, "pgen", 4) || !memcmp(tag, "igen", 4)) {
        gen_t *v;
        CNT(4);
        if ((v = calloc((size_t)n + 1, sizeof *v)) == NULL) return -1;
        for (k = 0; k < n; k++) { v[k].op = le16(b + 4 * k); v[k].amt = (int16_t)le16(b + 4 * k + 2); }
        if (tag[0] == 'p') { free(s->pg); s->pg = v; s->npg = n; } else { free(s->ig); s->ig = v; s->nig = n; }
    } else if (!memcmp(tag, "pmod", 4) || !memcmp(tag, "imod", 4)) {
        CNT(10);
        if (tag[0] == 'p') s->npm = n; else s->nim = n;
    } else if (!memcmp(tag, "inst", 4)) {
        CNT(22);
        free(s->ih);
        s->nih = 0;
        if ((s->ih = calloc((size_t)n + 1, sizeof *s->ih)) == NULL) return -1;
        for (k = 0; k < n; k++) { name20(s->ih[k].name, b + 22 * k); s->ih[k].bag = le16(b + 22 * k + 20); }
        s->nih = n;
    } else if (!memcmp(tag, "shdr", 4)) {
        CNT(46);
        free(s->sh);
        s->nsh = 0;
        if ((s->sh = calloc((size_t)n + 1, sizeof *s->sh)) == NULL) return -1;
        for (k = 0; k < n; k++) {
            const unsigned char *p = b + 46 * k;
            shdr_t *h = &s->sh[k];
            name20(h->name, p);
            h->start = le32(p + 20); h->end = le32(p + 24);
            h->lstart = le32(p + 28); h->lend = le32(p + 32);
            h->rate = le32(p + 36);
            h->pitch = p[40]; h->corr = (int8_t)p[41];
            h->link = le16(p + 42); h->type = le16(p + 44);
        }
        s->nsh = n;
    }
#undef CNT
    return 0;
}

static int sf2_open(sf2_t *s, const char *path)
{
    unsigned char h[12];
    uint64_t pos, end, fsize;
    memset(s, 0, sizeof *s);
    if ((s->f = fmt_fopen(path)) == NULL) return FMT_ERR_OPEN;
#ifdef _WIN32
    _fseeki64(s->f, 0, SEEK_END);
    fsize = (uint64_t)_ftelli64(s->f);
#else
    fseeko(s->f, 0, SEEK_END);
    fsize = (uint64_t)ftello(s->f);
#endif
    if (seek64(s->f, 0) || fread(h, 1, 12, s->f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "sfbk", 4))
        return FMT_ERR_FORMAT;
    end = 8 + (uint64_t)le32(h + 4);
    if (end > fsize) end = fsize;
    for (pos = 12; pos + 12 <= end; ) {
        uint32_t sz;
        uint64_t sub, lend;
        if (seek64(s->f, pos) || fread(h, 1, 12, s->f) != 12) break;
        sz = le32(h + 4);
        lend = pos + 8 + sz;
        if (lend > end) lend = end;
        if (!memcmp(h, "LIST", 4) && (!memcmp(h + 8, "sdta", 4) || !memcmp(h + 8, "pdta", 4))) {
            int pd = h[8] == 'p';
            for (sub = pos + 12; sub + 8 <= lend; ) {
                uint32_t ssz;
                if (seek64(s->f, sub) || fread(h, 1, 8, s->f) != 8) break;
                ssz = le32(h + 4);
                if (sub + 8 + ssz > lend) return FMT_ERR_FORMAT;
                if (!pd && !memcmp(h, "smpl", 4)) { s->smpl_off = sub + 8; s->smpl_size = ssz; }
                else if (!pd && !memcmp(h, "sm24", 4)) s->sm24_off = sub + 8;
                else if (pd) {
                    unsigned char *b = chunk(s->f, sub + 8, ssz);
                    char tag[4];
                    int r;
                    memcpy(tag, h, 4);
                    if (!b) return FMT_ERR_MEM;
                    r = pdta_chunk(s, tag, b, ssz);
                    free(b);
                    if (r) return FMT_ERR_FORMAT;
                }
                sub += 8 + (uint64_t)ssz + (ssz & 1);
            }
        }
        pos += 8 + (uint64_t)sz + (sz & 1);
    }
    /* each list ends with a terminal record */
    if (s->nph < 2 || s->npb < 1 || s->nih < 2 || s->nib < 1 || s->nsh < 1 || !s->smpl_off || !s->pg || !s->ig)
        return FMT_ERR_FORMAT;
    if (s->sm24_off) {   /* sm24 is used only when its size matches smpl (spec 2.04) */
        uint64_t want = s->smpl_size / 2;
        unsigned char t[8];
        if (seek64(s->f, s->sm24_off - 8) || fread(t, 1, 8, s->f) != 8 ||
            (le32(t + 4) != want && le32(t + 4) != want + (want & 1)))
            s->sm24_off = 0;
    }
    return FMT_OK;
}

static int preset_cmp(const void *a, const void *b)
{
    const fmt_sf2_preset_t *x = a, *y = b;
    if (x->bank != y->bank) return x->bank - y->bank;
    if (x->program != y->program) return x->program - y->program;
    return x->index - y->index;
}

int fmt_sf2_presets(const char *path, fmt_sf2_preset_t **out, int *n)
{
    sf2_t s;
    int k, r = sf2_open(&s, path);
    *out = NULL;
    *n = 0;
    if (r) { sf2_free(&s); return r; }
    if ((*out = calloc((size_t)s.nph, sizeof **out)) == NULL) { sf2_free(&s); return FMT_ERR_MEM; }
    for (k = 0; k < s.nph - 1; k++) {   /* last = EOP */
        fmt_sf2_preset_t *p = &(*out)[k];
        snprintf(p->name, sizeof p->name, "%s", s.ph[k].name);
        p->bank = s.ph[k].bank;
        p->program = s.ph[k].prog;
        p->index = k;
    }
    *n = s.nph - 1;
    qsort(*out, (size_t)*n, sizeof **out, preset_cmp);
    sf2_free(&s);
    return FMT_OK;
}

/* ---- zones --------------------------------------------------------------- */

typedef struct { int16_t v[G_N]; uint8_t set[G_N]; } zone_t;

static void zone_gens(zone_t *z, const gen_t *g, int from, int to, int ngen)
{
    int k;
    if (from < 0) from = 0;
    if (to > ngen) to = ngen;
    for (k = from; k < to; k++)
        if (g[k].op < G_N) { z->v[g[k].op] = g[k].amt; z->set[g[k].op] = 1; }
}

static void inst_defaults(zone_t *z)
{
    static const int tc[] = { G_MODLFO_DELAY, G_VIBLFO_DELAY, G_MODENV_DELAY, G_MODENV_ATTACK, G_MODENV_HOLD,
                              G_MODENV_DECAY, G_MODENV_RELEASE, G_VOLENV_DELAY, G_VOLENV_ATTACK, G_VOLENV_HOLD,
                              G_VOLENV_DECAY, G_VOLENV_RELEASE };
    size_t k;
    memset(z, 0, sizeof *z);
    for (k = 0; k < sizeof tc / sizeof tc[0]; k++) z->v[tc[k]] = -12000;
    z->v[G_FC] = 13500;
    z->v[G_KEYRANGE] = (int16_t)(127 << 8);   /* lo 0, hi 127 */
    z->v[G_VELRANGE] = (int16_t)(127 << 8);
    z->v[G_KEYNUM] = z->v[G_VELOCITY] = z->v[G_ROOT] = -1;
    z->v[G_SCALE] = 100;
}

static int lo_of(int16_t v) { return (uint16_t)v & 0xff; }
static int hi_of(int16_t v) { return (uint16_t)v >> 8; }

/* generators that are not added at preset level (spec 8.5: sample offsets,
 * ranges, keynum, velocity, modes, exclusive class, root key, ids) */
static int preset_additive(int op)
{
    switch (op) {
    case G_START: case G_END: case G_LSTART: case G_LEND: case G_START_C: case G_END_C:
    case G_LSTART_C: case G_LEND_C: case G_KEYNUM: case G_VELOCITY: case G_MODES: case G_EXCL:
    case G_ROOT: case G_INSTRUMENT: case G_SAMPLE: case G_KEYRANGE: case G_VELRANGE:
        return 0;
    }
    return 1;
}

static int known_gen(int op)
{
    return op < G_N && op != 14 && op != 18 && op != 19 && op != 20 && op != 42 && op != 49 && op != 55 && op != 59 && op != 60;
}

/* -12000 tc (the default, about 1 ms) is taken as 0, as most players do */
static float tc_s(int tc) { return tc <= -12000 ? 0.0f : (float)pow(2.0, tc / 1200.0); }
static float abs_hz(int c) { return (float)(8.176 * pow(2.0, c / 1200.0)); }

static int sample_entry(fmt_inst_t *in, sf2_t *s, int *map, int id, const char *path)
{
    const shdr_t *h = &s->sh[id];
    fmt_sample_t m;
    int k;
    if (map[id] >= 0) return map[id];
    memset(&m, 0, sizeof m);
    if ((m.path = malloc(strlen(path) + 1)) == NULL) return -1;
    strcpy(m.path, path);
    m.enc = FMT_ENC_SF2;
    m.ch = 1;
    m.rate = h->rate;
    m.root = h->pitch <= 127 ? h->pitch : 60;   /* 255 = unpitched */
    m.tune = h->corr;
    m.status = FMT_SMP_OK;
    if (h->type & 0x8000) { m.status = FMT_SMP_BAD; fmt_warn(in, "ROM sample %s", h->name); }
    else if (h->type & 0x10) { m.status = FMT_SMP_BAD; fmt_warn(in, "compressed sample %s (SF3)", h->name); }
    else if (h->end <= h->start || (uint64_t)h->end * 2 > s->smpl_size || !h->rate) {
        m.status = FMT_SMP_BAD;
        fmt_warn(in, "bad sample bounds %s", h->name);
    }
    if (m.status == FMT_SMP_OK) {
        m.frames = h->end - h->start;
        m.data_off = s->smpl_off + 2ull * h->start;
        m.data24_off = s->sm24_off ? s->sm24_off + h->start : 0;
        m.loop_start = (int64_t)h->lstart - h->start;
        m.loop_end = (int64_t)h->lend - h->start;
        if (m.loop_start < 0 || m.loop_end <= m.loop_start || m.loop_end > (int64_t)m.frames)
            m.loop_start = m.loop_end = -1;
    } else
        m.loop_start = m.loop_end = -1;
    k = fmt_add_sample(in, &m);
    if (k < 0) { free(m.path); return -1; }
    map[id] = k;
    return k;
}

/* one instrument zone 'iz' under the preset zone 'pz' (both complete) */
static void make_region(fmt_inst_t *in, sf2_t *s, int *map, const zone_t *iz, const zone_t *pz, const char *path)
{
    int g[G_N], k, id = (uint16_t)iz->v[G_SAMPLE], lo, hi, vlo, vhi, smp;
    fmt_region_t *r;
    const fmt_sample_t *m;
    int64_t a;
    if (id < 0 || id >= s->nsh - 1) { fmt_warn(in, "bad sample id %d", id); return; }
    lo = lo_of(iz->v[G_KEYRANGE]); hi = hi_of(iz->v[G_KEYRANGE]);
    vlo = lo_of(iz->v[G_VELRANGE]); vhi = hi_of(iz->v[G_VELRANGE]);
    if (pz->set[G_KEYRANGE]) {
        if (lo_of(pz->v[G_KEYRANGE]) > lo) lo = lo_of(pz->v[G_KEYRANGE]);
        if (hi_of(pz->v[G_KEYRANGE]) < hi) hi = hi_of(pz->v[G_KEYRANGE]);
    }
    if (pz->set[G_VELRANGE]) {
        if (lo_of(pz->v[G_VELRANGE]) > vlo) vlo = lo_of(pz->v[G_VELRANGE]);
        if (hi_of(pz->v[G_VELRANGE]) < vhi) vhi = hi_of(pz->v[G_VELRANGE]);
    }
    if (lo > hi || vlo > vhi) return;   /* ranges do not overlap */
    for (k = 0; k < G_N; k++) g[k] = iz->v[k] + (pz->set[k] && preset_additive(k) ? pz->v[k] : 0);
    if ((smp = sample_entry(in, s, map, id, path)) < 0 || (r = fmt_add_region(in)) == NULL) return;
    m = &in->smp[smp];
    fmt_region_defaults(r);
    r->sample = smp;
    r->lokey = lo; r->hikey = hi;
    r->lovel = vlo; r->hivel = vhi;
    r->vel_curve = FMT_VEL_SF2;
    r->fixed_key = iz->v[G_KEYNUM] >= 0 && iz->v[G_KEYNUM] <= 127 ? iz->v[G_KEYNUM] : -1;
    r->fixed_vel = iz->v[G_VELOCITY] >= 1 && iz->v[G_VELOCITY] <= 127 ? iz->v[G_VELOCITY] : -1;
    /* pitch */
    r->pitch_keycenter = iz->v[G_ROOT] >= 0 && iz->v[G_ROOT] <= 127 ? iz->v[G_ROOT] : (m->root >= 0 ? m->root : 60);
    r->pitch_keytrack = (float)g[G_SCALE];
    r->tune = (float)(g[G_COARSE] * 100 + g[G_FINE]) + m->tune;
    /* amplitude: attenuation in cB (spec units), pan in 0.1 % */
    r->volume = -(float)(g[G_ATTEN] < 0 ? 0 : g[G_ATTEN]) / 10.0f;
    r->pan = (float)(g[G_PAN] < -500 ? -500 : g[G_PAN] > 500 ? 500 : g[G_PAN]) / 5.0f;
    /* half of a linked stereo pair with no pan of its own: hard left / right, so the
     * pair (two regions) sounds like the stereo sample it was cut from */
    if (g[G_PAN] == 0 && (s->sh[id].type & 0x7fff) == 4) r->pan = -100.0f;
    if (g[G_PAN] == 0 && (s->sh[id].type & 0x7fff) == 2) r->pan = 100.0f;
    /* sample addresses, relative to the sample start */
    r->offset = g[G_START] + 32768LL * g[G_START_C];
    if (r->offset < 0) r->offset = 0;
    a = (int64_t)m->frames + g[G_END] + 32768LL * g[G_END_C];
    r->end = (a > (int64_t)m->frames ? (int64_t)m->frames : a) - 1;
    switch (iz->v[G_MODES] & 3) {
    case 1: r->loop_mode = FMT_LOOP_CONTINUOUS; break;
    case 3: r->loop_mode = FMT_LOOP_SUSTAIN; break;
    default: r->loop_mode = FMT_LOOP_NONE; break;
    }
    if (m->loop_start >= 0) {
        r->loop_start = m->loop_start + g[G_LSTART] + 32768LL * g[G_LSTART_C];
        r->loop_end = m->loop_end + g[G_LEND] + 32768LL * g[G_LEND_C] - 1;   /* SF2 end = first frame after */
        if (r->loop_start < 0 || r->loop_end <= r->loop_start || r->loop_end > r->end) {
            fmt_warn(in, "bad loop in %s", s->sh[id].name);
            r->loop_mode = FMT_LOOP_NONE;
        }
    } else if (r->loop_mode != FMT_LOOP_NONE)
        r->loop_mode = FMT_LOOP_NONE;
    if (iz->v[G_EXCL] > 0) r->group = r->off_by = iz->v[G_EXCL];
    /* filter: initialFilterFc in absolute cents, 13500 and above = open */
    if (g[G_FC] < 13500) r->cutoff = abs_hz(g[G_FC] < 1500 ? 1500 : g[G_FC]);
    r->resonance = (float)(g[G_Q] < 0 ? 0 : g[G_Q] > 960 ? 960 : g[G_Q]) / 10.0f;
    /* volume envelope */
    r->eg[0].delay = tc_s(g[G_VOLENV_DELAY]);
    r->eg[0].attack = tc_s(g[G_VOLENV_ATTACK]);
    r->eg[0].hold = tc_s(g[G_VOLENV_HOLD]);
    r->eg[0].decay = tc_s(g[G_VOLENV_DECAY]);
    r->eg[0].sustain = (float)(100.0 * pow(10.0, -(g[G_VOLENV_SUSTAIN] < 0 ? 0 : g[G_VOLENV_SUSTAIN] > 1440 ? 1440 : g[G_VOLENV_SUSTAIN]) / 200.0));
    r->eg[0].release = tc_s(g[G_VOLENV_RELEASE]);
    r->eg[0].hold_key = (float)g[G_VOLENV_KEYHOLD];
    r->eg[0].decay_key = (float)g[G_VOLENV_KEYDECAY];
    /* modulation envelope: drives pitch and filter */
    r->eg[1].delay = tc_s(g[G_MODENV_DELAY]);
    r->eg[1].attack = tc_s(g[G_MODENV_ATTACK]);
    r->eg[1].hold = tc_s(g[G_MODENV_HOLD]);
    r->eg[1].decay = tc_s(g[G_MODENV_DECAY]);
    r->eg[1].sustain = 100.0f - (float)(g[G_MODENV_SUSTAIN] < 0 ? 0 : g[G_MODENV_SUSTAIN] > 1000 ? 1000 : g[G_MODENV_SUSTAIN]) / 10.0f;
    r->eg[1].release = tc_s(g[G_MODENV_RELEASE]);
    r->eg[1].hold_key = (float)g[G_MODENV_KEYHOLD];
    r->eg[1].decay_key = (float)g[G_MODENV_KEYDECAY];
    r->eg[1].to_pitch = (float)g[G_MODENV_PITCH];
    r->eg[1].to_cutoff = (float)g[G_MODENV_FC];
    /* modulation LFO (pitch, filter, volume) and vibrato LFO (pitch) */
    r->lfo[0].delay = tc_s(g[G_MODLFO_DELAY]);
    r->lfo[0].freq = abs_hz(g[G_MODLFO_FREQ]);
    r->lfo[0].to_pitch = (float)g[G_MODLFO_PITCH];
    r->lfo[0].to_cutoff = (float)g[G_MODLFO_FC];
    r->lfo[0].to_volume = -(float)g[G_MODLFO_VOL] / 10.0f;
    r->lfo[2].delay = tc_s(g[G_VIBLFO_DELAY]);
    r->lfo[2].freq = abs_hz(g[G_VIBLFO_FREQ]);
    r->lfo[2].to_pitch = (float)g[G_VIBLFO_PITCH];
    r->lfo[2].cc1_pitch = 50.0f;   /* default modulator: mod wheel to vibrato, 50 cents */
    fmt_region_limits(r);
}

int fmt_sf2_load(fmt_inst_t *in, const char *path, int preset)
{
    sf2_t s;
    zone_t pglob, pz, iglob, iz;
    int *map, pb, ib, r, k;
    fmt_inst_init(in);
    snprintf(in->path, sizeof in->path, "%s", path);
    if ((r = sf2_open(&s, path)) != FMT_OK) { sf2_free(&s); return r; }
    if (preset < 0 || preset >= s.nph - 1) { sf2_free(&s); return FMT_ERR_RANGE; }
    snprintf(in->name, sizeof in->name, "%s", s.ph[preset].name);
    if ((map = malloc((size_t)s.nsh * sizeof *map)) == NULL) { sf2_free(&s); return FMT_ERR_MEM; }
    for (k = 0; k < s.nsh; k++) map[k] = -1;
    if (s.npm > 1 || s.nim > 1) fmt_unknown(in, "modulators");   /* beyond the terminal record */
    for (k = 0; k < s.npg; k++) if (!known_gen(s.pg[k].op)) fmt_unknown(in, "generator");
    memset(&pglob, 0, sizeof pglob);
    for (pb = s.ph[preset].bag; pb < s.ph[preset + 1].bag && pb < s.npb - 1; pb++) {
        int g0 = s.pb[pb].gen, g1 = s.pb[pb + 1].gen, inst;
        pz = pglob;
        zone_gens(&pz, s.pg, g0, g1, s.npg);
        if (g1 > s.npg) { fmt_warn(in, "damaged preset zone"); continue; }   /* cut file */
        if (g1 <= g0 || s.pg[g1 - 1].op != G_INSTRUMENT) {   /* no instrument: global zone (first only) */
            if (pb == s.ph[preset].bag) pglob = pz;
            continue;
        }
        inst = (uint16_t)s.pg[g1 - 1].amt;
        if (inst >= s.nih - 1) { fmt_warn(in, "bad instrument %d", inst); continue; }
        inst_defaults(&iglob);
        for (ib = s.ih[inst].bag; ib < s.ih[inst + 1].bag && ib < s.nib - 1; ib++) {
            int h0 = s.ib[ib].gen, h1 = s.ib[ib + 1].gen, j;
            iz = iglob;
            zone_gens(&iz, s.ig, h0, h1, s.nig);
            for (j = h0; j < h1 && j < s.nig; j++) if (!known_gen(s.ig[j].op)) fmt_unknown(in, "generator");
            if (h1 > s.nig) { fmt_warn(in, "damaged instrument zone"); continue; }
            if (h1 <= h0 || s.ig[h1 - 1].op != G_SAMPLE) {
                if (ib == s.ih[inst].bag) iglob = iz;
                continue;
            }
            make_region(in, &s, map, &iz, &pz, path);
        }
    }
    free(map);
    sf2_free(&s);
    return in->nrg ? FMT_OK : FMT_ERR_FORMAT;
}
