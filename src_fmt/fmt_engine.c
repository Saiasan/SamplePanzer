/* fmt_engine.c - region engine for SF2 / SFZ instruments (see fmt_engine.h).
 *
 * Behaviour taken from the public specs; choices the specs leave open are
 * marked "choice:" in the comments.
 */
#include "fmt_engine.h"
#include "st3_stretch.h"
#include "st3_voice.h"
#include "ui_pitchk.h"
#include "ui_filter3.h"
#include "ui_fmt.h"

#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define NCH 16
#define FAST_OFF_S 0.006f         /* choice: off_mode=fast fade, 6 ms */
#define BEND_CENTS 200.0f         /* SFZ bend_up default, SF2 default modulator */
#define FLOOR_DB (-96.0f)         /* envelope floor: 96 dB below full level */

/* disk streaming (see fmt_engine.h): per voice FMT_STRM_SLOTS buffers of
 * FMT_STRM_CHUNK frames, tagged (generation << 20 | chunk index) */
#define CHUNK_SHIFT 12
#define CHUNK ((int64_t)1 << CHUNK_SHIFT)
#define TAG_EMPTY 0xFFFFFFFFu
#define TAG(g, c) (((uint32_t)(g) << 20) | (uint32_t)(c))
#define ALD(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define AST(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)

enum { EG_DELAY, EG_ATTACK, EG_HOLD, EG_DECAY, EG_SUSTAIN, EG_RELEASE, EG_DONE };

typedef struct {
    int   stage, amp;             /* amp: decay/release linear in dB, else linear in level */
    float t, lvl, db;
    float delay, start, attack, hold, decay, sus, release;
} eg_t;

typedef struct {
    float t, ph, inc, delay, fade;
    int   shape;                  /* -1 triangle of the file, else the SHAPE edit (FMT_LFO1_*) */
    float rnd; uint32_t x;        /* random shape: value and generator */
} lfo_t;

typedef struct {
    float b0, b1, b2, a1, a2;     /* biquad, or b0 = one pole coefficient */
    float z1[2], z2[2];
    st3v_filt_t m;                /* the types played by st3_voice.c */
} filt_t;

typedef struct {
    float  *pcm;                  /* interleaved, ch channels: frames [0, head) */
    int     ch;
    int64_t frames;
    int64_t head;                 /* resident frames (== frames: whole sample in RAM) */
    float   rate;
} smp_t;

/* stream state of one voice slot. Written by the audio thread: gen, pos,
 * released and the descriptor (before gen). Written by the stream thread:
 * the buffers and their tags. gen 0 = voice idle. */
typedef struct {
    uint32_t gen;                 /* 1..4095 */
    uint32_t pos;                 /* playback frame at the end of the last block */
    uint32_t released;
    int      smp, loop;
    int64_t  ls, le, end;
    uint32_t tag[FMT_STRM_SLOTS];
    float   *buf[FMT_STRM_SLOTS];
    /* stream thread only */
    FILE    *f;
    int      fsmp;
} strm_t;

typedef struct {
    int     on;
    const fmt_region_t *rg;
    const smp_t *s;
    int     ch, key, vel, kp;      /* kp = key used for pitch / scaling (SF2 keynum) */
    uint32_t id;                   /* note-on batch, for the choke groups */
    uint32_t gen;                  /* stream generation (streaming mode) */
    int      hint;                 /* last stream slot hit */
    uint64_t age;
    int     released, pedal, one_shot;
    int     loop;                  /* FMT_LOOP_NONE / CONTINUOUS / SUSTAIN (resolved) */
    double  pos;
    int64_t ls, le, end;           /* loop [ls, le), playback end (exclusive) */
    float   cents0;                /* static pitch (key, tune, transpose) */
    float   rate_ratio;            /* sample rate / output rate */
    float   gain, pl, pr;          /* static gain, pan gains */
    float   amp_prev;              /* amplitude at the end of the previous block */
    float   fade, fade_dec;        /* fast off: 1 -> 0 */
    float   fc_cents0;             /* static cutoff offset (key, velocity) */
    float   fc_sm;                 /* ST3 SynthVCF: smoothed cutoff (Hz) */
    st3v_glide_t gl;              /* glide offset (semitones) */
    float   gain_to, xdb;          /* gain reached at the end of the block, extra dB */
    int     filt;
    st3v_ws_t ws;                  /* waveshaper state */
    eg_t    eg[3];
    lfo_t   lfo[3];
    filt_t  f;
    int     psts;                  /* reading through ps (PS/TS or STRETCH) */
    fmt_psts_t ps;
    /* ST3 envelopes 2 and 1 and LFO1 of the matrix modulations */
    st3v_env_t me2, me1;
    st3v_lfo_t lf1;
    float   m1, m1_raw;            /* last LFO1 value, bipolar one times the depth */
    /* SYNTH edits frozen at note-on (fmt_edit_t) */
    int     fty;                   /* filter type override, -1 = region's */
    int     vcf;                   /* filter model when fty < 0 (ST3V_*, 0: rg->fil_type) */
    st3v_fmodel_t vm;              /* settings of the filter played by st3_voice.c */
    int     btype;                 /* vflt_type() */
    int     foff;                  /* filter type edit "Off" */
    int     xfilt;                 /* filter added by an edit (region without one) */
    int     fsel;                  /* filt_key() of the edits the filter was chosen with */
    int     l1shape, l1free;       /* LFO1 shape and free run used by the voice */
    float   fbase;                 /* cutoff base (Hz) */
    float   vsrc;                  /* velocity source, bipolar */
    float   x_db, x_cut, x_cents, x_resq, x_lfo;   /* velocity amounts, LFO1 depth gain */
} voice_t;

struct fmt_engine {
    float rate;
    int nvoice;
    int *prog;                    /* loading indicator, 0..100 (fmt_engine_set_progress) */
    voice_t v[FMT_MAX_VOICES];
    const fmt_inst_t *in;
    /* regions played: those of in, or the last ones read for other macros */
    const fmt_region_t *rg;
    fmt_region_t *alt[2];
    const fmt_region_t *pend;     /* read by the worker, not played yet; under rmx */
    pthread_mutex_t rmx;
    smp_t *smp;
    int nsmp;
    size_t ram;
    int streaming;                /* some samples are not fully resident */
    strm_t *st;                   /* per voice, streaming mode */
    fmt_ppool_t *pp;              /* PS/TS and STRETCH readers */
    fmt_pmap_t **pmap;            /* per sample: [2 * sample + FMT_PMAP_*] */
    float *slotmem;
    uint32_t gen;
    uint64_t underruns;           /* frames read before the stream delivered them */
    int *seq;                     /* round robin counter per region */
    int seqk[128];                /* note-ons per note number (seq_key regions) */
    int *rrg;                     /* per rr_grp: take played last, -1 = none yet */
    uint32_t *rrg_id;             /* per rr_grp: note event that last stepped it */
    int nrrg;
    uint32_t rr_lcg;              /* random takes, apart from the per-note random */
    uint8_t is_sw[128];           /* keys that are a sw_last keyswitch */
    int sw_last, prev_key;
    uint8_t down[NCH][128];
    uint8_t on_vel[NCH][128];
    uint64_t on_frame[NCH][128];
    uint8_t pend_rel[NCH][128];   /* note off seen while the pedal was down */
    st3v_keys_t keys[NCH][FMT_ELEMS];  /* mono modes: held keys */
    int cc1[NCH], pedal[NCH], bend[NCH];
    float at[NCH], expr[NCH];     /* channel pressure, CC11: 0..1, 0.5 at creation (ST3) */
    int16_t ccv[NCH][128];        /* last value of each CC since the load, -1 = none */
    uint64_t frame, age;
    uint32_t id, lcg;
    float tempo;                  /* PS/TS and STRETCH speed factor (loop sync) */
    float bpm;                    /* host tempo for the LFO2 sync, 0 = none */
    /* ST3 LFO2 per element: state and output */
    st3v_lfo_t l2[FMT_ELEMS];
    float l2_out[FMT_ELEMS];
    fmt_edit_t ed;                /* SYNTH edits (fmt_engine_set_edit) */
    st3v_lfo_t xl2;               /* LFO2 of the edit amounts, and its bipolar output */
    float xl2_out;
    /* 0.2.6: level per instrument format (user setting, dB), format of the
     * instrument loaded (FMT_KIND_*, from its file name) */
    float gain_db[FMT_KIND_N];
    int kind;
};

/* ---- helpers ------------------------------------------------------------- */

static float db2lin(float db) { return powf(10.0f, db / 20.0f); }
static float clampf(float x, float lo, float hi) { return x < lo ? lo : x > hi ? hi : x; }

static float rnd01(fmt_engine_t *e)
{
    e->lcg = e->lcg * 1664525u + 1013904223u;
    return (float)(e->lcg >> 8) / 16777216.0f;
}

/* ---- envelope (DAHDSR) --------------------------------------------------- */

static void eg_init(eg_t *g, const fmt_eg_t *p, int amp, int kp)
{
    float k = (float)(60 - kp);
    memset(g, 0, sizeof *g);
    g->amp = amp;
    g->delay = p->delay > 0 ? p->delay : 0;
    g->start = clampf(p->start / 100.0f, 0, 1);
    g->attack = p->attack > 0 ? p->attack : 0;
    /* SF2 keynumTo*: timecents per key, relative to key 60 */
    g->hold = (p->hold > 0 ? p->hold : 0) * powf(2.0f, k * p->hold_key / 1200.0f);
    g->decay = (p->decay > 0 ? p->decay : 0) * powf(2.0f, k * p->decay_key / 1200.0f);
    g->sus = clampf(p->sustain / 100.0f, 0, 1);
    g->release = p->release > 0.0005f ? p->release : 0.0005f;
    g->stage = EG_DELAY;
}

static void eg_release(eg_t *g)
{
    if (g->stage >= EG_RELEASE) return;
    g->db = g->lvl > 1e-5f ? 20.0f * log10f(g->lvl) : FLOOR_DB;
    g->stage = EG_RELEASE;
    g->t = 0;
}

/* advances the envelope by dt seconds, returns the level */
static float eg_run(eg_t *g, float dt)
{
    while (dt > 0) {
        float rem;
        switch (g->stage) {
        case EG_DELAY:
            rem = g->delay - g->t;
            if (dt < rem) { g->t += dt; g->lvl = 0; return 0; }
            dt -= rem; g->t = 0; g->lvl = g->start; g->stage = EG_ATTACK;
            break;
        case EG_ATTACK:           /* linear in level, start -> 1 */
            rem = g->attack - g->t;
            if (dt < rem) { g->t += dt; g->lvl = g->start + (1.0f - g->start) * g->t / g->attack; return g->lvl; }
            dt -= rem; g->t = 0; g->lvl = 1; g->stage = EG_HOLD;
            break;
        case EG_HOLD:
            rem = g->hold - g->t;
            if (dt < rem) { g->t += dt; return g->lvl; }
            dt -= rem; g->t = 0; g->db = 0; g->stage = EG_DECAY;
            break;
        case EG_DECAY:
            if (g->decay <= 0) { g->lvl = g->sus; g->stage = EG_SUSTAIN; break; }
            if (g->amp) {         /* SF2: linear in dB, full level to -96 dB in 'decay' */
                float sdb = g->sus > 1e-5f ? 20.0f * log10f(g->sus) : FLOOR_DB;
                g->db += FLOOR_DB / g->decay * dt;
                if (g->db <= sdb) { g->lvl = g->sus; g->stage = EG_SUSTAIN; }
                else g->lvl = db2lin(g->db);
            } else {              /* linear, 1 -> 0 in 'decay', stops at sustain */
                g->lvl -= dt / g->decay;
                if (g->lvl <= g->sus) { g->lvl = g->sus; g->stage = EG_SUSTAIN; }
            }
            return g->lvl;
        case EG_SUSTAIN:
            g->lvl = g->sus;
            if (g->amp && g->sus <= 0) g->stage = EG_DONE;
            return g->lvl;
        case EG_RELEASE:
            if (g->amp) {
                g->db += FLOOR_DB / g->release * dt;
                if (g->db <= FLOOR_DB) { g->lvl = 0; g->stage = EG_DONE; }
                else g->lvl = db2lin(g->db);
            } else {
                g->lvl -= dt / g->release;
                if (g->lvl <= 0) { g->lvl = 0; g->stage = EG_DONE; }
            }
            return g->lvl;
        default:
            g->lvl = 0;
            return 0;
        }
    }
    return g->lvl;
}

/* ---- LFO (triangle, starts at 0 rising) ---------------------------------- */

static void lfo_init(lfo_t *o, const fmt_lfo_t *p, float rate)
{
    memset(o, 0, sizeof *o);
    o->inc = p->freq > 0 ? p->freq / rate : 0;
    o->delay = p->delay > 0 ? p->delay : 0;
    o->fade = p->fade > 0 ? p->fade : 0;
    o->shape = -1;
}

/* value -1..1 times the fade-in depth, after n frames */
static float lfo_run(lfo_t *o, int n, float rate)
{
    float dt = (float)n / rate, d, x;
    if (o->inc <= 0) return 0;
    o->t += dt;
    if (o->t < o->delay) return 0;
    d = o->fade > 0 ? clampf((o->t - o->delay) / o->fade, 0, 1) : 1;
    o->ph += o->inc * (float)n;
    if (o->shape == FMT_LFO1_RANDOM && o->ph >= 1.0f) {
        o->x = o->x * 0x41c64e6du + 0x3039u;
        o->rnd = (float)(o->x & 0x3fffffffu) * 1.8626451e-9f - 1.0f;
    }
    o->ph -= floorf(o->ph);
    switch (o->shape) {
    case FMT_LFO1_SQUARE: return (o->ph < 0.5f ? 1.0f : -1.0f) * d;
    case FMT_LFO1_SAW:    return (2.0f * o->ph - 1.0f) * d;
    case FMT_LFO1_SINE:   return sinf(6.2831853f * o->ph) * d;
    case FMT_LFO1_RANDOM: return o->rnd * d;
    default: break;
    }
    x = o->ph < 0.25f ? 4 * o->ph : o->ph < 0.75f ? 2 - 4 * o->ph : 4 * o->ph - 4;
    return x * d;
}

