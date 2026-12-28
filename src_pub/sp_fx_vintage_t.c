/* sp_fx_vintage_t.c - effect 0x4f7 "Vintage T Amp": tube combo. Mono:
 * (L + R) / 2 -> preamp -> spring -> power stage -> cabinet -> both sides.
 *
 * Cabinet: 1024-tap convolution without latency. The first 64 taps are run
 * directly, the 15 other partitions of 64 by FFT (overlap-save, size 128).
 * The products of partitions 2..15 are known one partition ahead and are
 * spread over the incoming samples, so the load stays even for any block size.
 *
 * Cab Size: the new response is built in small steps counted in samples while
 * the old one keeps playing, then both are crossfaded over one partition.
 * Right after setup or reset (nothing played yet) it is built at once.
 *
 * Vector loops use the GCC/Clang vector extension (NEON or SSE). */
/* Clean-room: written from a behaviour sheet and test measurements only, by an
 * author who had access neither to the original program nor to any earlier
 * version of this effect. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "fmt_region.h"
#include "sp_fx.h"

#define PI 3.14159265358979323846

enum { P_GAIN, P_BASS, P_MID, P_TREBLE, P_PRESENCE, P_SPRING, P_CAB, NP };

typedef float v4f __attribute__((vector_size(16)));
static inline v4f ld(const float *p) { v4f v; memcpy(&v, p, sizeof v); return v; }
static inline void sto(float *p, v4f v) { memcpy(p, &v, sizeof v); }

/* tiny memories to zero, so that tails never reach denormals */
static inline double tiny(double x) { return fabs(x) < 1e-25 ? 0.0 : x; }

/* ==================================================== cabinet response == */

#define IR_N 1024
#define IR_RATE 44100
#define PAD 64
#define WORK_SRC 0                          /* padded source */
#define WORK_FLT (PAD + IR_N + PAD)         /* padded low-passed source */
#define WORK_LP  (2 * WORK_FLT)             /* 128 FIR taps */
#define WORK_WIN (WORK_LP + 128)            /* cos, sin of the Hann window */
#define WORK_N   (WORK_WIN + 64)

/* step numbers of the builder */
#define LP_STEPS 8                          /* 16 taps each */
#define FLT_STEPS 64                        /* 16 samples each */
#define INT_STEPS 256                       /* 4 samples each */
#define S_FLT LP_STEPS
#define S_WIN (S_FLT + FLT_STEPS)
#define S_INT (S_WIN + 1)
#define S_END (S_INT + INT_STEPS)

/* Resamples h (IR_N values at 44100 Hz) to rate X into out (IR_N values),
 * one small step at a time. Touches nothing but its arguments. Start with
 * step = 0; returns the next step, S_END when done. */
static int cab_ir_step(const float *h, int X, float *out, float *work, int step)
{
    float *src = work + WORK_SRC + PAD, *flt = work + WORK_FLT + PAD;
    float *lp = work + WORK_LP, *wc = work + WORK_WIN, *ws = wc + 32;
    const int down = X < IR_RATE;
    int i, j;

    if (step == 0) {
        memset(work, 0, WORK_LP * sizeof *work);
        memcpy(src, h, IR_N * sizeof *h);
        if (!down) return S_WIN;
    }
    if (step < S_FLT) {                     /* windowed sinc, centre 64 */
        const double fc = 0.45 * X / IR_RATE;
        for (i = 16 * step; i < 16 * step + 16; i++) {
            const int d = i - 64;
            const double s = d ? sin(2.0 * PI * fc * d) / (PI * d) : 2.0 * fc;
            lp[i] = (float)(s * (0.5 - 0.5 * cos(2.0 * PI * i / 128.0)));
        }
        return step + 1;
    }
    if (step < S_WIN) {                     /* zero-phase filtering */
        const int o = 16 * (step - S_FLT);
        v4f a = { 0, 0, 0, 0 }, b = a, c = a, d = a;
        for (j = -63; j <= 63; j++) {       /* symmetric, lp[0] = 0 */
            const float k = lp[64 + j];
            const float *x = src + o + j;
            a += k * ld(x); b += k * ld(x + 4); c += k * ld(x + 8); d += k * ld(x + 12);
        }
        sto(flt + o, a); sto(flt + o + 4, b); sto(flt + o + 8, c); sto(flt + o + 12, d);
        return step + 1;
    }
    if (step == S_WIN) {
        for (i = 0; i < 32; i++) {
            wc[i] = (float)cos(PI * (i - 15) / 16.0);
            ws[i] = (float)sin(PI * (i - 15) / 16.0);
        }
        return step + 1;
    }
    {                                       /* sinc interpolation */
        const float *x = down ? flt : src;
        const double g = (double)IR_RATE / X;
        const int o = 4 * (step - S_INT);
        for (j = o; j < o + 4; j++) {
            const int k0 = j * IR_RATE / X, rem = j * IR_RATE % X;
            float y = 0.0f;
            if (k0 < IR_N + 16) {
                if (rem == 0) {
                    y = x[k0];
                } else {
                    const double u = (double)rem / X;
                    const float cu = (float)cos(PI * u / 16.0), su = (float)sin(PI * u / 16.0);
                    const float uf = (float)u;
                    /* sin(pi (u - m)) = (-1)^m sin(pi u); m = i - 15 */
                    for (i = 0; i < 32; i += 2) {
                        y -= x[k0 + i - 15] * (1.0f + cu * wc[i] + su * ws[i])
                             / (uf - (float)(i - 15));
                        y += x[k0 + i - 14] * (1.0f + cu * wc[i + 1] + su * ws[i + 1])
                             / (uf - (float)(i - 14));
                    }
                    y *= (float)(0.5 * sin(PI * u) / PI);
                }
            }
            out[j] = (float)(y * g);
        }
    }
    return step + 1;
}

