/* sp_fx_1176.c - effect 0x502 "Black 76": FET limiter, per-channel
 * detection, common gain reduction, soft saturation.
 * Written from the behaviour sheet 0x502_black_76.md only.
 *
 * The detector is a 2-state circuit closed by a diode: one scalar implicit
 * equation per channel and per sample, solved by a safeguarded Newton. */
/* Clean-room: written from a behaviour sheet and test measurements only, by an
 * author who had access neither to the original program nor to any earlier
 * version of this effect. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "sp_fx.h"
#include "fmt_region.h"

#define PI 3.14159265358979323846
#define NP 6
#define CN 1001             /* points of the saturation curve */

#define DB2LN 0.11512925464970229       /* ln(10) / 20 */
#define FET_V0 (-4.235)
#define FET_V1 (-2.625226498)
#define FET_G1 (-0.16097735)            /* dB at FET_V1 */
#define FET_HI (80.023015 * DB2LN)      /* slopes, in nepers per volt */
#define FET_LO (0.1 * DB2LN)
#define DIO_IS 2.52e-9
#define DIO_D  22.83105023

typedef struct { double x1, x2, i, s; } det;    /* detector state of a channel */
typedef struct { float z1, z2, hp; } chan;      /* audio filters of a channel */

typedef struct {
    int ok;                     /* curve available */
    float seg[CN + 1][2];       /* C(w) = seg[0] + seg[1] w, per interval */
    float c0;                   /* gain used when w = 0 */
    double etab[32];            /* 2^(j/32) */

    double fs;
    /* detector: X[n] = p X[n-1] + r (i[n] + i[n-1] + ib) */
    double p11, p12, p21, p22, r1, r2, ib;
    double bias, drive, res;    /* drive = 9.25 gdet, res = A - 450 + r1 */
    int all;
    float sm_q, sm_g;           /* 100 Hz gain smoothing */
    float lp_b, lp_a2;          /* quarter-rate low-pass (a1 = 0) */
    float hp_q, post;
    float tin, tout;            /* gain targets */
    /* audio state */
    det d[2];
    chan c[2];
    float gin, gin_u, gout, gout_u;
    double vref;
} black_76;

static float knob(float p) { return p >= 0.99609375f ? 1.0f : p > 0.0f ? p : 0.0f; }

static int choice(float p, int n)
{
    int i = (int)(128.0f * (p > 0.0f ? p : 0.0f) + 0.5f);
    return i < n ? i : n - 1;
}

/* exp() good to about 1e-12, 2^(j/32) table and a 5th order polynomial */
static inline double fexp(const double *tab, double x)
{
    union { double d; int64_t i; } u;
    double r;
    int n;
    x = x > 700.0 ? 700.0 : x < -700.0 ? -700.0 : x;
    n = (int)(x * 46.166241308446828);          /* 32 / ln 2 */
    r = x - n * 0.021660849392498290;
    u.d = tab[n & 31];
    u.i += (int64_t)(n >> 5) * ((int64_t)1 << 52);
    return u.d * (1.0 + r * (1.0 + r * (0.5 + r * (1.0 / 6 + r * (1.0 / 24 + r * (1.0 / 120))))));
}

/* linear FET gain, and its slope d(gain)/dV when dg is not NULL */
static inline double fet(const double *tab, double v, double *dg)
{
    double g, k;
    if (v > FET_V1)      { k = -FET_HI; g = fexp(tab, k * (v - FET_V1) + FET_G1 * DB2LN); }
    else if (v < FET_V0) { k = 0.0;     g = 1.0; }
    else                 { k = -FET_LO; g = fexp(tab, k * (v - FET_V0)); }
    if (dg) *dg = k * g;
    return g;
}

/* side-chain gain L(V) / 20.1 */
static inline double side(const black_76 *t, double v, double *dg)
{
    double g;
    if (t->all) return fet(t->etab, v, dg);
    g = fexp(t->etab, -FET_HI * (v - FET_V1) + FET_G1 * DB2LN);
    *dg = -FET_HI * g;
    return g;
}