/* ---- filter -------------------------------------------------------------- */

/* SF2 / SFZ filters and the 2 pole ones: RBJ cookbook biquads. Q 0.7071 = Butterworth */
static void filt_set(filt_t *f, int type, float fc, float q, float rate)
{
    float w, cw, sw, al, a0;
    fc = clampf(fc, 10.0f, rate * 0.45f);
    w = 2.0f * 3.14159265f * fc / rate;
    if (type == FMT_FIL_LPF_1P || type == FMT_FIL_HPF_1P) {
        f->b0 = 1.0f - expf(-w);
        return;
    }
    cw = cosf(w); sw = sinf(w);
    al = sw / (2.0f * q);
    a0 = 1.0f + al;
    switch (type) {
    case FMT_FIL_HPF_2P: f->b0 = (1 + cw) / 2; f->b1 = -(1 + cw); f->b2 = (1 + cw) / 2; break;
    case FMT_FIL_BPF_2P: f->b0 = al; f->b1 = 0; f->b2 = -al; break;
    case FMT_FIL_BRF_2P: f->b0 = 1; f->b1 = -2 * cw; f->b2 = 1; break;
    default:             f->b0 = (1 - cw) / 2; f->b1 = 1 - cw; f->b2 = (1 - cw) / 2; break;
    }
    f->b0 /= a0; f->b1 /= a0; f->b2 /= a0;
    f->a1 = -2 * cw / a0; f->a2 = (1 - al) / a0;
}

static float filt_run(filt_t *f, int type, int c, float x)
{
    float y;
    if (type == FMT_FIL_LPF_1P || type == FMT_FIL_HPF_1P) {
        f->z1[c] += f->b0 * (x - f->z1[c]);
        return type == FMT_FIL_LPF_1P ? f->z1[c] : x - f->z1[c];
    }
    y = f->b0 * x + f->z1[c];         /* transposed direct form II */
    f->z1[c] = f->b1 * x - f->a1 * y + f->z2[c];
    f->z2[c] = f->b2 * x - f->a2 * y;
    return y;
}

/* filter type of an edit: family (1 LP, 2 BP, 3 HP) and slope (1 6 dB,
 * 2 12 dB, 3 18 dB, 4 24 dB); 0 keeps the region's family / pole count */
static int edit_ftype(const fmt_region_t *rg, int fam, int slope)
{
    static const int tab[3][4] = {
        { FMT_FIL_LPF_1P, FMT_FIL_LPF_2P, FMT_FIL_LPF_3P, FMT_FIL_LPF_4P },
        { FMT_FIL_BPF_2P, FMT_FIL_BPF_2P, FMT_FIL_BPF_3P, FMT_FIL_BPF_4P },
        { FMT_FIL_HPF_1P, FMT_FIL_HPF_2P, FMT_FIL_HPF_3P, FMT_FIL_HPF_4P } };
    int t = rg->cutoff > 0 && !rg->vcf ? rg->fil_type : FMT_FIL_LPF_2P, rf = 1, rs = 2;
    if (!fam && !slope) return -1;
    switch (t) {
    case FMT_FIL_LPF_1P: case FMT_FIL_LPF_1S: rs = 1; break;
    case FMT_FIL_LPF_3P: rs = 3; break;
    case FMT_FIL_LPF_4P: rs = 4; break;
    case FMT_FIL_HPF_1P: case FMT_FIL_HPF_1S: rf = 3; rs = 1; break;
    case FMT_FIL_HPF_2P: rf = 3; break;
    case FMT_FIL_HPF_3P: rf = 3; rs = 3; break;
    case FMT_FIL_HPF_4P: rf = 3; rs = 4; break;
    case FMT_FIL_BPF_2P: rf = 2; break;
    case FMT_FIL_BPF_3P: rf = 2; rs = 3; break;
    case FMT_FIL_BPF_4P: rf = 2; rs = 4; break;
    default: break;
    }
    if (fam >= 1 && fam <= 3) rf = fam;
    if (slope >= 1 && slope <= 4) rs = slope;
    return tab[rf - 1][rs - 1];
}

/* SYNTH filter type and slope frozen at note-on (0.2.6). Type 0 keeps the
 * 0.2.5 edits (ftype 1..3, slope 1..3 = 6/12/24 dB); the ST3 types:
 * VCF -> the synth filter of that family and slope; M Ladder -> the ladder
 * with the output mix of that family (LP: stage n, BP: stage n+1 - stage n
 * as the ST3 presets, HP: binomial difference [INFERE]), Peak = its input
 * {1,0,0,0,0}; Notch, Formant, Phaser -> those models (formant size and
 * phaser stages of the region when it has that model, else 0.5 / 2);
 * O-Type -> the 2 pole filters, C-Type and R-Type -> the 4 pole low pass
 * [INFERE: not analysed, approximations]. Drive: the region's when it has
 * the same model, else none. No slope given: the region's, else 24 dB low
 * pass, 12 dB band / high pass. */
static void voice_ftype(const fmt_edit_t *x, voice_t *v, const fmt_region_t *r)
{
    static const float ml[3][4][5] = {
        { { 0, 1, 0, 0, 0 }, { 0, 0, 1, 0, 0 }, { 0, 0, 0, 1, 0 }, { 0, 0, 0, 0, 1 } },
        { { 0, -1, 1, 0, 0 }, { 0, 0, -1, 1, 0 }, { 0, 0, 0, -1, 1 }, { 0, 0, 0, -1, 1 } },
        { { 1, -1, 0, 0, 0 }, { 1, -2, 1, 0, 0 }, { 1, -3, 3, -1, 0 }, { 1, -4, 6, -4, 1 } } };
    int t = x->f3, s = x->s3, fam = ui_f3_family(t), want = 0, i;
    v->vcf = r->vcf;
    v->vm = r->vm;
    v->foff = 0;
    v->fty = -1;
    switch (t) {
    case UI_F3_PRESET:
        if (x->ftype || x->slope || s) v->fty = edit_ftype(r, x->ftype, s ? s : x->slope == 3 ? 4 : x->slope);
        return;
    case UI_F3_OFF: v->foff = 1; return;
    case UI_F3_VCF_LP: case UI_F3_VCF_HP: case UI_F3_VCF_BP:
    case UI_F3_O_LP: case UI_F3_O_HP: case UI_F3_O_BP: case UI_F3_C_LP: case UI_F3_R_LP:
        if (!s && (t == UI_F3_C_LP || t == UI_F3_R_LP)) s = 4;
        else if (!s && t >= UI_F3_O_LP) s = 2;
        else if (!s && (r->vcf || r->cutoff <= 0)) s = fam == 1 ? 4 : 2;
        v->fty = edit_ftype(r, fam, s);
        return;
    case UI_F3_O_NOTCH: v->fty = FMT_FIL_BRF_2P; return;
    case UI_F3_ML_LP: case UI_F3_ML_HP: case UI_F3_ML_BP: case UI_F3_PEAK:
        want = ST3V_LADDER;
        break;
    case UI_F3_NOTCH: want = ST3V_NOTCH; break;
    case UI_F3_FORMANT: want = ST3V_FORMANT; break;
    case UI_F3_PHASER: want = ST3V_PHASER; break;
    default: return;
    }
    if (r->vcf != want) {
        v->vcf = v->vm.kind = want; v->vm.sat = 0; v->vm.drive = 0.0f;
        v->vm.size = 0.5f; v->vm.stages = 2;
    }
    if (want == ST3V_LADDER) {
        if (t == UI_F3_PEAK) { v->vm.mix[0] = 1.0f; for (i = 1; i < 5; i++) v->vm.mix[i] = 0.0f; }
        else {
            if (!s) s = fam == 1 ? 4 : 2;
            for (i = 0; i < 5; i++) v->vm.mix[i] = ml[fam - 1][s - 1][i];
        }
    }
}

/* ST3V_* kind of a FMT_FIL_* type played by st3_voice.c, -1 for the others */
static int st3_kind(int type)
{
    switch (type) {
    case FMT_FIL_LPF_4P: return ST3V_LP4;
    case FMT_FIL_HPF_4P: return ST3V_HP4;
    case FMT_FIL_BPF_4P: return ST3V_BP4;
    case FMT_FIL_LPF_3P: return ST3V_LP3;
    case FMT_FIL_HPF_3P: return ST3V_HP3;
    case FMT_FIL_BPF_3P: return ST3V_BP3;
    case FMT_FIL_LPF_1S: return ST3V_LP1;
    case FMT_FIL_HPF_1S: return ST3V_HP1;
    default: return -1;
    }
}

/* biquad type the voice plays, -1 when its filter is v->vm (st3_voice.c) */
static int vflt_type(voice_t *v)
{
    int t = v->fty >= 0 ? v->fty : v->rg->fil_type, k;
    if (v->fty < 0 && v->vcf) { v->vm.kind = v->vcf; return -1; }
    k = st3_kind(t);
    if (k < 0) return t;
    v->vm.kind = k;
    return -1;
}

static void vflt_set(const fmt_engine_t *e, voice_t *v, float fc, float q)
{
    if (v->btype < 0) st3v_filt_set(&v->f.m, &v->vm, fc, q, e->rate);
    else filt_set(&v->f, v->btype, fc, q, e->rate);
}

/* n frames in place; r NULL: mono */
static void vflt_run(voice_t *v, float *l, float *r, int n)
{
    int i;
    if (v->btype < 0) { st3v_filt_run(&v->f.m, &v->vm, l, r, n); return; }
    for (i = 0; i < n; i++) l[i] = filt_run(&v->f, v->btype, 0, l[i]);
    if (r) for (i = 0; i < n; i++) r[i] = filt_run(&v->f, v->btype, 1, r[i]);
}

/* ---- engine -------------------------------------------------------------- */

static void mono_reset(fmt_engine_t *e)
{
    int c, el;
    for (c = 0; c < NCH; c++)
        for (el = 0; el < FMT_ELEMS; el++) st3v_keys_reset(&e->keys[c][el]);
}

static pthread_once_t tables_once = PTHREAD_ONCE_INIT;
static void voice_tables(void) { st3v_init(); }

fmt_engine_t *fmt_engine_create(float rate, int voices)
{
    fmt_engine_t *e = calloc(1, sizeof *e);
    int k;
    if (!e) return NULL;
    pthread_mutex_init(&e->rmx, NULL);
    e->rate = rate > 0 ? rate : 44100.0f;
    e->tempo = 1.0f;
    pthread_once(&tables_once, voice_tables);
    e->nvoice = voices < 1 ? 1 : voices > FMT_MAX_VOICES ? FMT_MAX_VOICES : voices;
    e->sw_last = e->prev_key = -1;
    e->lcg = 0x12345678u;
    for (k = 0; k < NCH; k++) e->at[k] = e->expr[k] = 0.5f;
    mono_reset(e);
    fmt_edit_neutral(&e->ed);
    e->gain_db[FMT_KIND_ST3] = FMT_GAIN_ST3_DEF;
    st3v_lfo_start(&e->xl2, FMT_LFO1_TRI, 0, 0, 0.0f, 0.0f, e->rate, 0x2468ace1u);
    return e;
}

void fmt_edit_neutral(fmt_edit_t *x)
{
    int d, k;
    memset(x, 0, sizeof *x);
    x->lfo_rate_mul = 1.0f;
    for (d = 0; d < 2; d++) for (k = 0; k < 4; k++) x->env_mul[d][k] = 1.0f;
    x->lfo_shape = x->lfo_free = x->lfo2_shape = x->mode = x->gl_prop = -1;
    x->lfo2_rate_mul = x->ptime_mul = x->pcurve = 1.0f;
}

static float oct8(float v) { return v != 0.0f ? powf(2.0f, v / 8.0f) : 1.0f; }