/* the whole response at once: input, rate, output, work buffer */
static void cab_ir_build(const float *h, int X, float *out, float *work)
{
    int s = 0;
    while (s < S_END) s = cab_ir_step(h, X, out, work, s);
}

/* ========================================================== convolver == */

#define PB 64                               /* partition size */
#define NPART (IR_N / PB)
#define NFDL (NPART - 1)

typedef struct { float re[PB], im[PB]; } spec;  /* im[0] holds the Nyquist bin */

typedef struct {
    int rate;                               /* X, 0 = none */
    float h[IR_N];
    spec part[NPART];                       /* part[0] unused */
    spec acc;
    float tail[PB];                         /* partitions 1.. for this block */
} cab_ir;

enum { SW_NONE, SW_PREPARE, SW_FADE };

typedef struct {
    /* FFT tables */
    float w1r[2][16], w1i[2][16], w2r[2][16], w2i[2][16], w3r[2][16], w3i[2][16];
    float rr[PB], ri[PB];                   /* exp(-2 pi i k / 128) */
    /* signal */
    float in[2 * PB];                       /* previous and current partition */
    int pos, done;                          /* samples in, partitions summed */
    spec fdl[NFDL];
    int w;
    /* responses */
    cab_ir ir[2];
    int cur, sw;
    int job, job_step, want;                /* rate being built (0 = none) */
    float work[WORK_N];
} conv;

static void fft_init(conv *c)
{
    int s, p, n;
    for (s = 0, n = 64; s < 2; s++, n /= 4)
        for (p = 0; p < n / 4; p++) {
            const double a = -2.0 * PI * p / n;
            c->w1r[s][p] = (float)cos(a);       c->w1i[s][p] = (float)sin(a);
            c->w2r[s][p] = (float)cos(2.0 * a); c->w2i[s][p] = (float)sin(2.0 * a);
            c->w3r[s][p] = (float)cos(3.0 * a); c->w3i[s][p] = (float)sin(3.0 * a);
        }
    for (p = 0; p < PB; p++) {
        c->rr[p] = (float)cos(PI * p / 64.0);
        c->ri[p] = (float)-sin(PI * p / 64.0);
    }
}

/* Forward complex FFT of 64 points, radix-4 Stockham (natural order).
 * Swapping re and im gives the inverse (unscaled). Destroys the input. */
