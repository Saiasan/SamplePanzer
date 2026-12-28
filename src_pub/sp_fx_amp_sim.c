/* sp_fx_amp_sim.c - effect 0x4f3 "Amp Sim": four simple amplifiers and four
 * cabinets. Mono: (L + R) / 2 -> amp -> cab -> both sides.
 *
 * All IIR sections run in double precision (transposed direct form II): the
 * tone stacks have poles very close to z = 1. One section is run over the
 * whole block at a time. Coefficients are recomputed only for the knobs that
 * moved, and only for the selected amplifier. */
/* Clean-room: written from a behaviour sheet and test measurements only, by an
 * author who had access neither to the original program nor to any earlier
 * version of this effect. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "fmt_region.h"
#include "sp_fx.h"

#define PI 3.14159265358979323846

enum { P_AMP, P_GAIN, P_BASS, P_MID, P_TREBLE, P_PRESENCE, P_VOLUME, P_CAB, NP };
enum { AMP_BYPASS, AMP_CLEAN, AMP_CRUNCH, AMP_LEAD, AMP_BASS };

#define C1_N 67
#define C2_N 81
#define C3_N 81
#define C4_N 11

typedef struct { double b0, b1, b2, a1, a2, s1, s2; } biquad;
typedef struct { double b0, b1, b2, b3, a1, a2, a3, s1, s2, s3; } cubic;
typedef struct { double c, s; } angle;          /* cos and sin of 2 pi f / fs */

typedef struct {
    int ok;                        /* user curves available */
    double fs;
    float p[NP];                   /* continuous knobs, clamped to 0..1 */
    int amp, cab;
    /* amplifier: up to four second-order sections and one tone stack */
    biquad f[4];
    cubic tone;
    double g_in, g_out;            /* knob gains around the curve */
    /* cabinets: coefficients of the four, memories of the current one */
    biquad cabs[4][4];
    biquad cur[4];
    /* fixed-frequency terms of the knob-driven RBJ filters */
    angle a_pres, a_lead, a_bass, a_mid, a_treb;
    float c1[C1_N], c2[C2_N], c3[C3_N], c4[C4_N];
} amp_sim;

/* ------------------------------------------------------------- helpers */

static double db(double x) { return exp(x * (2.302585092994045684 / 20.0)); }

static angle mkangle(double f, double fs)
{
    angle a;
    a.c = cos(2.0 * PI * f / fs);
    a.s = sin(2.0 * PI * f / fs);
    return a;
}

/* The setters below change coefficients only: the memories are kept. */
static void bq_set(biquad *q, double b0, double b1, double b2,
                   double a0, double a1, double a2)
{
    double i = 1.0 / a0;
    q->b0 = b0 * i; q->b1 = b1 * i; q->b2 = b2 * i;
    q->a1 = a1 * i; q->a2 = a2 * i;
}

/* (n0 + n1 s + n2 s^2) / (d0 + d1 s + d2 s^2), bilinear, k = 2 fs */
static void bq_analog(biquad *q, double k, double n0, double n1, double n2,
                      double d0, double d1, double d2)
{
    double k2 = k * k;
    n1 *= k; n2 *= k2; d1 *= k; d2 *= k2;
    bq_set(q, n0 + n1 + n2, 2.0 * (n0 - n2), n0 - n1 + n2,
              d0 + d1 + d2, 2.0 * (d0 - d2), d0 - d1 + d2);
}

/* g (s + z) / (s + p), bilinear */
static void bq_first(biquad *q, double k, double g, double z, double p)
{
    bq_set(q, g * (k + z), g * (z - k), 0.0, k + p, p - k, 0.0);
}

