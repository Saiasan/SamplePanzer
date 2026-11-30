/* sp_fx_limiter.c - Multiband Limiter (effect id 0x4e9), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4e9_limiter.md, section 14 (verified
 * corrections; it replaces sections 1, 5, 6, 7, 8 and anomaly 1).
 *
 * Three bands, each fed by the untouched input (not complementary):
 *   band 1 = 2nd-order low-pass  D1 Drive w1 w2 / (s^2 + (w1+w2) s + w1 w2)
 *   band 2 = band-pass           D2 Drive w2 s  / (s^2 + (w1+w2) s + w1 w2)
 *   band 3 = 1st-order high-pass D3 Drive s / (s + w2)
 * (bilinear, K = 2 fs, no prewarp). Each band is scaled by 1/(env_k + 1);
 * the sum goes through a soft clipper (knee 0.75, ceiling 1.3).
 *
 * Port choices (reported as deviations):
 *  - The original has 17 parameters; the interface carries 8 at most. The
 *    first eight are exposed in preset order (spec section 14): Drive,
 *    Overload, Release, Attack1, Release1, Drive1, Threshold1, Attack2 (an
 *    .sth stores five knobs, a .stip eight). The other nine stay at their
 *    default (raw 64).
 *  - The per-band display laws are not given by the spec: the band knobs
 *    show their raw value.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sp_dsp.h"
#include "sp_fx.h"

#define LIM_NP 8

typedef struct {
    float fs;
    float v[17];                  /* normalised parameters (raw / 128) */
    float drive, overload, release;
    float atk[3], relk[3], dk[3], thrk[3];
    float w1, w2;
    float thr[3], rc[3], env[3];
    /* band 1 and 2 biquads: y = n0 x + n1 x1 + n2 x2 - d1 y1 - d2 y2 */
    float n[2][3], d[2][2];
    float bx1[2][2], bx2[2][2], by1[2][2], by2[2][2];   /* [band][channel] */
    /* band 3 one-pole: y = h0 x + h1 x1 - e1 y1 */
    float h0, h1, e1;
    float hx[2], hy[2];
    float out[2 * SP_FX_BLOCK], b[3][2 * SP_FX_BLOCK];
} lim_t;

static const float k_def[LIM_NP] = {98, 0, 38, 64, 64, 64, 64, 64};
static const float k_slew[LIM_NP] = {0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f};
static const char *const k_name[LIM_NP] = {"Drive",    "Overload", "Release",    "Attack1",
                                           "Release1", "Drive1",   "Threshold1", "Attack2"};
static const char *const k_unit[LIM_NP] = {"dB", "dB", "ms", "", "", "", "", ""};

static const float atk_a[3] = {0.003f, 0.005f, 0.02f};
static const float atk_b[3] = {1.004f, 0.007f, 0.03f};
static const float rel_m[3] = {0.95f, 0.6f, 0.5f};
static const float thr_m[3] = {0.5263158f, 0.5263158f, 0.4545454f};

static float lim_law(int idx, float p)
{
    float raw = 128.0f * p;
    switch (idx) {
    case 0: return (raw - 45.0f) * 0.2f;                               /* dB */
    case 1: return (64.0f - raw) * 0.08333f;                           /* dB */
    case 2: return sp_pow10((raw - 64.0f) * 0.01f) * 0.35f * 1000.0f;  /* ms */
    default: return raw;
    }
}

/* Bilinear transform (K = 2 fs) of (p0 s^2 + p1 s + p2) / (s^2 + q1 s + q2). */
static void lim_bilin2(lim_t *l, int k, double p0, double p1, double p2, double q1, double q2)
{
    double K = 2.0 * l->fs, KK = K * K;
    double a0 = KK + q1 * K + q2;
    l->n[k][0] = (float)((p0 * KK + p1 * K + p2) / a0);
    l->n[k][1] = (float)(2.0 * (p2 - p0 * KK) / a0);
    l->n[k][2] = (float)((p0 * KK - p1 * K + p2) / a0);
    l->d[k][0] = (float)(2.0 * (q2 - KK) / a0);
    l->d[k][1] = (float)((KK - q1 * K + q2) / a0);
}