static void fft64(const conv *c, float *xr, float *xi, float *yr, float *yi)
{
    int p, q;
    for (p = 0; p < 16; p++) {              /* stage 1: x -> y */
        const float ar = xr[p] + xr[p + 32], ai = xi[p] + xi[p + 32];
        const float br = xr[p] - xr[p + 32], bi = xi[p] - xi[p + 32];
        const float cr = xr[p + 16] + xr[p + 48], ci = xi[p + 16] + xi[p + 48];
        const float dr = xr[p + 16] - xr[p + 48], di = xi[p + 16] - xi[p + 48];
        const float t1r = br + di, t1i = bi - dr, t3r = br - di, t3i = bi + dr;
        const float t2r = ar - cr, t2i = ai - ci;
        const float w1r = c->w1r[0][p], w1i = c->w1i[0][p], w2r = c->w2r[0][p];
        const float w2i = c->w2i[0][p], w3r = c->w3r[0][p], w3i = c->w3i[0][p];
        yr[4 * p] = ar + cr;                      yi[4 * p] = ai + ci;
        yr[4 * p + 1] = t1r * w1r - t1i * w1i;    yi[4 * p + 1] = t1r * w1i + t1i * w1r;
        yr[4 * p + 2] = t2r * w2r - t2i * w2i;    yi[4 * p + 2] = t2r * w2i + t2i * w2r;
        yr[4 * p + 3] = t3r * w3r - t3i * w3i;    yi[4 * p + 3] = t3r * w3i + t3i * w3r;
    }
    for (p = 0; p < 4; p++) {               /* stage 2: y -> x */
        const float *r = yr + 4 * p, *i = yi + 4 * p;
        float *or = xr + 16 * p, *oi = xi + 16 * p;
        const v4f x0r = ld(r), x1r = ld(r + 16), x2r = ld(r + 32), x3r = ld(r + 48);
        const v4f x0i = ld(i), x1i = ld(i + 16), x2i = ld(i + 32), x3i = ld(i + 48);
        const v4f ar = x0r + x2r, ai = x0i + x2i, br = x0r - x2r, bi = x0i - x2i;
        const v4f cr = x1r + x3r, ci = x1i + x3i, dr = x1r - x3r, di = x1i - x3i;
        const v4f t1r = br + di, t1i = bi - dr, t3r = br - di, t3i = bi + dr;
        const v4f t2r = ar - cr, t2i = ai - ci;
        const float w1r = c->w1r[1][p], w1i = c->w1i[1][p], w2r = c->w2r[1][p];
        const float w2i = c->w2i[1][p], w3r = c->w3r[1][p], w3i = c->w3i[1][p];
        sto(or, ar + cr);                       sto(oi, ai + ci);
        sto(or + 4, t1r * w1r - t1i * w1i);     sto(oi + 4, t1r * w1i + t1i * w1r);
        sto(or + 8, t2r * w2r - t2i * w2i);     sto(oi + 8, t2r * w2i + t2i * w2r);
        sto(or + 12, t3r * w3r - t3i * w3i);    sto(oi + 12, t3r * w3i + t3i * w3r);
    }
    for (q = 0; q < 16; q += 4) {           /* stage 3: x -> y, no twiddle */
        const v4f x0r = ld(xr + q), x1r = ld(xr + q + 16), x2r = ld(xr + q + 32), x3r = ld(xr + q + 48);
        const v4f x0i = ld(xi + q), x1i = ld(xi + q + 16), x2i = ld(xi + q + 32), x3i = ld(xi + q + 48);
        const v4f ar = x0r + x2r, ai = x0i + x2i, br = x0r - x2r, bi = x0i - x2i;
        const v4f cr = x1r + x3r, ci = x1i + x3i, dr = x1r - x3r, di = x1i - x3i;
        sto(yr + q, ar + cr);       sto(yi + q, ai + ci);
        sto(yr + q + 16, br + di);  sto(yi + q + 16, bi - dr);
        sto(yr + q + 32, ar - cr);  sto(yi + q + 32, ai - ci);
        sto(yr + q + 48, br - di);  sto(yi + q + 48, bi + dr);
    }
}

/* real FFT of 128 samples, result times 2 */
static void rfft(const conv *c, const float *x, spec *o)
{
    float ar[64], ai[64], zr[64], zi[64];
    int k;
    for (k = 0; k < 64; k++) { ar[k] = x[2 * k]; ai[k] = x[2 * k + 1]; }
    fft64(c, ar, ai, zr, zi);
    o->re[0] = 2.0f * (zr[0] + zi[0]);
    o->im[0] = 2.0f * (zr[0] - zi[0]);
    for (k = 1; k < 64; k++) {
        const float er = zr[k] + zr[64 - k], ei = zi[k] - zi[64 - k];
        const float dr = zi[k] + zi[64 - k], di = zr[64 - k] - zr[k];
        o->re[k] = er + dr * c->rr[k] - di * c->ri[k];
        o->im[k] = ei + dr * c->ri[k] + di * c->rr[k];
    }
}

/* last 64 samples of the inverse; irfft(rfft(x)) = 256 x */
static void irfft_tail(const conv *c, const spec *s, float *y)
{
    float zr[64], zi[64], or[64], oi[64];
    int k;
    zr[0] = s->re[0] + s->im[0];
    zi[0] = s->re[0] - s->im[0];
    for (k = 1; k < 64; k++) {
        const float er = s->re[k] + s->re[64 - k], ei = s->im[k] - s->im[64 - k];
        const float dr = s->re[k] - s->re[64 - k], di = s->im[k] + s->im[64 - k];
        const float tr = dr * c->rr[k] + di * c->ri[k], ti = di * c->rr[k] - dr * c->ri[k];
        zr[k] = er - ti;
        zi[k] = ei + tr;
    }
    fft64(c, zi, zr, oi, or);
    for (k = 0; k < 32; k++) { y[2 * k] = or[32 + k]; y[2 * k + 1] = oi[32 + k]; }
}

static void mul_add(spec *a, const spec *x, const spec *h)
{
    const float dc = a->re[0] + x->re[0] * h->re[0];
    const float ny = a->im[0] + x->im[0] * h->im[0];
    int k;
    for (k = 0; k < PB; k += 4) {
        const v4f xr = ld(x->re + k), xi = ld(x->im + k), hr = ld(h->re + k), hi = ld(h->im + k);
        sto(a->re + k, ld(a->re + k) + xr * hr - xi * hi);
        sto(a->im + k, ld(a->im + k) + xr * hi + xi * hr);
    }
    a->re[0] = dc;
    a->im[0] = ny;
}