/* same third-order fraction, n[i] and d[i] being the factors of s^i */
static void cubic_analog(cubic *q, double k, const double *n, const double *d)
{
    double n0 = n[0], n1 = n[1] * k, n2 = n[2] * k * k, n3 = n[3] * k * k * k;
    double d0 = d[0], d1 = d[1] * k, d2 = d[2] * k * k, d3 = d[3] * k * k * k;
    double i = 1.0 / (d0 + d1 + d2 + d3);
    q->b0 = (n0 + n1 + n2 + n3) * i;
    q->b1 = (3.0 * n0 + n1 - n2 - 3.0 * n3) * i;
    q->b2 = (3.0 * n0 - n1 - n2 + 3.0 * n3) * i;
    q->b3 = (n0 - n1 + n2 - n3) * i;
    q->a1 = (3.0 * d0 + d1 - d2 - 3.0 * d3) * i;
    q->a2 = (3.0 * d0 - d1 - d2 + 3.0 * d3) * i;
    q->a3 = (d0 - d1 + d2 - d3) * i;
}

/* RBJ audio EQ cookbook */
static void rbj_hp(biquad *q, angle w, double Q)
{
    double al = w.s / (2.0 * Q);
    bq_set(q, 0.5 * (1.0 + w.c), -(1.0 + w.c), 0.5 * (1.0 + w.c),
              1.0 + al, -2.0 * w.c, 1.0 - al);
}

static void rbj_lp(biquad *q, angle w, double Q)
{
    double al = w.s / (2.0 * Q);
    bq_set(q, 0.5 * (1.0 - w.c), 1.0 - w.c, 0.5 * (1.0 - w.c),
              1.0 + al, -2.0 * w.c, 1.0 - al);
}

static void rbj_peak(biquad *q, angle w, double Q, double gdb)
{
    double A = db(0.5 * gdb), al = w.s / (2.0 * Q);
    bq_set(q, 1.0 + al * A, -2.0 * w.c, 1.0 - al * A,
              1.0 + al / A, -2.0 * w.c, 1.0 - al / A);
}

/* dir = +1: low shelf, -1: high shelf */
static void rbj_shelf(biquad *q, angle w, double S, double gdb, double dir)
{
    double A = db(0.5 * gdb), c = dir * w.c;
    double al = 0.5 * w.s * sqrt((A + 1.0 / A) * (1.0 / S - 1.0) + 2.0);
    double r = 2.0 * sqrt(A) * al, m = A - 1.0, n = A + 1.0;
    bq_set(q, A * (n - m * c + r), dir * 2.0 * A * (m - n * c), A * (n - m * c - r),
              n + m * c + r, dir * -2.0 * (m + n * c), n + m * c - r);
}

static void bq_clear(biquad *q) { q->s1 = q->s2 = 0.0; }

/* tiny memories to zero, so that tails never reach denormals */
static inline double tiny(double x) { return fabs(x) < 1e-25 ? 0.0 : x; }

static void bq_run(biquad *q, double *x, int n)
{
    const double b0 = q->b0, b1 = q->b1, b2 = q->b2, a1 = q->a1, a2 = q->a2;
    double s1 = q->s1, s2 = q->s2;
    int i;
    for (i = 0; i < n; i++) {
        double u = x[i], y = b0 * u + s1;
        s1 = b1 * u - a1 * y + s2;
        s2 = b2 * u - a2 * y;
        x[i] = y;
    }
    q->s1 = tiny(s1); q->s2 = tiny(s2);
}

static void cubic_run(cubic *q, double *x, int n)
{
    const double b0 = q->b0, b1 = q->b1, b2 = q->b2, b3 = q->b3;
    const double a1 = q->a1, a2 = q->a2, a3 = q->a3;
    double s1 = q->s1, s2 = q->s2, s3 = q->s3;
    int i;
    for (i = 0; i < n; i++) {
        double u = x[i], y = b0 * u + s1;
        s1 = b1 * u - a1 * y + s2;
        s2 = b2 * u - a2 * y + s3;
        s3 = b3 * u - a3 * y;
        x[i] = y;
    }
    q->s1 = tiny(s1); q->s2 = tiny(s2); q->s3 = tiny(s3);
}

static void gain_run(double *x, int n, double g)
{
    int i;
    for (i = 0; i < n; i++) x[i] *= g;
}