/* One detector step; returns V. ax = |input of the stage|. */
static inline double detect(const black_76 *t, det *d, double ax)
{
    const double ii = d->i + t->ib;
    const double h1 = t->p11 * d->x1 + t->p12 * d->x2 + t->r1 * ii;
    const double h2 = t->p21 * d->x1 + t->p22 * d->x2 + t->r2 * ii;
    const double hv = 0.5 * (h1 + h2), rv = 0.5 * (t->r1 + t->r2);
    const double off = t->bias - h1, c = 20.1 * t->drive * ax;
    double s, i = -DIO_IS, dl, hi;

    /* Diode blocked: i = -Is gives an upper bound of s. Low enough, the
     * exponential is out of reach of the 1e-8 accuracy and s is final. */
    s = off + t->res * DIO_IS + c * side(t, hv - rv * DIO_IS, &dl);
    if (s > -0.6) {
        double lo = -40.0;
        int k;
        hi = s < 25.0 ? s : 25.0;
        s = d->s > 0.3 ? d->s : 0.3;            /* diode knee when it was off */
        if (s > hi) s = hi;
        for (k = 0; k < 60; k++) {
            double e = DIO_IS * fexp(t->etab, DIO_D * s), di = DIO_D * e, f, ds, sn, u;
            i = e - DIO_IS;
            f = s - off + t->res * i - c * side(t, hv + rv * i, &dl);
            if (f > 0.0) hi = s; else lo = s;
            ds = -f / (1.0 + di * (t->res - c * dl * rv));
            if (ds < 1e-5 && ds > -1e-5) {      /* quadratic: error < 2e-9 */
                s += ds;
                i += di * ds * (1.0 + 0.5 * DIO_D * ds);
                break;
            }
            /* upward steps are taken in the current, not in the voltage:
             * the exponential then never overshoots */
            u = DIO_D * ds;
            sn = s + (u > 0.05 ? (double)logf(1.0f + (float)u) / DIO_D : ds);
            s = sn > lo && sn < hi ? sn : 0.5 * (lo + hi);
        }
    }
    d->s = s < -40.0 ? -40.0 : s;
    d->i = i;
    d->x1 = h1 + t->r1 * i;
    d->x2 = h2 + t->r2 * i;
    return hv + rv * i;
}

static void *b7_create(void)
{
    black_76 *t = calloc(1, sizeof *t);
    float *c;
    int j;
    if (!t) return NULL;
    for (j = 0; j < 32; j++) t->etab[j] = pow(2.0, j / 32.0);
    c = malloc(CN * sizeof *c);
    if (c && fmt_st3_vpa_f32(0x8da080, 0xa064c66cu, c, CN) == 0) {
        for (j = 0; j <= CN; j++) {             /* one line per interval */
            double x = -10.0 + 0.02 * (j ? j - 1 : 0), y = c[j ? j - 1 : 0], k;
            k = j == 0 ? 0.0061875 : j == CN ? 0.042110499 : (c[j] - y) * 50.0;
            if (j == CN / 2 + 1) x = 0.0;
            if (j == CN / 2) { x = 0.0; y = c[j]; }     /* same line, exact at 0 */
            t->seg[j][0] = (float)(y - k * x);
            t->seg[j][1] = (float)k;
        }
        t->c0 = t->seg[CN / 2 + 6][0] / 0.1f + t->seg[CN / 2 + 6][1];
        t->ok = 1;
    }
    free(c);
    return t;
}

static void b7_destroy(void *st) { free(st); }

static void b7_reset(void *st)
{
    black_76 *t = st;
    int c;
    memset(t->c, 0, sizeof t->c);
    t->gin = t->gin_u = t->gout = t->gout_u = 0.0f;
    for (c = 0; c < 2; c++) {
        t->d[c].x1 = t->d[c].x2 = t->vref;
        t->d[c].s = t->d[c].i = 0.0;
    }
}

static void b7_setup(void *st, float fs, uint32_t mode)
{
    black_76 *t = st;
    double w, al;
    (void)mode;
    t->fs = fs;
    w = PI * 100.0;
    t->sm_q = (float)((fs - w) / (fs + w));
    t->sm_g = (float)(w / (fs + w));
    al = 1.0 / (2.0 * 0.7);                     /* RBJ low-pass, w0 = pi/2 */
    t->lp_b = (float)(0.5 / (1.0 + al));
    t->lp_a2 = (float)((1.0 - al) / (1.0 + al));
    w = 20.0 * PI;
    t->hp_q = (float)((fs - w) / (fs + w));
    t->post = (float)(pow(10.0, -14.85 / 20.0) * fs / (fs + w));
    t->vref = 0.0;                              /* 0: no ratio known yet */
}