/* y[i] = sum of h[k] x[i - k], 64 taps */
static void fir64(const float *h, const float *x, float *y, int n)
{
    int i = 0, k;
    for (; i + 16 <= n; i += 16) {
        v4f a = { 0, 0, 0, 0 }, b = a, c = a, d = a;
        for (k = 0; k < PB; k++) {
            const float g = h[k];
            const float *p = x + i - k;
            a += g * ld(p); b += g * ld(p + 4); c += g * ld(p + 8); d += g * ld(p + 12);
        }
        sto(y + i, a); sto(y + i + 4, b); sto(y + i + 8, c); sto(y + i + 12, d);
    }
    for (; i + 4 <= n; i += 4) {
        v4f a = { 0, 0, 0, 0 };
        for (k = 0; k < PB; k++) a += h[k] * ld(x + i - k);
        sto(y + i, a);
    }
    for (; i < n; i++) {
        float a = 0.0f;
        for (k = 0; k < PB; k++) a += h[k] * x[i - k];
        y[i] = a;
    }
}

/* spectrum of partition k, with the scale of the inverse included */
static void ir_spectrum(const conv *c, cab_ir *r, int k)
{
    float b[2 * PB];
    int i;
    for (i = 0; i < PB; i++) { b[i] = r->h[k * PB + i] * (1.0f / 512.0f); b[PB + i] = 0.0f; }
    rfft(c, b, &r->part[k]);
}

static void conv_reset(conv *c)
{
    int i;
    memset(c->in, 0, sizeof c->in);
    memset(c->fdl, 0, sizeof c->fdl);
    c->pos = c->done = c->w = 0;
    for (i = 0; i < 2; i++) {
        memset(&c->ir[i].acc, 0, sizeof c->ir[i].acc);
        memset(c->ir[i].tail, 0, sizeof c->ir[i].tail);
    }
    if (c->sw != SW_NONE) { c->cur ^= 1; c->sw = SW_NONE; }
    c->job = 0;
}

/* builds the wanted response now; only when nothing is playing */
static void conv_build_now(conv *c, const float *h)
{
    cab_ir *r = &c->ir[c->cur];
    int k;
    if (r->rate == c->want) return;
    cab_ir_build(h, c->want, r->h, c->work);
    for (k = 1; k < NPART; k++) ir_spectrum(c, r, k);
    r->rate = c->want;
    c->job = 0;
}

/* one step of the background build: resampling, then 15 spectra */
static void conv_job(conv *c, const float *h)
{
    cab_ir *r = &c->ir[c->cur ^ 1];
    if (c->job_step < S_END) {
        c->job_step = cab_ir_step(h, c->job, r->h, c->work, c->job_step);
    } else if (c->job_step < S_END + NFDL) {
        ir_spectrum(c, r, c->job_step - S_END + 1);
        c->job_step++;
    }
}

static void conv_accumulate(conv *c, int k)
{
    const spec *x = &c->fdl[(c->w + 1 - k + NFDL) % NFDL];
    if (c->sw != SW_FADE) mul_add(&c->ir[c->cur].acc, x, &c->ir[c->cur].part[k]);
    if (c->sw != SW_NONE) mul_add(&c->ir[c->cur ^ 1].acc, x, &c->ir[c->cur ^ 1].part[k]);
}

static void conv_finish(const conv *c, cab_ir *r)
{
    irfft_tail(c, &r->acc, r->tail);
    memset(&r->acc, 0, sizeof r->acc);
}

/* a partition of input is complete */
static void conv_boundary(conv *c)
{
    rfft(c, c->in, &c->fdl[c->w]);
    conv_accumulate(c, 1);
    if (c->sw != SW_FADE) conv_finish(c, &c->ir[c->cur]);
    if (c->sw != SW_NONE) conv_finish(c, &c->ir[c->cur ^ 1]);
    c->w = c->w + 1 == NFDL ? 0 : c->w + 1;
    memcpy(c->in, c->in + PB, PB * sizeof *c->in);
    c->pos = c->done = 0;

    if (c->sw == SW_PREPARE) {
        c->sw = SW_FADE;
    } else if (c->sw == SW_FADE) {
        c->cur ^= 1;
        c->sw = SW_NONE;
    } else if (c->job && c->job_step >= S_END + NFDL) {
        c->ir[c->cur ^ 1].rate = c->job;
        c->job = 0;
        c->sw = SW_PREPARE;
    }
    if (c->sw == SW_NONE && !c->job && c->want != c->ir[c->cur].rate) {
        c->job = c->want;
        c->job_step = 0;
    }
}

static void conv_run(conv *c, const float *h, float *x, int n)
{
    while (n > 0) {
        const int pos = c->pos, m = n < PB - pos ? n : PB - pos;
        const cab_ir *a = &c->ir[c->cur], *b = &c->ir[c->cur ^ 1];
        float *in = c->in + PB + pos;
        int i, steps, parts;
        memcpy(in, x, (size_t)m * sizeof *x);
        fir64(a->h, in, x, m);
        for (i = 0; i < m; i++) x[i] += a->tail[pos + i];
        if (c->sw == SW_FADE) {
            float y[PB];
            fir64(b->h, in, y, m);
            for (i = 0; i < m; i++)
                x[i] += (y[i] + b->tail[pos + i] - x[i]) * ((float)(pos + i + 1) * (1.0f / PB));
        }
        c->pos = pos + m;
        parts = (NFDL - 1) * c->pos / PB;
        for (; c->done < parts; c->done++) conv_accumulate(c, c->done + 2);
        if (c->job)
            for (steps = c->pos / 8 - pos / 8; steps > 0; steps--) conv_job(c, h);
        if (c->pos == PB) conv_boundary(c);
        x += m;
        n -= m;
    }
}