void fmt_edit_from_ui(fmt_edit_t *x, const float *u)
{
    static const int shape[6] = { -1, FMT_LFO1_TRI, FMT_LFO1_SQUARE, FMT_LFO1_SAW, FMT_LFO1_SINE, FMT_LFO1_RANDOM };
    static const int mode[5] = { -1, 1, 2, 2, 0 }, prop[5] = { -1, 0, 0, 1, 0 };
    int d, k, i;
    fmt_edit_neutral(x);
    x->cents = u[FMT_UI_TRANSPOSE] * 100.0f + u[FMT_UI_FINE];
    x->db = u[FMT_UI_VOLUME];
    x->cut_oct = u[FMT_UI_CUTOFF] / 8.0f;
    x->res_n = (int)u[FMT_UI_RESO];
    x->ftype = (int)u[FMT_UI_FTYPE];
    x->slope = (int)u[FMT_UI_SLOPE];
    x->f3 = ui_f3_clamp((int)u[FMT_UI_FTYPE3]);
    x->s3 = ui_s3_clamp((int)u[FMT_UI_SLOPE3]);
    for (d = 0; d < 2; d++) {
        const int b = d ? FMT_UI_MA : FMT_UI_AA;
        static const int st[4] = { 0, 1, 2, 4 };   /* A H D R; S at +3 */
        for (k = 0; k < 4; k++) x->env_mul[d][k] = oct8(u[b + st[k]]);
        x->env_sus[d] = u[b + 3] / 63.0f;
    }
    i = (int)u[FMT_UI_LSHAPE];
    x->lfo_shape = i >= 0 && i <= 5 ? shape[i] : -1;
    x->lfo_sync_hz = u[FMT_UI_L1SYNC_HZ];
    x->lfo_rate_mul = x->lfo_sync_hz > 0.0f ? 1.0f : oct8(u[FMT_UI_LRATE]);
    x->lfo_depth_n = (int)u[FMT_UI_LDEPTH];
    x->lfo_delay_n = (int)u[FMT_UI_LDELAY];
    x->lfo_phase_add = u[FMT_UI_LPHASE] / 360.0f;
    x->lfo_fade_n = (int)u[FMT_UI_LFADE];
    i = (int)u[FMT_UI_LFREE];
    x->lfo_free = i == 1 ? 0 : i == 2 ? 1 : -1;
    x->e2_cut = u[FMT_UI_E2FILT] * 0.1f;
    x->e2_pitch = u[FMT_UI_E2PITCH] * 0.1f;
    x->bend = u[FMT_UI_BENDER];
    x->v_db = u[FMT_UI_VAMP];
    x->v_cut = u[FMT_UI_VFILT] * 0.1f;
    x->v_pitch = u[FMT_UI_VPITCH] * 0.1f;
    x->v_e2sus_db = u[FMT_UI_VE2S];
    x->v_lfo_db = u[FMT_UI_VLFO] * 0.2f;
    x->v_res = u[FMT_UI_VRES] * 0.1f;
    x->l1_db = ui_amt_units(u[FMT_UI_L1LEVEL], 1);
    x->l1_pitch = ui_amt_units(u[FMT_UI_L1PITCH], 10) * 0.1f;
    x->l1_cut = ui_amt_units(u[FMT_UI_L1FILT], 10) * 0.1f;
    x->l2_db = ui_amt_units(u[FMT_UI_L2LEVEL], 1);
    x->l2_pitch = ui_amt_units(u[FMT_UI_L2PITCH], 10) * 0.1f;
    x->l2_cut = ui_amt_units(u[FMT_UI_L2FILT], 10) * 0.1f;
    x->l2_pan = u[FMT_UI_L2PAN] / 60.0f;
    i = (int)u[FMT_UI_L2SHAPE];
    x->lfo2_shape = i >= 0 && i <= 5 ? shape[i] : -1;
    x->lfo2_sync_hz = u[FMT_UI_L2SYNC_HZ];
    x->lfo2_rate_mul = x->lfo2_sync_hz > 0.0f ? 1.0f : oct8(u[FMT_UI_L2RATE]);
    x->lfo2_depth_add = u[FMT_UI_L2DEPTH] * 0.01f;
    i = (int)u[FMT_UI_VMODE];
    if (i < 0 || i > 4) i = 0;
    x->mode = mode[i];
    x->gl_prop = prop[i];
    x->ptime_mul = oct8(u[FMT_UI_PTIME]);
    x->pcurve = (100.0f + u[FMT_UI_PCURVE]) * 0.01f;
}

void fmt_engine_set_edit(fmt_engine_t *e, const fmt_edit_t *x)
{
    int m = e->ed.mode, g = e->ed.gl_prop;
    e->ed = *x;
    if (x->mode != m || x->gl_prop != g) mono_reset(e);   /* held lists of the old mode */
}

void fmt_engine_unload(fmt_engine_t *e)
{
    int k;
    for (k = 0; k < FMT_MAX_VOICES; k++) e->v[k].on = 0;
    for (k = 0; k < e->nsmp; k++) free(e->smp[k].pcm);
    if (e->st)
        for (k = 0; k < e->nvoice; k++)
            if (e->st[k].f) fclose(e->st[k].f);
    if (e->pmap)
        for (k = 0; k < 2 * e->nsmp; k++) fmt_pmap_free(e->pmap[k]);
    free(e->pmap);
    fmt_ppool_free(e->pp);
    e->pmap = NULL; e->pp = NULL;
    for (k = 0; k < FMT_MAX_VOICES; k++) e->v[k].psts = 0;
    free(e->st);
    free(e->slotmem);
    free(e->smp);
    free(e->seq); free(e->rrg); free(e->rrg_id);
    e->rrg = NULL; e->rrg_id = NULL; e->nrrg = 0;
    free(e->alt[0]); free(e->alt[1]);
    e->alt[0] = e->alt[1] = NULL;
    e->rg = e->pend = NULL;
    e->smp = NULL; e->seq = NULL; e->nsmp = 0; e->ram = 0; e->in = NULL;
    e->st = NULL; e->slotmem = NULL; e->streaming = 0; e->underruns = 0;
    memset(e->is_sw, 0, sizeof e->is_sw);
    e->sw_last = e->prev_key = -1;
    mono_reset(e);
}

void fmt_engine_destroy(fmt_engine_t *e)
{
    if (!e) return;
    fmt_engine_unload(e);
    pthread_mutex_destroy(&e->rmx);
    free(e);
}

size_t fmt_engine_ram(const fmt_engine_t *e) { return e->ram; }
void fmt_engine_seed(fmt_engine_t *e, uint32_t seed) { e->lcg = seed; }

/* PS/TS and STRETCH: pitch maps of the resident samples their regions use,
 * and the reader pool. On failure the regions are resampled. */
static void psts_load(fmt_engine_t *e, const fmt_inst_t *in)
{
    int k;
    float maxrate = 0;
    for (k = 0; k < in->nrg; k++) {
        const fmt_region_t *r = &in->rg[k];
        const smp_t *d;
        if (!r->psts || r->sample < 0 || r->sample >= e->nsmp) continue;
        d = &e->smp[r->sample];
        if (!d->pcm || d->head != d->frames) continue;
        if (d->rate > maxrate) maxrate = d->rate;
        if (r->psts != 2) continue;
        if (!e->pmap && !(e->pmap = calloc((size_t)(2 * e->nsmp), sizeof *e->pmap))) return;
        if (!e->pmap[2 * r->sample + (r->psts_map ? 1 : 0)])
            e->pmap[2 * r->sample + (r->psts_map ? 1 : 0)] =
                fmt_pmap_build(d->pcm, d->ch, d->frames, d->rate, in->smp[r->sample].loop_start,
                               in->smp[r->sample].loop_end, r->psts_map ? FMT_PMAP_NOTE : FMT_PMAP_PHRASE);
    }
    if (maxrate > 0) e->pp = fmt_ppool_create((int)(maxrate / 20.0f) + 2);   /* grain >= 20 Hz */
}

void fmt_engine_set_reader(fmt_engine_t *e, fmt_inst_t *in, int reader)
{
    int k;
    if (reader < 1 || reader > 3 || e->in != in) return;
    in->reader = reader;
    for (k = 0; k < in->nrg; k++) fmt_region_reader(&in->rg[k], reader);
    if (e->pmap)
        for (k = 0; k < 2 * e->nsmp; k++) fmt_pmap_free(e->pmap[k]);
    free(e->pmap);
    fmt_ppool_free(e->pp);
    e->pmap = NULL; e->pp = NULL;
    psts_load(e, in);
}

int fmt_engine_kind_of(const char *path)
{
    size_t n = strlen(path);
    const char *x = n >= 5 ? path + n - 5 : path;
    if (n >= 5 && (x[0] == '.') && (x[1] | 32) == 's' && (x[2] | 32) == 't' && x[3] == '3' && (x[4] | 32) == 'i')
        return FMT_KIND_ST3;
    x = n >= 4 ? path + n - 4 : path;
    if (n >= 4 && x[0] == '.' && (x[1] | 32) == 's' && (x[2] | 32) == 'f' && x[3] == '2') return FMT_KIND_SF2;
    return FMT_KIND_SFZ;
}

void fmt_engine_set_gain(fmt_engine_t *e, int kind, float db)
{
    if (kind >= 0 && kind < FMT_KIND_N) e->gain_db[kind] = db;
}

int fmt_engine_kind(const fmt_engine_t *e)
{
    return e->kind;
}

int fmt_engine_load(fmt_engine_t *e, const fmt_inst_t *in, size_t ram_max, char *report, size_t report_len)
{
    int k, nused = 0, nskip = 0;
    uint64_t need = 0;            /* can pass 4 GB on 32 bits */
    int64_t head = -1;            /* -1: whole samples */
    uint8_t *used;
    fmt_engine_unload(e);
    e->kind = fmt_engine_kind_of(in->path);
    used = calloc((size_t)(in->nsmp > 0 ? in->nsmp : 1), 1);
    e->smp = calloc((size_t)(in->nsmp > 0 ? in->nsmp : 1), sizeof *e->smp);
    e->seq = calloc((size_t)(in->nrg > 0 ? in->nrg : 1), sizeof *e->seq);
    if (!used || !e->smp || !e->seq) { free(used); fmt_engine_unload(e); return FMT_ERR_MEM; }
    memset(e->seqk, 0, sizeof e->seqk);
    for (k = 0; k < in->nrg; k++)
        if (in->rg[k].rr_grp >= e->nrrg) e->nrrg = in->rg[k].rr_grp + 1;
    if (e->nrrg) {
        e->rrg = malloc((size_t)e->nrrg * sizeof *e->rrg);
        e->rrg_id = malloc((size_t)e->nrrg * sizeof *e->rrg_id);
        if (!e->rrg || !e->rrg_id) { free(used); fmt_engine_unload(e); return FMT_ERR_MEM; }
        for (k = 0; k < e->nrrg; k++) { e->rrg[k] = -1; e->rrg_id[k] = e->id - 1; }
    }
    e->rr_lcg = 0x2545f491u;
    e->nsmp = in->nsmp;
    for (k = 0; k < in->nrg; k++) {
        const fmt_region_t *r = &in->rg[k];
        if (r->sample >= 0 && r->sample < in->nsmp) used[r->sample] = 1;
        if (r->sw_last >= 0 && r->sw_last < 128) e->is_sw[r->sw_last] = 1;
        if (r->sw_default >= 0 && r->sw_default < 128 && e->sw_last < 0) e->sw_last = r->sw_default;
    }
    for (k = 0; k < in->nsmp; k++)
        if (used[k] && in->smp[k].status == FMT_SMP_OK)
            need += (uint64_t)in->smp[k].frames * (uint64_t)in->smp[k].ch * sizeof(float);
    if (ram_max && need > ram_max) {
        /* streaming: stream buffers, then the same head length for every sample */
        size_t slots = (size_t)e->nvoice * FMT_STRM_SLOTS * (size_t)CHUNK * 2 * sizeof(float), per = 0;
        for (k = 0; k < in->nsmp; k++)
            if (used[k] && in->smp[k].status == FMT_SMP_OK) per += (size_t)in->smp[k].ch * sizeof(float);
        if (ram_max < slots || !per || (ram_max - slots) / per < (size_t)CHUNK) {
            if (report) snprintf(report, report_len, "samples need %lu MB, budget %lu MB too small to stream",
                                 (unsigned long)(need >> 20), (unsigned long)(ram_max >> 20));
            free(used); fmt_engine_unload(e); return FMT_ERR_MEM;
        }
        head = (int64_t)((ram_max - slots) / per) & ~(CHUNK - 1);
        e->st = calloc((size_t)e->nvoice, sizeof *e->st);
        e->slotmem = malloc(slots);
        if (!e->st || !e->slotmem) { free(used); fmt_engine_unload(e); return FMT_ERR_MEM; }
        for (k = 0; k < e->nvoice; k++) {
            int j;
            for (j = 0; j < FMT_STRM_SLOTS; j++) {
                e->st[k].tag[j] = TAG_EMPTY;
                e->st[k].buf[j] = e->slotmem + ((size_t)k * FMT_STRM_SLOTS + (size_t)j) * (size_t)CHUNK * 2;
            }
            e->st[k].fsmp = -1;
        }
        e->ram = slots;
        e->streaming = 1;
    }
    {
        int nu = 0, done = 0;
        for (k = 0; k < in->nsmp; k++) nu += used[k] != 0;
    for (k = 0; k < in->nsmp; k++) {
        const fmt_sample_t *s = &in->smp[k];
        smp_t *d = &e->smp[k];
        FILE *f;
        int64_t got = 0, h;
        if (!used[k]) continue;
        if (e->prog) __atomic_store_n(e->prog, done++ * 100 / nu, __ATOMIC_RELAXED);
        if (s->status != FMT_SMP_OK || !s->frames || s->ch < 1 || s->ch > 2) { nskip++; continue; }
        h = head < 0 || head > (int64_t)s->frames ? (int64_t)s->frames : head;
        d->pcm = malloc((size_t)h * (size_t)s->ch * sizeof(float));
        if (!d->pcm) { free(used); fmt_engine_unload(e); return FMT_ERR_MEM; }
        if ((f = fmt_fopen(s->path)) != NULL) {
            while (got < h) {
                uint32_t n = h - got > 65536 ? 65536u : (uint32_t)(h - got);
                int r = fmt_sample_read(s, f, (uint32_t)got, n, d->pcm + got * s->ch);
                if (r <= 0) break;
                got += r;
            }
            fclose(f);
        }
        if (got < h) { free(d->pcm); d->pcm = NULL; nskip++; continue; }
        d->ch = s->ch;
        d->frames = s->frames;
        d->head = h;
        d->rate = (float)s->rate;
        e->ram += (size_t)h * (size_t)s->ch * sizeof(float);
        nused++;
    }
        if (e->prog) __atomic_store_n(e->prog, 100, __ATOMIC_RELAXED);
    }
    free(used);
    e->in = in;
    e->rg = in->rg;
    memset(e->ccv, 0xff, sizeof e->ccv);
    {
        int j;
        for (j = 0; j < FMT_ELEMS; j++) {
            st3v_lfo_start(&e->l2[j], in->lfo2_shape[j], 0, 0, in->lfo2_phase[j], 0.0f, e->rate, 1u + (uint32_t)j);
            e->l2_out[j] = 0.0f;
        }
    }
    psts_load(e, in);
    if (report) {
        if (e->streaming)
            snprintf(report, report_len, "%d samples streamed, head %ld frames (%lu KB with buffers), %d skipped",
                     nused, (long)head, (unsigned long)(e->ram >> 10), nskip);
        else
            snprintf(report, report_len, "%d samples loaded (%lu KB), %d skipped", nused, (unsigned long)(e->ram >> 10), nskip);
    }
    return FMT_OK;
}

