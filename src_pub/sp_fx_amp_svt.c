/* sp_fx_amp_svt.c - Bass Amp (0x4fb): two-stage tube bass amplifier with tone
 * stack, selectable midrange, power stage and cabinet.
 *
 * Mono: both outputs are identical. The curves, the midrange tables and the
 * cabinet response come from the user's own data: without them the effect
 * passes the sound unchanged. The serial filter chain runs in double
 * precision (corners of a few Hz). */
/* Clean-room: written from a behaviour sheet and test measurements only, by an
 * author who had access neither to the original program nor to any earlier
 * version of this effect. */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "sp_fx.h"
#include "fmt_region.h"

#define PI 3.14159265358979323846

/* ------------------------------------------------------------ helpers */

static double db(double x) { return pow(10.0, x / 20.0); }

/* Continuous knob: 0..1, the top step (raw 127.5) reads as exactly 1. */
static double knob(float p)
{
    return p <= 0.0f ? 0.0 : p >= 0.99609375f ? 1.0 : (double)p;
}

static int choice(float p, int n)
{
    int i = (int)floorf(128.0f * p + 0.5f);
    return i < 0 ? 0 : i >= n ? n - 1 : i;
}

/* Mono input. The magnitude test is done on the bits (it must survive
 * -ffast-math): a NaN or infinity must never reach a table index. */
static double mono_in(const float *lr)
{
    float x = 0.5f * (lr[0] + lr[1]);
    uint32_t b, a;
    memcpy(&b, &x, sizeof b);
    a = b & 0x7fffffffu;
    if (a > 0x42800000u) /* above 64 */
        x = a >= 0x7f800000u ? 0.0f : (b >> 31) ? -64.0f : 64.0f;
    return x;
}

/* Remove vanishing filter states (no denormal arithmetic after a sound). */
static void flush_states(double *z, int n)
{
    int i;
    for (i = 0; i < n; i++)
        if (fabs(z[i]) < 1e-30) z[i] = 0.0;
}

/* ------------------------------------------------- second-order sections */

typedef struct { double b0, b1, b2, a1, a2; } biquad;

/* (n0 + n1 s + n2 s^2) / (d0 + d1 s + d2 s^2), s = k (1-z^-1)/(1+z^-1) */
static void bq_bilinear(biquad *q, double n0, double n1, double n2,
                        double d0, double d1, double d2, double k)
{
    double k2 = k * k, g = 1.0 / (d0 + d1 * k + d2 * k2);
    q->b0 = g * (n0 + n1 * k + n2 * k2);
    q->b1 = g * 2.0 * (n0 - n2 * k2);
    q->b2 = g * (n0 - n1 * k + n2 * k2);
    q->a1 = g * 2.0 * (d0 - d2 * k2);
    q->a2 = g * (d0 - d1 * k + d2 * k2);
}

/* Peaking equalizer of the Audio EQ Cookbook. */
static void bq_peak(biquad *q, double f, double Q, double gain_db, double fs)
{
    double w = 2.0 * PI * f / fs, al = sin(w) / (2.0 * Q);
    double A = pow(10.0, gain_db / 40.0), g = 1.0 / (1.0 + al / A);
    q->b0 = g * (1.0 + al * A);
    q->b1 = q->a1 = g * -2.0 * cos(w);
    q->b2 = g * (1.0 - al * A);
    q->a2 = g * (1.0 - al / A);
}

/* Analog pulsation that the bilinear transform puts at exactly f Hz. */
static double warped(double f, double fs) { return 2.0 * fs * tan(PI * f / fs); }

/* Transposed direct form II, in place; z holds two states. */
static void bq_run(const biquad *q, double *z, double *x, int n)
{
    const double b0 = q->b0, b1 = q->b1, b2 = q->b2, a1 = q->a1, a2 = q->a2;
    double z0 = z[0], z1 = z[1];
    int i;
    for (i = 0; i < n; i++) {
        const double u = x[i], y = b0 * u + z0;
        z0 = b1 * u - a1 * y + z1;
        z1 = b2 * u - a2 * y;
        x[i] = y;
    }
    z[0] = z0; z[1] = z1;
}