/* ============================================================ filters == */

typedef struct { double b0, b1, a1, s; } one;
typedef struct { double b0, b1, b2, a1, a2, s1, s2; } biquad;

/* The setters change coefficients only: the memories are kept.
 * g (s + z) / (s + p), bilinear, k = 2 fs */
static void one_analog(one *q, double k, double g, double z, double p)
{
    const double i = 1.0 / (k + p);
    q->b0 = g * (k + z) * i; q->b1 = g * (z - k) * i; q->a1 = (p - k) * i;
}

/* first order, exact cutoff at f (at most 0.45 fs) */
static double warp(double f, double fs)
{
    return tan(PI * (f < 0.45 * fs ? f : 0.45 * fs) / fs);
}

static void one_lp(one *q, double f, double fs)
{
    const double t = warp(f, fs);
    q->b0 = q->b1 = t / (1.0 + t); q->a1 = (t - 1.0) / (1.0 + t);
}

static void one_hp(one *q, double f, double fs)
{
    const double t = warp(f, fs);
    q->b0 = 1.0 / (1.0 + t); q->b1 = -q->b0; q->a1 = (t - 1.0) / (1.0 + t);
}

/* (n0 + n1 s + n2 s^2) / (d0 + d1 s + s^2), bilinear */
static void bq_analog(biquad *q, double k, double n0, double n1, double n2,
                      double d0, double d1)
{
    const double k2 = k * k, i = 1.0 / (d0 + d1 * k + k2);
    q->b0 = (n0 + n1 * k + n2 * k2) * i;
    q->b1 = 2.0 * (n0 - n2 * k2) * i;
    q->b2 = (n0 - n1 * k + n2 * k2) * i;
    q->a1 = 2.0 * (d0 - k2) * i;
    q->a2 = (d0 - d1 * k + k2) * i;
}

/* RBJ bell */
static void bq_peak(biquad *q, double f, double Q, double gdb, double fs)
{
    const double w = 2.0 * PI * f / fs, al = sin(w) / (2.0 * Q);
    const double A = pow(10.0, gdb / 40.0), i = 1.0 / (1.0 + al / A);
    q->b0 = (1.0 + al * A) * i;
    q->b1 = q->a1 = -2.0 * cos(w) * i;
    q->b2 = (1.0 - al * A) * i;
    q->a2 = (1.0 - al / A) * i;
}

static void one_run(one *q, double *x, int n)
{
    const double b0 = q->b0, b1 = q->b1, a1 = q->a1;
    double s = q->s;
    int i;
    for (i = 0; i < n; i++) {
        const double u = x[i], y = b0 * u + s;
        s = b1 * u - a1 * y;
        x[i] = y;
    }
    q->s = tiny(s);
}

static void bq_run(biquad *q, double *x, int n)
{
    const double b0 = q->b0, b1 = q->b1, b2 = q->b2, a1 = q->a1, a2 = q->a2;
    double s1 = q->s1, s2 = q->s2;
    int i;
    for (i = 0; i < n; i++) {
        const double u = x[i], y = b0 * u + s1;
        s1 = b1 * u - a1 * y + s2;
        s2 = b2 * u - a2 * y;
        x[i] = y;
    }
    q->s1 = tiny(s1); q->s2 = tiny(s2);
}

/* post * curve(pre * x), n points from x0 every dx, edge values outside */
static void curve_run(const float *c, int cn, double x0, double dx,
                      double *x, int n, double pre, double post)
{
    const float g = (float)(pre / dx), o = (float)(-x0 / dx), top = (float)(cn - 1);
    int i;
    for (i = 0; i < n; i++) {
        float t = (float)x[i] * g + o;
        int k;
        t = t < 0.0f ? 0.0f : t;
        t = t > top ? top : t;
        k = (int)t;
        k = k > cn - 2 ? cn - 2 : k;
        x[i] = post * (double)(c[k] + (t - (float)k) * (c[k + 1] - c[k]));
    }
}

/* ============================================================= effect == */

#define C1_N 1001
#define C2_N 1001
#define C3_N 1201
#define TAB_N 1001
#define NCOMB 4

typedef struct {
    float *buf;                             /* len = d + 1 past outputs */
    int len, pos, full;                     /* full = 0: older outputs are 0 */
    float g;
} comb;