/* ---- voices -------------------------------------------------------------- */

static voice_t *voice_alloc(fmt_engine_t *e)
{
    int k, best = -1;
    for (k = 0; k < e->nvoice; k++)
        if (!e->v[k].on) return &e->v[k];
    /* steal: oldest released voice, else oldest */
    for (k = 0; k < e->nvoice; k++)
        if (e->v[k].released && (best < 0 || e->v[k].age < e->v[best].age)) best = k;
    if (best < 0)
        for (k = 0; k < e->nvoice; k++)
            if (best < 0 || e->v[k].age < e->v[best].age) best = k;
    return &e->v[best];
}

/* ---- ST3 modulators (st3_voice.c) ---------------------------------------- */

/* edited envelope time (s): t = max(t, 0.01) * mul, at most 30 s, when edited */
static float edit_time(float t, float mul)
{
    if (mul == 1.0f) return t;
    t = (t > 0.01f ? t : 0.01f) * mul;
    return t > 30.0f ? 30.0f : t;
}

/* LFO rate with the knob: at most 50 Hz, as shown and as on ST2 */
static float rate_edit(float hz, float mul)
{
    hz *= mul;
    return hz > 50.0f ? 50.0f : hz;
}

/* LFO1 over n frames; v->m1: its value for the matrix, v->m1_raw: bipolar,
 * for the SYNTH amounts, which follow the depth too */
static void m1_run(const fmt_engine_t *e, voice_t *v, int n)
{
    const fmt_region_t *r = v->rg;
    float dp = (float)ui_depth_edit(r->lfo1_depth, e->ed.lfo_depth_n);
    float hz = r->lfo1_sync > 0.0f ? r->lfo1_sync * (e->bpm > 0.0f ? e->bpm : 60.0f) / 240.0f : r->lfo1_rate;
    if (e->ed.lfo_sync_hz > 0.0f) hz = e->ed.lfo_sync_hz;
    else if (e->ed.lfo_rate_mul != 1.0f) hz = rate_edit(hz, e->ed.lfo_rate_mul);
    v->m1 = st3v_lfo_step(&v->lf1, v->l1shape, r->lfo1_inv, r->lfo1_sym, hz, dp, n, e->rate);
    v->m1_raw = v->lf1.bip * dp * v->x_lfo;
}

/* values of the matrix sources for a voice */
static void voice_src(const fmt_engine_t *e, const voice_t *v, st3v_src_t *s, float env1, float env2, float lfo1)
{
    int c = v->ch, el = v->rg->elem;
    st3v_sources(s, v->vel, v->key, e->at[c], e->expr[c], e->bend[c], e->cc1[c], env1, env2, lfo1,
                 el >= 0 && el < FMT_ELEMS ? e->l2_out[el] : 0.0f);
}

/* envelopes and LFO1 of an ST3 voice at note on */
static void m12_start(const fmt_engine_t *e, voice_t *v, const fmt_region_t *r, uint32_t seed)
{
    static const int ix[4] = { 0, 1, 2, 4 };
    st3v_src_t s;
    st3v_lfo_t keep;
    float p[10], add[10];
    int d, k;
    memcpy(p, r->env1, sizeof r->env1);
    memcpy(p + 5, r->env2, sizeof r->env2);
    memcpy(add, r->et_st, sizeof add);
    if (r->et_n) {                  /* matrix to the envelope settings, envelopes at rest */
        voice_src(e, v, &s, -1.0f, -1.0f, -1.0f);
        for (k = 0; k < r->et_n; k++) if (r->et_dst[k] < 10) add[r->et_dst[k]] += st3v_sum(&r->et[k], 1, &s);
    }
    for (d = 0; d < 10; d++) if (add[d] != 0.0f) p[d] *= powf(10.0f, add[d]);
    for (d = 0; d < 2; d++) {          /* SYNTH edits: env 1 = amp, env 2 = mod */
        float *q = p + (d ? 5 : 0);
        for (k = 0; k < 4; k++) q[ix[k]] = edit_time(q[ix[k]], e->ed.env_mul[d][k]);
        q[3] += e->ed.env_sus[d] + (d ? e->ed.v_e2sus_db / 96.0f * v->vsrc : 0.0f);
        q[3] = clampf(q[3], -1.0f, 0.0f);
    }
    st3v_env_start(&v->me1, p, e->rate);
    st3v_env_start(&v->me2, p + 5, e->rate);
    st3v_lfo_start(&v->lf1, v->l1shape, r->lfo1_inv, v->l1free, r->lfo1_phase + e->ed.lfo_phase_add,
                   (float)ui_fade_edit(r->lfo1_fade, e->ed.lfo_fade_n), e->rate, seed | 1u);
    keep = v->lf1;                  /* value at the first frame, without moving the LFO */
    m1_run(e, v, 1);
    v->lf1 = keep;
}

/* Q of a voice's filter (raw 0..40 for the ST3 regions) without the edits */
static float res_cur(const voice_t *v, const fmt_region_t *rg, const st3v_src_t *s)
{
    float q;
    (void)v;
    if (!rg->st3_amp) return 0.70710678f * db2lin(rg->resonance);
    q = clampf(rg->rq_base + (rg->rq_n ? st3v_sum(rg->rq, rg->rq_n, s) : 0.0f), 0.0f, 40.0f);
    if (!rg->vcf && st3_kind(rg->fil_type) < 0 && q < 0.70710678f) q = 0.70710678f;   /* 2 poles */
    return q;
}

/* with the SYNTH edits: knob law of ST2 (ui_res_edit) plus the velocity amount */
static float res_edit(const fmt_engine_t *e, const voice_t *v, const fmt_region_t *rg, const st3v_src_t *s)
{
    float q = v->xfilt || (!rg->vcf && rg->cutoff <= 0) ? 0.70710678f : res_cur(v, rg, s);
    int model = v->fty < 0 && v->vcf;
    if (e->ed.res_n == 0 && v->x_resq == 0.0f && v->fty < 0 && v->vcf == rg->vcf) return q;
    if (e->ed.res_n) q = (float)ui_res_edit(q, e->ed.res_n);
    q += v->x_resq;
    if (model && v->vcf == ST3V_PHASER && rg->vcf != ST3V_PHASER)
        /* phaser forced by the type edit: its feedback is null at Q 20, so
         * the neutral Q 0.707 goes there and Q 40 stays the most [INFERE] */
        return clampf(20.0f + 20.0f * (q - 0.70710678f) / 39.29f, 0.0f, 40.0f);
    return model ? clampf(q, 0.0f, 40.0f) : clampf(q, 0.3f, 30.0f);
}

/* ST3 LFO2 of each element that has a voice on */
static void lfo2_step(fmt_engine_t *e, int n)
{
    uint64_t act = 0;
    const fmt_edit_t *x = &e->ed;
    float bar = (e->bpm > 0.0f ? e->bpm : 60.0f) / 240.0f, hz;   /* bars per second */
    int k;
    if (!e->in) return;
    for (k = 0; k < e->nvoice; k++)
        if (e->v[k].on && e->v[k].rg && e->v[k].rg->elem >= 0 && e->v[k].rg->elem < FMT_ELEMS)
            act |= 1ull << e->v[k].rg->elem;
    for (k = 0; k < FMT_ELEMS; k++) {
        float dep = ui_depth2(e->in->lfo2_depth[k], x->lfo2_depth_add);
        if (x->lfo2_depth_add != 0.0f) dep = clampf(dep, 0.0f, 1.0f);
        if (dep == 0.0f) e->l2_out[k] = 0.0f;
        if (!(act >> k & 1u) || dep == 0.0f) continue;
        hz = e->in->lfo2_sync[k] > 0.0f ? e->in->lfo2_sync[k] * bar : e->in->lfo2_rate[k];
        if (x->lfo2_sync_hz > 0.0f) hz = x->lfo2_sync_hz;
        else if (x->lfo2_rate_mul != 1.0f) hz = rate_edit(hz, x->lfo2_rate_mul);
        e->l2_out[k] = st3v_lfo2_step(&e->l2[k], x->lfo2_shape >= 0 ? x->lfo2_shape : e->in->lfo2_shape[k], hz, dep, n, e->rate);
    }
    /* LFO2 of the SYNTH amounts (one per engine, like the channel LFO of
     * the original instruments): shape and rate of element 0 for ST3,
     * else triangle at 1 Hz, then the edits [INFERE] */
    if (x->l2_db == 0.0f && x->l2_pitch == 0.0f && x->l2_cut == 0.0f && x->l2_pan == 0.0f) { e->xl2_out = 0.0f; return; }
    hz = e->in->lfo2_rate[0] > 0.0f ? e->in->lfo2_rate[0] : 1.0f;
    hz = x->lfo2_sync_hz > 0.0f ? x->lfo2_sync_hz : rate_edit(hz, x->lfo2_rate_mul);
    e->xl2_out = st3v_lfo2_step(&e->xl2, x->lfo2_shape >= 0 ? x->lfo2_shape : e->in->lfo2_rate[0] > 0.0f ? e->in->lfo2_shape[0] : FMT_LFO1_TRI,
                                hz, clampf(ui_depth2(e->in->lfo2_depth[0], x->lfo2_depth_add), 0.0f, 1.0f), n, e->rate);   /* as ST2 */
}

/* pan: constant power for a mono sample (centre -3 dB), balance for stereo.
 * ST3 mono: st3v_pan_mono. */
static void pan_set(voice_t *v, float pan, int ch)
{
    pan = clampf(pan, -100, 100);
    if (ch == 1 && v->rg->st3_amp) {
        st3v_pan_mono(pan, &v->pl, &v->pr);
    } else if (ch == 1) {
        float a = (pan + 100.0f) / 200.0f * 1.57079633f;
        v->pl = cosf(a); v->pr = sinf(a);
    } else {
        v->pl = pan > 0 ? 1.0f - pan / 100.0f : 1.0f;
        v->pr = pan < 0 ? 1.0f + pan / 100.0f : 1.0f;
    }
}

static void voice_stop(fmt_engine_t *e, voice_t *v, int fast)
{
    if (fast) { v->fade_dec = 1.0f / (FAST_OFF_S * e->rate); return; }
    v->released = 1;
    eg_release(&v->eg[0]); eg_release(&v->eg[1]); eg_release(&v->eg[2]);
    if (v->rg->st3_amp) { st3v_env_release(&v->me2); st3v_env_release(&v->me1); }
}

static float vel_gain(const fmt_region_t *r, int vel)
{
    float t = r->vel_curve == FMT_VEL_SF2 ? 1.0f : clampf(r->amp_veltrack / 100.0f, -1, 1);
    float x = (float)vel / 127.0f, c;
    if (t < 0) { t = -t; x = 1.0f - x; }
    c = x * x;                       /* (vel/127)^2: -40 log10(vel/127) dB */
    if (r->vel_curve == FMT_VEL_SF2 && c < 1.5849e-5f) c = 1.5849e-5f;  /* 96 dB */
    return 1.0f - t + t * c;
}

static float voice_gain(const fmt_region_t *r, int kp, int vel, float extra_db)
{
    return db2lin(r->volume + r->amp_keytrack * (float)(kp - r->amp_keycenter) + extra_db) * vel_gain(r, vel);
}

static float voice_fc(const fmt_region_t *r, int kp, int vel)
{
    return r->fil_keytrack * (float)(kp - r->fil_keycenter) + r->fil_veltrack * (float)vel / 127.0f;
}

static void voice_filt(const fmt_engine_t *e, voice_t *v, const fmt_region_t *r);

