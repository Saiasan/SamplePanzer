/* sp_fx_phaser.c - Phaser (effect id 0x4ed).
 *
 * Clean-room: handoff/specs_pub/0x4ed_phaser.md only (sections 2-8).
 * 1..10 stages, each a squared first-order allpass ((c - z^-1)/(1 - c z^-1))^2
 * run in float in the order of the sheet; one "RC" LFO per channel
 * (exponential charge / discharge), one sweep per 64 frames, feedback from
 * the last wet sample, fixed 50/50 dry/wet mix.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sp_dsp.h"
#include "sp_fx.h"

#define PH_STAGES 10

typedef struct {
    float D;          /* current duration */
    float k8, range, out, phase;
    unsigned A, B, cnt;
    int fs;
} ph_lfo_t;

typedef struct {
    float w;
    float b0, b1, b2, a1, a2;
    float x1, x2, y1, y2;
    int fs;
} ph_stage_t;

typedef struct {
    int fs;
    float rate, bias, depth, fbk, spread;
    float rate_k;        /* rate from the Rate knob */
    float div, spb;      /* ST3 tempo division in beats, 0 = none */
    int nst;
    float w;
    float fbs[2];
    ph_lfo_t lfo[2];
    ph_stage_t st[2][PH_STAGES];
} ph_t;

static const float k_def[6] = {80, 44, 28, 42, 108, 83};
static const char *const k_name[6] = {"Rate", "Stages", "Bias", "Depth", "Feedback", "Spread"};
static const char *const k_unit[6] = {"s", "", "", "", "%", ""};

/* ---- RC LFO (section 3) ---- */

static void lfo_freq(ph_lfo_t *l, float D)
{
    double v;
    if (D == l->D) return;
    l->D = D;
    v = (double)l->fs * l->k8 * D;
    l->A = (unsigned)(v * 0.28768208622932434f);
    l->B = (unsigned)(v * 0.40546509623527527f);
}

static void lfo_shape(ph_lfo_t *l)
{
    float F = (float)l->fs;
    double r = (double)l->cnt / F;
    double k = -1.0 / ((double)l->k8 * l->D);
    if (l->cnt > l->A && l->cnt < l->A + l->B) {
        l->out = (float)(exp((r - (double)(float)(l->A / F)) * k) * l->range * 0.5);
    } else {
        if (l->cnt > l->A) {
            l->cnt = 0;
            r = 0.0;
        }
        l->out = (float)((1.0 - exp(r * k) * 0.6666666865348816f) * l->range);
    }
}

static void lfo_phase(ph_lfo_t *l, float ph)
{
    unsigned s = l->A + l->B;
    l->phase = ph;
    /* the original divides by zero when s == 0: guarded here */
    l->cnt = s ? (unsigned)((long long)((double)s * ph) % (long long)s) : 0u;
    lfo_shape(l);
}

/* Sweep (section 4): returns the stage "resistance" w. */
static float ph_sweep(ph_t *p, ph_lfo_t *l)
{
    double t = (float)(9.0 * 0.4166666567325592f);
    unsigned q = l->A + l->B;
    double x, y, f;
    l->cnt += 64;
    l->phase = (float)(q ? l->cnt / q : 0u);
    lfo_shape(l);
    x = (l->out - t) * p->depth + p->bias * 9.0 * 0.5 + t * 0.1552249938249588f - 9.0 * 0.5;
    if (x < (double)-2.2f) x = (double)-2.2f;
    if (x > 0.0) x = 0.0;
    y = (((x * x * 0.08817466348409653 - 0.26543498039245605) * x * x + 0.6015721559524536) * x) * x
        + 2.43302059173584;
    f = exp(y * 2.3025851249694824);
    return (float)((20000.0 / (20000.0 + f)) * f);
}

/* ---- stage (section 5) ---- */

static void stage_set(ph_stage_t *s, float w)
{
    double T, k, c;
    if (w == s->w) return;
    s->w = w;
    T = 1.0 / s->fs;
    k = 2.0 * w * 5e-8f;
    c = (k - T) / (k + T);
    s->b0 = s->a2 = (float)(c * c);
    s->b1 = s->a1 = (float)(-2.0 * c);
    s->b2 = 1.0f;
}

static inline float stage_run(ph_stage_t *s, float x)
{
    float y = s->b2 * s->x2 + s->b0 * x;
    y = y + s->b1 * s->x1;
    y = y - s->a1 * s->y1;
    y = y - s->a2 * s->y2;
    y = sp_flush(y);
    s->x2 = s->x1;
    s->x1 = x;
    s->y2 = s->y1;
    s->y1 = y;
    return y;
}

static void ph_init_fs(ph_t *p, int fs)
{
    int c, j;
    p->fs = fs;
    for (c = 0; c < 2; c++) {
        p->lfo[c].fs = fs;
        for (j = 0; j < PH_STAGES; j++) p->st[c][j].fs = fs;
    }
}