typedef struct {
    int ok;                                 /* user data available */
    int fresh;                              /* nothing played since reset */
    double fs;
    float v[NP];
    /* preamp */
    one in_lp, dc1, gain, bright;
    biquad pres, band;
    struct { double a[3][3], b[3], c[3], d, x[3], u1; } tone;
    /* spring */
    biquad sp_band, sp_peak;
    comb cb[NCOMB];
    float *mem;
    int spring_on;
    float spring_g;
    /* power stage */
    one out_hp;
    conv cv;
    /* user data */
    float c1[C1_N], c2[C2_N], c3[C3_N], ta[TAB_N], tb[TAB_N], tc[TAB_N], h[IR_N];
} vintage;

static double table(const float *t, double x)       /* TAB_N points, 0..1 */
{
    double p = x * (TAB_N - 1);
    int k;
    if (p < 0.0) p = 0.0;
    k = (int)p;
    if (k > TAB_N - 2) { k = TAB_N - 2; if (p > TAB_N - 1) p = TAB_N - 1; }
    return t[k] + (p - k) * ((double)t[k + 1] - t[k]);
}

static double clampd(double x, double lo, double hi)
{
    return x < lo ? lo : x > hi ? hi : x;
}

static void gain_coefs(vintage *st)
{
    const double q = clampd(st->v[P_GAIN], 0.001, 0.999), i = q - 0.001;
    const double P = pow(q, 3.32192802) * table(st->tc, i);
    one_analog(&st->gain, 2.0 * st->fs, P, table(st->ta, i), table(st->tb, i));
}

static void presence_coefs(vintage *st)
{
    const double W = 309510816.0, w = 58643.0625;
    const double G = pow(10.0, 0.5 * st->v[P_PRESENCE]);
    bq_analog(&st->pres, 2.0 * st->fs, W, w * G, 1.0, W, w);
}

/* Trapezoidal rule: X[n] = Ad X[n-1] + Bd (u[n] + u[n-1]), with
 * M = (2 fs I - A)^-1, Ad = M (2 fs I + A) = 4 fs M - I, Bd = M B. */
static void tone_coefs(vintage *st)
{
    const double b = clampd((double)st->v[P_BASS] * st->v[P_BASS], 0.001, 1.0);
    const double m = clampd(st->v[P_MID], 0.0, 0.999), t = clampd(st->v[P_TREBLE], 0.0, 0.999);
    const double k = 2.0 * st->fs;
    const double r = 1.0 / (2.672612419 + 0.3741657387 * m);
    const double q = 1.0 / (0.5345224838 + 13.3630621 * b - 0.4596893361 * m
                            + 1.870828693 * b * m - 0.07483314774 * m * m);
    const double e = 3.100868365 * b + 0.3100868365 * m;
    const double a11 = -13522.46808 * r * (3.16227766 + 0.316227766 * m);
    const double a12 = r * (42761.7987174 + 4276.179871 * m);
    const double a13 = -42761.79871 * r;
    const double a21 = r * (106.904496762 + 10.69044968 * m);
    const double a22 = -34.47566429 * q * (16.1245155 + 15.50434182 * b + 1.61245155 * m
                                           + 1.550434182 * b * m - 0.06201736729 * m * m);
    const double a23 = q * (555.903383206 + 172.3783215 * e);
    const double a31 = -227.4563761 * r;
    const double a32 = q * (1182.77315553 + 366.7623861 * e);
    const double a33 = -2271.718777 * q * (0.5707138387 + 1.75219161 * b);
    const double b1 = 42761.79871 * r, b2 = -106.9044968 * r, b3 = 796.0973163 * r;
    /* N = 2 fs I - A and its inverse by cofactors */
    const double n11 = k - a11, n12 = -a12, n13 = -a13;
    const double n21 = -a21, n22 = k - a22, n23 = -a23;
    const double n31 = -a31, n32 = -a32, n33 = k - a33;
    const double c11 = n22 * n33 - n23 * n32, c12 = n23 * n31 - n21 * n33;
    const double c13 = n21 * n32 - n22 * n31;
    const double id = 1.0 / (n11 * c11 + n12 * c12 + n13 * c13);
    double M[3][3];
    int i, j;
    M[0][0] = c11 * id;
    M[0][1] = (n13 * n32 - n12 * n33) * id;
    M[0][2] = (n12 * n23 - n13 * n22) * id;
    M[1][0] = c12 * id;
    M[1][1] = (n11 * n33 - n13 * n31) * id;
    M[1][2] = (n13 * n21 - n11 * n23) * id;
    M[2][0] = c13 * id;
    M[2][1] = (n12 * n31 - n11 * n32) * id;
    M[2][2] = (n11 * n22 - n12 * n21) * id;
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++) st->tone.a[i][j] = 2.0 * k * M[i][j] - (i == j ? 1.0 : 0.0);
        st->tone.b[i] = M[i][0] * b1 + M[i][1] * b2 + M[i][2] * b3;
    }
    st->tone.c[0] = -0.5345224838 * r * (0.2 * m + 5.0 * t + 0.5 * m * t);
    st->tone.c[1] = -0.8451542547 * r * (1.0 - t) * (3.16227766 + 0.316227766 * m);
    st->tone.c[2] = 2.672612419 * r * (1.0 - t);
    st->tone.d = r * (2.672612419 * t + 0.3741657387 * m);
}