/* post * curve(pre * x), n points over -1..1, edge values outside */
static void curve_run(const float *c, int cn, double *x, int n, double pre, double post)
{
    const float half = 0.5f * (float)(cn - 1), top = (float)(cn - 1);
    const float g = (float)pre * half;
    const int last = cn - 2;
    int i;
    for (i = 0; i < n; i++) {
        float t = (float)x[i] * g + half;
        int k;
        t = t < 0.0f ? 0.0f : t;
        t = t > top ? top : t;
        k = (int)t;
        k = k > last ? last : k;
        x[i] = post * (double)(c[k] + (t - (float)k) * (c[k + 1] - c[k]));
    }
}

/* post * clip(pre * x) */
static void clip_run(double *x, int n, double pre, double post)
{
    int i;
    for (i = 0; i < n; i++) {
        double y = x[i] * pre;
        y = y > 1.0 ? 1.0 : y;
        y = y < -1.0 ? -1.0 : y;
        x[i] = y * post;
    }
}

/* -------------------------------------------------------- coefficients */

#define BIT(i) (1u << (i))
#define TONE (BIT(P_BASS) | BIT(P_MID) | BIT(P_TREBLE))

static void clean_coefs(amp_sim *st, uint32_t ch, int all)
{
    const double k = 2.0 * st->fs, G = st->p[P_GAIN], B = st->p[P_BASS];
    const double M = st->p[P_MID], T = st->p[P_TREBLE], P = st->p[P_PRESENCE];
    if (all) {
        const double w = 26.0 * PI;
        bq_first(&st->f[0], k, db(10.0), db(-5.0) * w, db(5.0) * w);
        bq_first(&st->f[1], k, 1.0, 0.0, 170.0 * PI);
    }
    if (ch & BIT(P_GAIN)) st->g_in = db(15.0 * (2.0 * G - 1.0));
    if (ch & TONE) {
        double L = B * B < 0.99 ? B * B : 0.99, m = M * M, n[4], d[4];
        n[0] = 0.0;
        n[1] = 6.25e-5 * T + 0.0014725 * m + 0.0250625 * L;
        n[2] = 2.48125e-6 * L + 1.28625e-7 * m + 9.1875e-7 * T + 1.17793752e-5 * L * m;
        n[3] = 7.34375e-9 * L * T + 1.028125e-9 * L * m;
        d[0] = 1.0;
        d[1] = 0.0014725 * m + 0.0250625 * L + 0.0147625;
        d[2] = 1.19981247e-4 * L + 1.28625e-7 * m + 1.17793752e-5 * L * m + 9.1875e-7;
        d[3] = 7.34375e-9 * L + 1.028125e-9 * L * m;
        cubic_analog(&st->tone, k, n, d);
    }
    if (ch & BIT(P_PRESENCE)) rbj_peak(&st->f[2], st->a_pres, 0.6, 9.0 * P * P);
    if (ch & BIT(P_VOLUME)) st->g_out = 2.0 * st->p[P_VOLUME] * db(8.0);
}

static void crunch_coefs(amp_sim *st, uint32_t ch, int all)
{
    const double k = 2.0 * st->fs, B = st->p[P_BASS], T = st->p[P_TREBLE];
    if (all) {
        const double w = 11.0 * PI;
        bq_first(&st->f[0], k, db(3.2), db(-1.6) * w, db(1.6) * w);
        rbj_shelf(&st->f[1], mkangle(1000.0, st->fs), 0.7, -12.0, -1.0);
    }
    if (ch & BIT(P_GAIN)) st->g_in = st->p[P_GAIN];
    if (ch & (BIT(P_BASS) | BIT(P_TREBLE))) {
        double L = 0.08 * B * B + 0.01, L2 = L * L, t = T * T, n[4], d[4];
        n[0] = 0.0;
        n[1] = 430.234375 + 55.234375 * t + 21324.21875 * L - 54.6875 * L * t - 21539.0625 * L2;
        n[2] = 0.02646875 + 0.24303125 * t + 6.1703125 * L - 0.240625 * L * t - 6.18234375 * L2;
        n[3] = 2.9115625e-4 * (L - L2) + 2.67334375e-3 * L * t - 2.646875e-3 * L2 * t;
        d[0] = 986328.125 - 976562.5 * L;
        d[1] = 4825.3125 + 16972.65625 * L - 21539.0625 * L2;
        d[2] = 0.2695 + 53.66796875 * L - 53.44796875 * L2;
        d[3] = 0.0029645 * L - 0.00293803125 * L2;
        cubic_analog(&st->tone, k, n, d);
    }
    if (ch & BIT(P_VOLUME)) st->g_out = st->p[P_VOLUME] * db(30.0);
}