static void lim_filters(lim_t *l)
{
    float prod = l->w1 * l->w2, sum = l->w1 + l->w2;     /* rounded to float */
    double K = 2.0 * l->fs, g3 = (double)l->dk[2] * l->drive, a0 = K + l->w2;
    lim_bilin2(l, 0, 0.0, 0.0, (double)l->dk[0] * l->drive * prod, sum, prod);
    lim_bilin2(l, 1, 0.0, (double)l->dk[1] * l->w2 * l->drive, 0.0, sum, prod);
    l->h0 = (float)(g3 * K / a0);
    l->h1 = (float)(-g3 * K / a0);
    l->e1 = (float)((l->w2 - K) / a0);
}

static void lim_thresholds(lim_t *l)
{
    int k;
    for (k = 0; k < 3; k++) l->thr[k] = l->thrk[k] * l->overload;
}

static void lim_releases(lim_t *l)
{
    int k;
    for (k = 0; k < 3; k++)
        l->rc[k] = (float)pow(10.0, -(2.0 / l->fs) / ((double)l->relk[k] * l->release));
}

/* Laws of spec section 14 for parameter i (0..16), from l->v[i]. */
static void lim_law_apply(lim_t *l, int i)
{
    float v = l->v[i], raw = 128.0f * v;
    if (i == 0) l->drive = sp_pow10((raw - 45.0f) * 0.01f);
    else if (i == 1) l->overload = sp_pow10((raw - 64.0f) / 12.0f / 20.0f);
    else if (i == 2) l->release = sp_pow10((raw - 64.0f) * 0.01f);
    else if (i < 15) {
        int k = (i - 3) / 4;
        switch ((i - 3) % 4) {
        case 0: l->atk[k] = (2.0f * v - 1.0f) * atk_a[k] + atk_b[k]; break;
        case 1: l->relk[k] = sp_pow10(v - 0.5f) * rel_m[k]; break;
        case 2: l->dk[k] = sp_pow10(2.0f * v - 1.0f); break;
        default: l->thrk[k] = sp_pow10(v - 0.5f) * thr_m[k]; break;
        }
    } else if (i == 15) l->w1 = 1256.6f * powf(2.0f, 4.0f * v - 2.0f);
    else l->w2 = 15079.2f * powf(2.0f, 4.0f * v - 2.0f);
}

static void lim_reset(void *st)
{
    lim_t *l = (lim_t *)st;
    memset(l->bx1, 0, sizeof l->bx1);
    memset(l->bx2, 0, sizeof l->bx2);
    memset(l->by1, 0, sizeof l->by1);
    memset(l->by2, 0, sizeof l->by2);
    l->hx[0] = l->hx[1] = l->hy[0] = l->hy[1] = 0.0f;
    l->env[0] = l->env[1] = l->env[2] = 0.02f;
}

static void *lim_create(void)
{
    lim_t *l = (lim_t *)calloc(1, sizeof *l);
    int i;
    if (!l) return NULL;
    l->fs = 44100.0f;
    for (i = 0; i < 17; i++) l->v[i] = (i < LIM_NP ? k_def[i] : 64.0f) / 128.0f;
    for (i = 0; i < 17; i++) lim_law_apply(l, i);
    lim_thresholds(l);
    lim_releases(l);
    lim_filters(l);
    lim_reset(l);
    return l;
}

static void lim_destroy(void *st) { free(st); }

static void lim_setup(void *st, float fs, uint32_t mode)
{
    lim_t *l = (lim_t *)st;
    (void)mode;
    l->fs = fs;
    lim_releases(l);
    lim_filters(l);
}