static void *ph_create(void)
{
    ph_t *p = (ph_t *)calloc(1, sizeof *p);
    int c, j;
    if (!p) return NULL;
    p->rate = p->rate_k = 250000.0f;
    p->spb = 22050.0f;
    p->w = 100.0f;
    p->depth = 0.22f;
    p->nst = 2;
    for (c = 0; c < 2; c++) {
        p->lfo[c].k8 = 1e-5f;
        p->lfo[c].range = 9.0f;
        p->lfo[c].A = p->lfo[c].B = 1u;
        p->lfo[c].D = 0.0f;   /* [INFERE] so that the first lfo_freq computes */
        for (j = 0; j < PH_STAGES; j++) {
            p->st[c][j].w = -1.0f;
            p->st[c][j].b2 = 1.0f;
        }
    }
    ph_init_fs(p, 44100);
    return p;
}

static void ph_destroy(void *st)
{
    free(st);
}

static void ph_setup(void *st, float fs, uint32_t mode)
{
    ph_t *p = (ph_t *)st;
    int c, j;
    p->div = sp_fx_div_beats(mode);
    ph_init_fs(p, (int)fs);
    for (c = 0; c < 2; c++)
        for (j = 0; j < PH_STAGES; j++) p->st[c][j].w = -1.0f;   /* force a redesign */
    lfo_phase(&p->lfo[1], 0.0f);
    lfo_phase(&p->lfo[0], 0.0f);
}

static void ph_reset(void *st)
{
    ph_t *p = (ph_t *)st;
    int c, j;
    for (c = 0; c < 2; c++)
        for (j = 0; j < PH_STAGES; j++) {
            ph_stage_t *s = &p->st[c][j];
            s->x1 = s->x2 = s->y1 = s->y2 = 0.0f;
        }
}

/* LFO rate: one cycle (fs 1e-5 rate ln 2 frames [INFERE]) per ST3 tempo
 * division, kept in the knob range; else the knob. */
static float ph_rate(const ph_t *p)
{
    double r;
    if (!(p->div > 0.0f && p->spb > 0.0f)) return p->rate_k;
    r = (double)p->spb * p->div / ((double)p->fs * 1e-5 * 0.69314718055994531);
    return (float)(r < 7500.0 ? 7500.0 : r > 1007500.0 ? 1007500.0 : r);
}

static void ph_set_tempo(void *st, float spb)
{
    ph_t *p = (ph_t *)st;
    p->spb = spb;
    p->rate = ph_rate(p);   /* lfo_freq takes it at the next block */
}

static void ph_set_params(void *st, const float *pp, uint32_t changed)
{
    ph_t *p = (ph_t *)st;
    if (changed & 1u) {
        p->rate_k = (float)((1.0 - powf(pp[0], 0.2f)) * 1e6 + 7500.0);
        p->rate = ph_rate(p);
        lfo_phase(&p->lfo[1], p->lfo[0].phase + p->spread);   /* old spread */
    }
    if (changed & 2u) p->nst = (int)(9.0f * pp[1] + 1.5f);
    if (changed & 4u) p->bias = (float)(pp[2] * 0.45f + 0.42f);
    if (changed & 8u) p->depth = (float)(pp[3] * pp[3] * 1.33f);
    if (changed & 16u) p->fbk = (float)((pp[4] - 0.5) * 2.0);
    if (changed & 32u) {
        p->spread = pp[5];
        lfo_freq(&p->lfo[0], p->rate);
        lfo_freq(&p->lfo[1], p->rate);
        lfo_phase(&p->lfo[0], p->lfo[0].phase);
        lfo_phase(&p->lfo[1], p->lfo[0].phase + p->spread);
    }
    if (p->nst < 1) p->nst = 1;
    if (p->nst > PH_STAGES) p->nst = PH_STAGES;
}

static void ph_process(void *st, float *lr, int frames)
{
    ph_t *p = (ph_t *)st;
    float wet[2][SP_FX_BLOCK];
    int c, i, j;
    for (c = 0; c < 2; c++) {
        ph_lfo_t *l = &p->lfo[c];
        int cpt = 0;
        lfo_freq(l, p->rate);
        for (i = 0; i < frames; i++) {
            float v;
            if (cpt == 0) {
                p->w = ph_sweep(p, l);
                cpt = 64;
                for (j = 0; j < p->nst; j++) stage_set(&p->st[c][j], p->w);
            } else {
                cpt = cpt - 1;
            }
            v = (float)(p->fbk * p->fbs[c] + lr[2 * i + c]);
            for (j = 0; j < p->nst; j++) v = stage_run(&p->st[c][j], v);
            wet[c][i] = v;
            p->fbs[c] = v;
        }
    }
    for (i = 0; i < frames; i++) {
        lr[2 * i] = (float)(lr[2 * i] * 0.5 + wet[0][i] * 0.5);
        lr[2 * i + 1] = (float)(wet[1][i] * 0.5 + lr[2 * i + 1] * 0.5);
    }
}

static float ph_law(int idx, float p)
{
    switch (idx) {
    case 0: return (float)(((1.0 - powf(p, 0.2f)) * 1e6 + 7500.0) * 1e-5 * 0.6931472); /* period s */
    case 1: return (float)(int)(9.0f * p + 1.5f);
    case 4: return (p - 0.5f) * 200.0f;
    default: return p;
    }
}

const sp_fx_vt sp_fx_phaser = {
    0x4ed, "Phaser", 6, k_def, NULL, k_name, k_unit,
    ph_create, ph_destroy, ph_setup, ph_reset, ph_set_params,
    ph_set_tempo, ph_process, ph_law,
};