static void lead_coefs(amp_sim *st, uint32_t ch, int all)
{
    const double k = 2.0 * st->fs, G = st->p[P_GAIN], B = st->p[P_BASS];
    const double M = st->p[P_MID], T = st->p[P_TREBLE], P = st->p[P_PRESENCE];
    if (all)
        bq_analog(&st->f[1], k, 0.0, 60.0 * PI, 1.0, 202129.516, 1055.5752, 1.0);
    if (ch & BIT(P_GAIN)) {
        const double q = 1470000.0;
        double a = 1e6 * (0.3 + 0.15 * G * G), b = 1e6 - a;
        bq_analog(&st->f[0], k,
                  q, q * (1e-9 * b + 2.20899994e-4),
                  4.7e-19 * b * (470000.0 * b + 470000.0 * a + 2.209e11),
                  q, 2.209e-4 * a + 6.909e-4 * b + 1e-9 * a * b, 2.209e-13 * a * b);
        st->g_in = 16.5 * G * G + 0.05;
    }
    if (ch & TONE) {
        double n[4], d[4], M2 = M * M;
        n[0] = 0.0;
        n[1] = 88.188 + 1.88 * T + 3527.52 * B + 88.0 * M;
        n[2] = 0.001306976 + 0.00272976 * T + 0.05227904 * B + 0.0495374 * M
             + 1.940136 * B * M - 0.0485034 * M2;
        n[3] = 7.50684e-7 * T + 6.437684e-7 * M + 3.002736e-5 * B * T
             + 2.5750736e-5 * B * M - 7.50684e-7 * M * T - 6.437684e-7 * M2;
        d[0] = 160000.0;
        d[1] = 322.388 + 3527.52 * B + 88.0 * M;
        d[2] = 0.067924736 + 2.60779904 * B - 0.0143506 * M + 1.940136 * B * M
             - 0.0485034 * M2;
        d[3] = 7.50684e-7 + 3.002736e-5 * B - 1.069156e-7 * M
             + 2.5750736e-5 * B * M - 6.437684e-7 * M2;
        cubic_analog(&st->tone, k, n, d);
    }
    if (ch & BIT(P_PRESENCE)) rbj_peak(&st->f[2], st->a_lead, 0.3, 10.0 * P * P);
    if (ch & BIT(P_VOLUME)) st->g_out = st->p[P_VOLUME];
}

static double knob_db(double v, double boost, double cut)
{
    return (v >= 0.5 ? boost : cut) * (2.0 * v - 1.0);
}

static void bass_coefs(amp_sim *st, uint32_t ch, int all)
{
    if (all) rbj_hp(&st->f[3], mkangle(30.0, st->fs), 3.0);
    if (ch & BIT(P_BASS))
        rbj_shelf(&st->f[0], st->a_bass, 1.0, knob_db(st->p[P_BASS], 12.0, 10.0), 1.0);
    if (ch & BIT(P_MID))
        rbj_peak(&st->f[1], st->a_mid, 1.0, knob_db(st->p[P_MID], 14.0, 18.0));
    if (ch & BIT(P_TREBLE))
        rbj_shelf(&st->f[2], st->a_treb, 0.7, knob_db(st->p[P_TREBLE], 14.0, 18.0), -1.0);
    if (ch & BIT(P_GAIN)) st->g_in = (double)st->p[P_GAIN] * st->p[P_GAIN] * db(17.0);
    if (ch & BIT(P_VOLUME)) st->g_out = (double)st->p[P_VOLUME] * st->p[P_VOLUME];
}

