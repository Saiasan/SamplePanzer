/* sp_fx_fairchild.c - effect 0x504, Tube Limiter.
 *
 * Feedback tube compressor: a static amplifier/rectifier drives a diode that
 * charges a capacitor (plus up to two slower reservoirs); the averaged control
 * voltage of both channels goes through a measured gain curve (user data) and
 * sets the gain of the next sample. A polynomial audio stage follows.
 *
 * The diode equation is implicit. Inside the exponential zone it reduces to
 * y + ln(y) = z (Wright omega function), solved by a close first guess and one
 * fourth-order correction; outside of it the solution is a straight line.
 */
/* Clean-room: written from a behaviour sheet and test measurements only, by an
 * author who had access neither to the original program nor to any earlier
 * version of this effect. */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "sp_fx.h"
#include "fmt_region.h"

#define PI_D 3.14159265358979323846

#define L_N    1001
#define L_LO   (-60.0f)
#define L_HI   30.0f
#define L_SLO  0.45465547f
#define L_SHI  0.33482283f

#define DIO_IS 2e-10            /* diode: saturation current */
#define DIO_VT 0.11388          /* diode: thermal voltage */
#define DIO_VK 2.0              /* diode: end of the exponential zone */
#define DIO_RS 150.0            /* series resistance */

typedef struct { double b0, b1, b2, a1, a2; } biq;
typedef struct { double s1, s2; } biqst;

typedef struct {                /* charge circuit, discretised */
    int n;                      /* number of states */
    double P[3][3], Q[3];       /* X = P X' + Q (i + i') */
    float r;                    /* 150 + Q[0] */
    float beta, zoff;           /* r Is / Vt ; beta + ln(beta) */
    float yscale;               /* Vt / r */
    float vk, ik, lin;          /* start of the straight part, current, slope */
} cellk;

typedef struct { double x[3], i; } cellst;

typedef struct {                /* gain smoother, bilinear with k = fs */
    double y, x1, x;
} smooth;

typedef struct {
    int ok;                     /* gain curve available */
    float curve[L_N];
    float fs;

    /* settings */
    int time, last13;           /* last13: last choice among 0..3, or -1 */
    float drive;                /* 3.2 v2 */
    smooth gin, gout;
    double sm_b;

    cellk ck[6];
    biq lp, sh[3];
    int nsh;
    double hp_g, hp_a;

    /* audio state */
    cellst cell[3][2];          /* [Time 0..3 | 4 | 5][channel] */
    float t;                    /* common gain */
    biqst lps[2], shs[3][2];
    double hpx[2], hpy[2];
} tl_state;

/* ---- small math ------------------------------------------------------- */

static inline float knob(float p)
{
    if (p >= 0.99609375f) return 1.0f;
    return p > 0.0f ? p : 0.0f;
}

static inline int choice(float p, int n)
{
    int i = (int)floorf(128.0f * p + 0.5f);
    return i < 0 ? 0 : i >= n ? n - 1 : i;
}

static inline float clampf(float x, float lo, float hi)
{
    return x < lo ? lo : x > hi ? hi : x;
}

/* 2^x, relative error about 2e-7 */
static inline float fexp2(float x)
{
    union { float f; int32_t i; } u;
    int k;
    float r;
    x = clampf(x, -120.0f, 120.0f);
    k = (int)(x + 128.5f) - 128;
    r = (x - (float)k) * 0.693147181f;
    u.i = (k + 127) << 23;
    return u.f * (1.0f + r * (1.0f + r * (0.5f + r * (1.66666667e-1f
           + r * (4.16666667e-2f + r * (8.33333333e-3f + r * 1.38888889e-3f))))));
}

/* ln(x), x > 0 and normal */
static inline float fln(float x)
{
    union { float f; int32_t i; } u;
    int e;
    float s, s2;
    u.f = x;
    e = (u.i - 0x3f3504f3) >> 23;           /* mantissa in sqrt(1/2)..sqrt(2) */
    u.i -= e * (1 << 23);
    s = (u.f - 1.0f) / (u.f + 1.0f);
    s2 = s * s;
    return (float)e * 0.693147181f
         + s * (2.0f + s2 * (0.666666667f + s2 * (0.4f + s2 * (0.285714286f + s2 * 0.222222222f))));
}

/* y + ln(y) = z */
static inline float womega(float z)
{
    float y, r, t, a;
    if (z < -20.0f) return 0.0f;
    if (z < -1.0f) {
        float e = fexp2(z * 1.44269504f);
        y = e * (1.0f - e * (1.0f - e * (1.5f - e * 2.66666667f)));
        if (z < -7.0f) return y;
    } else if (z < 5.0f) {
        float d = z - 1.0f;
        y = 1.0f + d * (0.5f + d * (0.0625f - d * 0.00520833333f));
    } else {
        float l = fln(z);
        y = z - l + l / z;
    }
    r = z - y - fln(y);
    t = 1.0f + y;
    a = t * (t + 0.666666667f * r);
    return y * (1.0f + r * (a - 0.5f * r) / (t * (a - r)));
}

