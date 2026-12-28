/* sp_fx_pedal_flanger.c - 0x500 Pedal Flanger.
 * Short modulated delay with a coloured feedback path and a soft clipper.
 *
 * The three fifth order filters F0, F1, F2 have the same poles, so they are
 * run as parallel first order sections (partial fractions) on two shared sets
 * of states, one fed by y (used by F1 and F2) and one by e (F0). Both
 * channels are packed as four lanes { y left, y right, e left, e right },
 * which suits 4-wide SIMD. The parallel form is safe in single precision
 * where a fifth order direct form would not be. */
/* Clean-room: written from a behaviour sheet and test measurements only, by an
 * author who had access neither to the original program nor to any earlier
 * version of this effect. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "sp_fx.h"

#define LINE_N 1024             /* 5.71 ms at 96 kHz = 548 samples */
#define LINE_MASK (LINE_N - 1)
#define NP 5
#define TWO_PI 6.283185307179586

typedef struct { float b0, b1, a1; } sec1;

typedef struct {
    float fs, spb, div;
    float p_rate, range, color;
    int manual;
    uint32_t phase, inc;
    float d_mid, d_amp;         /* delay in samples = d_mid + d_amp u */
    sec1 hp, shelf, fb;         /* input high-pass, input shelf, P(s) */
    float pole[NP], w1[NP], wout[NP][4];
    float g1, g0, g2;           /* direct gains of F1, F0, F2 */
    /* audio state */
    float xh[2], yh[2], sh[2], r[2], fx[2];
    float ux[4];                /* previous { yL, yR, eL, eR } */
    float v[NP][4];
    int pos;
    float line[LINE_N][2];
} flanger;

static float knob(float p)
{
    if (p >= 0.99609375f) return 1.0f;
    return p > 0.0f ? p : 0.0f;
}

static double rate_hz(double v)
{
    return (v > 0.0 ? 6.24675512 * pow(v, 2.23460197) : 0.0) + 0.0425531901;
}

static void update_rate(flanger *s)
{
    double v = s->p_rate;
    if (s->div > 0.0f && s->spb > 0.0f) {
        v = ((double)s->fs / ((double)s->spb * s->div) - 0.0425531901) * 0.160083115;
        v = v > 0.0 ? pow(v, 0.447506994) : 0.0;
        if (v > 1.0) v = 1.0;
    }
    s->inc = (uint32_t)(rate_hz(v) / s->fs * 4294967296.0 + 0.5);
}

static double delay_s(double m) { return 4.88995633e-4 * m + 4.98251582e-4; }

static void update_range(flanger *s)
{
    const double lo = delay_s(0.1) * s->fs, hi = delay_s(0.1 + 10.56 * s->range) * s->fs;
    s->d_mid = (float)(0.5 * (hi + lo));
    s->d_amp = (float)(0.5 * (hi - lo));
}

/* bilinear (n0 + n1 s) / (1 + d1 s) */
static sec1 bilin(double n0, double n1, double d1, double k)
{
    const double g = 1.0 / (1.0 + d1 * k);
    sec1 r;
    r.b0 = (float)((n0 + n1 * k) * g);
    r.b1 = (float)((n0 - n1 * k) * g);
    r.a1 = (float)((1.0 - d1 * k) * g);
    return r;
}

/* Partial fractions: F(s) = g + sum res[i] / (s + wp[i]). */
static void residues(double g, double f1, double f2, double f3, double *res)
{
    static const double fp[NP] = { 44.1091423, 263.794098, 372.699249, 715.687439, 1201.58984 };
    const double fz[NP] = { 0.0, 7204.84131, f1, f2, f3 };
    int i, j;
    for (i = 0; i < NP; i++) {
        double r = g * TWO_PI;
        for (j = 0; j < NP; j++) {
            r *= fz[j] - fp[i];
            if (j != i) r /= fp[j] - fp[i];
        }
        res[i] = r;
    }
}