/* First-order section (b2 = a2 = 0); z holds one state. */
static void o1_run(const biquad *q, double *z, double *x, int n)
{
    const double b0 = q->b0, b1 = q->b1, a1 = q->a1;
    double z0 = z[0];
    int i;
    for (i = 0; i < n; i++) {
        const double u = x[i], y = b0 * u + z0;
        z0 = b1 * u - a1 * y;
        x[i] = y;
    }
    z[0] = z0;
}

/* (n0 + n1 s) / (d0 + d1 s) */
static void o1_bilinear(biquad *q, double n0, double n1, double d0, double d1, double k)
{
    double g = 1.0 / (d0 + d1 * k);
    q->b0 = g * (n0 + n1 * k);
    q->b1 = g * (n0 - n1 * k);
    q->a1 = g * (d0 - d1 * k);
    q->b2 = q->a2 = 0.0;
}

/* ------------------------------------------------------ tabulated curves */

typedef struct {
    const float *t;
    int n;
    double x0, x1, inv, lo, hi; /* range, points per unit, outer slopes */
} curve;

static void curve_init(curve *c, const float *t, int n, double x0, double x1,
                       double lo, double hi)
{
    c->t = t; c->n = n; c->x0 = x0; c->x1 = x1;
    c->inv = (n - 1) / (x1 - x0); c->lo = lo; c->hi = hi;
}

/* x[i] = curve(gain x[i]) */
static void curve_run(const curve *c, double gain, double *x, int n)
{
    const float *t = c->t;
    const double x0 = c->x0, x1 = c->x1, inv = c->inv;
    const int last = c->n - 2;
    int i;
    for (i = 0; i < n; i++) {
        const double u = gain * x[i];
        if (u >= x1) {
            x[i] = t[last + 1] + c->hi * (u - x1);
        } else if (u <= x0) {
            x[i] = t[0] + c->lo * (u - x0);
        } else {
            const double f = (u - x0) * inv;
            int k = (int)f;
            if (k > last) k = last;
            x[i] = t[k] + (f - k) * ((double)t[k + 1] - t[k]);
        }
    }
}

/* ------------------------------------------------- zero-latency convolution
 *
 * 1024 taps: the first 64 run as a direct FIR, the 15 other groups of 64 as
 * uniform frequency-domain partitions, whose sum is computed as soon as 64
 * input frames are complete. One transform pair per 64 frames, always.
 *
 * The 128-point real products use the right-angle form: a real polynomial of
 * degree < 128 modulo x^64 = i is 64 complex values; after a rotation by
 * exp(i pi n / 128) a plain 64-point complex FFT diagonalizes the product.
 * The inverse gives samples 0..63 in the real part and 64..127 in the
 * imaginary part, and no reordering is needed anywhere. */

#define CP 64
#define CN 15
#define CTAPS (CP * (CN + 1))

typedef struct {
    float head[CP];                 /* first taps, time reversed */
    float hr[CN][CP], hi[CN][CP];   /* spectra of the other taps */
    float wc[CP], ws[CP];           /* exp(2 i pi n / 64) */
    float tc[CP], ts[CP];           /* exp(i pi n / 128) */
} conv_ir;

typedef struct {
    float in[2 * CP];               /* previous and current input block */
    float tail[CP], ov[CP];         /* partition output, overlap */
    float xr[CN][CP], xi[CN][CP];   /* spectra of the last input blocks */
    int pos, slot;
} conv_st;

#if defined(__GNUC__) && !defined(SP_FX_NO_VEC)
/* Generic 4-float vectors (NEON on ARM), loadable from any float address. */
typedef float v4 __attribute__((vector_size(16), aligned(4), may_alias));

static float dot_head(const float *a, const float *b)
{
    v4 s0 = {0, 0, 0, 0}, s1 = s0, s2 = s0, s3 = s0;
    int i;
    for (i = 0; i < CP; i += 16) {
        s0 += *(const v4 *)(a + i) * *(const v4 *)(b + i);
        s1 += *(const v4 *)(a + i + 4) * *(const v4 *)(b + i + 4);
        s2 += *(const v4 *)(a + i + 8) * *(const v4 *)(b + i + 8);
        s3 += *(const v4 *)(a + i + 12) * *(const v4 *)(b + i + 12);
    }
    s0 = (s0 + s1) + (s2 + s3);
    return (s0[0] + s0[1]) + (s0[2] + s0[3]);
}

