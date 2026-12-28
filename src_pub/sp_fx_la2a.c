/* sp_fx_la2a.c - effect 0x503 "White 2A": optical compressor. The side
 * chain drives a light panel, the light charges two cells, the charges set
 * the gain. Written from the behaviour sheet 0x503_opto_comp.md only.
 *
 * Both implicit equations are solved in closed form, without iterations:
 *  - panel: only x9 feeds the nonlinearity, so the 9-state system is used in
 *    its modal form (same transfer functions, hence the same output) and
 *    x9 + r P(x9) = h is inverted through the 2001-point table of P;
 *  - cells: the curve is piecewise linear, so is its implicit inverse. */
/* Clean-room: written from a behaviour sheet and test measurements only, by an
 * author who had access neither to the original program nor to any earlier
 * version of this effect. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "sp_fx.h"
#include "fmt_region.h"

#define PI 3.14159265358979323846
#define NP 4
#define CN 1001             /* points of the saturation curve */
#define KN 23               /* points of the cell curve */
#define PN 1000             /* intervals of P on 0..26 (P is odd) */
#define PSTEP 0.026
#define LUTN 2048

/* Panel modes: eigenvalues of the matrix A of the sheet, with the residues
 * of x9 for the audio input u and for the panel current I (N included). The
 * matrix does not depend on any knob nor on the sample rate. Two negligible
 * terms are dropped (u into the 0.06 rad/s mode: 1e-7 at 100 Hz; I into the
 * 1153 rad/s mode: 1e-13 of the total): modes 0..3 see u only, the last
 * mode sees I only. */
#define NM 9
#define NMU 8               /* modes 0..7 see u */
#define FIRSTI 4            /* modes 4..8 see I */
static const double mode_p[NM] = {
    -1153.4699099678414, -60102.982242793703, -282027.55979043606, -10029523.244747493,
    -31.978070311617294, -67.608243484989927, -77.454419685803629, -77997.706576060969,
    -0.059968164532818627
};
static const double mode_u[NMU] = {
    1012607.2209592403, -249573114.08010992, -205490217.76600212, -11482.911521078957,
    -11701.574006423096, 1060311.6318366581, -1327501.9861028767, 454341099.46499914
};
static const double mode_i[NM - FIRSTI] = {
    73.095156914431271, -81364763.292097032, -3211505.0932267616, -493972278.12465888,
    -98526.585262583612
};

typedef struct {
    double q[KN + 1];       /* interval bounds in the implicit variable */
    double a[KN + 2], b[KN + 2];    /* R = a + b q, per interval */
    double kap;             /* m / (2 fs) */
} cell;

typedef struct { float b0, b1, a1, a2; } lowpass;    /* b2 = b0 */

typedef struct {
    double m[NM];           /* panel modes, history part */
    double s[2], r[2];      /* cells: charge, previous R (slow, fast) */
    float lp[2][2];         /* gain smoothing low-passes */
    float w1, w2, hp;
} chan;

typedef struct {
    int ok;
    float seg[CN + 1][2];   /* C(w) = seg[0] + seg[1] w, per interval */
    float c0;
    float kx[KN], ky[KN];   /* cell curve */
    double pn[PN + 1];      /* P at the table points */

    double mq[NM], mu[NMU], mi[NM - FIRSTI];  /* one-step modal coefficients */
    double gu;              /* sum of mu */
    double pa[PN + 1], pb[PN + 1], ph[PN + 1];  /* I = pa + pb h from ph up */
    double lutk;
    uint16_t lut[LUTN + 1];
    cell ce[2];
    lowpass lpf[2];
    float wb, wa2;          /* quarter-rate low-pass (a1 = 0) */
    float sm_q, sm_g, hp_q, post;

    float tgain, pr, h, k;  /* knobs */
    int comp;
    chan c[2];
    float gain, gain_u;
} opto;

static float knob(float p) { return p >= 0.99609375f ? 1.0f : p > 0.0f ? p : 0.0f; }

static int choice(float p, int n)
{
    int i = (int)(128.0f * (p > 0.0f ? p : 0.0f) + 0.5f);
    return i < n ? i : n - 1;
}

