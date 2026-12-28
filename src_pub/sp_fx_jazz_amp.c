/* sp_fx_jazz_amp.c - Jazz Amp 120 (0x4fa): transistor amplifier with a diode
 * clipper, spring reverb, vibrato and chorus.
 *
 * Mono input; the right channel differs from the left one only when the
 * vibrato or the chorus is on. The curves and the cabinet response come from
 * the user's own data: without them the effect passes the sound unchanged.
 * The serial filter chain runs in double precision (corners of a few Hz). */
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

enum { P_DIST, P_REVERB, P_TREBLE, P_MID, P_BASS, P_VSPEED, P_VDEPTH, P_SWITCH, NPAR };
enum { SW_OFF, SW_VIBRATO, SW_CHORUS };

#define N1 881
#define N2 1121
#define N3 1121
#define NDIODE 50          /* half of the odd 101-point diode table */
#define VLINE 512          /* vibrato line, > 2.95 ms at 96 kHz */
#define NCOMB 4

/* Filter states, in one array so that they are cleared and flushed at once. */
enum {
    Z_IN = 0, Z_PRE = 1, Z_TONE = 3, Z_CLIP = 8, Z_HP3 = 11, Z_SHELF = 13,
    Z_POST = 14, Z_NOTCH = 15, Z_MHP = 17, Z_MOUT = 18, Z_SBAND = 20,
    Z_SBELL = 22, NZ = 24
};

typedef struct {
    int ok;                /* user data present */
    double fs;
    float t1[N1], t2[N2], t3[N3], cab[CTAPS];
    curve c1, c2, c3;

    biquad in, pre, hp3, shelf, post, notch, mhp, mout, sband, sbell;
    double tone_m[6][6];   /* bilinear expansion of s'^k */
    double tb[6], ta[6];

    /* diode clipper, scaled by 2 fs */
    double mq[3][3], mu[3], mi[3], cy[3], du;
    int32_t wbits[64];     /* warped abscissas as float bits, for the search */
    double wabs[NDIODE + 1], cur[NDIODE + 1], slope[NDIODE + 1];

    double z[NZ];

    float *comb_mem, *comb[NCOMB];
    int comb_d[NCOMB], comb_pos[NCOMB];
    float comb_g[NCOMB], spring_gain;
    int spring_age;        /* frames since the spring started, saturated */

    float vline[VLINE];
    unsigned vpos;
    uint32_t phase, inc_vib, inc_cho;
    float vib_center, vib_depth;
    float vib_ms[51];      /* delay table, in frames */
    int sw;

    conv_ir ir;
    conv_st cl, cr;
    int r_on, r_left;      /* right convolution running; frames it still needs */
} jazz;

/* Delay of the vibrato / chorus against its control position, ms. */
static const float vib_table[51] = {
    1.137778f, 1.141886f, 1.153714f, 1.172697f, 1.198445f, 1.230668f, 1.269108f, 1.313471f, 1.363347f, 1.418115f,
    1.476842f, 1.538154f, 1.600123f, 1.660224f, 1.716707f, 1.769101f, 1.817148f, 1.860769f, 1.900071f, 1.935345f,
    1.967052f, 1.995813f, 2.022386f, 2.047655f, 2.072613f, 2.098361f, 2.125885f, 2.155351f, 2.186703f, 2.219874f,
    2.254791f, 2.291364f, 2.329488f, 2.369035f, 2.409859f, 2.451785f, 2.494609f, 2.538094f, 2.581964f, 2.625856f,
    2.669304f, 2.711785f, 2.752721f, 2.791481f, 2.827389f, 2.859733f, 2.887777f, 2.910780f, 2.928020f, 2.938809f,
    2.942529f
};

/* ---------------------------------------------------------- coefficients */

/* tone_m[k][m]: z^-m coefficient of (K (1-z^-1))^k (1+z^-1)^(5-k). */
static void tone_matrix(double m[6][6], double K)
{
    int k, i, j;
    for (k = 0; k < 6; k++) {
        double p[6] = {1, 0, 0, 0, 0, 0};
        for (i = 0; i < 5; i++) {
            const double c = i < k ? -1.0 : 1.0, g = i < k ? K : 1.0;
            for (j = 5; j > 0; j--) p[j] = g * (p[j] + c * p[j - 1]);
            p[0] *= g;
        }
        memcpy(m[k], p, sizeof p);
    }
}