static void voice_start(fmt_engine_t *e, const fmt_region_t *r, int ch, int key, int vel, float extra_db)
{
    const smp_t *s = &e->smp[r->sample];
    voice_t *v;
    int64_t ls, le, end, off;
    int lm, k;
    st3v_src_t ms;
    float cents;
    if (!s->pcm) return;
    end = r->end >= 0 && r->end + 1 < s->frames ? r->end + 1 : s->frames;
    off = r->offset > 0 ? r->offset : 0;
    if (off >= end) return;
    ls = r->loop_start >= 0 ? r->loop_start : e->in->smp[r->sample].loop_start;
    le = r->loop_end >= 0 ? r->loop_end + 1 : e->in->smp[r->sample].loop_end;
    lm = r->loop_mode;
    if (lm == FMT_LOOP_DEFAULT) lm = ls >= 0 && le > ls ? FMT_LOOP_CONTINUOUS : FMT_LOOP_NONE;
    if ((lm == FMT_LOOP_CONTINUOUS || lm == FMT_LOOP_SUSTAIN) && !(ls >= 0 && le > ls + 1 && le <= end))
        lm = FMT_LOOP_NONE;          /* invalid loop: play once */

    v = voice_alloc(e);
    if (v->psts) fmt_psts_stop(&v->ps, e->pp);
    memset(v, 0, sizeof *v);
    v->on = 1;
    v->rg = r; v->s = s;
    v->ch = ch; v->key = key;
    v->vel = r->fixed_vel >= 0 ? r->fixed_vel : vel;
    v->kp = r->fixed_key >= 0 ? r->fixed_key : key;
    v->id = e->id;
    v->age = e->age++;
    {   /* SYNTH edits frozen at note-on */
        const fmt_edit_t *x = &e->ed;
        v->vsrc = r->st3_amp ? st3v_vel(v->vel) : 2.0f * (float)v->vel / 127.0f - 1.0f;
        v->x_db = x->v_db * v->vsrc;
        v->x_cut = x->v_cut * v->vsrc * 1200.0f;
        v->x_cents = x->v_pitch * v->vsrc * 100.0f;
        v->x_resq = x->v_res * v->vsrc;
        v->x_lfo = db2lin(x->v_lfo_db * v->vsrc);
        v->l1shape = x->lfo_shape >= 0 ? x->lfo_shape : r->lfo1_shape;
        v->l1free = x->lfo_free >= 0 ? x->lfo_free : r->lfo1_free;
    }
    memset(&ms, 0, sizeof ms);
    if (r->st3_amp) {
        m12_start(e, v, r, e->lcg);
        voice_src(e, v, &ms, v->me1.val, v->me2.val, v->m1);
        off += st3v_start_frame(r->ss_base + (r->ss_n ? st3v_sum(r->ss, r->ss_n, &ms) : 0.0f), s->rate, r->ss_grid);
        if (off >= end) { v->on = 0; return; }   /* past the end: the voice is dropped */
    }
    v->one_shot = lm == FMT_LOOP_ONE_SHOT;
    v->loop = lm == FMT_LOOP_ONE_SHOT ? FMT_LOOP_NONE : lm;
    v->pos = (double)off;
    v->ls = ls; v->le = le; v->end = end;
    v->rate_ratio = s->rate / e->rate;
    cents = (float)(v->kp - r->pitch_keycenter) * r->pitch_keytrack + (float)r->transpose * 100.0f + r->tune;
    v->cents0 = cents;

    v->xdb = extra_db;
    v->gain = v->gain_to = voice_gain(r, v->kp, v->vel, extra_db);
    pan_set(v, r->pan, s->ch);
    v->fade = 1.0f;
    if (r->psts && e->pp && s->head == s->frames) {
        fmt_psrc_t ps;
        ps.pcm = s->pcm; ps.ch = s->ch; ps.end = end; ps.ls = ls; ps.le = le;
        ps.looping = v->loop == FMT_LOOP_CONTINUOUS || v->loop == FMT_LOOP_SUSTAIN;
        v->psts = fmt_psts_start(&v->ps, e->pp, r->psts,
                                 r->psts == 2 && e->pmap ? e->pmap[2 * r->sample + (r->psts_map ? 1 : 0)] : NULL,
                                 &ps, s->rate, e->rate, off) >= 0;
    }
    if (e->streaming) {
        strm_t *st = &e->st[v - e->v];
        if (++e->gen > 4095) e->gen = 1;
        v->gen = e->gen;
        AST(&st->gen, 0u);
        st->smp = r->sample; st->loop = v->loop;
        st->ls = ls; st->le = le; st->end = end;
        AST(&st->pos, (uint32_t)off);
        AST(&st->released, 0u);
        AST(&st->gen, v->gen);
    }
    for (k = 0; k < 3; k++) {
        eg_init(&v->eg[k], &r->eg[k], k == 0, v->kp);
        lfo_init(&v->lfo[k], &r->lfo[k], e->rate);
    }
    for (k = 0; k < 2; k++) {        /* SYNTH edits: eg 0 = amp, eg 1 = mod (SF2 / SFZ) */
        eg_t *g = &v->eg[k];
        const float *m = e->ed.env_mul[k];
        g->attack = edit_time(g->attack, m[0]);
        g->hold = edit_time(g->hold, m[1]);
        g->decay = edit_time(g->decay, m[2]);
        g->release = edit_time(g->release, m[3]);
        if (k == 0 && e->ed.env_sus[0] != 0.0f) {   /* dB share: 1 = 96 dB */
            float db = (g->sus > 1e-5f ? 20.0f * log10f(g->sus) : FLOOR_DB) + 96.0f * e->ed.env_sus[0];
            g->sus = db >= 0.0f ? 1.0f : db <= FLOOR_DB ? 0.0f : db2lin(db);
        } else if (k == 1)
            g->sus = clampf(g->sus + e->ed.env_sus[1] + e->ed.v_e2sus_db / 96.0f * v->vsrc, 0.0f, 1.0f);
    }
    if (e->ed.lfo_rate_mul != 1.0f) v->lfo[0].inc = rate_edit(v->lfo[0].inc * e->rate, e->ed.lfo_rate_mul) / e->rate;
    if (e->ed.lfo_sync_hz > 0.0f) v->lfo[0].inc = e->ed.lfo_sync_hz / e->rate;
    else if (v->lfo[0].inc <= 0.0f && (e->ed.l1_db != 0.0f || e->ed.l1_pitch != 0.0f || e->ed.l1_cut != 0.0f))
        v->lfo[0].inc = rate_edit(5.0f, e->ed.lfo_rate_mul) / e->rate;   /* no LFO in the region: 5 Hz [INFERE] */
    v->lfo[0].delay = (float)ui_delay_edit(v->lfo[0].delay, e->ed.lfo_delay_n);
    v->lfo[0].fade = (float)ui_fade_edit(v->lfo[0].fade, e->ed.lfo_fade_n);
    if (!r->st3_amp) {               /* SHAPE, PHASE, FREE RUN edits of SF2 / SFZ */
        lfo_t *o = &v->lfo[0];
        o->shape = e->ed.lfo_shape;
        o->x = e->lcg * 0x41c64e6du + 0x3039u;
        o->rnd = (float)(o->x & 0x3fffffffu) * 1.8626451e-9f - 1.0f;
        o->ph = v->l1free ? (o->rnd + 1.0f) * 0.5f : e->ed.lfo_phase_add;
        o->ph -= floorf(o->ph);
    }
    v->amp_prev = r->st3_amp ? 1.0f : eg_run(&v->eg[0], 0);
    if (r->va_n) v->amp_prev *= st3v_vca_gain(r->vca_base, r->va_db + st3v_sum(r->va, r->va_n, &ms));   /* from the first sample */
    if (r->lv_n) v->amp_prev *= db2lin(st3v_sum(r->lv, r->lv_n, &ms));
    if (r->bl_n) v->amp_prev *= st3v_balance_gain(r->bl_osc, r->bl_b0, st3v_sum(r->bl, r->bl_n, &ms));
    if (r->pa_n) pan_set(v, r->pan + 200.0f * st3v_sum(r->pa, r->pa_n, &ms), s->ch);
    voice_filt(e, v, r);
    v->fc_cents0 = voice_fc(r, v->kp, v->vel);
    v->fc_sm = v->fbase * powf(2.0f, v->fc_cents0 / 1200.0f);
    if (v->filt) vflt_set(e, v, v->fc_sm, res_edit(e, v, r, &ms));
    v->fc_sm = -1.0f;                        /* starts at its first target, matrix and macros in (0.2.9) */
}

/* What the choice of the filter depends on: type and slope edits, and the
 * edits that add a filter to a region without one. */
static int filt_key(const fmt_edit_t *x)
{
    return x->f3 | x->s3 << 5 | x->ftype << 8 | x->slope << 10 |
           (x->cut_oct < 0.0f || x->ftype || x->f3 > UI_F3_OFF || x->e2_cut != 0.0f ||
            x->v_cut != 0.0f || x->l1_cut != 0.0f || x->l2_cut != 0.0f) << 12;
}

/* Filter of the voice for the current edits: at note-on, and again under a
 * held note when TYPE or SLOPE moves (0.2.8). */
static void voice_filt(const fmt_engine_t *e, voice_t *v, const fmt_region_t *r)
{
    voice_ftype(&e->ed, v, r);
    v->fsel = filt_key(&e->ed);
    v->filt = r->cutoff > 0;
    v->xfilt = 0;
    v->fbase = r->cutoff;
    if (!v->filt && v->fsel >> 12) {
        /* region without a filter: an edit adds one from 20 kHz (as st_edit.h) */
        v->filt = v->xfilt = 1;
        v->fbase = 20000.0f;
        if (v->fty < 0 && !v->vcf)
            v->fty = edit_ftype(r, 1, e->ed.s3 ? e->ed.s3 : e->ed.slope == 3 ? 4 : e->ed.slope ? e->ed.slope : 2);
    }
    if (v->foff) v->filt = 0;
    v->btype = vflt_type(v);
}

/* choke: voices whose off_by is the group of a region just started */
static void choke(fmt_engine_t *e, int64_t group)
{
    int k;
    for (k = 0; k < e->nvoice; k++) {
        voice_t *v = &e->v[k];
        if (v->on && v->id != e->id && v->rg->off_by == group)
            voice_stop(e, v, v->rg->off_mode == FMT_OFF_FAST);
    }
}

static int held_others(const fmt_engine_t *e, int c, int key)
{
    int k;
    for (k = 0; k < 128; k++)
        if (k != key && e->down[c][k]) return 1;
    return 0;
}

/* ---- region selection: every region, one element, or a voice mode class -- */

#define SEL_ALL    (-1)
#define SEL_POLY   (-2)               /* elements in poly mode */
#define SEL_NOLEG  (-3)               /* elements in poly or mono mode */

/* voice mode of an element with the SYNTH edit (-1 = as loaded) */
static int mmode(const fmt_engine_t *e, int el)
{
    if (!e->in || el < 0 || el >= FMT_ELEMS) return 0;   /* later elements: poly */
    switch (e->ed.mode) {
    case 0: return 0;
    case 1: return 1;
    case 2: return e->ed.gl_prop > 0 ? 3 : 2;
    default: return e->in->mono_mode[el];
    }
}

static int el_mode(const fmt_engine_t *e, int el) { return mmode(e, el); }

static int sel_ok(const fmt_engine_t *e, const fmt_region_t *r, int sel)
{
    int m;
    if (sel == SEL_ALL) return 1;
    if (sel >= 0) return r->elem == sel;
    m = el_mode(e, r->elem);
    return sel == SEL_POLY ? m == 0 : m < 2;
}

/* ST3 articulation by control change: weight of region r on channel c */
static float acc_gain(const fmt_engine_t *e, const fmt_region_t *r, int c, int vel)
{
    float g = 1.0f;
    int i;
    for (i = 0; i < r->acc_n; i++) {
        int n = r->acc[i].cc;
        float v = n == FMT_ACC_VEL ? (float)vel : n == 1 ? (float)e->cc1[c]
                : n >= 0 && n < 128 ? (float)e->ccv[c][n] : -1.0f;
        g *= st3v_zone_gain(v, (float)r->acc[i].lo, (float)r->acc[i].hi, (float)r->acc[i].flo, (float)r->acc[i].fhi);
    }
    return g;
}

/* starts the selected regions of 'trigger' kind that match; the caller
 * advances e->id once per note event (choke groups compare it) */
static void trigger_sel(fmt_engine_t *e, int c, int key, int vel, int release, int sel, float rnd)
{
    const fmt_inst_t *in = e->in;
    const fmt_region_t *rg = e->rg;
    float extra = 0;
    int k, others = held_others(e, c, key);
    for (k = 0; k < in->nrg; k++) {
        const fmt_region_t *r = &rg[k];
        int t = r->trigger;
        if (r->muted || !sel_ok(e, r, sel)) continue;
        if (key < r->lokey || key > r->hikey || vel < r->lovel || vel > r->hivel) continue;
        if (c + 1 < r->lochan || c + 1 > r->hichan) continue;
        if (release ? t != FMT_TRIG_RELEASE : t == FMT_TRIG_RELEASE) continue;
        if (t == FMT_TRIG_FIRST && others) continue;
        if (t == FMT_TRIG_LEGATO && !others) continue;
        if (r->sw_last >= 0 && r->sw_last != e->sw_last) continue;
        if (r->sw_down >= 0 && (r->sw_down > 127 || !e->down[c][r->sw_down])) continue;
        if (r->sw_up >= 0 && r->sw_up <= 127 && e->down[c][r->sw_up]) continue;
        if (r->sw_previous >= 0 && r->sw_previous != e->prev_key) continue;
        if (r->seq_length > 1) {     /* round robin: counter per region */
            /* per note: the position of this key's latest note-on, also for
             * its release and a mono re-trigger */
            int pos = r->seq_key ? (e->seqk[key] > 0 ? e->seqk[key] - 1 : 0) % r->seq_length
                                 : e->seq[k]++ % r->seq_length;
            if (pos != r->seq_position - 1) continue;
        }
        if (rnd < r->lorand || (rnd >= r->hirand && r->hirand < 1.0f)) continue;
        if (r->rr_grp >= 0 && r->rr_grp < e->nrrg && r->rr_n > 1) {
            /* ST3 oscillator round robin: the Region's counter steps once per
             * voice start: next take, or a random take other than the last */
            int g = r->rr_grp, x = e->rrg[g];
            if (e->rrg_id[g] != e->id) {
                e->rrg_id[g] = e->id;
                x = st3v_next_take(x, r->rr_n, r->rr_rand, &e->rr_lcg);
                e->rrg[g] = x;
            }
            if (x != r->rr_idx) continue;
        }
        if (r->sample < 0 || r->sample >= e->nsmp) continue;
        if (r->acc_n) {              /* ST3 articulation by control change, velocity fade */
            float w = acc_gain(e, r, c, vel);
            if (w < 1e-4f) continue;
            extra = 20.0f * log10f(w);
        } else extra = 0;
        if (release) {               /* rt_decay: dB/s since the note-on */
            float held = (float)(e->frame - e->on_frame[c][key]) / e->rate;
            extra += -r->rt_decay * held;
            if (extra < FLOOR_DB) continue;
        }
        if (r->group) choke(e, r->group);
        voice_start(e, r, c, key, vel, extra);
    }
}