/* ---- design (set-up time) --------------------------------------------- */

static void cell_design(cellk *c, int n, const double A[3][3], double K, double fs)
{
    double M[3][7], k2 = 2.0 * fs, ex, r, slope;
    int i, j, k;
    memset(c, 0, sizeof *c);
    c->n = n;
    /* Gauss-Jordan on [2fs I - A | 2fs I + A | K e1] (diagonally dominant) */
    for (i = 0; i < n; i++) {
        for (j = 0; j < n; j++) {
            M[i][j] = (i == j ? k2 : 0.0) - A[i][j];
            M[i][n + j] = (i == j ? k2 : 0.0) + A[i][j];
        }
        M[i][2 * n] = i == 0 ? K : 0.0;
    }
    for (k = 0; k < n; k++) {
        double d = 1.0 / M[k][k];
        for (j = 0; j <= 2 * n; j++) M[k][j] *= d;
        for (i = 0; i < n; i++) {
            double m = M[i][k];
            if (i == k) continue;
            for (j = 0; j <= 2 * n; j++) M[i][j] -= m * M[k][j];
        }
    }
    for (i = 0; i < n; i++) {
        for (j = 0; j < n; j++) c->P[i][j] = M[i][n + j];
        c->Q[i] = M[i][2 * n];
    }
    r = DIO_RS + c->Q[0];
    ex = exp(DIO_VK / DIO_VT);
    slope = DIO_IS / DIO_VT * ex;
    c->r = (float)r;
    c->beta = (float)(r * DIO_IS / DIO_VT);
    c->zoff = (float)(r * DIO_IS / DIO_VT + log(r * DIO_IS / DIO_VT));
    c->yscale = (float)(DIO_VT / r);
    c->ik = (float)(DIO_IS * (ex - 1.0));
    c->vk = (float)(DIO_VK + r * DIO_IS * (ex - 1.0));
    c->lin = (float)(slope / (1.0 + r * slope));
}

/* RBJ shelf whose slope comes from q; high = 1: high shelf */
static void rbj_shelf(biq *f, double fs, double f0, double q, double db, int high)
{
    double A = pow(10.0, db / 40.0), w = 2.0 * PI_D * f0 / fs, c = cos(w);
    double al = 0.5 * sin(w) * sqrt((A + 1.0 / A) * (1.0 / q - 1.0) + 2.0);
    double g = 2.0 * sqrt(A) * al, s = high ? -1.0 : 1.0;
    double a0 = 1.0 / ((A + 1.0) + s * (A - 1.0) * c + g);
    f->b0 = A * ((A + 1.0) - s * (A - 1.0) * c + g) * a0;
    f->b1 = s * 2.0 * A * ((A - 1.0) - s * (A + 1.0) * c) * a0;
    f->b2 = A * ((A + 1.0) - s * (A - 1.0) * c - g) * a0;
    f->a1 = -s * 2.0 * ((A - 1.0) + s * (A + 1.0) * c) * a0;
    f->a2 = ((A + 1.0) + s * (A - 1.0) * c - g) * a0;
}

static void rbj_pass(biq *f, double fs, double f0, double q, int high)
{
    double w = 2.0 * PI_D * f0 / fs, c = cos(w), al = sin(w) / (2.0 * q);
    double a0 = 1.0 / (1.0 + al), m = high ? 1.0 + c : 1.0 - c;
    f->b0 = f->b2 = 0.5 * m * a0;
    f->b1 = (high ? -m : m) * a0;
    f->a1 = -2.0 * c * a0;
    f->a2 = (1.0 - al) * a0;
}

/* ---- audio helpers ---------------------------------------------------- */

static inline double biq_run(const biq *f, biqst *s, double x)
{
    double y = f->b0 * x + s->s1;
    s->s1 = f->b1 * x - f->a1 * y + s->s2;
    s->s2 = f->b2 * x - f->a2 * y;
    return y;
}

static inline float smooth_run(smooth *s, double b)
{
    s->y += b * (s->x + s->x1 - 2.0 * s->y);
    s->x1 = s->x;
    return (float)s->y;
}