static void *fl_create(void)
{
    flanger *s = calloc(1, sizeof *s);
    if (s) s->fs = 44100.0f;
    return s;
}
static void fl_destroy(void *st) { free(st); }

static void fl_reset(void *st)
{
    flanger *s = st;
    memset(s->xh, 0, sizeof s->xh);
    memset(s->yh, 0, sizeof s->yh);
    memset(s->sh, 0, sizeof s->sh);
    memset(s->r, 0, sizeof s->r);
    memset(s->fx, 0, sizeof s->fx);
    memset(s->ux, 0, sizeof s->ux);
    memset(s->v, 0, sizeof s->v);
    memset(s->line, 0, sizeof s->line);
    s->pos = 0;
    s->phase = 0;
}

static void fl_setup(void *st, float fs, uint32_t mode)
{
    static const double fp[NP] = { 44.1091423, 263.794098, 372.699249, 715.687439, 1201.58984 };
    flanger *s = st;
    const double k = 2.0 * fs, gin = pow(10.0, -6.0 / 20.0), gout = pow(10.0, 8.0 / 20.0);
    double r0[NP], r1[NP], r2[NP];
    int i;
    s->fs = fs;
    s->div = sp_fx_div_beats(mode);
    s->hp = bilin(0.0, 0.01 * gin, 0.01056, k);
    s->shelf = bilin(-1.31528044, -2.9054546e-4, 2.00818176e-5, k);
    s->fb = bilin(2.31528044, 3.10627278e-4, 2.00818176e-5, k);
    residues(0.0334258676, 1143.13086, 264.874725, 407.432281, r0);
    residues(0.0513236113, 686.235596, 118.669144, 338.627533, r1);
    residues(0.0369943865, 786.941895, 260.482727, 316.845490, r2);
    for (i = 0; i < NP; i++) {
        const double w = TWO_PI * fp[i], g = 1.0 / (k + w);
        s->pole[i] = (float)((k - w) * g);
        s->w1[i] = (float)(r1[i] * g);
        s->wout[i][0] = s->wout[i][1] = (float)(gout * r2[i] * g);
        s->wout[i][2] = s->wout[i][3] = (float)(gout * r0[i] * g);
    }
    s->g0 = (float)(gout * 0.0334258676);
    s->g1 = 0.0513236113f;
    s->g2 = (float)(gout * 0.0369943865);
    update_rate(s);
    update_range(s);
}

static void fl_set_params(void *st, const float *p, uint32_t changed)
{
    flanger *s = st;
    if (changed & 1u) { s->p_rate = knob(p[0]); update_rate(s); }
    if (changed & 2u) { s->range = knob(p[1]); update_range(s); }
    if (changed & 4u) s->manual = p[2] >= 0.5f;
    if (changed & 8u) s->color = knob(p[3]);
}

static void fl_set_tempo(void *st, float spb)
{
    flanger *s = st;
    if (spb == s->spb) return;
    s->spb = spb;
    update_rate(s);
}

/* Soft clipper, three straight segments. */
static inline float clip(float x)
{
    if (x > 0.525f) return 0.77595f + 0.48f * (x - 0.525f);
    if (x < -0.4f) return -0.5912f + 0.573f * (x + 0.4f);
    return 1.478f * x;
}

static inline float snap(float x) { return fabsf(x) < 1e-20f ? 0.0f : x; }