static void tone_set(jazz *s, double t, double m, double v4)
{
    const double l = pow(v4, 3.3219281), tl = t * l, tm = t * m, ml = m * l, tt = t * t;
    const double tml = tm * l, ttl = tt * l, ttm = tt * m, ttml = ttm * l;
    double n[6], d[6], b[6], a[6], g;
    int i, k;
    n[0] = n[1] = 0.0;
    n[2] = 154.244305 + 38561.0773 * l + 2424.91203 * m + 70.4097455 * t;
    n[3] = 158.205626 + 39551.4074 * l + 2812.46411 * m + 113874.605 * ml + 5752.16639 * t;
    n[4] = 37.9742708 + 9493.56793 * l + 955.97028 * m + 110658.865 * ml + 4737.96061 * t
         + 267820.801 * tl;
    n[5] = 96.3612886 * m + 24090.3228 * ml + 688.294929 * t + 172073.734 * tl;
    d[0] = 1.0;
    d[1] = 392.043784 + 257.846218 * l + 13.2669457 * m + 128.805299 * t;
    d[2] = 27734.3987 + 54828.3858 * l + 2912.32357 * m + 761.444973 * ml + 11873.6802 * t
         + 16560.4555 * tl + 1042.79282 * tm - 30.3489393 * tt;
    d[3] = 27656.0829 + 1328265.56 * l + 3294.0131 * m + 136728.993 * ml + 11851.6175 * t
         + 560717.395 * tl + 1013.20145 * tm + 48904.6341 * tml - 2790.20437 * tt
         - 3909.11663 * ttl - 245.988206 * ttm;
    d[4] = 7909.45241 + 1057504.18 * l + 1093.50301 * m + 128988.443 * ml + 3387.01168 * t
         + 450944.388 * tl + 248.217545 * tm + 38347.4211 * tml - 2109.66024 * tt
         - 131804.391 * ttl - 204.222414 * ttm - 11544.0001 * ttml;
    d[5] = 690.689886 + 172672.476 * l + 108.415378 * m + 27103.8453 * ml + 297.198765 * t
         + 74299.6884 * tl + 17.8007314 * tm + 4450.18278 * tml - 297.050207 * tt
         - 74262.5525 * ttl - 29.6678829 * ttm - 7416.97129 * ttml;
    for (i = 0; i < 6; i++) {
        b[i] = a[i] = 0.0;
        for (k = 0; k < 6; k++) {
            b[i] += n[k] * s->tone_m[k][i];
            a[i] += d[k] * s->tone_m[k][i];
        }
    }
    g = 1.0 / a[0];
    for (i = 0; i < 6; i++) { s->tb[i] = g * b[i]; s->ta[i] = g * a[i]; }
}

/* Trapezoidal rule with q = X + X'/(2 fs):
 *   X = M (q + (B u + E i)/(2 fs)),  M = (I - A/(2 fs))^-1,  q <- 2 X - q.
 * X1 = v - g i(X1) is solved by reading i against the warped abscissa
 * V + g i(V), rebuilt here (51 points) when the distortion moves. */
static void clip_set(jazz *s, double v0)
{
    const double k = pow(v0, 0.30103), r = 1.0 / (0.8729441 * k - 1.1455487);
    const double e = 1.0227572 - 0.97774917 * k, h = 1.2012502 - 0.83246607 * k;
    const double T = 1.0 / (2.0 * s->fs);
    const double A[3][3] = {
        { r * 91920.67 * e, r * 74740.58, r * 39506.332 * e },
        { r * -27.948559, r * 87.29441, r * -12.011934 },
        { r * 3.5340822 * h, r * -1.2011935, r * 10.446221 * (1.1534873 - 0.86693627 * k) }
    };
    const double B[3] = { r * 279039.16 * (0.8645164 * k - 1.1567161), r * -7.243921,
                          r * -0.38289875 * e };
    double p[3][3], det, g;
    int i, j;
    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++) p[i][j] = (i == j ? 1.0 : 0.0) - T * A[i][j];
    det = p[0][0] * (p[1][1] * p[2][2] - p[1][2] * p[2][1])
        - p[0][1] * (p[1][0] * p[2][2] - p[1][2] * p[2][0])
        + p[0][2] * (p[1][0] * p[2][1] - p[1][1] * p[2][0]);
    det = 1.0 / det;
    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++) {
            const int a = (j + 1) % 3, b = (j + 2) % 3, c = (i + 1) % 3, d = (i + 2) % 3;
            s->mq[i][j] = det * (p[a][c] * p[b][d] - p[a][d] * p[b][c]);
        }
    for (i = 0; i < 3; i++) {
        s->mu[i] = T * (s->mq[i][0] * B[0] + s->mq[i][1] * B[1] + s->mq[i][2] * B[2]);
        s->mi[i] = T * 1e10 * s->mq[i][0];
    }
    s->cy[0] = r * 0.34990913 * h;
    s->cy[1] = r * -0.11893004;
    s->cy[2] = r * 0.56571096 * (0.8840358 * k - 1.1311759);
    s->du = -0.037910767 * r * e;

    g = s->mi[0];
    for (i = 0; i <= NDIODE; i++) {
        const float w = (float)(0.014 * i + g * s->cur[i]);
        s->wabs[i] = w;
        memcpy(&s->wbits[i], &w, sizeof w);
    }
    for (i = 0; i < NDIODE; i++)
        s->slope[i] = (s->cur[i + 1] - s->cur[i]) / (s->wabs[i + 1] - s->wabs[i]);
    s->slope[NDIODE] = 0.0; /* constant current beyond the table */
}