/* One step of the charge circuit; returns the capacitor voltage. */
static inline float cell_run(const cellk *k, cellst *s, float u)
{
    double h0, h1 = 0.0, h2 = 0.0;
    float v, i;
    h0 = k->P[0][0] * s->x[0] + k->Q[0] * s->i;
    if (k->n > 1) {
        h0 += k->P[0][1] * s->x[1];
        h1 = k->P[1][0] * s->x[0] + k->P[1][1] * s->x[1] + k->Q[1] * s->i;
        if (k->n > 2) {
            h0 += k->P[0][2] * s->x[2];
            h1 += k->P[1][2] * s->x[2];
            h2 = k->P[2][0] * s->x[0] + k->P[2][1] * s->x[1]
               + k->P[2][2] * s->x[2] + k->Q[2] * s->i;
        }
    }
    v = (float)((double)u - h0);
    if (v >= k->vk)
        i = k->ik + (v - k->vk) * k->lin;
    else    /* below -2 V the straight part and the exponential are both -Is */
        i = womega(v * (float)(1.0 / DIO_VT) + k->zoff) * k->yscale - (float)DIO_IS;
    s->i = i;
    s->x[0] = h0 + k->Q[0] * i;
    if (k->n > 1) s->x[1] = h1 + k->Q[1] * i;
    if (k->n > 2) s->x[2] = h2 + k->Q[2] * i;
    return (float)s->x[0];
}

/* Rectified drive of the diode, from the compressed signal. */
static inline float side_amp(float x)
{
    float m = fabsf(x), r;
    if (m < 0.34f) return 0.0f;
    r = 6.0f * (m - 0.34f);
    m = 189.3f - 0.9f * (m - 32.0f);
    if (m < r) r = m;
    r = fabsf(6.7f * r);
    return 5.62341309f * (r > 200.0f ? 200.0f : r);
}

static inline float curve_l(const float *c, float x)
{
    float pos;
    int i;
    if (x <= L_LO) return c[0] + (x - L_LO) * L_SLO;
    if (x >= L_HI) return c[L_N - 1] + (x - L_HI) * L_SHI;
    pos = (x - L_LO) * ((L_N - 1) / (L_HI - L_LO));
    i = (int)pos;
    if (i > L_N - 2) i = L_N - 2;
    return c[i] + (pos - (float)i) * (c[i + 1] - c[i]);
}

static inline float tube_clip(float s)
{
    if (s > 184.0f)
        return s >= 216.0f ? 200.0f : s * (6.75f - s * (1.0f / 64.0f)) - 529.0f;
    if (s < -178.0f)
        return s < -222.0f ? -200.0f : (s * (s + 444.0f) + 31684.0f) * (1.0f / 88.0f);
    return s;
}

static inline void tiny0(double *x)
{
    if (fabs(*x) < 1e-30) *x = 0.0;
}

/* ---- effect table ----------------------------------------------------- */

static void *tl_create(void)
{
    tl_state *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->ok = fmt_st3_vpa_f32(0x8dc2c0L, 0xe62ad60fu, s->curve, L_N) == 0;
    s->time = 4;
    s->last13 = -1;
    s->t = 1.0f;
    return s;
}

static void tl_destroy(void *st) { free(st); }

static void tl_reset(void *st)
{
    tl_state *s = st;
    memset(s->cell, 0, sizeof s->cell);
    memset(s->lps, 0, sizeof s->lps);
    memset(s->shs, 0, sizeof s->shs);
    memset(s->hpx, 0, sizeof s->hpx);
    memset(s->hpy, 0, sizeof s->hpy);
    s->gin.y = s->gin.x1 = 0.0;
    s->gout.y = s->gout.x1 = 0.0;
    s->t = 1.0f;
}

static void tl_setup(void *st, float fs, uint32_t mode)
{
    static const double a1[4] = { -9.62566853, -3.33655715, -1.13636363, -0.568181813 };
    static const double k1[4] = { 500000.0, 500000.0, 250000.0, 125000.0 };
    static const double a4[3][3] = { { -7.27272749, 5.0, 0.0 }, { 1.25, -1.25, 0.0 }, { 0.0, 0.0, 0.0 } };
    static const double a5[3][3] = { { -12.272727, 5.0, 5.0 }, { 1.25, -1.25, 0.0 }, { 0.5, 0.0, -0.5 } };
    tl_state *s = st;
    double w;
    int i;
    (void)mode;
    s->fs = fs;
    for (i = 0; i < 4; i++) {
        double a[3][3] = { { 0.0 } };
        a[0][0] = a1[i];
        cell_design(&s->ck[i], 1, (const double (*)[3])a, k1[i], fs);
    }
    cell_design(&s->ck[4], 2, a4, 500000.0, fs);
    cell_design(&s->ck[5], 3, a5, 500000.0, fs);

    w = PI_D * 100.0;
    s->sm_b = w / (fs + w);
    w = 10.0 * PI_D;
    s->hp_g = fs / (fs + w);
    s->hp_a = (fs - w) / (fs + w);

    rbj_pass(&s->lp, fs, 0.18 * fs, 0.7, 0);
    s->nsh = 0;
    if (18400.0 < 0.5 * fs) rbj_shelf(&s->sh[s->nsh++], fs, 18400.0, 0.2, -3.0, 1);
    rbj_shelf(&s->sh[s->nsh++], fs, 29.0, 0.42, -3.0, 0);
    rbj_pass(&s->sh[s->nsh++], fs, 10.0, 0.8, 1);
    tl_reset(s);
}