static void cmac(float *yr, float *yi, const float *ar, const float *ai,
                 const float *br, const float *bi)
{
    int i;
    for (i = 0; i < CP; i += 4) {
        const v4 pr = *(const v4 *)(ar + i), pi = *(const v4 *)(ai + i);
        const v4 qr = *(const v4 *)(br + i), qi = *(const v4 *)(bi + i);
        *(v4 *)(yr + i) += pr * qr - pi * qi;
        *(v4 *)(yi + i) += pr * qi + pi * qr;
    }
}
#else
static float dot_head(const float *a, const float *b)
{
    float s = 0.0f;
    int i;
    for (i = 0; i < CP; i++) s += a[i] * b[i];
    return s;
}

static void cmac(float *yr, float *yi, const float *ar, const float *ai,
                 const float *br, const float *bi)
{
    int i;
    for (i = 0; i < CP; i++) {
        yr[i] += ar[i] * br[i] - ai[i] * bi[i];
        yi[i] += ar[i] * bi[i] + ai[i] * br[i];
    }
}
#endif

/* Radix-4, decimation in frequency: natural order in, digit-reversed out. */
static void fft_fwd(const conv_ir *h, float *re, float *im)
{
    int q, s, j;
    for (q = CP / 4; q >= 1; q >>= 2) {
        const int st = CP / 4 / q;
        for (j = 0; j < q; j++) {
            const float c1 = h->wc[j * st], s1 = -h->ws[j * st];
            const float c2 = h->wc[2 * j * st], s2 = -h->ws[2 * j * st];
            const float c3 = h->wc[3 * j * st], s3 = -h->ws[3 * j * st];
            for (s = j; s < CP; s += 4 * q) {
                float *r = re + s, *m = im + s;
                const float t0r = r[0] + r[2 * q], t0i = m[0] + m[2 * q];
                const float t1r = r[0] - r[2 * q], t1i = m[0] - m[2 * q];
                const float t2r = r[q] + r[3 * q], t2i = m[q] + m[3 * q];
                const float t3r = m[q] - m[3 * q], t3i = r[3 * q] - r[q];
                const float ar = t1r + t3r, ai = t1i + t3i;
                const float br = t0r - t2r, bi = t0i - t2i;
                const float cr = t1r - t3r, ci = t1i - t3i;
                r[0] = t0r + t2r;             m[0] = t0i + t2i;
                r[q] = ar * c1 - ai * s1;     m[q] = ar * s1 + ai * c1;
                r[2 * q] = br * c2 - bi * s2; m[2 * q] = br * s2 + bi * c2;
                r[3 * q] = cr * c3 - ci * s3; m[3 * q] = cr * s3 + ci * c3;
            }
        }
    }
}

/* Exact inverse of fft_fwd, times 64. */
static void fft_inv(const conv_ir *h, float *re, float *im)
{
    int q, s, j;
    for (q = 1; q <= CP / 4; q <<= 2) {
        const int st = CP / 4 / q;
        for (j = 0; j < q; j++) {
            const float c1 = h->wc[j * st], s1 = h->ws[j * st];
            const float c2 = h->wc[2 * j * st], s2 = h->ws[2 * j * st];
            const float c3 = h->wc[3 * j * st], s3 = h->ws[3 * j * st];
            for (s = j; s < CP; s += 4 * q) {
                float *r = re + s, *m = im + s;
                const float ar = r[q] * c1 - m[q] * s1, ai = r[q] * s1 + m[q] * c1;
                const float br = r[2 * q] * c2 - m[2 * q] * s2, bi = r[2 * q] * s2 + m[2 * q] * c2;
                const float cr = r[3 * q] * c3 - m[3 * q] * s3, ci = r[3 * q] * s3 + m[3 * q] * c3;
                const float t0r = r[0] + br, t0i = m[0] + bi;
                const float t2r = r[0] - br, t2i = m[0] - bi;
                const float t1r = ar + cr, t1i = ai + ci;
                const float t3r = ci - ai, t3i = ar - cr; /* i (y1 - y3) */
                r[0] = t0r + t1r;     m[0] = t0i + t1i;
                r[2 * q] = t0r - t1r; m[2 * q] = t0i - t1i;
                r[q] = t2r + t3r;     m[q] = t2i + t3i;
                r[3 * q] = t2r - t3r; m[3 * q] = t2i - t3i;
            }
        }
    }
}

/* Cabinet response at rate fs from its 1024 values at 44100 Hz: windowed-sinc
 * interpolation, 16 zero crossings a side, gain 44100/fs, first 1024 values.
 * (fs is never below 44100, so no anti-aliasing filter is needed.) */