/* ------------------------------------------------------------ processing */

static void tone_run(const jazz *s, double *z, double *x, int n)
{
    const double *b = s->tb, *a = s->ta;
    double z0 = z[0], z1 = z[1], z2 = z[2], z3 = z[3], z4 = z[4];
    int i;
    for (i = 0; i < n; i++) {
        const double u = x[i], y = b[0] * u + z0;
        z0 = b[1] * u - a[1] * y + z1;
        z1 = b[2] * u - a[2] * y + z2;
        z2 = b[3] * u - a[3] * y + z3;
        z3 = b[4] * u - a[4] * y + z4;
        z4 = b[5] * u - a[5] * y;
        x[i] = y;
    }
    z[0] = z0; z[1] = z1; z[2] = z2; z[3] = z3; z[4] = z4;
}

static void clip_run(const jazz *s, double *z, double *x, int n)
{
    double q0 = z[0], q1 = z[1], q2 = z[2];
    int i;
    for (i = 0; i < n; i++) {
        const double u = x[i];
        const double v0 = s->mq[0][0] * q0 + s->mq[0][1] * q1 + s->mq[0][2] * q2 + s->mu[0] * u;
        const double v1 = s->mq[1][0] * q0 + s->mq[1][1] * q1 + s->mq[1][2] * q2 + s->mu[1] * u;
        const double v2 = s->mq[2][0] * q0 + s->mq[2][1] * q1 + s->mq[2][2] * q2 + s->mu[2] * u;
        const double av = fabs(v0);
        const float af = (float)av;
        double c, x0, x1, x2;
        int32_t key;
        int k;
        /* Positive floats order like their bits: six integer steps, always. */
        memcpy(&key, &af, sizeof key);
        k = s->wbits[32] <= key ? 32 : 0;
        k += s->wbits[k + 16] <= key ? 16 : 0;
        k += s->wbits[k + 8] <= key ? 8 : 0;
        k += s->wbits[k + 4] <= key ? 4 : 0;
        k += s->wbits[k + 2] <= key ? 2 : 0;
        k += s->wbits[k + 1] <= key ? 1 : 0;
        c = s->cur[k] + s->slope[k] * (av - s->wabs[k]);
        if (v0 < 0.0) c = -c;
        x0 = v0 - s->mi[0] * c;
        x1 = v1 - s->mi[1] * c;
        x2 = v2 - s->mi[2] * c;
        q0 = 2.0 * x0 - q0;
        q1 = 2.0 * x1 - q1;
        q2 = 2.0 * x2 - q2;
        x[i] = s->cy[0] * x0 + s->cy[1] * x1 + s->cy[2] * x2 + s->du * u;
    }
    z[0] = q0; z[1] = q1; z[2] = q2;
}

/* Each comb is a ring of exactly d frames (d > SP_FX_BLOCK). What a ring holds
 * from before the start is read as silence, so nothing has to be cleared. */
