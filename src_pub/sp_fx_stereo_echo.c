/* sp_fx_stereo_echo.c - Stereo Echo (effect id 0x4b4), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4b4_stereo_echo.md only.
 * Tempo-synced delay on a 780000-float interleaved ring buffer, three read
 * heads A/B/C whose layout depends on the mode, crossed L/R feedback through
 * a band-pass, then a dry/wet crossfade with level = p3^1.7.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sp_dsp.h"
#include "sp_fx.h"

#define ECHO_LEN 780000      /* floats, 390000 stereo frames */
#define ECHO_FRAMES 390000
#define ECHO_UMAX 384000     /* cap of the longest delay, in buffer index */

typedef struct {
    float fs;
    float spb;               /* samples per beat */
    int mode;                /* knob0, truncated */
    float T;                 /* D. Time 1..120 */
    float fb;
    float level;
    int W, A, B, C;          /* buffer indexes (interleaved) */
    sp_biquad_t calc;        /* coefficient calculator only */
    sp_biquad_t filt;        /* ch 0 = filter A, ch 1 = filter B */
    float *buf;
} echo_t;

static const float k_def[5] = {80, 60, 30, 30, 64};
static const float k_slew[5] = {-1.0f, SP_DEFAULT_SLEW, -1.0f, SP_DEFAULT_SLEW, SP_DEFAULT_SLEW};
static const char *const k_name[5] = {"Mode", "FeedBack", "D. Time", "Level", "BandWidth"};
static const char *const k_unit[5] = {"", "%", "s", "", "Hz"};

static int wrap_neg(int h)
{
    while (h < 0) h += ECHO_LEN;   /* ch * 390000 with ch = 2 */
    return h;
}

static int align(int h)
{
    return (int)((unsigned)wrap_neg(h) & 0xfffffffcu) % ECHO_LEN;
}

/* Read heads from W, mode, T and the tempo (spec section 4), stereo ch = 2. */
static void echo_heads(echo_t *e)
{
    int u = (int)(e->spb * e->T * 0.033333335f) * 2;
    if (e->mode == 0) u *= 3;
    else if (e->mode == 1) u *= 2;
    if (u > ECHO_UMAX) u = ECHO_UMAX;
    if (e->mode == 3 && u < (int)(e->fs * 0.03f)) u = (int)(e->fs * 0.03f);
    switch (e->mode) {
    case 0:
        e->A = align(e->W - u);
        e->B = align(e->W - (u * 2) / 3);
        e->C = align(e->W - u / 3);
        break;
    case 1:
        e->A = align(e->W - u);
        e->C = align(e->W - (u >> 1));
        break;
    case 3:
        e->A = align(e->W - u);
        /* C = W - trunc(-0.015 fs) - u: 661 index nearer the write head than A at 44.1 kHz */
        e->C = align(e->W - (int)(e->fs * -0.015f) - u);
        break;
    case 2:
    case 4:
        e->B = align(e->W - u);
        break;
    default:
        break;
    }
}

static void *echo_create(void)
{
    echo_t *e = (echo_t *)calloc(1, sizeof *e);
    if (!e) return NULL;
    e->buf = (float *)calloc(ECHO_LEN, sizeof(float));
    if (!e->buf) {
        free(e);
        return NULL;
    }
    e->fs = 44100.0f;
    e->spb = 22050.0f;
    sp_biquad_init(&e->calc, e->fs);
    sp_biquad_init(&e->filt, e->fs);
    return e;
}

static void echo_destroy(void *st)
{
    echo_t *e = (echo_t *)st;
    if (!e) return;
    free(e->buf);
    free(e);
}

static void echo_setup(void *st, float fs, uint32_t mode)
{
    echo_t *e = (echo_t *)st;
    (void)mode;                      /* the .sth mode word is not read (9.1) */
    e->fs = fs;
    sp_biquad_set_fs(&e->calc, fs);
    sp_biquad_set_fs(&e->filt, fs);
}

static void echo_reset(void *st)
{
    echo_t *e = (echo_t *)st;
    memset(e->buf, 0, ECHO_LEN * sizeof(float));
    sp_biquad_reset(&e->filt);
    e->W = 0;
    echo_heads(e);
}