static void *op_create(void)
{
    opto *t = calloc(1, sizeof *t);
    float *c, k2[2 * KN];
    int j;
    if (!t) return NULL;
    for (j = 1; j <= PN; j++) {
        double x = j * PSTEP, y = 1562.5 * x;
        t->pn[j] = 0.8 * y * y * exp(-640.0 / x);
    }
    c = malloc(CN * sizeof *c);
    if (c && fmt_st3_vpa_f32(0x8db150, 0x1f4afc7au, c, CN) == 0 &&
        fmt_st3_vpa_f32(0x8dc100, 0x61f8a963u, k2, 2 * KN) == 0) {
        for (j = 0; j <= CN; j++) {             /* one line per interval */
            double x = -10.0 + 0.02 * (j ? j - 1 : 0), y = c[j ? j - 1 : 0], k;
            k = j == 0 ? 0.113507 : j == CN ? 0.0831458 : (c[j] - y) * 50.0;
            if (j == CN / 2 + 1) x = 0.0;
            if (j == CN / 2) { x = 0.0; y = c[j]; }     /* same line, exact at 0 */
            t->seg[j][0] = (float)(y - k * x);
            t->seg[j][1] = (float)k;
        }
        t->c0 = t->seg[CN / 2 + 6][0] / 0.1f + t->seg[CN / 2 + 6][1];
        for (j = 0; j < KN; j++) { t->kx[j] = k2[2 * j]; t->ky[j] = k2[2 * j + 1]; }
        t->ok = 1;
    }
    free(c);
    return t;
}

static void op_destroy(void *st) { free(st); }

static void op_reset(void *st)
{
    opto *t = st;
    int c;
    memset(t->c, 0, sizeof t->c);
    for (c = 0; c < 2; c++) t->c[c].s[0] = t->c[c].s[1] = 1.4901161e-7;
    t->gain = t->gain_u = 0.0f;
}

static lowpass rbj_lp(double fs, double f)
{
    double w = 2.0 * PI * f / fs, cw = cos(w), al = sin(w) / 1.4, a0 = 1.0 + al;
    lowpass k;
    k.b0 = (float)(0.5 * (1.0 - cw) / a0);
    k.b1 = (float)((1.0 - cw) / a0);
    k.a1 = (float)(-2.0 * cw / a0);
    k.a2 = (float)((1.0 - al) / a0);
    return k;
}

/* Implicit cell: x + kap R(x) = q, R piecewise linear. The scale changes
 * with the sign of x; 0 is a point of the curve, so it falls on a bound. */
static void cell_setup(const opto *t, cell *e, double kap, double pos, double neg)
{
    int j;
    e->kap = kap;
    for (j = 0; j < KN; j++)
        e->q[j] = t->kx[j] + kap * t->ky[j] * (t->kx[j] >= 0.0f ? pos : neg);
    for (j = 0; j <= KN; j++) {                 /* interval j ends at point j */
        int o = j ? j - 1 : 0;                  /* a point on its line */
        double sc = (j == KN || t->kx[j] > 0.0f) ? pos : neg, k, y, d;
        if (j == 0) k = 9.4503685e-6;
        else if (j == KN) k = 1.1850045e-4;
        else k = ((double)t->ky[j] - t->ky[j - 1]) / ((double)t->kx[j] - t->kx[j - 1]);
        k *= sc;
        y = t->ky[o] * sc;
        d = 1.0 + kap * k;
        /* R = y + k (x - x0), x = q - kap R */
        e->b[j] = k / d;
        e->a[j] = (y - k * t->kx[o]) / d;
    }
}