static void spring_run(jazz *s, const double *p, float *r, int n)
{
    double f[SP_FX_BLOCK];
    int i, c;
    memcpy(f, p, (size_t)n * sizeof *f);
    bq_run(&s->sband, s->z + Z_SBAND, f, n);
    bq_run(&s->sbell, s->z + Z_SBELL, f, n);
    for (i = 0; i < n; i++) r[i] = 0.0f;
    for (c = 0; c < NCOMB; c++) {
        const int d = s->comb_d[c];
        const float g = s->comb_g[c];
        int pos = s->comb_pos[c], done = 0;
        while (done < n) {
            float *b = s->comb[c] + pos;
            float sum = 0.0f;
            int m = n - done, quiet = d - s->spring_age - done;
            if (m > d - pos) m = d - pos;
            if (quiet > 0) {
                if (quiet > m) quiet = m;
                for (i = 0; i < quiet; i++) b[i] = 0.0f;
            }
            for (i = 0; i < m; i++) {
                const float o = b[i], w = (float)f[done + i] + g * o;
                r[done + i] += o;
                b[i] = w;
                sum += fabsf(w);
            }
            if (sum < 1e-18f) memset(b, 0, (size_t)m * sizeof *b);
            done += m;
            pos += m;
            if (pos == d) pos = 0;
        }
        s->comb_pos[c] = pos;
    }
    if (s->spring_age < (1 << 20)) s->spring_age += n;
    for (i = 0; i < n; i++) r[i] *= s->spring_gain;
}

/* Modulated voice h, gain included. The line itself is always fed. */
static void vibrato_run(jazz *s, float *h, unsigned vpos, int n)
{
    const int vib = s->sw == SW_VIBRATO;
    const uint32_t inc = vib ? s->inc_vib : s->inc_cho;
    const float gain = 12.5892541f; /* 22 dB */
    uint32_t ph = s->phase;
    int i;
    for (i = 0; i < n; i++) {
        /* triangle from 0 upwards; the sine is a polynomial of it */
        float t = (float)(int32_t)ph * (1.0f / 1073741824.0f), z, d, fr;
        int k;
        unsigned w;
        if (t > 1.0f) t = 2.0f - t;
        else if (t < -1.0f) t = -2.0f - t;
        if (vib) {
            const float q = t * t;
            const float sn = t * (1.57079633f + q * (-0.645964098f + q * (0.0796926262f
                           + q * (-0.00468175414f + q * 0.000160441185f))));
            z = s->vib_center + s->vib_depth * sn;
        } else {
            z = 4.46938f + 6.5980045f * t;
        }
        z *= 1.0f / 0.3f;
        if (z < 0.0f) z = 0.0f;
        if (z > 50.0f) z = 50.0f;
        k = (int)z;
        if (k > 49) k = 49;
        d = s->vib_ms[k] + (z - (float)k) * (s->vib_ms[k + 1] - s->vib_ms[k]);
        k = (int)d;
        fr = d - (float)k;
        w = vpos + (unsigned)i - (unsigned)k;
        h[i] = gain * (s->vline[w & (VLINE - 1)] * (1.0f - fr)
                       + s->vline[(w - 1u) & (VLINE - 1)] * fr);
        ph += inc;
    }
    s->phase = ph;
}