static void amp_coefs(amp_sim *st, uint32_t ch, int all)
{
    if (all) ch = ~0u;
    switch (st->amp) {
    case AMP_CLEAN:  clean_coefs(st, ch, all);  break;
    case AMP_CRUNCH: crunch_coefs(st, ch, all); break;
    case AMP_LEAD:   lead_coefs(st, ch, all);   break;
    case AMP_BASS:   bass_coefs(st, ch, all);   break;
    default: break;
    }
}

static void amp_clear(amp_sim *st)
{
    int i;
    for (i = 0; i < 4; i++) bq_clear(&st->f[i]);
    st->tone.s1 = st->tone.s2 = st->tone.s3 = 0.0;
}

static void cab_all_coefs(amp_sim *st)
{
    /* gain dB; high-pass Hz, Q; bell Hz, Q, dB; bell (Q > 0) or high shelf
     * (Q = 0, S 0.7) Hz, Q, dB; low-pass Hz, Q */
    static const double t[4][11] = {
        { -2.0, 134.0, 0.7,  1440.0, 1.1,  -10.4, 3000.0, 0.0,  -8.0, 4300.0, 1.0 },
        { -9.7,  99.0, 1.3,   390.0, 0.71,   6.3, 4060.0, 2.13, -2.7, 4040.0, 1.1 },
        { -1.8, 147.0, 1.1,  1500.0, 1.0,  -15.0, 8000.0, 1.8,  -7.0, 3270.0, 1.7 },
        { -2.5,  95.6, 1.6,  1700.0, 1.24, -13.7, 3000.0, 0.7,  -9.0, 3320.0, 1.6 }
    };
    int i;
    for (i = 0; i < 4; i++) {
        const double *c = t[i], g = db(c[0]);
        biquad *q = st->cabs[i];
        memset(q, 0, 4 * sizeof *q);
        rbj_hp(&q[0], mkangle(c[1], st->fs), c[2]);
        q[0].b0 *= g; q[0].b1 *= g; q[0].b2 *= g;
        rbj_peak(&q[1], mkangle(c[3], st->fs), c[4], c[5]);
        if (c[7] > 0.0) rbj_peak(&q[2], mkangle(c[6], st->fs), c[7], c[8]);
        else rbj_shelf(&q[2], mkangle(c[6], st->fs), 0.7, c[8], -1.0);
        rbj_lp(&q[3], mkangle(c[9], st->fs), c[10]);
    }
}

/* copies the coefficients with empty memories */
static void cab_select(amp_sim *st)
{
    if (st->cab > 0) memcpy(st->cur, st->cabs[st->cab - 1], sizeof st->cur);
}

/* ----------------------------------------------------------- interface */

static const float k_def[NP] = { 0, 64, 64, 64, 64, 127, 127, 0 };
static const float k_slew[NP] = { -1.0f, 0.0002f, 0.0002f, 0.0002f,
                                  0.0002f, 0.0002f, 0.0002f, -1.0f };
static const char *const k_name[NP] = { "Amp", "Gain", "Bass", "Mid", "Treble",
                                        "Presence", "Volume", "Cab" };
static const char *const k_unit[NP] = { "", "", "", "", "", "", "", "" };

static float knob(float p) { return p < 0.0f ? 0.0f : p > 1.0f ? 1.0f : p; }

static int choice(float p)
{
    int i = (int)(128.0f * knob(p) + 0.5f);
    return i > 4 ? 4 : i;
}

static void *amp_create(void)
{
    amp_sim *st = calloc(1, sizeof *st);
    int i;
    if (!st) return NULL;
    st->ok = fmt_st3_vpa_f32(0x8e5280L, 0xabadf359u, st->c1, C1_N) == 0
          && fmt_st3_vpa_f32(0x8e5440L, 0x976fb985u, st->c2, C2_N) == 0
          && fmt_st3_vpa_f32(0x8e56c0L, 0xf1ce983au, st->c3, C3_N) == 0
          && fmt_st3_vpa_f32(0x8e5930L, 0xa7de0becu, st->c4, C4_N) == 0;
    for (i = 0; i < NP; i++) st->p[i] = k_def[i] / 128.0f;
    return st;
}