static void echo_set_params(void *st, const float *p, uint32_t changed)
{
    echo_t *e = (echo_t *)st;
    if (changed & 1u) e->mode = (int)(p[0] * 128.0f);
    if (changed & 2u) e->fb = p[1] * 0.98f;
    if (changed & 4u) {
        float T = p[2] * 128.0f;
        if (T > 120.0f) T = 120.0f;
        if (T < 1.0f) T = 1.0f;
        e->T = T;
    }
    if (changed & 8u) e->level = powf(p[3], 1.7f);
    if (changed & 16u) {
        if (p[4] < 0.9921875f) {
            float t = 1.0f - p[4];
            float a = 434.846436f * powf(2.0f, 3.58f * t);
            float b = 65243.9258f * powf(2.0f, -3.64f * t);
            float A = a + b;
            sp_biquad_bilinear(&e->calc, 0.0f, A, 0.0f, 1.0f, A, a * b);
            sp_biquad_set(&e->filt, e->calc.b0, e->calc.b1, e->calc.b2, e->calc.a1, e->calc.a2);
        } else {
            sp_biquad_set(&e->filt, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f);
        }
    }
    if (changed & 5u) echo_heads(e);
}

static void echo_set_tempo(void *st, float spb)
{
    echo_t *e = (echo_t *)st;
    e->spb = spb;                    /* fs*60/BPM, spec 9.3 recommendation */
    echo_heads(e);
}

static inline int adv(int h)
{
    h += 2;
    return h >= ECHO_LEN ? h - ECHO_LEN : h;
}

static void echo_process(void *st, float *lr, int frames)
{
    echo_t *e = (echo_t *)st;
    float dry[2 * SP_FX_BLOCK];
    float *B = e->buf;
    int i;
    if (e->mode < 0 || e->mode > 4) return;   /* default case: wet not written */
    memcpy(dry, lr, (size_t)frames * 2 * sizeof(float));
    for (i = 0; i < frames; i++) {
        float inL = lr[2 * i], inR = lr[2 * i + 1];
        float wetL, wetR, fA, fB;
        switch (e->mode) {
        case 0:
            wetL = 0.5f * B[e->B] + B[e->C];
            wetR = 0.5f * B[e->B + 1] + B[e->A + 1];
            fA = sp_biquad_tick(&e->filt, 0, B[e->A + 1]) * e->fb;
            fB = sp_biquad_tick(&e->filt, 1, B[e->A]) * e->fb;
            B[e->W] = fA + inL;
            B[e->W + 1] = fB + inR;
            e->A = adv(e->A); e->B = adv(e->B); e->C = adv(e->C);
            break;
        case 1:
        case 3:
            wetL = B[e->C];
            wetR = B[e->A + 1];
            fA = sp_biquad_tick(&e->filt, 0, B[e->A + 1]) * e->fb;
            fB = sp_biquad_tick(&e->filt, 1, B[e->A]) * e->fb;
            B[e->W] = fA + inL;
            B[e->W + 1] = fB + inR;
            e->A = adv(e->A); e->C = adv(e->C);
            break;
        default: /* 2, 4 */
            wetL = B[e->B];
            wetR = B[e->B + 1];
            fA = sp_biquad_tick(&e->filt, 0, B[e->B + 1]) * e->fb;
            fB = sp_biquad_tick(&e->filt, 1, B[e->B]) * e->fb;
            B[e->W] = fA + inL;
            B[e->W + 1] = fB + inR;
            e->B = adv(e->B);
            break;
        }
        e->W = adv(e->W);
        lr[2 * i] = wetL;
        lr[2 * i + 1] = wetR;
    }
    sp_crossfade(lr, dry, frames * 2, 1.0f - e->level);
}

static float echo_law(int idx, float p)
{
    switch (idx) {
    case 0: return (float)(int)(p * 128.0f);
    case 1: return p * 0.98f * 100.0f;
    case 2: {
        float T = p * 128.0f;
        if (T > 120.0f) T = 120.0f;
        if (T < 1.0f) T = 1.0f;
        return 2.0f * T / 120.0f;    /* seconds at 120 BPM */
    }
    case 3: return powf(p, 1.7f);
    case 4: {
        float t, a, b;
        if (p >= 0.9921875f) return 0.0f;   /* bypass */
        t = 1.0f - p;
        a = 434.846436f * powf(2.0f, 3.58f * t);
        b = 65243.9258f * powf(2.0f, -3.64f * t);
        return (a + b) / (2.0f * (float)SP_PI);  /* -3 dB bandwidth in Hz [INFERE] */
    }
    default: return p;
    }
}

const sp_fx_vt sp_fx_stereo_echo = {
    0x4b4, "Stereo Echo", 5, k_def, k_slew, k_name, k_unit,
    echo_create, echo_destroy, echo_setup, echo_reset, echo_set_params,
    echo_set_tempo, echo_process, echo_law,
};