static void trigger(fmt_engine_t *e, int c, int key, int vel, int release)
{
    float rnd = rnd01(e);
    if (!e->in) return;
    e->id++;
    trigger_sel(e, c, key, vel, release, SEL_ALL, rnd);
}

/* ---- mono / legato (ST3 voice assignment, per element) -------------------- */

/* mode of st3v_key_on() / st3v_key_off() */
static int key_mode(int m) { return m == 1 ? ST3V_MONO : m ? ST3V_LEGATO : ST3V_POLY; }

static int any_mono(const fmt_engine_t *e)
{
    int k;
    if (!e->in) return 0;
    for (k = 0; k < FMT_ELEMS; k++)
        if (mmode(e, k)) return 1;
    return 0;
}

static int voice_of(const voice_t *v, int c, int el) { return v->on && v->ch == c && v->rg->elem == el; }

/* stops every voice of the channel and element at once */
static void kill_el(fmt_engine_t *e, int c, int el)
{
    int k;
    for (k = 0; k < e->nvoice; k++)
        if (voice_of(&e->v[k], c, el)) voice_stop(e, &e->v[k], 1);
}

/* glides every voice of the channel and element to key, from its current
 * offset. The voice's velocity source follows the new note (gain, cutoff) */
static void glide_el(fmt_engine_t *e, int c, int el, int key, int vel)
{
    const fmt_inst_t *in = e->in;
    float ms = in->porta_ms[el], cv = in->porta_curve[el] > 0 ? in->porta_curve[el] : 1.0f;
    int k;
    if (e->ed.ptime_mul != 1.0f) ms = (ms < 10.0f ? 10.0f : ms) * e->ed.ptime_mul;   /* P.TIME edit */
    if (e->ed.pcurve != 1.0f) cv = e->ed.pcurve;
    for (k = 0; k < e->nvoice; k++) {
        voice_t *v = &e->v[k];
        const fmt_region_t *r = v->rg;
        if (!voice_of(v, c, el)) continue;
        st3v_glide_to(&v->gl, (float)(key - v->key), ms, mmode(e, el) == 3, cv, e->rate);
        v->vel = r->fixed_vel >= 0 ? r->fixed_vel : vel;
        v->gain_to = voice_gain(r, v->kp, v->vel, v->xdb);
        v->fc_cents0 = voice_fc(r, v->kp, v->vel);
    }
}

static void release_el(fmt_engine_t *e, int c, int el)
{
    int k;
    for (k = 0; k < e->nvoice; k++) {
        voice_t *v = &e->v[k];
        if (voice_of(v, c, el) && !v->released && !v->one_shot && v->rg->trigger != FMT_TRIG_RELEASE)
            voice_stop(e, v, 0);
    }
}

void fmt_engine_note_on(fmt_engine_t *e, int ch, int key, int vel)
{
    int c = ch - 1, el;
    if (c < 0 || c >= NCH || key < 0 || key > 127) return;
    if (vel <= 0) { fmt_engine_note_off(e, ch, key); return; }
    if (vel > 127) vel = 127;
    if (e->is_sw[key]) e->sw_last = key;
    e->seqk[key]++;
    if (!any_mono(e))
        trigger(e, c, key, vel, 0);
    else {
        float rnd = rnd01(e);
        e->id++;
        trigger_sel(e, c, key, vel, 0, SEL_POLY, rnd);
        for (el = 0; el < FMT_ELEMS; el++) {
            int m = mmode(e, el);
            if (!m) continue;
            if (st3v_key_on(&e->keys[c][el], key_mode(m), key, vel) == ST3V_GLIDE) glide_el(e, c, el, key, vel);
            else {
                kill_el(e, c, el);
                trigger_sel(e, c, key, vel, 0, el, rnd);
            }
        }
    }
    e->down[c][key] = 1;
    e->pend_rel[c][key] = 0;
    e->on_vel[c][key] = (uint8_t)vel;
    e->on_frame[c][key] = e->frame;
    e->prev_key = key;
}

static void release_key(fmt_engine_t *e, int c, int key)
{
    int k, el, mono = any_mono(e), rv = e->on_vel[c][key] ? e->on_vel[c][key] : 64, bumped = 0;
    float rnd;
    /* legato voices end with the held list, not with their key */
    for (k = 0; k < e->nvoice; k++) {
        voice_t *v = &e->v[k];
        if (v->on && !v->released && v->ch == c && v->key == key && !v->one_shot
            && v->rg->trigger != FMT_TRIG_RELEASE && (!mono || el_mode(e, v->rg->elem) < 2))
            voice_stop(e, v, 0);
    }
    if (!mono) { trigger(e, c, key, rv, 1); return; }
    rnd = rnd01(e);
    e->id++;
    trigger_sel(e, c, key, rv, 1, SEL_NOLEG, rnd);
    for (el = 0; el < FMT_ELEMS; el++) {
        int m = mmode(e, el), k2 = key, v2 = 127;
        if (!m) continue;
        switch (st3v_key_off(&e->keys[c][el], key_mode(m), key, &k2, &v2)) {
        case ST3V_RELEASE: release_el(e, c, el); break;
        case ST3V_GLIDE: glide_el(e, c, el, k2, v2); break;
        case ST3V_RESTART:           /* mono: the highest held key sounds again */
            if (!bumped) { bumped = 1; e->id++; rnd = rnd01(e); }
            kill_el(e, c, el);
            trigger_sel(e, c, k2, v2, 0, el, rnd);
            break;
        default: break;
        }
    }
}

void fmt_engine_note_off(fmt_engine_t *e, int ch, int key)
{
    int c = ch - 1;
    if (c < 0 || c >= NCH || key < 0 || key > 127 || !e->down[c][key]) return;
    e->down[c][key] = 0;
    if (e->pedal[c]) { e->pend_rel[c][key] = 1; return; }
    release_key(e, c, key);
}

void fmt_engine_cc(fmt_engine_t *e, int ch, int cc, int val)
{
    int c = ch - 1, k;
    if (c < 0 || c >= NCH) return;
    if (cc >= 0 && cc < 128) e->ccv[c][cc] = (int16_t)val;
    if (cc == 1) e->cc1[c] = val;
    else if (cc == 11) e->expr[c] = (float)(val < 0 ? 0 : val > 127 ? 127 : val) / 127.0f;
    else if (cc == 64) {
        int on = val >= 64;
        if (e->pedal[c] && !on)
            for (k = 0; k < 128; k++)
                if (e->pend_rel[c][k]) { e->pend_rel[c][k] = 0; release_key(e, c, k); }
        e->pedal[c] = on;
    } else if (cc == 121) {
        /* reset controllers, as ST3: CC table 0 except CC7 100, CC10 64 (0.5
         * there), CC11 127; pressure 0, bend centred; the keys held by the
         * pedal are released (pedal value 0 too) */
        for (k = 0; k < 128; k++) e->ccv[c][k] = 0;
        e->ccv[c][7] = 100; e->ccv[c][10] = 64; e->ccv[c][11] = 127;
        e->at[c] = 0.0f; e->expr[c] = 1.0f; e->cc1[c] = 0; e->bend[c] = 0;
        e->pedal[c] = 0;
        for (k = 0; k < 128; k++)
            if (e->pend_rel[c][k]) { e->pend_rel[c][k] = 0; release_key(e, c, k); }
    }
    else if (cc == 120) fmt_engine_all_off(e, 1);
    else if (cc == 123) { if (!e->pedal[c]) fmt_engine_all_off(e, 0); }   /* ST3: not while the pedal is down */
}

void fmt_engine_bend(fmt_engine_t *e, int ch, int bend)
{
    int c = ch - 1;
    if (c >= 0 && c < NCH) e->bend[c] = bend < -8192 ? -8192 : bend > 8191 ? 8191 : bend;
}

void fmt_engine_pressure(fmt_engine_t *e, int ch, int val)
{
    int c = ch - 1;
    if (c >= 0 && c < NCH) e->at[c] = (float)(val < 0 ? 0 : val > 127 ? 127 : val) / 127.0f;
}

void fmt_engine_all_off(fmt_engine_t *e, int hard)
{
    int k;
    for (k = 0; k < e->nvoice; k++)
        if (e->v[k].on) {
            if (hard) {
                e->v[k].on = 0;
                if (e->v[k].psts) { fmt_psts_stop(&e->v[k].ps, e->pp); e->v[k].psts = 0; }
                if (e->streaming) AST(&e->st[k].gen, 0u);
            }
            else voice_stop(e, &e->v[k], 0);
        }
    memset(e->down, 0, sizeof e->down);
    memset(e->pend_rel, 0, sizeof e->pend_rel);
    mono_reset(e);
}

int fmt_engine_active(const fmt_engine_t *e)
{
    int k, n = 0;
    for (k = 0; k < e->nvoice; k++) n += e->v[k].on;
    return n;
}

/* ---- rendering ----------------------------------------------------------- */

/* frames from i on: pointer and count of contiguous frames, NULL when the
 * stream has not delivered them (0 <= i < frames) */
static const float *src(fmt_engine_t *e, voice_t *v, int64_t i, int64_t *avail)
{
    const smp_t *s = v->s;
    const strm_t *st;
    int64_t c, n;
    uint32_t want;
    int j;
    if (i < s->head) { *avail = s->head - i; return s->pcm + i * s->ch; }
    st = &e->st[v - e->v];
    c = i >> CHUNK_SHIFT;
    want = TAG(v->gen, c);
    j = v->hint;
    if (ALD(&st->tag[j]) != want) {
        for (j = 0; j < FMT_STRM_SLOTS; j++)
            if (ALD(&st->tag[j]) == want) break;
        if (j == FMT_STRM_SLOTS) return NULL;
        v->hint = j;
    }
    n = s->frames - (c << CHUNK_SHIFT);
    if (n > CHUNK) n = CHUNK;
    *avail = n - (i - (c << CHUNK_SHIFT));
    return st->buf[j] + (i - (c << CHUNK_SHIFT)) * s->ch;
}

/* frame i of channel c, loop-aware; 0 outside the sample */
static float tap(fmt_engine_t *e, voice_t *v, int64_t i, int c)
{
    const float *p;
    int64_t a;
    if (v->loop != FMT_LOOP_NONE && !(v->loop == FMT_LOOP_SUSTAIN && v->released) && i >= v->le)
        i = v->ls + (i - v->le) % (v->le - v->ls);
    if (i < 0 || i >= v->end) return 0;
    if ((p = src(e, v, i, &a)) == NULL) { e->underruns++; return 0; }
    return p[c];
}

/* Catmull-Rom cubic */
static float interp(float xm, float x0, float x1, float x2, float t)
{
    float c1 = 0.5f * (x1 - xm), c2 = xm - 2.5f * x0 + 2.0f * x1 - 0.5f * x2, c3 = 0.5f * (x2 - xm) + 1.5f * (x0 - x1);
    return ((c3 * t + c2) * t + c1) * t + x0;
}

static const char ws_order[8][4] = { "AF", "AFW", "AWF", "WAF", "FA", "WFA", "FAW", "FWA" };

void fmt_engine_set_tempo(fmt_engine_t *e, float ratio)
{
    e->tempo = ratio > 0.0f ? ratio : 1.0f;
}

void fmt_engine_set_bpm(fmt_engine_t *e, float bpm)
{
    e->bpm = bpm > 0.0f ? bpm : 0.0f;
}

