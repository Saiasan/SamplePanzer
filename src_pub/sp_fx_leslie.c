/* sp_fx_leslie.c - Rotary Speaker / Leslie (effect id 0x4ca), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4ca_leslie.md only (sections 4-6, recipe 9).
 * Two rotors fed by a soft-clipped, gained input:
 *   bass: LP 700 -> bell 70 Hz -> 1-pole LP following the rotor
 *         -> comb 48 frames -> two modulated reads in quadrature
 *   horn: HP 1 kHz -> LP 4.2 kHz -> comb 19/75 frames -> two modulated reads
 *         in quadrature + 0.45 x 127-frame tap, amplitude modulation 1 +/- 0.2
 * Lo/Hi balance, then L' = L - 0.2 R, R' = R - 0.2 L.
 * Rotor speeds ramp toward their targets with inertia. Block <= 64 frames.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sp_dsp.h"
#include "sp_fx.h"

#define LS_HIST 128               /* frames of history of the long lines */
#define LS_LEN (LS_HIST + SP_FX_BLOCK)
#define LS_H40 64                 /* history of the bass comb output */
#define LS_PH_ONE 16777216.0f     /* 2^24 */

typedef struct {
    float cur, tgt, up, dn;       /* speed in 24-bit phase units per 64 frames */
    uint32_t ph;
} ls_rotor_t;

typedef struct {
    float fs;
    sp_clip_t clip;
    float gain_in;                /* 3^(r1^3) */
    float hi, lo;                 /* r2, 1 - r2 */
    sp_biquad_t lp4200, hp1000, lp700, bell70;
    sp_onepole_t lpvar;
    ls_rotor_t bass, horn;
    float dhL, dhR;               /* horn delays (frames) */
    float dbL, dbR;               /* bass delays (frames) */
    float ghL, ghR;               /* horn amplitude gains */
    float b40[2 * (LS_H40 + SP_FX_BLOCK)];
    float b44[2 * LS_LEN];
    float b48[2 * LS_LEN];
    float b4c[2 * LS_LEN];
} ls_t;

static const float k_def[3] = {0, 16, 32};
static const char *const k_name[3] = {"Speed", "Drive", "Lo/Hi"};
static const char *const k_unit[3] = {"Hz", "", ""};

static void ls_filters(ls_t *s)
{
    sp_biquad_bilinear(&s->lp4200, 0.0f, 0.0f, 696358208.0f, 1.0f, 23749.7f, 696358208.0f);
    sp_biquad_bilinear(&s->hp1000, 1.0f, 0.0f, 0.0f, 1.0f, 5654.7f, 39476088.0f);
    sp_biquad_bilinear(&s->lp700, 0.0f, 0.0f, 19343284.0f, 1.0f, 5277.72f, 19343284.0f);
    sp_biquad_bilinear(&s->bell70, 1.0f, 1382.26f, 193432.8f, 1.0f, 125.66f, 193432.8f);
}

/* Inertia ramps [INFERE units]: the sheet gives 1 Hz per 0.75 s / 0.70 s
 * (bass, up / down) and 0.25 s / 0.30 s (horn); converted to a step per
 * 64-frame block in speed units (Hz / fs * 64 * 2^24). */
static void ls_ramps(ls_t *s)
{
    float u = 64.0f / s->fs * 64.0f * LS_PH_ONE / s->fs;   /* 1 Hz/s over one block */
    s->bass.up = u / 0.75f;
    s->bass.dn = -u / 0.70f;
    s->horn.up = u / 0.25f;
    s->horn.dn = -u / 0.30f;
}

static void ls_init_filters(ls_t *s, float fs)
{
    sp_biquad_init(&s->lp4200, fs);
    sp_biquad_init(&s->hp1000, fs);
    sp_biquad_init(&s->lp700, fs);
    sp_biquad_init(&s->bell70, fs);
    sp_onepole_init(&s->lpvar, fs);
    ls_filters(s);
}

static void *ls_create(void)
{
    ls_t *s = (ls_t *)calloc(1, sizeof *s);
    if (!s) return NULL;
    s->fs = 44100.0f;
    ls_init_filters(s, s->fs);
    ls_ramps(s);
    sp_clip_set(&s->clip, 7, 1.1f, -0.9f, 0.2f, -0.1f);   /* ctor values */
    s->gain_in = 1.0f;
    s->ghL = s->ghR = 1.0f;
    return s;
}