static void ir_prepare(conv_ir *h, const float *src, double fs)
{
    float t[CTAPS];
    const double step = 44100.0 / fs;
    int i, k, p;
    if (fabs(fs - 44100.0) < 0.5) {
        memcpy(t, src, sizeof t);
    } else {
        for (i = 0; i < CTAPS; i++) {
            const double x = i * step;
            const int c = (int)x;
            double s = 0.0;
            for (k = c - 16; k <= c + 17; k++) {
                const double d = x - k;
                if (k < 0 || k >= CTAPS || fabs(d) >= 16.0) continue;
                s += src[k] * (fabs(d) < 1e-9 ? 1.0
                     : sin(PI * d) / (PI * d) * (0.5 + 0.5 * cos(PI * d / 16.0)));
            }
            t[i] = (float)(s * step);
        }
    }
    for (i = 0; i < CP; i++) {
        h->wc[i] = (float)cos(2.0 * PI * i / CP);
        h->ws[i] = (float)sin(2.0 * PI * i / CP);
        h->tc[i] = (float)cos(PI * i / (2 * CP));
        h->ts[i] = (float)sin(PI * i / (2 * CP));
        h->head[CP - 1 - i] = t[i];
    }
    for (p = 0; p < CN; p++) {
        for (i = 0; i < CP; i++) {
            const float v = t[CP * (p + 1) + i] / CP; /* undoes the FFT gain */
            h->hr[p][i] = v * h->tc[i];
            h->hi[p][i] = v * h->ts[i];
        }
        fft_fwd(h, h->hr[p], h->hi[p]);
    }
}

/* A block of 64 inputs is complete: prepare the tail of the next 64 outputs. */
static void conv_step(conv_st *c, const conv_ir *h)
{
    float yr[CP], yi[CP], *xr, *xi;
    const float *in = c->in + CP;
    int i, p, s;
    c->slot = s = c->slot ? c->slot - 1 : CN - 1;
    xr = c->xr[s]; xi = c->xi[s];
    for (i = 0; i < CP; i++) {
        xr[i] = in[i] * h->tc[i];
        xi[i] = in[i] * h->ts[i];
    }
    fft_fwd(h, xr, xi);
    memset(yr, 0, sizeof yr);
    memset(yi, 0, sizeof yi);
    for (p = 0; p < CN; p++) {
        cmac(yr, yi, c->xr[s], c->xi[s], h->hr[p], h->hi[p]);
        if (++s == CN) s = 0;
    }
    fft_inv(h, yr, yi);
    for (i = 0; i < CP; i++) {
        c->tail[i] = yr[i] * h->tc[i] + yi[i] * h->ts[i] + c->ov[i];
        c->ov[i] = yi[i] * h->tc[i] - yr[i] * h->ts[i];
    }
    memcpy(c->in, c->in + CP, CP * sizeof(float));
    c->pos = 0;
}

/* y = h * x; x is not modified. */
static void conv_run(conv_st *c, const conv_ir *h, const float *x, float *y, int n)
{
    while (n > 0) {
        const int pos = c->pos;
        const int m = n < CP - pos ? n : CP - pos;
        int i;
        for (i = 0; i < m; i++) {
            c->in[CP + pos + i] = fabsf(x[i]) < 1e-20f ? 0.0f : x[i];
            y[i] = dot_head(c->in + pos + i + 1, h->head) + c->tail[pos + i];
        }
        c->pos = pos + m;
        if (c->pos == CP) conv_step(c, h);
        x += m; y += m; n -= m;
    }
}

/* ---------------------------------------------------------------- state */

enum { P_GAIN, P_ULTRA, P_BASS, P_MID, P_MFREQ, P_TREBLE, P_VOLUME, P_MIX, NPAR };

#define N123 1001
#define N4 1201
#define DLINE 256          /* dry delay line, > 89 + SP_FX_BLOCK frames */

/* Filter states, in one array so that they are cleared and flushed at once. */
enum {
    Z_HP1 = 0, Z_LO = 1, Z_HI = 3, Z_HP2 = 4, Z_TONE = 5, Z_MID = 9,
    Z_HP27 = 11, Z_HP25 = 13, NZ = 14
};

