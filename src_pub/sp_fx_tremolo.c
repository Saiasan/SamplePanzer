/* sp_fx_tremolo.c - Tremolo (effect id 0x4b5).
 *
 * Clean-room: handoff/specs_pub/0x4b5_tremolo.md only (recipe section 10).
 * Gate LFO counted in process calls (one call = one 64-frame block): the
 * "low" part of each cycle asks for the dip gain, a second-order low-pass
 * running at fs/64 (one sample per block) smooths that set point, and the
 * block is multiplied by a linear gain ramp toward the smoothed value.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sp_dsp.h"
#include "sp_fx.h"

typedef struct {
    float fs;
    float fs_int;        /* fs >> 6: rate of the set-point low-pass */
    float spb;           /* frames per beat (tempo entry) */
    float F;             /* LFO factor, f_LFO = F * BPM/60 */
    float Fk;            /* F from the Speed knob */
    float div;           /* ST3 tempo division in beats, 0 = none */
    int period;          /* LFO period in blocks */
    int low;             /* blocks at the low set point */
    int count;
    float dip;           /* 10^(-1.4 D) */
    int follow;          /* Depth exactly 0: peak-follow mode */
    float env;
    float gain;          /* gain smoother state */
    int gain_snap;       /* next block jumps to the target */
    sp_biquad_t lp;      /* channel 0 only */
} trem_t;

static const float k_def[2] = {64, 31};
static const char *const k_name[2] = {"Depth", "Speed"};
static const char *const k_unit[2] = {"dB", "Hz"};

/* Second-order low-pass, bilinear without pre-warp (spec section 9). */
static void trem_lp(trem_t *t, float p, float q)
{
    double S = 2.0 * t->fs_int;
    double pp = (double)p * p;
    double K = 1.0 / (pp + S * S + S * p * q);
    sp_biquad_set(&t->lp, (float)(K * pp), (float)(2.0 * K * pp), (float)(K * pp),
                  (float)(2.0 * K * (pp - S * S)), (float)(K * (pp + S * S - S * p * q)));
}

static void trem_times(trem_t *t)
{
    float X = t->spb / t->F;
    int x = (int)X;
    int x35 = (int)(0.35f * X);
    /* signed division by 64, truncated toward zero */
    t->period = x / 64;
    t->low = x35 / 64;
    trem_lp(t, 6.0f * t->F + 48.0f, 1.5f);
}

static void *trem_create(void)
{
    trem_t *t = (trem_t *)calloc(1, sizeof *t);
    if (!t) return NULL;
    t->fs = 44100.0f;
    t->spb = 22050.0f;
    t->F = t->Fk = 1.5f;
    sp_biquad_init(&t->lp, 44100.0f);
    return t;
}

static void trem_destroy(void *st)
{
    free(st);
}

static void trem_setup(void *st, float fs, uint32_t mode)
{
    trem_t *t = (trem_t *)st;
    t->div = sp_fx_div_beats(mode);   /* one cycle per division */
    t->F = t->div > 0.0f ? 1.0f / t->div : t->Fk;
    t->fs = fs;
    t->fs_int = (float)((int)fs >> 6);
    sp_biquad_set_fs(&t->lp, t->fs_int);
    trem_lp(t, 32.0f, 1.41f);
}

static void trem_reset(void *st)
{
    trem_t *t = (trem_t *)st;
    sp_biquad_reset(&t->lp);
    t->count = 0;
    t->env = 0.0f;
    t->gain_snap = 1;
}

static void trem_set_params(void *st, const float *p, uint32_t changed)
{
    trem_t *t = (trem_t *)st;
    if (changed & 1u) {
        if (p[0] == 0.0f) {
            t->dip = 0.0f;
            t->follow = 1;
        } else {
            t->dip = (float)pow(10.0, -1.4 * p[0]);
            t->follow = 0;
        }
    }
    if (changed & 2u) {
        t->Fk = 1.5f * (float)pow(2.0, 1.7 * p[1]);
        t->F = t->div > 0.0f ? 1.0f / t->div : t->Fk;
    }
    if (changed & 3u) trem_times(t);
}

static void trem_set_tempo(void *st, float spb)
{
    trem_t *t = (trem_t *)st;
    t->spb = spb;
    trem_times(t);
}

static void trem_process(void *st, float *lr, int frames)
{
    trem_t *t = (trem_t *)st;
    float mx = 0.0f, c, y, step, g;
    int k;
    for (k = 0; k < frames; k++) {           /* peak of channel 0 */
        float a = fabsf(lr[2 * k]);
        if (a > mx) mx = a;
    }
    t->env = 0.03f * mx + 0.99f * t->env;
    if (++t->count > t->period) t->count = 0;
    if (t->count <= t->low) {
        c = t->follow ? 1.0f - t->env : t->dip;
        if (c >= 1.0f) c = 1.0f;
        else if (c < 0.04f) c = 0.04f;
    } else {
        c = 1.0f;
    }
    y = sp_biquad_tick(&t->lp, 0, c);
    if (t->gain_snap) {
        t->gain_snap = 0;
        t->gain = y;
    }
    g = t->gain;
    step = (y - g) / (float)frames;
    for (k = 0; k < frames; k++) {
        lr[2 * k] *= g;
        lr[2 * k + 1] *= g;
        g += step;
    }
    t->gain = y;
}

static float trem_law(int idx, float p)
{
    if (idx == 0) return p * -28.0f;                          /* dB display */
    if (idx == 1) return 1.5f * powf(2.0f, 1.7f * p) * 2.0f;  /* Hz at 120 BPM */
    return p;
}

const sp_fx_vt sp_fx_tremolo = {
    0x4b5, "Tremolo", 2, k_def, NULL, k_name, k_unit,
    trem_create, trem_destroy, trem_setup, trem_reset, trem_set_params,
    trem_set_tempo, trem_process, trem_law,
};