static void ls_destroy(void *st)
{
    free(st);
}

static void ls_setup(void *st, float fs, uint32_t mode)
{
    ls_t *s = (ls_t *)st;
    (void)mode;
    s->fs = fs;
    ls_init_filters(s, fs);
    ls_ramps(s);
}

static void ls_reset(void *st)
{
    ls_t *s = (ls_t *)st;
    s->bass.cur = s->horn.cur = 0.0f;
    s->bass.ph = s->horn.ph = 0u;
    s->dhL = s->dhR = s->dbL = s->dbR = 0.0f;
    s->ghL = s->ghR = 1.0f;
    sp_biquad_reset(&s->lp4200);
    sp_biquad_reset(&s->hp1000);
    sp_biquad_reset(&s->lp700);
    sp_biquad_reset(&s->bell70);
    sp_onepole_reset(&s->lpvar);
    memset(s->b40, 0, sizeof s->b40);
    memset(s->b44, 0, sizeof s->b44);
    memset(s->b48, 0, sizeof s->b48);
    memset(s->b4c, 0, sizeof s->b4c);
}

static void ls_set_params(void *st, const float *p, uint32_t changed)
{
    ls_t *s = (ls_t *)st;
    float k = 64.0f * LS_PH_ONE / s->fs;
    if (changed & 1u) {
        s->bass.tgt = 0.77f * (float)pow(2.0, 2.9 * p[0]) * k;
        s->horn.tgt = 0.825f * (float)pow(2.0, 3.1 * p[0]) * k;
    }
    if (changed & 2u) {
        float a = (float)pow(10.0, 0.2 - 0.7 * p[1]);
        sp_clip_set(&s->clip, 7, a, -0.9f * a, 0.3f * a, -0.2f * a);
        s->gain_in = (float)pow(3.0, (double)p[1] * p[1] * p[1]);
    }
    if (changed & 4u) {
        s->hi = p[2];
        s->lo = 1.0f - p[2];
    }
}

static void ls_rotor_step(ls_rotor_t *r, int n)
{
    float d = r->tgt - r->cur;
    if (d > r->up) d = r->up;
    if (d < r->dn) d = r->dn;
    r->cur += d * (float)n / 64.0f;
    r->ph = (r->ph + (uint32_t)(int32_t)(r->cur * (float)n / 64.0f)) & 0xffffffu;
}

/* Horn delay shape S(x) = 2.5 sin x / (|2.5 sin x| + 1); the argument is
 * taken as 2 pi * phase [INFERE: the sheet writes S(p2)]. */
static float ls_shape(float x)
{
    float v = 2.5f * sinf(x);
    return v / (fabsf(v) + 1.0f);
}

static inline float ls_lerp(const float *b, int idx, int ch, float f)
{
    return (1.0f - f) * b[2 * idx + ch] + f * b[2 * (idx - 1) + ch];
}