static void amp_destroy(void *s) { free(s); }

static void amp_reset(void *s)
{
    amp_sim *st = s;
    int i;
    amp_clear(st);
    for (i = 0; i < 4; i++) bq_clear(&st->cur[i]);
}

static void amp_setup(void *s, float fs, uint32_t mode)
{
    amp_sim *st = s;
    (void)mode;
    st->fs = fs;
    st->a_pres = mkangle(10000.0, fs);
    st->a_lead = mkangle(2800.0, fs);
    st->a_bass = mkangle(160.0, fs);
    st->a_mid = mkangle(912.5, fs);
    st->a_treb = mkangle(1300.0, fs);
    cab_all_coefs(st);
    cab_select(st);
    amp_clear(st);
    amp_coefs(st, 0, 1);
}

static void amp_set_params(void *s, const float *p, uint32_t changed)
{
    amp_sim *st = s;
    int i, all = 0;
    for (i = P_GAIN; i <= P_VOLUME; i++) st->p[i] = knob(p[i]);
    if (changed & BIT(P_AMP)) {
        int a = choice(p[P_AMP]);
        if (a != st->amp) { st->amp = a; amp_clear(st); all = 1; }
    }
    if (changed & BIT(P_CAB)) {
        int c = choice(p[P_CAB]);
        if (c != st->cab) { st->cab = c; cab_select(st); }
    }
    amp_coefs(st, changed, all);
}

static void amp_process(void *s, float *lr, int n)
{
    amp_sim *st = s;
    double x[SP_FX_BLOCK];
    int i;
    if (!st->ok) return;
    for (i = 0; i < n; i++) x[i] = 0.5 * ((double)lr[2 * i] + (double)lr[2 * i + 1]);

    switch (st->amp) {
    case AMP_CLEAN:
        gain_run(x, n, st->g_in);
        bq_run(&st->f[0], x, n);
        cubic_run(&st->tone, x, n);
        bq_run(&st->f[1], x, n);
        bq_run(&st->f[2], x, n);
        curve_run(st->c1, C1_N, x, n, st->g_out, 0.5188 * 1.99526231496887961);
        break;
    case AMP_CRUNCH:
        gain_run(x, n, st->g_in);
        bq_run(&st->f[0], x, n);
        cubic_run(&st->tone, x, n);
        bq_run(&st->f[1], x, n);
        curve_run(st->c2, C2_N, x, n, st->g_out, 0.291742682 * 3.16227766016837933);
        break;
    case AMP_LEAD:
        gain_run(x, n, 70.7945784384137911);              /* 37 dB */
        bq_run(&st->f[0], x, n);
        bq_run(&st->f[1], x, n);
        curve_run(st->c3, C3_N, x, n, st->g_in, 1.0);
        cubic_run(&st->tone, x, n);
        bq_run(&st->f[2], x, n);
        clip_run(x, n, st->g_out, 0.506990671 * 2.51188643150958011);
        break;
    case AMP_BASS:
        bq_run(&st->f[0], x, n);
        bq_run(&st->f[1], x, n);
        bq_run(&st->f[2], x, n);
        curve_run(st->c4, C4_N, x, n, st->g_in, 1.0);
        bq_run(&st->f[3], x, n);
        clip_run(x, n, st->g_out, 2.06538015581052974);   /* 6.3 dB */
        break;
    default:
        break;
    }
    if (st->cab > 0)
        for (i = 0; i < 4; i++) bq_run(&st->cur[i], x, n);

    for (i = 0; i < n; i++) lr[2 * i] = lr[2 * i + 1] = (float)x[i];
}

static float amp_law(int idx, float p)
{
    return idx == P_AMP || idx == P_CAB ? (float)choice(p) : 10.0f * knob(p);
}

extern const sp_fx_vt sp_fx_amp_sim;
const sp_fx_vt sp_fx_amp_sim = {
    0x4f3, "Amp+Cab Eco", NP, k_def, k_slew, k_name, k_unit,
    amp_create, amp_destroy, amp_setup, amp_reset, amp_set_params,
    NULL, amp_process, amp_law
};