static void lim_set_params(void *st, const float *p, uint32_t changed)
{
    lim_t *l = (lim_t *)st;
    int i;
    for (i = 0; i < LIM_NP; i++)
        if (changed & (1u << i)) {
            l->v[i] = p[i];
            lim_law_apply(l, i);
        }
    if (changed & (2u | 64u)) lim_thresholds(l);
    if (changed & (4u | 16u)) lim_releases(l);
    if (changed & (1u | 32u)) lim_filters(l);
}

static void lim_set_tempo(void *st, float spb) { (void)st; (void)spb; }

/* Soft clipper: |x| <= 0.75 unchanged, parabolic knee up to 1.85, ceiling 1.3. */
static float lim_clip(float x)
{
    const float a = 1.3f, c = 0.75f, t = 2.0f * a - c, q = 0.25f / (a - c);
    float m = fabsf(x), y;
    if (m <= c) return x;
    y = m < t ? a - (t - m) * (t - m) * q : a;
    return x < 0.0f ? -y : y;
}

static void lim_process(void *st, float *lr, int frames)
{
    lim_t *l = (lim_t *)st;
    int i, ch, k;
    /* the three bands from the untouched input */
    for (k = 0; k < 2; k++)
        for (ch = 0; ch < 2; ch++) {
            float x1 = l->bx1[k][ch], x2 = l->bx2[k][ch], y1 = l->by1[k][ch], y2 = l->by2[k][ch];
            for (i = 0; i < frames; i++) {
                float x = lr[2 * i + ch];
                float y = l->n[k][0] * x + l->n[k][1] * x1 + l->n[k][2] * x2 - l->d[k][0] * y1 - l->d[k][1] * y2;
                if (k == 0) y = sp_flush(y);      /* band 1 flushes denormals, band 2 not */
                x2 = x1; x1 = x; y2 = y1; y1 = y;
                l->b[k][2 * i + ch] = y;
            }
            l->bx1[k][ch] = x1; l->bx2[k][ch] = x2; l->by1[k][ch] = y1; l->by2[k][ch] = y2;
        }
    for (ch = 0; ch < 2; ch++) {
        float x1 = l->hx[ch], y1 = l->hy[ch];
        for (i = 0; i < frames; i++) {
            float x = lr[2 * i + ch];
            float y = sp_flush(l->h0 * x + l->h1 * x1 - l->e1 * y1);
            x1 = x; y1 = y;
            l->b[2][2 * i + ch] = y;
        }
        l->hx[ch] = x1; l->hy[ch] = y1;
    }
    /* gain per band, detection on the weighted output (left or right) */
    for (k = 0; k < 3; k++)
        for (i = 0; i < frames; i++) {
            float g = 1.0f / (l->env[k] + 1.0f);
            float a = g * l->b[k][2 * i], r = g * l->b[k][2 * i + 1];
            int over = fabsf(a) > l->thr[k] || fabsf(r) > l->thr[k];
            if (k == 0) { l->out[2 * i] = a; l->out[2 * i + 1] = r; }
            else { l->out[2 * i] += a; l->out[2 * i + 1] += r; }
            if (k == 0) {
                if (over) l->env[0] *= l->atk[0];
                else if (l->env[0] > 0.1f) l->env[0] *= l->rc[0];
            } else {
                if (over) l->env[k] += l->atk[k];
                else l->env[k] *= l->rc[k];
            }
        }
    for (i = 0; i < 2 * frames; i++) lr[i] = lim_clip(l->out[i]);
    for (k = 0; k < 3; k++)
        if (l->env[k] < 1e-21f) l->env[k] = 0.0f;
}

const sp_fx_vt sp_fx_limiter = {
    0x4e9, "Multiband Limiter", LIM_NP, k_def, k_slew, k_name, k_unit,
    lim_create, lim_destroy, lim_setup, lim_reset, lim_set_params,
    lim_set_tempo, lim_process, lim_law,
};