static void voice_block(fmt_engine_t *e, voice_t *v, float *l, float *r, int n)
{
    const fmt_region_t *rg = v->rg;
    int c = v->ch, i, nc = v->s->ch, looping, wp = rg->ws_patch;
    const char *ord = wp > 0 && wp < 8 && wp != FMT_WSP_FA ? ws_order[wp] : NULL;
    float dt = (float)n / e->rate, l0, l1, l2, e1, e2, cents, step, amp, damp, lfo_cents, cutc, fc, gn, dgn;
    double pos = v->pos;
    int64_t lim;
    float pl[FMT_CTRL], pr[FMT_CTRL];
    int pend = 0;
    float xe2, xl1, gt[FMT_CTRL];
    float *cr = nc == 2 ? pr : NULL;
    int m;
    st3v_src_t ms;

    if (n > FMT_CTRL) n = FMT_CTRL;
    if (rg->st3_amp) {
        st3v_env_step(&v->me1, n);
        st3v_env_step(&v->me2, n);
        m1_run(e, v, n);
        voice_src(e, v, &ms, v->me1.val, v->me2.val, v->m1);
    }
    e1 = eg_run(&v->eg[1], dt);
    e2 = eg_run(&v->eg[2], dt);
    amp = rg->st3_amp ? 1.0f : eg_run(&v->eg[0], dt);
    l0 = lfo_run(&v->lfo[0], n, e->rate) * (float)ui_depth_edit(1.0, e->ed.lfo_depth_n);
    l1 = lfo_run(&v->lfo[1], n, e->rate);
    l2 = lfo_run(&v->lfo[2], n, e->rate);

    lfo_cents = l0 * rg->lfo[0].to_pitch + l1 * rg->lfo[1].to_pitch
              + l2 * (rg->lfo[2].to_pitch + rg->lfo[2].cc1_pitch * (float)e->cc1[c] / 127.0f);
    cents = v->cents0 + (rg->st3_amp ? (rg->pf_n ? st3v_sum(rg->pf, rg->pf_n, &ms) : 0.0f)
                                   : (float)e->bend[c] / 8192.0f * BEND_CENTS)
          + e1 * rg->eg[1].to_pitch + e2 * rg->eg[2].to_pitch + lfo_cents + v->gl.cur * 100.0f;
    {   /* SYNTH edits: envelope 2 0..1, LFO1 and LFO2 bipolar */
        const fmt_edit_t *x = &e->ed;
        xe2 = rg->st3_amp ? v->me2.val + 1.0f : e1;
        xl1 = rg->st3_amp ? v->m1_raw : l0 * v->x_lfo;
        cents += x->cents + v->x_cents + (float)e->bend[c] / 8192.0f * x->bend * 100.0f
               + 100.0f * (x->e2_pitch * xe2 + x->l1_pitch * xl1 + x->l2_pitch * e->xl2_out);
    }
    cents = clampf(cents, -14400.0f, 14400.0f);
    step = powf(2.0f, cents / 1200.0f) * v->rate_ratio;
    if (step > 64.0f) step = 64.0f;
    if (v->psts) {                   /* PS/TS, STRETCH: the reader makes the block */
        float add[4] = { 0.0f, 0.0f, 0.0f, 0.0f }, rd[4];
        for (i = 0; i < rg->rd_n; i++) add[rg->rd_dst[i] & 3] += st3v_sum(&rg->rd[i], 1, &ms);
        st3v_reader(rg->rd_base, add, rd);
        v->ps.src.looping = v->loop == FMT_LOOP_CONTINUOUS || (v->loop == FMT_LOOP_SUSTAIN && !v->released);
        fmt_psts_set(&v->ps, powf(2.0f, cents / 1200.0f), rd[0] * e->tempo, rd[2], rd[3], rd[1]);
        pend = fmt_psts_render(&v->ps, pl, pr, n) < 0;
    }

    if (v->fsel != filt_key(&e->ed)) {
        voice_filt(e, v, rg);
        memset(&v->f, 0, sizeof v->f);
        v->fc_sm = -1.0f;
    }
    if (v->filt) {
        cutc = v->fc_cents0 + e1 * rg->eg[1].to_cutoff + l0 * rg->lfo[0].to_cutoff + l1 * rg->lfo[1].to_cutoff;
        if (rg->fm_n || rg->fm_oct != 0.0f) cutc += 1200.0f * (rg->fm_oct + (rg->fm_n ? st3v_sum(rg->fm, rg->fm_n, &ms) : 0.0f));
        cutc += v->x_cut + 1200.0f * (e->ed.cut_oct + e->ed.e2_cut * xe2 + e->ed.l1_cut * xl1 + e->ed.l2_cut * e->xl2_out);
        fc = v->fbase * powf(2.0f, cutc / 1200.0f);
        if (v->fc_sm < 0.0f) v->fc_sm = fc;
        if (rg->st3_amp && v->fty < 0 && !v->vcf) fc = v->fc_sm = st3v_cut_follow(v->fc_sm, fc, n, e->rate);
        vflt_set(e, v, fc, res_edit(e, v, rg, &ms));
    }
    /* ST3 matrix to the gain and the pan (no ramp) */
    if (rg->va_n) amp *= st3v_vca_gain(rg->vca_base, rg->va_db + st3v_sum(rg->va, rg->va_n, &ms));
    if (rg->lv_n) amp *= db2lin(st3v_sum(rg->lv, rg->lv_n, &ms));   /* unlimited */
    if (rg->bl_n) amp *= st3v_balance_gain(rg->bl_osc, rg->bl_b0, st3v_sum(rg->bl, rg->bl_n, &ms));
    if (rg->pa_n || e->ed.l2_pan != 0.0f)
        pan_set(v, rg->pan + (rg->pa_n ? 200.0f * st3v_sum(rg->pa, rg->pa_n, &ms) : 0.0f)
                   + 100.0f * e->ed.l2_pan * e->xl2_out, nc);
    {   /* SYNTH edits: volume, velocity, LFO amounts (dB) */
        float xdb = e->ed.db + v->x_db + e->ed.l1_db * xl1 + e->ed.l2_db * e->xl2_out;
        /* level of the format (0.2.6 user setting; ST3 default +7 dB, 0.2.5
         * had a fixed +16 dB on ST3 regions) */
        xdb += e->gain_db[e->kind];
        if (xdb != 0.0f) amp *= db2lin(xdb);
    }
    /* amplitude LFOs (dB), ramped with the envelope over the block */
    amp *= db2lin(l0 * rg->lfo[0].to_volume + l1 * rg->lfo[1].to_volume + l2 * rg->lfo[2].to_volume);
    if (amp > 1000.0f) amp = 1000.0f;   /* +60 dB: a damaged file only */
    damp = (amp - v->amp_prev) / (float)n;
    amp = v->amp_prev;
    gn = v->gain; dgn = (v->gain_to - v->gain) / (float)n;   /* velocity change: ramp */

    /* read m frames (m < n: end of the sample) */
    looping = v->loop == FMT_LOOP_CONTINUOUS || (v->loop == FMT_LOOP_SUSTAIN && !v->released);
    lim = looping ? v->le : v->end;
    for (m = v->psts ? n : 0; m < n; m++) {
        int64_t ip, avail;
        const float *p = NULL;
        float t;
        if (pos >= (double)lim) {
            if (!looping) { v->on = 0; break; }
            pos -= (double)(v->le - v->ls) * floor((pos - (double)v->ls) / (double)(v->le - v->ls));
        }
        ip = (int64_t)pos;
        t = (float)(pos - (double)ip);
        if (ip >= 1 && ip + 2 < lim && ((p = src(e, v, ip - 1, &avail)) == NULL || avail < 4)) p = NULL;
        if (p) {
            pl[m] = interp(p[0], p[nc], p[2 * nc], p[3 * nc], t);
            if (cr) cr[m] = interp(p[1], p[nc + 1], p[2 * nc + 1], p[3 * nc + 1], t);
        } else {
            pl[m] = interp(tap(e, v, ip - 1, 0), tap(e, v, ip, 0), tap(e, v, ip + 1, 0), tap(e, v, ip + 2, 0), t);
            if (cr) cr[m] = interp(tap(e, v, ip - 1, 1), tap(e, v, ip, 1), tap(e, v, ip + 1, 1), tap(e, v, ip + 2, 1), t);
        }
        pos += step;
    }
    /* gain of each frame */
    for (i = 0; i < m; i++) {
        amp += damp;
        gn += dgn;
        gt[i] = amp * gn * v->fade;
        if (v->fade_dec > 0) {
            v->fade -= v->fade_dec;
            if (v->fade <= 0) { v->on = 0; m = i; break; }
        }
    }
    if (m > 0 && !ord) {
        if (v->filt) vflt_run(v, pl, cr, m);
        if (!cr) cr = pl;
        for (i = 0; i < m; i++) {
            l[i] += pl[i] * gt[i] * v->pl;
            r[i] += cr[i] * gt[i] * v->pr;
        }
    } else if (m > 0) {               /* chain with the waveshaper, on the panned pair */
        const char *o;
        if (!cr) memcpy(pr, pl, (size_t)m * sizeof *pr);
        for (o = ord; *o; o++) {
            if (*o == 'A') for (i = 0; i < m; i++) { pl[i] *= gt[i] * v->pl; pr[i] *= gt[i] * v->pr; }
            else if (*o == 'F') { if (v->filt) vflt_run(v, pl, pr, m); }
            else st3v_ws_run(&v->ws, rg->ws_shape, e->rate, pl, pr, m);
        }
        for (i = 0; i < m; i++) { l[i] += pl[i]; r[i] += pr[i]; }
    }
    if (v->psts) pos = fmt_psts_pos(&v->ps);
    if (pend) v->on = 0;             /* end of an unlooped source */
    v->pos = pos;
    v->amp_prev = amp;
    v->gain = v->gain_to;
    st3v_glide_step(&v->gl, n);      /* offset of the next block */
    /* ST3: the voice ends when envelope 1 reaches -1 (also with no
     * connection from it to VCAAmplitude) */
    if (rg->st3_amp ? v->me1.val <= -1.0f : v->eg[0].stage == EG_DONE) v->on = 0;
    if (!v->on && v->psts) { fmt_psts_stop(&v->ps, e->pp); v->psts = 0; }
    if (e->streaming) {
        strm_t *st = &e->st[v - e->v];
        AST(&st->pos, (uint32_t)(pos < 0 ? 0 : pos));
        AST(&st->released, (uint32_t)v->released);
        if (!v->on) AST(&st->gen, 0u);
    }
}

int fmt_engine_refold(fmt_engine_t *e, const float mac[8])
{
    fmt_region_t *to;
    int k;
    if (!e->in || !e->in->st3 || !e->in->st3_refold || e->in->nrg <= 0) return -1;
    for (k = 0; k < 2; k++)
        if (!e->alt[k] && !(e->alt[k] = malloc((size_t)e->in->nrg * sizeof **e->alt))) return -1;
    pthread_mutex_lock(&e->rmx);
    to = e->alt[e->rg == e->alt[0]];         /* the one not played */
    AST(&e->pend, NULL);
    pthread_mutex_unlock(&e->rmx);
    if (e->in->st3_refold(e->in, mac, to) != 0) return -1;
    pthread_mutex_lock(&e->rmx);
    AST(&e->pend, to);
    pthread_mutex_unlock(&e->rmx);
    return 0;
}

/* The regions just read are played: a held voice takes their level, tune, pan
 * and filter; what the matrix adds is read from the region at each block. */
static void take_regions(fmt_engine_t *e)
{
    const fmt_region_t *was = e->rg, *now = e->pend;
    int k;
    e->rg = now;
    e->pend = NULL;
    for (k = 0; k < e->nvoice; k++) {
        voice_t *v = &e->v[k];
        const fmt_region_t *o = v->rg, *r;
        int filt = v->filt, bt = v->btype;
        if (!v->on) continue;
        r = v->rg = now + (o - was);
        v->gain_to = voice_gain(r, v->kp, v->vel, v->xdb);
        v->cents0 += r->tune - o->tune;
        if (!r->pa_n) pan_set(v, r->pan, v->s->ch);
        voice_filt(e, v, r);
        if (v->filt != filt || v->btype != bt) {
            memset(&v->f, 0, sizeof v->f);
            v->fc_sm = -1.0f;
        }
    }
}

void fmt_engine_render(fmt_engine_t *e, float *l, float *r, int n)
{
    int k, done = 0;
    if (__atomic_load_n(&e->pend, __ATOMIC_ACQUIRE) && pthread_mutex_trylock(&e->rmx) == 0) {
        if (e->pend) take_regions(e);
        pthread_mutex_unlock(&e->rmx);
    }
    while (done < n) {
        int m = n - done > FMT_CTRL ? FMT_CTRL : n - done;
        lfo2_step(e, m);
        for (k = 0; k < e->nvoice; k++)
            if (e->v[k].on) voice_block(e, &e->v[k], l + done, r + done, m);
        e->frame += (uint64_t)m;
        done += m;
    }
}

/* ---- disk streaming (stream thread) ---------------------------------------- */

uint64_t fmt_engine_underruns(const fmt_engine_t *e) { return e->underruns; }
int fmt_engine_streaming(const fmt_engine_t *e) { return e->streaming; }
void fmt_engine_set_progress(fmt_engine_t *e, int *pct) { e->prog = pct; }

/* chunks a voice needs next, nearest first: the playback path from pos
 * (loops followed while they apply), then, for a sustain loop still held,
 * the first chunks after the loop (release tail) */
static int plan(const strm_t *st, const smp_t *s, int64_t pos, int rel, int64_t *need)
{
    int n = 0, k, looping = st->loop == FMT_LOOP_CONTINUOUS || (st->loop == FMT_LOOP_SUSTAIN && !rel);
    int max = st->loop == FMT_LOOP_SUSTAIN && !rel ? FMT_STRM_SLOTS - 2 : FMT_STRM_SLOTS;
    int64_t f = pos > 1 ? pos - 1 : 0, lim = looping ? st->le : st->end, c;
    int guard = 0;
    while (n < max && guard++ < 4 * FMT_STRM_SLOTS) {
        if (f >= lim) {
            if (!looping) break;
            f = st->ls > 0 ? st->ls - 1 : 0;      /* the tap before the loop start */
        }
        if (f < s->head) {
            if (lim <= s->head) break;             /* the rest of the path is resident */
            f = s->head;
        }
        c = f >> CHUNK_SHIFT;
        for (k = 0; k < n; k++) if (need[k] == c) break;
        if (k < n) break;                          /* the loop is covered */
        need[n++] = c;
        f = (c + 1) << CHUNK_SHIFT;
    }
    if (st->loop == FMT_LOOP_SUSTAIN && !rel)
        for (c = st->le >> CHUNK_SHIFT; c <= (st->le >> CHUNK_SHIFT) + 1 && n < FMT_STRM_SLOTS; c++) {
            if ((c << CHUNK_SHIFT) >= st->end || ((c + 1) << CHUNK_SHIFT) <= s->head) continue;
            for (k = 0; k < n; k++) if (need[k] == c) break;
            if (k == n) need[n++] = c;
        }
    return n;
}

