/* sp_fx_screamer.c - 0x501 Screamer.
 * High-pass, diode clipper inside a feedback stage (two states, trapezoidal
 * rule, implicit), then a second order tone stage.
 *
 * Solving the clipper. With v = x1 / VT each sample asks for the root of
 *     v + 2 h sinh(v) = q                                     (1)
 * where h depends on Drive and fs only. For q > 0, dropping exp(-v) leaves
 * v + h exp(v) = q, whose solution is v = lambda(q + ln h) - ln h, lambda
 * being the inverse of l -> l + exp(l). That function has no parameter: it is
 * tabulated once in create(), so moving Drive never rebuilds a table. One
 * Newton step on (1), needing no exponential because h exp(v) is already
 * known, restores the neglected term. The cost per sample is constant. */
/* Clean-room: written from a behaviour sheet and test measurements only, by an
 * author who had access neither to the original program nor to any earlier
 * version of this effect. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "sp_fx.h"

#define VT 0.0455
#define DIODE_IS 5.1e-9
#define DIODE_G 1.96078428e10
#define W_X0 4526.93506
#define W_X1 4171881.5
#define W_HP 99.965477

/* lambda(z) is sampled at w = z + 8 on a floating point grid: 64 steps per
 * octave, 25 octaves (the table reaches the 1 V limit of the diode law). */
#define LAM_BITS 6
#define LAM_OCT 25
#define LAM_N (LAM_OCT << LAM_BITS)
#define LAM_SHIFT (23 - LAM_BITS)
#define LAM_OFS 8.0f

typedef struct {
    float in1, u1;          /* high-pass */
    float x0, w1;           /* state x0, previous u - x0 */
    float v, jd;            /* x1 / VT, previous diode term (in v units) */
    float t1, t2;           /* tone, transposed direct form II */
} chan;

typedef struct {
    float fs, p[3];
    float hp_b, hp_a;       /* high-pass */
    float lp_b, lp_a;       /* x0 */
    float cv, cw;           /* x1 recursion */
    double den;             /* 2 fs + 1 / tau */
    float two_h, h2, ln_h, inv_lin, cub, q_flat, j_flat;
    float b0, b1, b2, a1, a2;
    chan c[2];
    float lam[LAM_N + 1][2];
} screamer;

static void build_lambda(screamer *s)
{
    int i, k;
    for (i = 0; i <= LAM_N; i++) {
        double w = ldexp(1.0 + (i & ((1 << LAM_BITS) - 1)) / (double)(1 << LAM_BITS), i >> LAM_BITS);
        double z = w - LAM_OFS, l = z < 1.0 ? z : log(z);
        for (k = 0; k < 60; k++) {
            double e = exp(l), d = (l + e - z) / (1.0 + e);
            l -= d;
            if (fabs(d) < 1e-14) break;
        }
        s->lam[i][0] = (float)l;
        if (i) s->lam[i - 1][1] = (float)(l - s->lam[i - 1][0]);
    }
    s->lam[LAM_N][1] = 0.0f;
}

static void *sc_create(void)
{
    screamer *s = calloc(1, sizeof *s);
    if (s) { s->fs = 44100.0f; build_lambda(s); }
    return s;
}
static void sc_destroy(void *st) { free(st); }

static void sc_reset(void *st)
{
    screamer *s = st;
    memset(s->c, 0, sizeof s->c);
}

static void update_drive(screamer *s)
{
    const double k = 2.0 * s->fs;
    const double b = 1.0 / (s->p[0] * 500000.0 * 51e-12 + 2.601e-6);
    const double den = k + b, two_h = DIODE_G * DIODE_IS / (VT * den);
    const double vmax = 1.0 / VT;
    const float ratio = (float)(s->den / den);
    /* the stored diode term is scaled by 1 / den: keep the physical value */
    s->c[0].jd *= ratio;
    s->c[1].jd *= ratio;
    s->den = den;
    s->cv = (float)((k - b) / den);
    s->cw = (float)(W_X1 / (VT * den));
    s->two_h = (float)two_h;
    s->h2 = (float)(0.25 * two_h * two_h);
    s->ln_h = (float)log(0.5 * two_h);
    s->inv_lin = (float)(1.0 / (1.0 + two_h));
    s->cub = (float)(two_h / (6.0 * (1.0 + two_h)));
    s->j_flat = (float)(two_h * sinh(vmax));
    s->q_flat = (float)(vmax + two_h * sinh(vmax));
}