static void tone_run(vintage *st, double *x, int n)
{
    const double a00 = st->tone.a[0][0], a01 = st->tone.a[0][1], a02 = st->tone.a[0][2];
    const double a10 = st->tone.a[1][0], a11 = st->tone.a[1][1], a12 = st->tone.a[1][2];
    const double a20 = st->tone.a[2][0], a21 = st->tone.a[2][1], a22 = st->tone.a[2][2];
    const double b0 = st->tone.b[0], b1 = st->tone.b[1], b2 = st->tone.b[2];
    const double c0 = st->tone.c[0], c1 = st->tone.c[1], c2 = st->tone.c[2], d = st->tone.d;
    double x0 = st->tone.x[0], x1 = st->tone.x[1], x2 = st->tone.x[2], u1 = st->tone.u1;
    int i;
    for (i = 0; i < n; i++) {
        const double u = x[i], w = u + u1;
        const double y0 = a00 * x0 + a01 * x1 + a02 * x2 + b0 * w;
        const double y1 = a10 * x0 + a11 * x1 + a12 * x2 + b1 * w;
        const double y2 = a20 * x0 + a21 * x1 + a22 * x2 + b2 * w;
        x0 = y0; x1 = y1; x2 = y2; u1 = u;
        x[i] = c0 * x0 + c1 * x1 + c2 * x2 + d * u;
    }
    st->tone.x[0] = tiny(x0); st->tone.x[1] = tiny(x1); st->tone.x[2] = tiny(x2);
    st->tone.u1 = u1;
}

/* constant time: old comb contents are ignored until overwritten */
static void spring_clear(vintage *st)
{
    int i;
    st->sp_band.s1 = st->sp_band.s2 = st->sp_peak.s1 = st->sp_peak.s2 = 0.0;
    for (i = 0; i < NCOMB; i++) st->cb[i].pos = st->cb[i].full = 0;
}

static void comb_run(comb *c, const float *f, float *sum, int n)
{
    while (n > 0) {
        const int m = n < c->len - c->pos ? n : c->len - c->pos;
        const float g = c->full ? c->g : 0.0f;
        float *b = c->buf + c->pos;
        int i;
        for (i = 0; i < m; i++) {
            float y = f[i] + g * b[i];
            y = fabsf(y) < 1e-20f ? 0.0f : y;
            b[i] = y;
            sum[i] += y;
        }
        c->pos += m;
        if (c->pos == c->len) { c->pos = 0; c->full = 1; }
        f += m; sum += m; n -= m;
    }
}

static void spring_run(vintage *st, double *x, int n)
{
    double t[SP_FX_BLOCK];
    float f[SP_FX_BLOCK], s[SP_FX_BLOCK];
    int i;
    memcpy(t, x, (size_t)n * sizeof *t);
    bq_run(&st->sp_band, t, n);
    bq_run(&st->sp_peak, t, n);
    for (i = 0; i < n; i++) { f[i] = (float)t[i]; s[i] = 0.0f; }
    for (i = 0; i < NCOMB; i++) comb_run(&st->cb[i], f, s, n);
    for (i = 0; i < n; i++) x[i] += (double)(st->spring_g * s[i]);
}

/* ---------------------------------------------------------- interface -- */

static const float k_def[NP] = { 64, 64, 64, 64, 64, 64, 64 };
static const float k_slew[NP] = { 0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f, -1.0f };
static const char *const k_name[NP] = { "Gain", "Bass", "Mid", "Treble", "Presence",
                                        "Spring", "Cab Size" };
static const char *const k_unit[NP] = { "", "", "", "", "", "", "" };

static float knob(float p) { return p < 0.0f ? 0.0f : p >= 0.99609375f ? 1.0f : p; }

static void *vt_create(void)
{
    vintage *st = calloc(1, sizeof *st);
    int i;
    if (!st) return NULL;
    st->ok = fmt_st3_vpa_f32(0x84c9c0L, 0xecd1466eu, st->c1, C1_N) == 0
          && fmt_st3_vpa_f32(0x84d970L, 0xdd1d34d2u, st->c2, C2_N) == 0
          && fmt_st3_vpa_f32(0x856740L, 0x2d009f6eu, st->c3, C3_N) == 0
          && fmt_st3_vpa_f32(0x84e920L, 0x69e79937u, st->ta, TAB_N) == 0
          && fmt_st3_vpa_f32(0x84f8c0L, 0x33a4d0eeu, st->tb, TAB_N) == 0
          && fmt_st3_vpa_f32(0x850860L, 0x7b3a1457u, st->tc, TAB_N) == 0
          && fmt_st3_vpa_f32(0x813e70L, 0xabef6192u, st->h, IR_N) == 0;
    for (i = 0; i < NP; i++) st->v[i] = knob(k_def[i] / 128.0f);
    fft_init(&st->cv);
    return st;
}

static void vt_destroy(void *s)
{
    vintage *st = s;
    if (st) free(st->mem);
    free(st);
}