int fmt_engine_stream(fmt_engine_t *e)
{
    int k, j, m, reads = 0;
    if (!e->streaming || !e->in) return 0;
    for (k = 0; k < e->nvoice; k++) {
        strm_t *st = &e->st[k];
        uint32_t g = ALD(&st->gen), keep = 0;
        int64_t need[FMT_STRM_SLOTS], pos;
        const fmt_sample_t *fs;
        const smp_t *s;
        int n, rel;
        if (!g) continue;
        if (st->smp < 0 || st->smp >= e->nsmp) continue;
        s = &e->smp[st->smp];
        fs = &e->in->smp[st->smp];
        if (!s->pcm || s->head >= s->frames) continue;
        pos = (int64_t)ALD(&st->pos);
        rel = (int)ALD(&st->released);
        n = plan(st, s, pos, rel, need);
        if (ALD(&st->gen) != g) continue;
        /* keep the slots that hold a needed chunk */
        for (j = 0; j < FMT_STRM_SLOTS; j++) {
            uint32_t t = st->tag[j];
            if (t == TAG_EMPTY || (t >> 20) != g) continue;
            for (m = 0; m < n; m++)
                if ((uint32_t)need[m] == (t & 0xFFFFFu)) { keep |= 1u << j; need[m] = -1; break; }
        }
        for (m = 0; m < n; m++) {
            int64_t first, cnt;
            int got;
            if (need[m] < 0) continue;
            for (j = 0; j < FMT_STRM_SLOTS && (keep >> j & 1); j++) ;
            if (j == FMT_STRM_SLOTS) break;
            keep |= 1u << j;
            AST(&st->tag[j], TAG_EMPTY);
            if (st->fsmp != st->smp || !st->f) {
                if (st->f) fclose(st->f);
                st->f = fmt_fopen(fs->path);
                st->fsmp = st->f ? st->smp : -1;
                if (!st->f) break;
            }
            first = need[m] << CHUNK_SHIFT;
            cnt = s->frames - first;
            if (cnt > CHUNK) cnt = CHUNK;
            got = fmt_sample_read(fs, st->f, (uint32_t)first, (uint32_t)cnt, st->buf[j]);
            if (got < cnt) memset(st->buf[j] + (got > 0 ? got : 0) * s->ch, 0,
                                  (size_t)(cnt - (got > 0 ? got : 0)) * (size_t)s->ch * sizeof(float));
            reads++;
            if (ALD(&st->gen) != g) break;
            AST(&st->tag[j], TAG(g, need[m]));
        }
        /* drop the slots of a previous note of this voice */
        for (j = 0; j < FMT_STRM_SLOTS; j++)
            if (!(keep >> j & 1) && st->tag[j] != TAG_EMPTY && (st->tag[j] >> 20) != g) AST(&st->tag[j], TAG_EMPTY);
    }
    return reads;
}

/* ---- SYNTH page texts (0.2.6) --------------------------------------------- */

static float base_amt(const fmt_fm_t *fm, int n, int src)
{
    float s = 0.0f;
    int k;
    for (k = 0; k < n; k++)
        if (fm[k].src == src) s += fm[k].amt;
    return s;
}

static float sus_share(float pct, int amp)
{
    /* SFZ / SF2 sustain in % as the edit scale [-1, 0]: amp in dB / 96 */
    float s = pct * 0.01f;
    if (!amp) return s - 1.0f;
    if (s <= 1e-5f) return -1.0f;
    s = 20.0f * log10f(s) / 96.0f;
    return s < -1.0f ? -1.0f : s > 0.0f ? 0.0f : s;
}

void fmt_engine_base(const fmt_engine_t *e, fmt_base_t *b)
{
    const fmt_inst_t *in = e ? e->in : NULL;
    const fmt_region_t *r = NULL;
    int k, d, el;
    memset(b, 0, sizeof *b);
    if (!in || in->nrg <= 0) return;
    for (k = 0; k < in->nrg && !r; k++) {
        const fmt_region_t *g = &in->rg[k];
        if (!g->muted && g->lokey <= 60 && g->hikey >= 60 && g->lovel <= 100 && g->hivel >= 100) r = g;
    }
    for (k = 0; k < in->nrg && !r; k++)
        if (!in->rg[k].muted) r = &in->rg[k];
    if (!r) r = &in->rg[0];
    b->ok = 1;
    if (r->st3_amp) {
        for (k = 0; k < 5; k++) { b->env[0][k] = r->env1[k]; b->env[1][k] = r->env2[k]; }
        b->lfo_shape = r->lfo1_shape;
        b->lfo_free = r->lfo1_free;
        b->lfo_rate = r->lfo1_rate;
        b->lfo_sync = r->lfo1_sync;
        b->lfo_depth = r->lfo1_depth;
        b->lfo_phase = r->lfo1_phase;
        b->lfo_fade = r->lfo1_fade;
        b->lfo_delay = -1.0f;   /* ST3 has no delay: the ST2 one is LFO1Fade */
        b->l1_db = base_amt(r->va, r->va_n, ST3V_S_LFO1);
        b->l1_pitch = base_amt(r->pf, r->pf_n, ST3V_S_LFO1) * 0.01f;
        b->l1_cut = base_amt(r->fm, r->fm_n, ST3V_S_LFO1);
        b->l2_db = base_amt(r->va, r->va_n, ST3V_S_LFO2);
        b->l2_pitch = base_amt(r->pf, r->pf_n, ST3V_S_LFO2) * 0.01f;
        b->l2_cut = base_amt(r->fm, r->fm_n, ST3V_S_LFO2);
        b->l2_pan = 2.0f * base_amt(r->pa, r->pa_n, ST3V_S_LFO2);
        el = r->elem >= 0 && r->elem < FMT_ELEMS ? r->elem : 0;
        b->lfo2_shape = in->lfo2_shape[el];
        b->lfo2_rate = in->lfo2_rate[el];
        b->lfo2_sync = in->lfo2_sync[el];
        b->lfo2_depth = in->lfo2_depth[el];
    } else {
        for (d = 0; d < 2; d++) {
            const fmt_eg_t *g = &r->eg[d];
            b->env[d][0] = g->attack;
            b->env[d][1] = g->hold;
            b->env[d][2] = g->decay;
            b->env[d][3] = sus_share(g->sustain, !d);
            b->env[d][4] = g->release;
        }
        b->lfo_shape = FMT_LFO1_TRI;
        b->lfo_rate = r->lfo[0].freq;
        b->lfo_depth = 1.0f;
        b->lfo_delay = r->lfo[0].delay;
        b->lfo_fade = r->lfo[0].fade;
        b->l1_db = r->lfo[0].to_volume;
        b->l1_pitch = r->lfo[0].to_pitch * 0.01f;
        b->l1_cut = r->lfo[0].to_cutoff / 1200.0f;
        b->lfo2_shape = FMT_LFO1_TRI;
    }
    b->cutoff = r->cutoff > 0.0f ? r->cutoff * powf(2.0f, r->fm_oct) : 0.0f;
    if (r->st3_amp) b->q = r->vcf || st3_kind(r->fil_type) >= 0 || r->rq_base > 0.70710678f ? r->rq_base : 0.70710678f;
    else b->q = r->resonance > 0.0f ? 0.70710678f * powf(10.0f, r->resonance / 20.0f) : 0.70710678f;
}

void fmt_base_env(const fmt_base_t *b, const float *u, int env, float out[5])
{
    static const int st[4] = { 0, 1, 2, 4 };
    const int base = env ? FMT_UI_MA : FMT_UI_AA;
    int k;
    for (k = 0; k < 4; k++) out[st[k]] = edit_time(b->env[env][st[k]], oct8(u[base + st[k]]));
    out[3] = b->env[env][3] + u[base + 3] / 63.0f;
    out[3] = out[3] < -1.0f ? -1.0f : out[3] > 0.0f ? 0.0f : out[3];
}

static int shape_text(char *buf, int len, int v, int pre)
{
    static const char *const nm[5] = { "Triangle", "Square", "Saw", "Sine", "Random" };
    if (v > 0 && v <= 5) return snprintf(buf, (size_t)len, "%s", nm[v - 1]);
    return snprintf(buf, (size_t)len, "PRE %s", pre >= 0 && pre < 5 ? nm[pre] : "?");
}

static int sync_text(char *buf, int len, float cyc)
{
    /* cycles per bar as a note value: 4 -> 1/4, 0.5 -> 2 bars */
    if (cyc >= 1.0f) return snprintf(buf, (size_t)len, "1/%.0f", cyc);
    return snprintf(buf, (size_t)len, "%.0f bars", 1.0f / cyc);
}

static int amt_text(char *buf, int len, float x)
{
    float r = floorf(x * 10.0f + 0.5f) * 0.1f;
    return snprintf(buf, (size_t)len, "%.1f", r > -0.05f && r < 0.05f ? 0.0f : r);   /* fast-math keeps -0 in a == test */
}

float fmt_edit_amount(const fmt_base_t *b, int idx)
{
    switch (idx) {
    case FMT_UI_L1LEVEL: return b->l1_db;
    case FMT_UI_L1PITCH: return b->l1_pitch;
    case FMT_UI_L1FILT:  return b->l1_cut;
    case FMT_UI_L2LEVEL: return b->l2_db;
    case FMT_UI_L2PITCH: return b->l2_pitch;
    case FMT_UI_L2FILT:  return b->l2_cut;
    default: return 0.0f;
    }
}

int fmt_edit_display(const fmt_base_t *b, const float *u, int idx, char *buf, int len)
{
    float v = u[idx], t;
    if (!b || !b->ok) return -1;
    if ((idx >= FMT_UI_AA && idx <= FMT_UI_AR) || (idx >= FMT_UI_MA && idx <= FMT_UI_MR)) {
        int env = idx >= FMT_UI_MA;
        float p[5];
        fmt_base_env(b, u, env, p);
        idx -= env ? FMT_UI_MA : FMT_UI_AA;
        if (idx == 3) return ui_fmt_vdb(buf, len, p[3] * 96.0f);
        return ui_fmt_vtime(buf, len, p[idx]);
    }
    switch (idx) {
    case FMT_UI_CUTOFF:
        if (b->cutoff <= 0.0f && v == 0.0f) return snprintf(buf, (size_t)len, "Off");
        t = (b->cutoff > 0.0f ? b->cutoff : 20000.0f) * powf(2.0f, v / 8.0f);
        return ui_fmt_vfreq(buf, len, t > 20000.0f ? 20000.0f : t < 20.0f ? 20.0f : t);
    case FMT_UI_RESO:
        return ui_fmt_vres(buf, len, ui_res_edit(b->q, (int)v));
    case FMT_UI_LSHAPE:
        return shape_text(buf, len, (int)v, b->lfo_shape);
    case FMT_UI_LRATE:
        if (u[FMT_UI_L1SYNC_HZ] > 0.0f) return -1;
        if (b->lfo_sync > 0.0f && v == 0.0f) return sync_text(buf, len, b->lfo_sync);
        if (b->lfo_rate <= 0.0f && v == 0.0f) return snprintf(buf, (size_t)len, "Off");
        t = (b->lfo_rate > 0.0f ? b->lfo_rate : 5.0f) * oct8(v);
        return ui_fmt_vhz(buf, len, t > 50.0f ? 50.0f : t);
    case FMT_UI_LDEPTH:
        t = (float)ui_depth_edit(b->lfo_depth, (int)v) * 100.0f;
        return snprintf(buf, (size_t)len, "%.0f", t > 0.0f ? floorf(t + 0.5f) : 0.0f);
    case FMT_UI_LDELAY:
        if (b->lfo_delay < 0.0f) return snprintf(buf, (size_t)len, "-");
        return ui_fmt_vnum(buf, len, ui_delay_edit(b->lfo_delay, (int)v) * 1000.0);
    case FMT_UI_LFREE:
        if (v == 1.0f || v == 2.0f) return snprintf(buf, (size_t)len, "%s", v == 2.0f ? "ON" : "OFF");
        return snprintf(buf, (size_t)len, "%s", b->lfo_free ? "PRE ON" : "PRE OFF");
    case FMT_UI_LPHASE:
        t = fmodf(b->lfo_phase * 360.0f + v, 360.0f);
        if (t < 0.0f) t += 360.0f;
        return snprintf(buf, (size_t)len, "%.0f", t >= 359.5f ? 0.0f : t);
    case FMT_UI_LFADE:
        return ui_fmt_vtime(buf, len, ui_fade_edit(b->lfo_fade, (int)v));
    case FMT_UI_L1LEVEL: return amt_text(buf, len, b->l1_db + ui_amt_units(v, 1));
    case FMT_UI_L1PITCH: return amt_text(buf, len, b->l1_pitch + ui_amt_units(v, 10) * 0.1f);
    case FMT_UI_L1FILT:  return amt_text(buf, len, b->l1_cut + ui_amt_units(v, 10) * 0.1f);
    case FMT_UI_L2LEVEL: return amt_text(buf, len, b->l2_db + ui_amt_units(v, 1));
    case FMT_UI_L2PITCH: return amt_text(buf, len, b->l2_pitch + ui_amt_units(v, 10) * 0.1f);
    case FMT_UI_L2FILT:  return amt_text(buf, len, b->l2_cut + ui_amt_units(v, 10) * 0.1f);
    case FMT_UI_L2PAN:   return snprintf(buf, (size_t)len, "%.0f", b->l2_pan * 60.0f + v);
    case FMT_UI_L2SHAPE:
        return shape_text(buf, len, (int)v, b->lfo2_shape);
    case FMT_UI_L2RATE:
        if (u[FMT_UI_L2SYNC_HZ] > 0.0f) return -1;
        if (b->lfo2_sync > 0.0f && v == 0.0f) return sync_text(buf, len, b->lfo2_sync);
        if (b->lfo2_rate <= 0.0f && v == 0.0f) return snprintf(buf, (size_t)len, "Off");
        t = (b->lfo2_rate > 0.0f ? b->lfo2_rate : 1.0f) * oct8(v);
        return ui_fmt_vhz(buf, len, t > 50.0f ? 50.0f : t);
    case FMT_UI_L2DEPTH:
        t = ui_depth2(b->lfo2_depth, v * 0.01f) * 100.0f;
        if (v != 0.0f && t > 100.0f) t = 100.0f;
        return snprintf(buf, (size_t)len, "%.0f", t > 0.0f ? floorf(t + 0.5f) : 0.0f);
    default:
        return -1;
    }
}