typedef struct {
    int ok;                /* user data present */
    double fs;
    float t1[N123], t2[N123], t3[N123], t4[N4], mid[20][7][2], cab[CTAPS];
    curve c1, c2, c3, c4;

    biquad hp1, lo_on, hi_on, lo, hi, hp2, peak, hp27, hp25;
    double tone_m[5][5];   /* bilinear expansion of s'^k */
    double tb[5], ta[5];
    double gain, volume;
    float wet, dry;
    double z[NZ];

    float dline[DLINE];
    unsigned dpos, dlen;

    conv_ir ir;
    conv_st cv;
} bass;

/* ---------------------------------------------------------- coefficients */

/* tone_m[k][m]: z^-m coefficient of (K (1-z^-1))^k (1+z^-1)^(4-k). */
static void tone_matrix(double m[5][5], double K)
{
    int k, i, j;
    for (k = 0; k < 5; k++) {
        double p[5] = {1, 0, 0, 0, 0};
        for (i = 0; i < 4; i++) {
            const double c = i < k ? -1.0 : 1.0, g = i < k ? K : 1.0;
            for (j = 4; j > 0; j--) p[j] = g * (p[j] + c * p[j - 1]);
            p[0] *= g;
        }
        memcpy(m[k], p, sizeof p);
    }
}

static double pot(double v)
{
    const double q = 1.0 - pow(v, 3.321928);
    return q < 0.01 ? 0.01 : q > 0.99 ? 0.99 : q;
}

static void tone_set(bass *s, double treble, double low)
{
    const double t = pot(treble), b = pot(low), bb = b * b, tt = t * t;
    const double tb = t * b, tbb = t * bb, ttb = tt * b, ttbb = tt * bb;
    double n[5], d[5], x[5], y[5], g;
    int i, k;
    n[0] = 0.543211097 - 0.531517707 * b;
    n[1] = 17.3241296 - 11.7590173 * b - 4.9092475 * bb - 14.4373959 * t + 14.1266104 * tb;
    n[2] = 40.7397856 + 133.496436 * b - 164.779049 * bb + 11.6661546 * t - 154.712813 * tb
         + 135.112609 * tbb - 47.3722558 * tt + 46.3525008 * ttb;
    n[3] = 84.576488 + 526.713574 * b - 602.832413 * bb - 20.503391 * t - 261.510447 * tb
         + 279.963499 * tbb - 64.073097 * tt - 233.575556 * ttb + 291.241343 * ttbb;
    n[4] = 531.409732 * (b - bb) - 128.826602 * (tb - tbb) - 402.58313 * (ttb - ttbb);
    d[0] = 1.0 + 0.493036555 * b - 0.681599863 * bb;
    d[1] = 49.4003232 + 59.9641827 * b - 81.2203862 * bb - 26.5778736 * t - 13.1038632 * tb
         + 18.115475 * tbb;
    d[2] = 429.079735 + 1230.89232 * b - 1606.01914 * bb - 240.083349 * t - 832.919274 * tb
         + 1105.83448 * tbb - 87.2078204 * tt - 42.9966433 * ttb + 59.4408384 * ttbb;
    d[3] = 173.056134 + 3171.08178 * b - 3326.8323 * bb + 1024.2702 * t + 570.406838 * tb
         - 1492.25002 * tbb - 1078.15326 * tt - 2837.84603 * ttb + 3808.18397 * ttbb;
    d[4] = 1087.34373 * (b - bb) + 6435.67932 * (tb - tbb) - 6774.23655 * (ttb - ttbb);
    for (i = 0; i < 5; i++) {
        x[i] = y[i] = 0.0;
        for (k = 0; k < 5; k++) {
            x[i] += n[k] * s->tone_m[k][i];
            y[i] += d[k] * s->tone_m[k][i];
        }
    }
    g = 1.0 / y[0];
    for (i = 0; i < 5; i++) { s->tb[i] = g * x[i]; s->ta[i] = g * y[i]; }
}

/* Seven (abscissa, value) pairs, linear in between, held at the ends. */
static double pairs_at(float t[7][2], double x)
{
    int i;
    if (x <= t[0][0]) return t[0][1];
    for (i = 1; i < 7; i++)
        if (x < t[i][0])
            return t[i - 1][1] + (x - t[i - 1][0]) * ((double)t[i][1] - t[i - 1][1])
                                 / ((double)t[i][0] - t[i - 1][0]);
    return t[6][1];
}