static void vt_reset(void *s)
{
    vintage *st = s;
    st->in_lp.s = st->dc1.s = st->gain.s = st->bright.s = st->out_hp.s = 0.0;
    st->pres.s1 = st->pres.s2 = st->band.s1 = st->band.s2 = 0.0;
    st->tone.x[0] = st->tone.x[1] = st->tone.x[2] = st->tone.u1 = 0.0;
    spring_clear(st);
    conv_reset(&st->cv);
    st->fresh = 1;
}

static void vt_set_params(void *s, const float *p, uint32_t changed)
{
    vintage *st = s;
    int i;
    if (!st->ok) return;
    for (i = 0; i < NP; i++) st->v[i] = knob(p[i]);
    if (changed & (1u << P_GAIN)) gain_coefs(st);
    if (changed & (1u << P_BASS | 1u << P_MID | 1u << P_TREBLE)) tone_coefs(st);
    if (changed & (1u << P_PRESENCE)) presence_coefs(st);
    if (changed & (1u << P_SPRING)) {
        const int on = st->v[P_SPRING] > 0.0f;
        st->spring_g = st->v[P_SPRING] * (1.0f / 16.0f);
        if (!on && st->spring_on) spring_clear(st);
        st->spring_on = on;
    }
    if (changed & (1u << P_CAB))
        st->cv.want = (int)(st->fs * (0.75 + 0.5 * st->v[P_CAB])) / 300 * 300;
    if (st->fresh) conv_build_now(&st->cv, st->h);
}

static void vt_setup(void *s, float fs, uint32_t mode)
{
    static const double len[NCOMB] = { 0.0297, 0.033, 0.0411, 0.0437 };
    vintage *st = s;
    float *mem;
    int i, d[NCOMB], total = 0;
    (void)mode;
    if (!st->ok) return;
    st->fs = fs;
    /* the margin keeps exact products (0.033 * 48000) from rounding down */
    for (i = 0; i < NCOMB; i++) { d[i] = (int)(len[i] * st->fs + 1e-6); total += d[i] + 1; }
    mem = calloc((size_t)total, sizeof *mem);
    if (!mem) { st->ok = 0; return; }
    free(st->mem);
    st->mem = mem;
    for (i = 0; i < NCOMB; i++) {
        st->cb[i].buf = mem;
        st->cb[i].len = d[i] + 1;
        st->cb[i].g = (float)pow(0.001, len[i] / 2.6);
        mem += d[i] + 1;
    }
    one_lp(&st->in_lp, 18000.0, st->fs);
    one_analog(&st->dc1, 2.0 * st->fs, 1.0, 0.0, 77.0976181);
    bq_analog(&st->band, 2.0 * st->fs, 0.0, 48.7804985, 1.0, 41184.4414, 651.874756);
    one_analog(&st->bright, 2.0 * st->fs, 1.0, 30303.0312, 47335.6367);
    bq_analog(&st->sp_band, 2.0 * st->fs, 0.0, 34556.5, 0.0, 177642400.0, 34556.5);
    bq_peak(&st->sp_peak, 700.0, 0.3, 8.0, st->fs);
    one_hp(&st->out_hp, 25.0, st->fs);
    vt_reset(st);
    {
        float v[NP];
        memcpy(v, st->v, sizeof v);
        vt_set_params(st, v, ~0u);
    }
}

static void vt_process(void *s, float *lr, int n)
{
    vintage *st = s;
    double x[SP_FX_BLOCK];
    float y[SP_FX_BLOCK];
    int i;
    if (!st->ok) return;
    st->fresh = 0;
    for (i = 0; i < n; i++) x[i] = 1.639431355 * ((double)lr[2 * i] + (double)lr[2 * i + 1]);

    one_run(&st->in_lp, x, n);
    curve_run(st->c1, C1_N, -3.992, 0.008, x, n, 1.0, 1.0);
    tone_run(st, x, n);
    bq_run(&st->pres, x, n);
    one_run(&st->dc1, x, n);
    one_run(&st->gain, x, n);
    bq_run(&st->band, x, n);
    one_run(&st->bright, x, n);
    curve_run(st->c2, C2_N, -269.46, 0.54, x, n, 1.0, 1.39177656);

    if (st->spring_on) spring_run(st, x, n);

    curve_run(st->c3, C3_N, -6.0, 0.01, x, n, 3.84317136, 0.0227617268);
    one_run(&st->out_hp, x, n);

    for (i = 0; i < n; i++) y[i] = (float)x[i];
    conv_run(&st->cv, st->h, y, n);
    for (i = 0; i < n; i++) lr[2 * i] = lr[2 * i + 1] = y[i];
}

static float vt_law(int idx, float p) { (void)idx; return 10.0f * knob(p); }

extern const sp_fx_vt sp_fx_vintage_t;
const sp_fx_vt sp_fx_vintage_t = {
    0x4f7, "American Vintage T", NP, k_def, k_slew, k_name, k_unit,
    vt_create, vt_destroy, vt_setup, vt_reset, vt_set_params,
    NULL, vt_process, vt_law
};