static void jazz_process(void *st, float *lr, int n)
{
    jazz *s = (jazz *)st;
    double x[SP_FX_BLOCK];
    float m[SP_FX_BLOCK], r[SP_FX_BLOCK], h[SP_FX_BLOCK];
    float yl[SP_FX_BLOCK], yr[SP_FX_BLOCK];
    const float gi = 0.434441399f;  /* dB(-7.24137592) */
    const float lim = 0.794328235f; /* dB(-2) */
    const float go = 0.675010104f;  /* dB(-3.41379452) */
    const unsigned vpos = s->vpos;
    int i;

    if (!s->ok) return;

    /* preamplifier */
    for (i = 0; i < n; i++) x[i] = mono_in(lr + 2 * i);
    o1_run(&s->in, s->z + Z_IN, x, n);
    curve_run(&s->c1, 1.0, x, n);
    bq_run(&s->pre, s->z + Z_PRE, x, n);
    tone_run(s, s->z + Z_TONE, x, n);
    clip_run(s, s->z + Z_CLIP, x, n);
    bq_run(&s->hp3, s->z + Z_HP3, x, n);
    o1_run(&s->shelf, s->z + Z_SHELF, x, n);
    curve_run(&s->c2, 1.0, x, n);
    o1_run(&s->post, s->z + Z_POST, x, n);
    bq_run(&s->notch, s->z + Z_NOTCH, x, n);

    /* branches */
    for (i = 0; i < n; i++) s->vline[(vpos + (unsigned)i) & (VLINE - 1)] = (float)x[i];
    s->vpos = vpos + (unsigned)n;
    if (s->spring_gain > 0.0f) {
        spring_run(s, x, r, n);
    } else {
        s->spring_age = 0;
        s->z[Z_SBAND] = s->z[Z_SBAND + 1] = s->z[Z_SBELL] = s->z[Z_SBELL + 1] = 0.0;
        memset(r, 0, sizeof r);
    }
    if (s->sw != SW_OFF) vibrato_run(s, h, vpos, n);

    /* power stage */
    o1_run(&s->mhp, s->z + Z_MHP, x, n);
    curve_run(&s->c3, 1.0, x, n);
    bq_run(&s->mout, s->z + Z_MOUT, x, n);
    for (i = 0; i < n; i++) m[i] = (float)x[i];
    flush_states(s->z, NZ);

    /* The right cabinet starts from a copy of the left one, and goes on after
     * the switch returns to Off until both have heard the same 1024 frames. */
    if (s->sw != SW_OFF) {
        if (!s->r_on) { s->cr = s->cl; s->r_on = 1; }
        s->r_left = CTAPS;
        for (i = 0; i < n; i++) {
            const float v = gi * (h[i] + r[i]);
            h[i] = go * (v > lim ? lim : v < -lim ? -lim : v);
        }
    }
    for (i = 0; i < n; i++) {
        const float v = gi * (m[i] + r[i]);
        m[i] = go * (v > lim ? lim : v < -lim ? -lim : v);
    }
    conv_run(&s->cl, &s->ir, m, yl, n);
    if (s->r_on) {
        conv_run(&s->cr, &s->ir, s->sw != SW_OFF ? h : m, yr, n);
        if (s->sw == SW_OFF && (s->r_left -= n) <= 0) s->r_on = 0;
        for (i = 0; i < n; i++) { lr[2 * i] = yl[i]; lr[2 * i + 1] = yr[i]; }
    } else {
        for (i = 0; i < n; i++) lr[2 * i] = lr[2 * i + 1] = yl[i];
    }
}

/* ------------------------------------------------------------- interface */

static void *jazz_create(void)
{
    jazz *s = (jazz *)calloc(1, sizeof *s);
    int i;
    if (!s) return NULL;
    s->ok = fmt_st3_vpa_f32(0x8b31a0, 0xb1f95e79u, s->t1, N1) == 0
         && fmt_st3_vpa_f32(0x8b3f70, 0xbb716a15u, s->t2, N2) == 0
         && fmt_st3_vpa_f32(0x8b5100, 0xafecc2d6u, s->t3, N3) == 0
         && fmt_st3_vpa_f32(0x817140, 0xc3ffc9b9u, s->cab, CTAPS) == 0;
    curve_init(&s->c1, s->t1, N1, -2.0, 2.4, 0.0, 0.457001179);
    curve_init(&s->c2, s->t2, N2, -1.2, 1.6, 0.0, 0.918367326);
    curve_init(&s->c3, s->t3, N3, -11.0, 3.0, 0.0, 0.00399595639);
    for (i = 0; i <= NDIODE; i++) {
        const double v = 0.014 * i / 0.0455;
        s->cur[i] = 2.55e-9 * (exp(v) - exp(-v));
    }
    for (i = NDIODE + 1; i < 64; i++) s->wbits[i] = INT32_MAX;
    return s;
}

static void jazz_destroy(void *st)
{
    jazz *s = (jazz *)st;
    if (!s) return;
    free(s->comb_mem);
    free(s);
}