static void op_setup(void *st, float fs_, uint32_t mode)
{
    opto *t = st;
    const double fs = fs_, K = 2.0 * fs;
    double f2, w, al, r = 0.0;
    int j, l;
    (void)mode;
    t->gu = 0.0;
    for (j = 0; j < NM; j++) {
        double d = 1.0 / (K - mode_p[j]);
        t->mq[j] = (K + mode_p[j]) * d;
        if (j < NMU) { t->mu[j] = mode_u[j] * d; t->gu += t->mu[j]; }
        if (j >= FIRSTI) { t->mi[j - FIRSTI] = mode_i[j - FIRSTI] * d; r -= t->mi[j - FIRSTI]; }
    }
    /* h = x + r P(x), x >= 0, r > 0: one line I(h) per table interval */
    for (j = 0; j <= PN; j++) {
        double x = j * PSTEP, k = j < PN ? (t->pn[j + 1] - t->pn[j]) / PSTEP : 0.0;
        double d = 1.0 + r * k;
        t->ph[j] = x + r * t->pn[j];
        t->pa[j] = (t->pn[j] - k * x) / d;
        t->pb[j] = k / d;
    }
    t->lutk = LUTN / t->ph[PN];
    for (j = 0, l = 0; j <= LUTN; j++) {
        while (l < PN && t->ph[l + 1] <= j / t->lutk) l++;
        t->lut[j] = (uint16_t)l;
    }
    cell_setup(t, &t->ce[0], 100000.0 / K, 0.4592, 72.16);
    cell_setup(t, &t->ce[1], pow(10.0, 0.83) * 100000.0 / K, 1.0304, 292.64);

    f2 = 0.5 * fs - 22000.0;
    if (f2 < 10000.0) f2 = 10000.0;
    t->lpf[0] = rbj_lp(fs, f2);
    t->lpf[1] = rbj_lp(fs, 1.3 * f2 < 0.499 * fs ? 1.3 * f2 : 0.499 * fs);
    al = 1.0 / (2.0 * 0.7);                     /* w0 = pi/2 */
    t->wb = (float)(0.5 / (1.0 + al));
    t->wa2 = (float)((1.0 - al) / (1.0 + al));
    w = PI * 100.0;
    t->sm_q = (float)((fs - w) / (fs + w));
    t->sm_g = (float)(w / (fs + w));
    w = 20.0 * PI;
    t->hp_q = (float)((fs - w) / (fs + w));
    t->post = (float)(pow(10.0, -0.1 / 20.0) * fs / (fs + w));
}

static void op_set_params(void *st, const float *p, uint32_t changed)
{
    static const float gx[13] = { 0, 1, 2, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100 };
    static const float gy[13] = { -90, -60, -50, -34, -22, -15, -9, -5, -2, 5, 10, 16, 20 };
    opto *t = st;
    if (changed & 1u) {
        float x = 100.0f * knob(p[0]), d;
        int j = 0;
        while (j < 11 && x > gx[j + 1]) j++;
        d = gy[j] + (gy[j + 1] - gy[j]) * (x - gx[j]) / (gx[j + 1] - gx[j]);
        t->tgain = powf(10.0f, d / 20.0f);
    }
    if (changed & 2u) t->pr = powf(knob(p[1]), 3.321928f);
    if (changed & 4u) {
        t->comp = choice(p[2], 2);
        t->h = t->comp ? 0.476f : 0.486f;
        t->k = t->comp ? 29922.0f : 28571.0f;
    }
}

/* Light panel: input u, returns |I|. */
static inline double panel(const opto *t, chan *c, double u)
{
    double *m = c->m, hu[NMU], h, ah, cur;
    int j, l;
    h = t->gu * u;
    for (j = 0; j < NM; j++) h += m[j];
    ah = fabs(h);
    if (ah >= t->ph[PN]) {
        l = PN;
    } else {
        l = t->lut[(int)(ah * t->lutk)];
        while (l > 0 && ah < t->ph[l]) l--;
        while (l < PN - 1 && ah >= t->ph[l + 1]) l++;
    }
    ah = t->pa[l] + t->pb[l] * ah;
    cur = h < 0.0 ? -ah : ah;
    /* trapezoid: x = m + g in, next m = q x + g in */
    for (j = 0; j < NMU; j++) hu[j] = t->mu[j] * u;
    for (j = 0; j < FIRSTI; j++) m[j] = t->mq[j] * (m[j] + hu[j]) + hu[j];
    for (; j < NMU; j++) {
        double g = hu[j] + t->mi[j - FIRSTI] * cur;
        m[j] = t->mq[j] * (m[j] + g) + g;
    }
    h = t->mi[NM - 1 - FIRSTI] * cur;
    m[NM - 1] = t->mq[NM - 1] * (m[NM - 1] + h) + h;
    return ah;
}

static inline void charge(const cell *e, double *s, double *r, double lum)
{
    double q = lum - *s - e->kap * *r;
    int lo = 0, hi = KN;                        /* first bound above q */
    while (lo < hi) {
        int mid = (lo + hi) >> 1;
        if (q < e->q[mid]) hi = mid; else lo = mid + 1;
    }
    *r = e->a[lo] + e->b[lo] * q;
    *s = lum - (q - e->kap * *r);
}