static void mid_set(bass *s, double v, int sel)
{
    const int j = 4 - sel;
    const double g = pairs_at(s->mid[j], v), f = pairs_at(s->mid[5 + j], v);
    const double lo = pairs_at(s->mid[10 + j], v), hi = pairs_at(s->mid[15 + j], v);
    bq_peak(&s->peak, f, f / (hi - lo), g, s->fs);
}

/* ------------------------------------------------------------ processing */

static void tone_run(const bass *s, double *z, double *x, int n)
{
    const double *b = s->tb, *a = s->ta;
    double z0 = z[0], z1 = z[1], z2 = z[2], z3 = z[3];
    int i;
    for (i = 0; i < n; i++) {
        const double u = x[i], y = b[0] * u + z0;
        z0 = b[1] * u - a[1] * y + z1;
        z1 = b[2] * u - a[2] * y + z2;
        z2 = b[3] * u - a[3] * y + z3;
        z3 = b[4] * u - a[4] * y;
        x[i] = y;
    }
    z[0] = z0; z[1] = z1; z[2] = z2; z[3] = z3;
}

static void bass_process(void *st, float *lr, int n)
{
    bass *s = (bass *)st;
    double x[SP_FX_BLOCK];
    float w[SP_FX_BLOCK], y[SP_FX_BLOCK];
    const unsigned dpos = s->dpos;
    int i;

    if (!s->ok) return;

    for (i = 0; i < n; i++) {
        x[i] = mono_in(lr + 2 * i);
        s->dline[(dpos + (unsigned)i) & (DLINE - 1)] = (float)x[i];
    }
    s->dpos = dpos + (unsigned)n;

    curve_run(&s->c1, 1.99526231, x, n);             /* first stage, 6 dB */
    o1_run(&s->hp1, s->z + Z_HP1, x, n);
    bq_run(&s->lo, s->z + Z_LO, x, n);
    o1_run(&s->hi, s->z + Z_HI, x, n);
    curve_run(&s->c2, s->gain, x, n);                /* second stage */
    o1_run(&s->hp2, s->z + Z_HP2, x, n);
    tone_run(s, s->z + Z_TONE, x, n);
    bq_run(&s->peak, s->z + Z_MID, x, n);
    curve_run(&s->c3, 1.0, x, n);
    bq_run(&s->hp27, s->z + Z_HP27, x, n);
    curve_run(&s->c4, s->volume, x, n);              /* power stage */
    for (i = 0; i < n; i++) x[i] = 1.99526231 * x[i] + 1.592006;
    o1_run(&s->hp25, s->z + Z_HP25, x, n);
    flush_states(s->z, NZ);

    for (i = 0; i < n; i++) w[i] = (float)x[i];
    conv_run(&s->cv, &s->ir, w, y, n);
    for (i = 0; i < n; i++) {
        const float d = s->dline[(dpos + (unsigned)i - s->dlen) & (DLINE - 1)];
        lr[2 * i] = lr[2 * i + 1] = s->dry * d - s->wet * y[i];
    }
}

/* ------------------------------------------------------------- interface */

static void *bass_create(void)
{
    bass *s = (bass *)calloc(1, sizeof *s);
    if (!s) return NULL;
    s->ok = fmt_st3_vpa_f32(0x8b68e0, 0xa9b35b41u, s->t1, N123) == 0
         && fmt_st3_vpa_f32(0x8b7890, 0xb1d27b19u, s->t2, N123) == 0
         && fmt_st3_vpa_f32(0x8b8840, 0xa38a129fu, s->t3, N123) == 0
         && fmt_st3_vpa_f32(0x8d35d0, 0x7b5516fbu, s->t4, N4) == 0
         && fmt_st3_vpa_f32(0x8e5e58, 0x79f859a3u, &s->mid[0][0][0], 280) == 0
         && fmt_st3_vpa_f32(0x818270, 0x4a116c08u, s->cab, CTAPS) == 0;
    curve_init(&s->c1, s->t1, N123, -4.3935, 5.7065, 0.0, 0.07);
    curve_init(&s->c2, s->t2, N123, -6.0755, 8.4245, 0.0, 0.88);
    curve_init(&s->c3, s->t3, N123, -126.754, -125.754, 0.5, 0.98);
    curve_init(&s->c4, s->t4, N4, -30.0, 30.0, 0.0, 0.0);
    return s;
}