static float tl_law(int idx, float p)
{
    switch (idx) {
    case 0: return (float)(choice(p, 7) + 1);
    case 1: return 20.0f * knob(p) - 20.0f;
    case 2: return 10.0f * knob(p);
    case 3: return 30.0f * knob(p) - 15.0f;
    default: return 0.0f;
    }
}

static void tl_set_params(void *st, const float *p, uint32_t changed)
{
    tl_state *s = st;
    if (changed & 1u) {
        s->time = choice(p[0], 7);
        if (s->time < 4) s->last13 = s->time;
    }
    if (changed & 2u) s->gin.x = 3.16 * pow(10.0, tl_law(1, p[1]) / 20.0);
    if (changed & 4u) s->drive = 3.2f * knob(p[2]);
    if (changed & 8u) s->gout.x = 0.912010849 * pow(10.0, tl_law(3, p[3]) / 20.0);
}

static void tl_process(void *st, float *lr, int frames)
{
    static const float KP[2][6] = {
        { 0.18744458f, 2.645e-5f, -2.6852606e-4f, 4.0520183e-5f, 1.20979e-6f, 2.7118767e-7f },
        { 0.17628695f, -4.744e-5f, 4.6754043e-4f, 6.9713118e-5f, 1.3731246e-6f, 3.3248338e-7f }
    };
    static const float PRE[2] = { 5.35759652f, 5.67505408f };  /* 5 dB(0.6), 5 dB(1.1) */
    tl_state *s = st;
    const cellk *ck = NULL;
    cellst *cs = NULL;
    float t;
    int n, ch, j;

    if (!s->ok) return;
    if (s->time == 4 || s->time == 5) {
        ck = &s->ck[s->time];
        cs = s->cell[s->time - 3];
    } else if (s->last13 >= 0) {
        ck = &s->ck[s->last13];
        cs = s->cell[0];
    }
    t = s->t;
    for (n = 0; n < frames; n++, lr += 2) {
        float g = smooth_run(&s->gin, s->sm_b) * t, go = smooth_run(&s->gout, s->sm_b);
        float a[2], c = -6.0f;
        a[0] = lr[0] * g;
        a[1] = lr[1] * g;
        if (ck)
            c -= 0.5f * (cell_run(ck, &cs[0], side_amp(s->drive * a[0]))
                       + cell_run(ck, &cs[1], side_amp(s->drive * a[1])));
        t = fexp2(0.166096405f * curve_l(s->curve, c));

        for (ch = 0; ch < 2; ch++) {
            const float *k = KP[ch];
            float f = clampf((float)biq_run(&s->lp, &s->lps[ch], PRE[ch] * a[ch]), -200.0f, 200.0f);
            double x, y;
            /* k0 is applied to b, the unfiltered signal */
            x = tube_clip(k[0] * PRE[ch] * a[ch]
                          + f * (k[1] + f * (k[2] + f * (k[3] + f * (k[4] + f * k[5])))));
            y = s->hp_g * (x - s->hpx[ch]) + s->hp_a * s->hpy[ch];
            s->hpx[ch] = x;
            s->hpy[ch] = y;
            for (j = 0; j < s->nsh; j++) y = biq_run(&s->sh[j], &s->shs[j][ch], y);
            lr[ch] = (float)y * go;
        }
    }
    s->t = t;
    for (ch = 0; ch < 2; ch++) {
        tiny0(&s->lps[ch].s1); tiny0(&s->lps[ch].s2);
        tiny0(&s->hpx[ch]); tiny0(&s->hpy[ch]);
        for (j = 0; j < s->nsh; j++) { tiny0(&s->shs[j][ch].s1); tiny0(&s->shs[j][ch].s2); }
    }
}

static const float tl_def[5] = { 4.0f, 64.0f, 22.0f, 73.0f, 0.0f };
static const float tl_slew[5] = { -1.0f, -1.0f, -1.0f, -1.0f, -1.0f };
static const char *const tl_names[5] = { "Time", "Input", "Threshold", "Output", "Gain Reduction" };
static const char *const tl_units[5] = { "", "dB", "", "dB", "dB" };

const sp_fx_vt sp_fx_fairchild = {
    0x504, "Model 670", 5, tl_def, tl_slew, tl_names, tl_units,
    tl_create, tl_destroy, tl_setup, tl_reset, tl_set_params, NULL, tl_process, tl_law
};