static void b7_set_params(void *st, const float *p, uint32_t changed)
{
    static const double gdet[5] = { 0.11897517, 0.219021842, 0.329771847, 0.551769018, 0.45500001 };
    static const double bias[5] = { -2.85, -3.67, -4.63, -7.21, -4.81 };
    black_76 *t = st;
    float v;
    if (changed & 1u) { v = knob(p[0]); t->tin = 4.0f * v * v * v * v; }
    if (changed & 16u) { v = knob(p[4]); t->tout = 39.8107f * v * v * sqrtf(v); }
    if (changed & 14u) {
        const double k = 125.0 / 121.0, K = 2.0 * t->fs;
        int r = choice(p[1], 5), c;
        double a = cbrt(knob(p[2])), b = cbrt(knob(p[3])), A, B, a11, det_, m11, m12, m22, vref;
        t->all = r == 4;
        if (t->all) { a *= 0.8; b *= 0.8; }
        A = (1175000.0 + 62500000.0 * a * (1.0 - a)) / (2547.0 - 2500.0 * (1.0 - a));
        B = (1.0 + 18.51851852 * b * (1.0 - b)) / (3.703703704e-6 * b + 2e-7);
        vref = t->all ? -4.2350001 : -2.586;
        /* inverse of (K I - M), M = [[-a11, k], [k, -k]] */
        a11 = k * (1.0 + 4400000.0 / B);
        det_ = 1.0 / ((K + a11) * (K + k) - k * k);
        m11 = (K + k) * det_; m12 = k * det_; m22 = (K + a11) * det_;
        t->p11 = 2.0 * K * m11 - 1.0; t->p12 = t->p21 = 2.0 * K * m12;
        t->p22 = 2.0 * K * m22 - 1.0;
        t->r1 = m11 / 2.2e-7; t->r2 = m12 / 2.2e-7;
        t->ib = 2.0 * vref / B;
        t->res = A - 450.0 + t->r1;
        t->bias = bias[r];
        t->drive = 9.25 * gdet[r];
        if (t->vref == 0.0)                     /* first call after setup */
            for (c = 0; c < 2; c++) t->d[c].x1 = t->d[c].x2 = vref;
        t->vref = vref;
    }
}

/* x C(w) / w, w = quarter-rate low-pass of x */
static inline float saturate(const black_76 *t, chan *c, float x)
{
    float w = t->lp_b * x + c->z1, pos;
    const float *sg;
    c->z1 = 2.0f * t->lp_b * x + c->z2;
    c->z2 = t->lp_b * x - t->lp_a2 * w;
    if (w == 0.0f) return x * t->c0;
    pos = w * 50.0f + (float)(CN / 2 + 1);
    pos = pos > 0.0f ? pos : 0.0f;
    sg = t->seg[pos < (float)CN ? (int)pos : CN];
    return x * (sg[1] + sg[0] / w);
}

static void b7_process(void *st, float *lr, int frames)
{
    black_76 *t = st;
    const float up = 31.6227766f;               /* dB(30) */
    det dl, dr;
    int n, c;
    if (!t->ok) return;
    dl = t->d[0]; dr = t->d[1];
    for (n = 0; n < frames; n++, lr += 2) {
        double vl, vr;
        float g, x[2];
        t->gin = t->sm_q * t->gin + t->sm_g * (t->tin + t->gin_u);
        t->gin_u = t->tin;
        t->gout = t->sm_q * t->gout + t->sm_g * (t->tout + t->gout_u);
        t->gout_u = t->tout;
        x[0] = lr[0] * t->gin;
        x[1] = lr[1] * t->gin;
        vl = detect(t, &dl, fabsf(x[0]));
        vr = detect(t, &dr, fabsf(x[1]));
        g = up * (float)fet(t->etab, 0.5 * (vl + vr), NULL);
        for (c = 0; c < 2; c++) {
            float y = saturate(t, &t->c[c], x[c] * g) * t->post, o = y + t->c[c].hp;
            t->c[c].hp = t->hp_q * o - y;
            lr[c] = o * t->gout;
        }
    }
    t->d[0] = dl; t->d[1] = dr;
    for (c = 0; c < 2; c++) {                   /* no denormal tails */
        if (fabsf(t->c[c].z1) < 1e-20f) t->c[c].z1 = 0.0f;
        if (fabsf(t->c[c].z2) < 1e-20f) t->c[c].z2 = 0.0f;
        if (fabsf(t->c[c].hp) < 1e-20f) t->c[c].hp = 0.0f;
    }
    if (t->gin < 1e-20f) t->gin = 0.0f;
    if (t->gout < 1e-20f) t->gout = 0.0f;
}

static float b7_law(int idx, float p)
{
    static const float ratio[5] = { 4, 8, 12, 20, 0 };
    if (idx == 1) return ratio[choice(p, 5)];
    return idx == 5 ? 0.0f : 10.0f * knob(p);
}

static const float b7_def[NP] = { 79, 0, 81, 111, 67, 0 };
static const float b7_slew[NP] = { -1, -1, -1, -1, -1, -1 };
static const char *const b7_names[NP] = { "Input", "Ratio", "Attack", "Release", "Output",
                                          "Gain Reduction" };
static const char *const b7_units[NP] = { "", "", "", "", "", "dB" };

const sp_fx_vt sp_fx_1176 = {
    0x502, "Black 76", NP, b7_def, b7_slew, b7_names, b7_units,
    b7_create, b7_destroy, b7_setup, b7_reset, b7_set_params, NULL, b7_process, b7_law
};