static void bass_destroy(void *st) { free(st); }

static void bass_setup(void *st, float fsf, uint32_t mode)
{
    bass *s = (bass *)st;
    const double fs = fsf, k = 2.0 * fs;
    double w, al, g;
    (void)mode;
    s->fs = fs;
    if (!s->ok) return;

    o1_bilinear(&s->hp1, 0.0, 1.0, 2.0 * PI * 1.59, 1.0, k);
    bq_bilinear(&s->lo_on, 0.600873030, 1.52501570e-4, 6.42426975e-8,
                1.0, 1.23548676e-3, 1.60317898e-7, k);
    w = warped(3850.0, fs);
    o1_bilinear(&s->hi_on, w, db(10.0), w, 1.0, k);
    o1_bilinear(&s->hp2, 0.0, 1.0, 2.0 * PI, 1.0, k);
    w = 2.0 * PI * 27.0 / fs;                        /* RBJ high-pass, Q 3 */
    al = sin(w) / 6.0;
    g = 1.0 / (1.0 + al);
    s->hp27.b0 = s->hp27.b2 = g * 0.5 * (1.0 + cos(w));
    s->hp27.b1 = -g * (1.0 + cos(w));
    s->hp27.a1 = -g * 2.0 * cos(w);
    s->hp27.a2 = g * (1.0 - al);
    o1_bilinear(&s->hp25, 0.0, 1.0 / 73.0, warped(25.0, fs), 1.0, k);
    tone_matrix(s->tone_m, k / (2000.0 * PI));
    s->dlen = (unsigned)(41.0 * fs / 44100.0 + 1e-6);
    ir_prepare(&s->ir, s->cab, fs);
}

static void bass_reset(void *st)
{
    bass *s = (bass *)st;
    memset(s->z, 0, sizeof s->z);
    memset(s->dline, 0, sizeof s->dline);
    memset(&s->cv, 0, sizeof s->cv);
    s->dpos = 0;
}

static void bass_set_params(void *st, const float *p, uint32_t ch)
{
    static const biquad lo_off = { 0.407380253, 0, 0, 0, 0 }, unity = { 1, 0, 0, 0, 0 };
    bass *s = (bass *)st;
    if (!s->ok) return;
    if (ch & (1u << P_GAIN)) s->gain = pow(knob(p[P_GAIN]), 3.321928);
    if (ch & (1u << P_ULTRA)) {
        const int u = choice(p[P_ULTRA], 4);
        s->hi = (u & 1) ? s->hi_on : unity;
        s->lo = (u & 2) ? s->lo_on : lo_off;
    }
    if (ch & (1u << P_BASS | 1u << P_TREBLE))
        tone_set(s, knob(p[P_TREBLE]), knob(p[P_BASS]));
    if (ch & (1u << P_MID | 1u << P_MFREQ))
        mid_set(s, knob(p[P_MID]), choice(p[P_MFREQ], 5));
    if (ch & (1u << P_VOLUME))
        s->volume = 30.0 * db(-16.9195404) * knob(p[P_VOLUME]);
    if (ch & (1u << P_MIX)) {
        const double v = knob(p[P_MIX]);
        s->wet = (float)(v * v);
        s->dry = (float)(1.0 - v * v);
    }
}

static float bass_law(int idx, float p)
{
    if (idx == P_ULTRA) return (float)choice(p, 4);
    if (idx == P_MFREQ) return (float)choice(p, 5);
    return (float)(10.0 * knob(p));
}

static const float bass_def[NPAR] = { 67, 0, 64, 64, 2, 73, 63, 128 };
static const float bass_slew[NPAR] = {
    0.0002f, -1.0f, 0.0002f, 0.0002f, -1.0f, 0.0002f, 0.0002f, 0.0002f
};
static const char *const bass_names[NPAR] = {
    "Gain", "Ultra", "Bass", "Mid", "Mid Freq", "Treble", "Volume", "Mix"
};
static const char *const bass_units[NPAR] = { "", "", "", "", "", "", "", "" };

extern const sp_fx_vt sp_fx_amp_svt;
const sp_fx_vt sp_fx_amp_svt = {
    0x4fb, "SVT Classic", NPAR, bass_def, bass_slew, bass_names, bass_units,
    bass_create, bass_destroy, bass_setup, bass_reset, bass_set_params, NULL,
    bass_process, bass_law
};