static void jazz_setup(void *st, float fsf, uint32_t mode)
{
    static const double len[NCOMB] = { 0.0297, 0.033, 0.0411, 0.0437 };
    jazz *s = (jazz *)st;
    const double fs = fsf, k = 2.0 * fs, w5 = 10.0 * PI, w3 = 6.0 * PI;
    double wl;
    int i, total = 0;
    (void)mode;
    s->fs = fs;
    if (!s->ok) return;

    o1_bilinear(&s->in, 0.0, db(-17.9655037), w5, 1.0, k);
    wl = warped(fmin(10500.0, 0.45 * fs), fs);
    bq_bilinear(&s->pre, 0.0, wl, 0.0, w5 * wl, w5 + wl, 1.0, k);
    bq_bilinear(&s->hp3, 0.0, 0.0, db(-1.13793361), w3 * w3, 2.0 * w3, 1.0, k);
    o1_bilinear(&s->shelf, 45146.8, 30.022622, 492363.4, 186.562543, k);
    o1_bilinear(&s->post, 0.0, 1.0, w5, 1.0, k);
    bq_bilinear(&s->notch, w5 * w5, db(-6.85) / 1.21 * w5, 1.0,
                w5 * w5, db(6.85) / 1.21 * w5, 1.0, k);
    o1_bilinear(&s->mhp, 0.0, db(25.0), w5, 1.0, k);
    wl = warped(fmin(16000.0, 0.45 * fs), fs);
    bq_bilinear(&s->mout, 0.0, wl, 0.0, w5 * wl, w5 + wl, 1.0, k);
    bq_bilinear(&s->sband, 0.0, 34557.5195, 0.0, 177652896.0, 34557.5195, 1.0, k);
    bq_peak(&s->sbell, 700.0, 0.3, 8.0, fs);
    tone_matrix(s->tone_m, k / (2000.0 * PI));

    for (i = 0; i < NCOMB; i++) {
        s->comb_d[i] = (int)(len[i] * fs + 1e-6); /* 0.033 * 48000 is 1584 */
        s->comb_g[i] = (float)pow(0.001, len[i] / 2.6);
        total += s->comb_d[i];
    }
    free(s->comb_mem);
    s->comb_mem = (float *)calloc((size_t)total, sizeof(float));
    if (!s->comb_mem) { s->ok = 0; return; }
    for (i = 0, total = 0; i < NCOMB; i++) {
        s->comb[i] = s->comb_mem + total;
        total += s->comb_d[i];
    }
    for (i = 0; i <= 50; i++) s->vib_ms[i] = (float)(vib_table[i] * 0.001 * fs);
    s->inc_cho = (uint32_t)(4294967296.0 / fs + 0.5);
    ir_prepare(&s->ir, s->cab, fs);
}

static void jazz_reset(void *st)
{
    jazz *s = (jazz *)st;
    memset(s->z, 0, sizeof s->z);
    memset(s->comb_pos, 0, sizeof s->comb_pos);
    memset(s->vline, 0, sizeof s->vline);
    memset(&s->cl, 0, sizeof s->cl);
    s->spring_age = 0; /* the comb rings now read as silence */
    s->vpos = 0;
    s->phase = 0;
    s->r_on = s->r_left = 0;
}

static void jazz_set_params(void *st, const float *p, uint32_t ch)
{
    jazz *s = (jazz *)st;
    if (!s->ok) return;
    if (ch & (1u << P_DIST)) clip_set(s, knob(p[P_DIST]));
    if (ch & (1u << P_REVERB)) s->spring_gain = (float)(1.2589254 * knob(p[P_REVERB]));
    if (ch & (1u << P_TREBLE | 1u << P_MID | 1u << P_BASS))
        tone_set(s, knob(p[P_TREBLE]), knob(p[P_MID]), knob(p[P_BASS]));
    if (ch & (1u << P_VSPEED | 1u << P_VDEPTH)) {
        const double v5 = knob(p[P_VSPEED]), v6 = knob(p[P_VDEPTH]);
        s->inc_vib = (uint32_t)((3.4 + 9.1 * v5) * 4294967296.0 / s->fs + 0.5);
        s->vib_center = (float)(4.46938 * v6);
        s->vib_depth = (float)(0.59981859 * v6 * (11.0 - 8.5 * v5));
    }
    if (ch & (1u << P_SWITCH)) s->sw = choice(p[P_SWITCH], 3);
}

static float jazz_law(int idx, float p)
{
    return idx == P_SWITCH ? (float)choice(p, 3) : (float)(10.0 * knob(p));
}

static const float jazz_def[NPAR] = { 0, 37, 65, 64, 64, 64, 64, 0 };
static const float jazz_slew[NPAR] = {
    0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f, -1.0f
};
static const char *const jazz_names[NPAR] = {
    "Distortion", "Reverb", "Treble", "Mid", "Bass", "Vib Speed", "Vib Depth", "Switch"
};
static const char *const jazz_units[NPAR] = { "", "", "", "", "", "", "", "" };

extern const sp_fx_vt sp_fx_jazz_amp;
const sp_fx_vt sp_fx_jazz_amp = {
    0x4fa, "Jazz Amp 120", NPAR, jazz_def, jazz_slew, jazz_names, jazz_units,
    jazz_create, jazz_destroy, jazz_setup, jazz_reset, jazz_set_params, NULL,
    jazz_process, jazz_law
};