static void update_tone(screamer *s)
{
    const double k = 2.0 * s->fs, t = 1.0 - s->p[2], lv = s->p[1];
    const double n0 = 10000.0 * lv, n1 = lv * (2.684 + 41.8 * t - 44.0 * t * t) * k;
    const double d1 = (2.7324 + 50.6 * t - 48.4 * t * t) * k;
    const double d2 = (0.00010648 + 0.00968 * t * (1.0 - t)) * k * k;
    const double g = 1.0 / (11000.0 + d1 + d2);
    s->b0 = (float)((n0 + n1) * g);
    s->b1 = (float)(2.0 * n0 * g);
    s->b2 = (float)((n0 - n1) * g);
    s->a1 = (float)(2.0 * (11000.0 - d2) * g);
    s->a2 = (float)((11000.0 - d1 + d2) * g);
}

static void sc_setup(void *st, float fs, uint32_t mode)
{
    screamer *s = st;
    const double k = 2.0 * fs;
    (void)mode;
    s->fs = fs;
    s->hp_b = (float)(k / (k + W_HP));
    s->hp_a = (float)((k - W_HP) / (k + W_HP));
    s->lp_b = (float)(W_X0 / (k + W_X0));
    s->lp_a = (float)((k - W_X0) / (k + W_X0));
    update_drive(s);
    update_tone(s);
}

static void sc_set_params(void *st, const float *p, uint32_t changed)
{
    screamer *s = st;
    int i;
    for (i = 0; i < 3; i++)
        if (changed & (1u << i)) s->p[i] = p[i] < 0.0f ? 0.0f : p[i] > 1.0f ? 1.0f : p[i];
    if (changed & 1u) update_drive(s);
    if (changed & 6u) update_tone(s);
}

/* Root v of v + 2 h sinh(v) = q. */
static inline float solve(const screamer *s, float q)
{
    const float aq = fabsf(q);
    float v;
    if (aq < 0.25f) {               /* odd series: exact zero at rest */
        v = q * s->inv_lin;
        return v - s->cub * v * v * v;
    }
    if (aq >= s->q_flat) {          /* beyond 1 V the diode current is constant */
        v = aq - s->j_flat;
    } else {
        const float z = aq + s->ln_h;
        union { float f; uint32_t u; } w;
        int i;
        float l, o;
        w.f = z + LAM_OFS;
        i = (int)(w.u >> LAM_SHIFT) - (127 << LAM_BITS);
        if (i < 0) i = 0;
        if (i > LAM_N - 1) i = LAM_N - 1;
        l = s->lam[i][0] + s->lam[i][1]
            * ((float)(int)(w.u & ((1u << LAM_SHIFT) - 1u)) * (1.0f / (float)(1 << LAM_SHIFT)));
        o = z - l;                  /* h exp(v) */
        v = l - s->ln_h + s->h2 / (o * (1.0f + o) + s->h2);
    }
    return q < 0.0f ? -v : v;
}

static inline float snap(float x) { return fabsf(x) < 1e-20f ? 0.0f : x; }

static void sc_process(void *st, float *lr, int frames)
{
    screamer *s = st;
    int ch, i;
    for (ch = 0; ch < 2; ch++) {
        chan c = s->c[ch];
        float *io = lr + ch;
        for (i = 0; i < frames; i++, io += 2) {
            const float in = *io;
            const float u = s->hp_b * (in - c.in1) + s->hp_a * c.u1;
            const float x0 = s->lp_a * c.x0 + s->lp_b * (u + c.u1);
            const float w = u - x0;
            const float q = s->cv * c.v - c.jd + s->cw * (w + c.w1);
            const float v = solve(s, q);
            const float y = u + (float)VT * v;
            const float o = s->b0 * y + c.t1;
            c.t1 = s->b1 * y - s->a1 * o + c.t2;
            c.t2 = s->b2 * y - s->a2 * o;
            c.in1 = in; c.u1 = u; c.x0 = x0; c.w1 = w;
            c.v = v; c.jd = q - v;
            *io = o;
        }
        c.u1 = snap(c.u1); c.x0 = snap(c.x0); c.w1 = snap(c.w1);
        c.v = snap(c.v); c.jd = snap(c.jd);
        c.t1 = snap(c.t1); c.t2 = snap(c.t2);
        s->c[ch] = c;
    }
}

static const float sc_def[3] = { 120.0f, 81.0f, 0.0f };
static const float sc_slew[3] = { -1.0f, -1.0f, -1.0f };
static const char *const sc_names[3] = { "Drive", "Level", "Tone" };

extern const sp_fx_vt sp_fx_screamer;
const sp_fx_vt sp_fx_screamer = {
    0x501, "Overscream", 3, sc_def, sc_slew, sc_names, NULL,
    sc_create, sc_destroy, sc_setup, sc_reset, sc_set_params, NULL, sc_process, NULL
};