static void fl_process(void *st, float *lr, int frames)
{
    flanger *s = st;
    const uint32_t inc = s->manual ? 0u : s->inc;
    uint32_t ph = s->phase;
    int pos = s->pos, n, ch, i, j;
    for (n = 0; n < frames; n++, lr += 2) {
        float now[4], u[4], f1[2], out[4];
        for (ch = 0; ch < 2; ch++) {
            /* input filters */
            const float x = lr[ch];
            const float h = s->hp.b0 * x + s->hp.b1 * s->xh[ch] - s->hp.a1 * s->yh[ch];
            const float q = s->shelf.b0 * h + s->shelf.b1 * s->yh[ch] - s->shelf.a1 * s->sh[ch];
            const float lim = q < -4.9f ? -4.9f : q > 8.15f ? 8.15f : q;
            const float e = lim + s->r[ch];
            float tri = 1.0f, d, fr, a, b;
            int di;
            s->xh[ch] = x; s->yh[ch] = h; s->sh[ch] = q;
            s->line[pos][ch] = clip(0.676589966f * e);
            /* modulated read; the triangle is -1 at phase 0 */
            if (!s->manual) {
                const uint32_t t = ph + (ch ? 0x80000000u : 0u);
                tri = 1.0f - fabsf((float)(int32_t)(t ^ 0x80000000u)) * (4.0f / 4294967296.0f);
            }
            d = s->d_mid + s->d_amp * tri;
            di = (int)d;
            fr = d - (float)di;
            a = s->line[(pos - di) & LINE_MASK][ch];
            b = s->line[(pos - di - 1) & LINE_MASK][ch];
            now[ch] = a + fr * (b - a);
            now[2 + ch] = e;
        }
        ph += inc;
        pos = (pos + 1) & LINE_MASK;
        /* shared-pole filter bank */
        f1[0] = s->g1 * now[0];
        f1[1] = s->g1 * now[1];
        out[0] = s->g2 * now[0]; out[1] = s->g2 * now[1];
        out[2] = s->g0 * now[2]; out[3] = s->g0 * now[3];
        for (j = 0; j < 4; j++) { u[j] = now[j] + s->ux[j]; s->ux[j] = now[j]; }
        for (i = 0; i < NP; i++) {
            float *v = s->v[i];
            const float *w = s->wout[i];
            const float a = s->pole[i];
            for (j = 0; j < 4; j++) v[j] = a * v[j] + u[j];
            for (j = 0; j < 4; j++) out[j] += w[j] * v[j];
            f1[0] += s->w1[i] * v[0];
            f1[1] += s->w1[i] * v[1];
        }
        for (ch = 0; ch < 2; ch++) {
            const float c = s->color * f1[ch];
            s->r[ch] = s->fb.b0 * c + s->fb.b1 * s->fx[ch] - s->fb.a1 * s->r[ch];
            s->fx[ch] = c;
            lr[ch] = out[ch] + out[2 + ch];
        }
    }
    s->phase = ph;
    s->pos = pos;
    for (ch = 0; ch < 2; ch++) {
        s->yh[ch] = snap(s->yh[ch]); s->sh[ch] = snap(s->sh[ch]);
        s->r[ch] = snap(s->r[ch]); s->fx[ch] = snap(s->fx[ch]);
    }
    for (i = 0; i < NP; i++)
        for (j = 0; j < 4; j++) s->v[i][j] = snap(s->v[i][j]);
}

static float fl_law(int idx, float p)
{
    switch (idx) {
    case 0: return (float)rate_hz(knob(p));
    case 1: return (float)(1000.0 * delay_s(0.1 + 10.56 * knob(p)));
    case 2: return p >= 0.5f ? 1.0f : 0.0f;
    default: return knob(p);
    }
}

static const float fl_def[5] = { 14.0f, 58.0f, 0.0f, 81.0f, 0.0f };
static const float fl_slew[5] = { -1.0f, -1.0f, -1.0f, -1.0f, -1.0f };
static const char *const fl_names[5] = { "Rate", "Range", "Manual", "Color", "LED" };
static const char *const fl_units[5] = { "Hz", "ms", "", "", "" };

extern const sp_fx_vt sp_fx_pedal_flanger;
const sp_fx_vt sp_fx_pedal_flanger = {
    0x500, "Electric Flanger", 5, fl_def, fl_slew, fl_names, fl_units,
    fl_create, fl_destroy, fl_setup, fl_reset, fl_set_params, fl_set_tempo, fl_process, fl_law
};