static void op_process(void *st, float *lr, int frames)
{
    opto *t = st;
    const float in = 5.24807460f;               /* dB(14.4) */
    const float ka = 8.03526122f * t->h;        /* dB(18.1) h */
    const float mk = 4.84172368f;               /* 10 dB(-6.3) */
    float gain = t->gain, gu = t->gain_u;
    int ch, n, j;
    if (!t->ok) return;
    for (ch = 0; ch < 2; ch++) {
        chan c = t->c[ch];
        float *s = lr + ch;
        gain = t->gain; gu = t->gain_u;
        for (n = 0; n < frames; n++, s += 2) {
            float e = in * *s, a = e * ka, d0, d1, g, y, w, pos;
            const float *sg;
            double lum;
            /* 0.8 / d0 + 0.2 / d1 with one division */
            d0 = t->k * (float)c.s[0] + 1.0f;
            d1 = t->k * (float)c.s[1] + 1.0f;
            g = (0.8f * d1 + 0.2f * d0) / (d0 * d1);

            lum = 0.19503309 * panel(t, &c, a * g * t->pr) + 1.25e-7;
            if (lum > 0.003465052) lum = 0.003465052;
            charge(&t->ce[0], &c.s[0], &c.r[0], lum);
            charge(&t->ce[1], &c.s[1], &c.r[1], lum);

            /* the low-passes smooth the gain; detection used the raw one */
            for (j = 0; j < 2; j++) {
                const lowpass *k = &t->lpf[j];
                float o = k->b0 * g + c.lp[j][0];
                c.lp[j][0] = k->b1 * g - k->a1 * o + c.lp[j][1];
                c.lp[j][1] = k->b0 * g - k->a2 * o;
                g = o;
            }
            y = a * g;
            if (t->comp) y += 0.063231848f * (0.68f * e - y);

            gain = t->sm_q * gain + t->sm_g * (t->tgain + gu);
            gu = t->tgain;
            y *= gain * mk;

            /* saturation: y C(w) / w */
            w = t->wb * y + c.w1;
            c.w1 = 2.0f * t->wb * y + c.w2;
            c.w2 = t->wb * y - t->wa2 * w;
            if (w == 0.0f) {
                y *= t->c0;
            } else {
                pos = w * 50.0f + (float)(CN / 2 + 1);
                pos = pos > 0.0f ? pos : 0.0f;
                sg = t->seg[pos < (float)CN ? (int)pos : CN];
                y *= sg[1] + sg[0] / w;
            }
            y *= t->post;
            w = y + c.hp;                       /* s / (s + 20 pi) */
            c.hp = t->hp_q * w - y;
            *s = w;
        }
        /* no denormal tails */
        for (j = 0; j < NM; j++) if (fabs(c.m[j]) < 1e-30) c.m[j] = 0.0;
        for (j = 0; j < 4; j++) if (fabsf(c.lp[j >> 1][j & 1]) < 1e-20f) c.lp[j >> 1][j & 1] = 0.0f;
        if (fabsf(c.w1) < 1e-20f) c.w1 = 0.0f;
        if (fabsf(c.w2) < 1e-20f) c.w2 = 0.0f;
        if (fabsf(c.hp) < 1e-20f) c.hp = 0.0f;
        t->c[ch] = c;
    }
    t->gain = gain;
    t->gain_u = gu;
}

static float op_law(int idx, float p)
{
    if (idx == 2) return (float)choice(p, 2);
    return idx == 3 ? 0.0f : 100.0f * knob(p);
}

static const float op_def[NP] = { 48, 36, 0, 0 };
static const float op_slew[NP] = { -1, -1, -1, -1 };
static const char *const op_names[NP] = { "Gain", "Peak Reduction", "Limit/Compress",
                                          "Gain Reduction" };
static const char *const op_units[NP] = { "", "", "", "dB" };

const sp_fx_vt sp_fx_la2a = {
    0x503, "White 2A", NP, op_def, op_slew, op_names, op_units,
    op_create, op_destroy, op_setup, op_reset, op_set_params, NULL, op_process, op_law
};