static void ls_process(void *st, float *lr, int frames)
{
    ls_t *s = (ls_t *)st;
    const float tp = 2.0f * (float)SP_PI;
    float a34[2 * SP_FX_BLOCK], a38[2 * SP_FX_BLOCK], a3c[2 * SP_FX_BLOCK];
    float p1, p2, nf = (float)frames, dbl, dbr, dhl, dhr, ghl, ghr, fv;
    int i, c;

    if (frames <= 0) return;

    /* rotors, once per block */
    ls_rotor_step(&s->bass, frames);
    ls_rotor_step(&s->horn, frames);
    p1 = -(float)s->bass.ph * (1.0f / LS_PH_ONE);
    p2 = (float)s->horn.ph * (1.0f / LS_PH_ONE);
    dbl = ((sinf(tp * p1) + 1.0f) * s->fs * 0.00025f - s->dbL) / nf;
    dbr = ((sinf(tp * (p1 + 0.25f)) + 1.0f) * s->fs * 0.00025f - s->dbR) / nf;
    dhl = ((ls_shape(tp * p2) + 1.0f) * s->fs * 0.0003f - s->dhL) / nf;
    dhr = ((ls_shape(tp * (p2 + 0.25f)) + 1.0f) * s->fs * 0.0003f - s->dhR) / nf;
    ghl = ((1.0f + 0.2f * sinf(tp * p2)) * s->hi - s->ghL) / nf;
    ghr = ((1.0f + 0.2f * sinf(tp * (p2 + 0.25f))) * s->hi - s->ghR) / nf;
    fv = tp * 1000.0f / (0.7f * sinf(tp * (p1 + 0.125f)) + 2.0f);
    sp_onepole_bilinear(&s->lpvar, 0.0f, fv, 1.0f, fv);

    /* input: soft clip in place, then input gain */
    sp_clip_process(&s->clip, lr, 2 * frames);
    for (i = 0; i < 2 * frames; i++) a34[i] = s->gain_in * lr[i];

    /* bass rotor */
    sp_biquad_process_stereo(&s->lp700, a38, a34, frames);
    sp_biquad_process_stereo(&s->bell70, a3c, a38, frames);
    sp_onepole_process_stereo(&s->lpvar, s->b48 + 2 * LS_HIST, a3c, frames);
    for (i = 0; i < frames; i++)
        for (c = 0; c < 2; c++)
            s->b40[2 * (LS_H40 + i) + c] =
                s->b48[2 * (LS_HIST + i) + c] - 0.7f * s->b48[2 * (LS_HIST + i - 48) + c];
    for (i = 0; i < frames; i++) {
        int k1 = (int)s->dbL, k2 = (int)s->dbR;
        float f1 = s->dbL - (float)k1, f2 = s->dbR - (float)k2;
        s->dbL += dbl;
        s->dbR += dbr;
        lr[2 * i] = ls_lerp(s->b40, i + LS_H40 - k1, 0, f1) * s->lo;
        lr[2 * i + 1] = ls_lerp(s->b40, i + LS_H40 - k2, 1, f2) * s->lo;
    }

    /* horn rotor */
    sp_biquad_process_stereo(&s->hp1000, a3c, a34, frames);
    sp_biquad_process_stereo(&s->lp4200, s->b4c + 2 * LS_HIST, a3c, frames);
    for (i = 0; i < frames; i++)
        for (c = 0; c < 2; c++) {
            int j = 2 * (LS_HIST + i) + c;
            s->b44[j] = s->b4c[j] - 0.7f * (s->b4c[j - 2 * 19] + s->b4c[j - 2 * 75]);
        }
    for (i = 0; i < frames; i++) {
        int k3 = (int)s->dhL, k4 = (int)s->dhR;
        float f3 = s->dhL - (float)k3, f4 = s->dhR - (float)k4;
        float gl = s->ghL, gr = s->ghR;
        s->dhL += dhl;
        s->dhR += dhr;
        s->ghL += ghl;
        s->ghR += ghr;
        lr[2 * i] += (ls_lerp(s->b44, i + LS_HIST - k3, 0, f3) + 0.45f * s->b44[2 * (i + 1)]) * gl;
        lr[2 * i + 1] += (ls_lerp(s->b44, i + LS_HIST - k4, 1, f4) + 0.45f * s->b44[2 * (i + 1) + 1]) * gr;
    }

    /* output matrix */
    for (i = 0; i < frames; i++) {
        float l = lr[2 * i], r = lr[2 * i + 1];
        lr[2 * i] = l - 0.2f * r;
        lr[2 * i + 1] = r - 0.2f * l;
    }

    /* slide the history windows */
    memmove(s->b48, s->b48 + 2 * frames, sizeof(float) * 2 * LS_HIST);
    memmove(s->b4c, s->b4c + 2 * frames, sizeof(float) * 2 * LS_HIST);
    memmove(s->b44, s->b44 + 2 * frames, sizeof(float) * 2 * LS_HIST);
    memmove(s->b40, s->b40 + 2 * frames, sizeof(float) * 2 * LS_H40);
}

static float ls_law(int idx, float p)
{
    if (idx == 0) return 0.77f * powf(2.0f, 2.9f * p);   /* bass rotor Hz */
    return p;
}

const sp_fx_vt sp_fx_leslie = {
    0x4ca, "Rotary Speaker", 3, k_def, NULL, k_name, k_unit,
    ls_create, ls_destroy, ls_setup, ls_reset, ls_set_params,
    NULL, ls_process, ls_law,
};
