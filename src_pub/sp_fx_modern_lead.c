/* sp_fx_modern_lead.c - 0x4f9 Modern Lead Amp: filters, tube curve, four-state
 * tone stack, spring, power stage, cabinet. Mono effect. The power curve and
 * the cabinet response are read from the program of the user; without them the
 * effect is transparent. */
/* Clean-room: written from a behaviour sheet and test measurements only, by an
 * author who had access neither to the original program nor to any earlier
 * version of this effect. */
#include <math.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "fmt_region.h"
#include "sp_fx.h"

#define PI 3.14159265358979323846
#define BLK 64

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static double db_gain(double db) { return pow(10.0, db / 20.0); }

/* Continuous knob: raw / 128 -> 0..1, with 1 reached at raw 127.5. */
static float knob(float p)
{
    if (p >= 0.99609375f) return 1.0f;
    return p > 0.0f ? p : 0.0f;
}

/* v^3.321928 (audio taper, 0.1 at mid travel), 0 at 0. */
static double taper(double v) { return v > 0.0 ? pow(v, 3.321928) : 0.0; }

/* ------------------------------------------------------------------ */
/* Second order sections (double precision, transposed direct form II)  */
/* ------------------------------------------------------------------ */

typedef struct { double b0, b1, b2, a1, a2; } bq_coef;
typedef struct { double z1, z2; } bq_state;

/* (n0 + n1 s + n2 s^2) / (d0 + d1 s + d2 s^2), s = k (1 - 1/z) / (1 + 1/z) */
static void bq_bilinear(bq_coef *c, double k, double n0, double n1, double n2,
                        double d0, double d1, double d2)
{
    double k2 = k * k, i;
    n1 *= k; n2 *= k2; d1 *= k; d2 *= k2;
    i = 1.0 / (d0 + d1 + d2);
    c->b0 = (n0 + n1 + n2) * i;
    c->b1 = 2.0 * (n0 - n2) * i;
    c->b2 = (n0 - n1 + n2) * i;
    c->a1 = 2.0 * (d0 - d2) * i;
    c->a2 = (d0 - d1 + d2) * i;
}

static void bq_scale(bq_coef *c, double g) { c->b0 *= g; c->b1 *= g; c->b2 *= g; }

/* RBJ peaking filter. */
static void bq_peak(bq_coef *c, double fs, double f, double q, double db)
{
    double a = pow(10.0, db / 40.0), w = 2.0 * PI * f / fs;
    double al = sin(w) / (2.0 * q), i = 1.0 / (1.0 + al / a);
    c->b0 = (1.0 + al * a) * i;
    c->b1 = c->a1 = -2.0 * cos(w) * i;
    c->b2 = (1.0 - al * a) * i;
    c->a2 = (1.0 - al / a) * i;
}

/* First order high-pass, exact corner at f. */
static void bq_ph1(bq_coef *c, double fs, double f)
{
    double g = tan(PI * f / fs), i = 1.0 / (1.0 + g);
    c->b0 = i; c->b1 = -i; c->b2 = 0.0;
    c->a1 = (g - 1.0) * i; c->a2 = 0.0;
}

static void bq_run(const bq_coef *c, bq_state *s, double *x, int n)
{
    const double b0 = c->b0, b1 = c->b1, b2 = c->b2, a1 = c->a1, a2 = c->a2;
    double z1 = s->z1, z2 = s->z2;
    int i;
    for (i = 0; i < n; i++) {
        double u = x[i], y = b0 * u + z1;
        z1 = b1 * u - a1 * y + z2;
        z2 = b2 * u - a2 * y;
        x[i] = y;
    }
    s->z1 = z1; s->z2 = z2;
}

/* Far below audibility: zero the state so that it never gets denormal. */
static void flush_tiny(double *z, int n)
{
    int i;
    for (i = 0; i < n; i++) if (fabs(z[i]) < 1e-30) z[i] = 0.0;
}

/* ------------------------------------------------------------------ */
/* Linear state systems, trapezoidal rule                              */
/* ------------------------------------------------------------------ */

/* Solves (k I - A) Y = [k I + A | B] in place: m is n rows of n + nb
 * values, on input the right-hand side, on output Y. a: n x n. */
static void trapeze(int n, int nb, double k, const double *a, const double *b, double *m)
{
    double l[4][4];
    int i, j, r, w = n + nb;
    for (i = 0; i < n; i++) {
        for (j = 0; j < n; j++) {
            l[i][j] = (i == j ? k : 0.0) - a[i * n + j];
            m[i * w + j] = (i == j ? k : 0.0) + a[i * n + j];
        }
        for (j = 0; j < nb; j++) m[i * w + n + j] = b[i * nb + j];
    }
    for (i = 0; i < n; i++) {
        int p = i;
        double d;
        for (r = i + 1; r < n; r++) if (fabs(l[r][i]) > fabs(l[p][i])) p = r;
        if (p != i) {
            for (j = 0; j < n; j++) { double t = l[i][j]; l[i][j] = l[p][j]; l[p][j] = t; }
            for (j = 0; j < w; j++) {
                double t = m[i * w + j]; m[i * w + j] = m[p * w + j]; m[p * w + j] = t;
            }
        }
        d = 1.0 / l[i][i];
        for (j = i; j < n; j++) l[i][j] *= d;
        for (j = 0; j < w; j++) m[i * w + j] *= d;
        for (r = 0; r < n; r++) {
            double f = l[r][i];
            if (r == i || f == 0.0) continue;
            for (j = i; j < n; j++) l[r][j] -= f * l[i][j];
            for (j = 0; j < w; j++) m[r * w + j] -= f * m[i * w + j];
        }
    }
}

/* ------------------------------------------------------------------ */
/* Spring: band-pass, bell, four parallel combs                        */
/* ------------------------------------------------------------------ */

static const double comb_len[4] = { 0.0297, 0.033, 0.0411, 0.0437 };

typedef struct {
    bq_coef cbp, cpk;
    bq_state sbp, spk;
    float *mem;             /* the four rings, one after the other */
    size_t total;
    int len[4], pos[4];     /* ring length = loop delay, d + 1 */
    float fb[4];
    float mix;              /* v5 / 16 */
    int dirty;              /* the memories are not all zero */
} spring;

static void spring_setup(spring *s, double fs)
{
    int i;
    /* f = 34556.5 s / (s^2 + 34556.5 s + 177642400) */
    bq_bilinear(&s->cbp, 2.0 * fs, 0.0, 34556.5, 0.0, 177642400.0, 34556.5, 1.0);
    bq_peak(&s->cpk, fs, 700.0, 0.3, 8.0);
    s->total = 0;
    for (i = 0; i < 4; i++) {
        /* the small offset keeps exact products (0.033 * 48000) exact */
        s->len[i] = (int)(comb_len[i] * fs + 1e-6) + 1;
        s->fb[i] = (float)pow(0.001, comb_len[i] / 2.6);
        s->pos[i] = 0;
        s->total += (size_t)s->len[i];
    }
    free(s->mem);
    s->mem = (float *)calloc(s->total, sizeof(float));  /* NULL: no spring */
    s->dirty = 0;
    memset(&s->sbp, 0, sizeof s->sbp);
    memset(&s->spk, 0, sizeof s->spk);
}

static void spring_clear(spring *s)
{
    if (s->mem && s->dirty) memset(s->mem, 0, s->total * sizeof(float));
    memset(s->pos, 0, sizeof s->pos);
    memset(&s->sbp, 0, sizeof s->sbp);
    memset(&s->spk, 0, sizeof s->spk);
    s->dirty = 0;
}

static void spring_run(spring *s, double *x, int n)
{
    double f[BLK];
    float in[BLK], sum[BLK], *ring = s->mem;
    int c, i;
    if (s->mix <= 0.0f || !ring) return;
    s->dirty = 1;
    memcpy(f, x, (size_t)n * sizeof *f);
    bq_run(&s->cbp, &s->sbp, f, n);
    bq_run(&s->cpk, &s->spk, f, n);
    for (i = 0; i < n; i++) {
        in[i] = (float)f[i] + 1e-20f;   /* keeps the decaying loops normal */
        sum[i] = 0.0f;
    }
    for (c = 0; c < 4; c++) {
        const float g = s->fb[c];
        int p = s->pos[c];
        const int len = s->len[c];
        for (i = 0; i < n; i++) {
            float y = in[i] + g * ring[p];
            ring[p] = y;
            sum[i] += y;
            if (++p == len) p = 0;
        }
        s->pos[c] = p;
        ring += len;
    }
    for (i = 0; i < n; i++) x[i] += (double)(s->mix * sum[i]);
}

/* ------------------------------------------------------------------ */
/* Cabinet response                                                    */
/* ------------------------------------------------------------------ */

#define IR_N 1024
#define CAB_FS 44100
#define CAB_WORK (IR_N + 128)

/* Response in[IR_N] (at 44100 Hz) resampled to x Hz, into out[IR_N].
 * Touches nothing but its arguments (work: CAB_WORK floats), hence may be
 * moved to another thread. */
static void cab_build(const float *in, int x, float *out, float *work)
{
    const float *src = in;
    const double step = (double)CAB_FS / x;
    int n, k;
    if (x == CAB_FS) { memcpy(out, in, IR_N * sizeof(float)); return; }
    if (x < CAB_FS) {
        /* 128-point low-pass at 0.45 x, centred on point 64 (delay removed) */
        float *fir = work + IR_N;
        const double fc = 0.45 * x / CAB_FS;
        for (k = 0; k < 128; k++) {
            double t = PI * (k - 64);
            double h = k == 64 ? 2.0 * fc : sin(2.0 * fc * t) / t;
            fir[k] = (float)(h * (0.5 - 0.5 * cos(2.0 * PI * k / 128.0)));
        }
        for (n = 0; n < IR_N; n++) {
            int k0 = n + 64 - (IR_N - 1), k1 = n + 64;
            float a = 0.0f;
            if (k0 < 0) k0 = 0;
            if (k1 > 127) k1 = 127;
            for (k = k0; k <= k1; k++) a += fir[k] * in[n + 64 - k];
            work[n] = a;
        }
        src = work;
    }
    {
        const double cr = cos(PI / 16.0), sr = sin(PI / 16.0);
        for (n = 0; n < IR_N; n++) {
            /* 32 points around t = i + d; one sine gives them all, and the
             * window cosine comes from a rotation */
            double t = n * step, d, sn, cw, sw, a = 0.0;
            int i = (int)t;
            d = t - i;
            if (i - 15 >= IR_N) { out[n] = 0.0f; continue; }
            if (d < 1e-9) { out[n] = i < IR_N ? (float)(src[i] * step) : 0.0f; continue; }
            sn = sin(PI * d) / PI;
            cw = cos(PI * (d + 15.0) / 16.0);
            sw = sin(PI * (d + 15.0) / 16.0);
            for (k = -15; k <= 16; k++) {
                int j = i + k;
                double tmp;
                if (j >= 0 && j < IR_N) {
                    double v = sn / (d - k) * (0.5 + 0.5 * cw);
                    a += (k & 1) ? -v * src[j] : v * src[j];
                }
                tmp = cw * cr + sw * sr;        /* angle - pi / 16 */
                sw = sw * cr - cw * sr;
                cw = tmp;
            }
            out[n] = (float)(a * step);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Zero-latency convolution, 1024 points, even load                    */
/*                                                                     */
/* The first 64 points run directly; the 15 other partitions of 64 run */
/* in the frequency domain. A right-angle transform is used (products  */
/* modulo x^128 + 1): one 64-point complex FFT per 128 real points and */
/* plain complex products. Partitions 2..15 only need past blocks, so  */
/* they are spread over the frames of the current block.               */
/* ------------------------------------------------------------------ */

#define PARTS 15

typedef struct {
    float head[64];                     /* first points, reversed */
    float hs[PARTS][2][64];             /* spectra of the partitions */
} kernel;

typedef struct {
    float tw64[6][16], tw16[6][4];      /* w^j, w^2j, w^3j: re, im */
    float rr[64], ri[64];               /* right-angle twist */
    kernel *k;                          /* the one that plays */
    float xs[16][2][64];                /* spectra of the last inputs */
    float acc[2][64];
    float buf[128];                     /* previous and current input */
    float tail[64];                     /* FFT part of the current block */
    int pos, cur, done;
} conv;

#if defined(__GNUC__)
typedef float v4f __attribute__((vector_size(16), aligned(4), may_alias));

static float dot64(const float *a, const float *b)
{
    v4f s0 = { 0, 0, 0, 0 }, s1 = s0, s2 = s0, s3 = s0;
    int i;
    for (i = 0; i < 64; i += 16) {
        s0 += *(const v4f *)(a + i) * *(const v4f *)(b + i);
        s1 += *(const v4f *)(a + i + 4) * *(const v4f *)(b + i + 4);
        s2 += *(const v4f *)(a + i + 8) * *(const v4f *)(b + i + 8);
        s3 += *(const v4f *)(a + i + 12) * *(const v4f *)(b + i + 12);
    }
    s0 += s1; s2 += s3; s0 += s2;
    return (s0[0] + s0[1]) + (s0[2] + s0[3]);
}

static void cmac64(float (*o)[64], float (*a)[64], float (*b)[64])
{
    int i;
    for (i = 0; i < 64; i += 4) {
        v4f ar = *(const v4f *)(a[0] + i), ai = *(const v4f *)(a[1] + i);
        v4f br = *(const v4f *)(b[0] + i), bi = *(const v4f *)(b[1] + i);
        *(v4f *)(o[0] + i) += ar * br - ai * bi;
        *(v4f *)(o[1] + i) += ar * bi + ai * br;
    }
}
#else
static float dot64(const float *a, const float *b)
{
    float s = 0.0f;
    int i;
    for (i = 0; i < 64; i++) s += a[i] * b[i];
    return s;
}

static void cmac64(float (*o)[64], float (*a)[64], float (*b)[64])
{
    int i;
    for (i = 0; i < 64; i++) {
        o[0][i] += a[0][i] * b[0][i] - a[1][i] * b[1][i];
        o[1][i] += a[0][i] * b[1][i] + a[1][i] * b[0][i];
    }
}
#endif

/* Forward transform, decimation in frequency: digit-reversed output. */
static void fft_fwd(const conv *c, float *re, float *im)
{
    int len, m, o, j;
    for (len = 64; len >= 4; len >>= 2) {
        const float *w = len == 64 ? c->tw64[0] : c->tw16[0];
        m = len >> 2;
        for (o = 0; o < 64; o += len) {
            float *r0 = re + o, *r1 = r0 + m, *r2 = r1 + m, *r3 = r2 + m;
            float *i0 = im + o, *i1 = i0 + m, *i2 = i1 + m, *i3 = i2 + m;
            for (j = 0; j < m; j++) {
                float ar = r0[j] + r2[j], ai = i0[j] + i2[j];
                float br = r0[j] - r2[j], bi = i0[j] - i2[j];
                float cr = r1[j] + r3[j], ci = i1[j] + i3[j];
                float dr = i1[j] - i3[j], di = r3[j] - r1[j];
                float pr = br + dr, pi = bi + di;
                float qr = ar - cr, qi = ai - ci;
                float sr = br - dr, si = bi - di;
                r0[j] = ar + cr; i0[j] = ai + ci;
                if (m == 1) {
                    r1[j] = pr; i1[j] = pi; r2[j] = qr; i2[j] = qi; r3[j] = sr; i3[j] = si;
                } else {
                    r1[j] = pr * w[j] - pi * w[m + j];
                    i1[j] = pr * w[m + j] + pi * w[j];
                    r2[j] = qr * w[2 * m + j] - qi * w[3 * m + j];
                    i2[j] = qr * w[3 * m + j] + qi * w[2 * m + j];
                    r3[j] = sr * w[4 * m + j] - si * w[5 * m + j];
                    i3[j] = sr * w[5 * m + j] + si * w[4 * m + j];
                }
            }
        }
    }
}

/* Inverse transform (times 64), from the digit-reversed order. */
static void fft_inv(const conv *c, float *re, float *im)
{
    int len, m, o, j;
    for (len = 4; len <= 64; len <<= 2) {
        const float *w = len == 64 ? c->tw64[0] : c->tw16[0];
        m = len >> 2;
        for (o = 0; o < 64; o += len) {
            float *r0 = re + o, *r1 = r0 + m, *r2 = r1 + m, *r3 = r2 + m;
            float *i0 = im + o, *i1 = i0 + m, *i2 = i1 + m, *i3 = i2 + m;
            for (j = 0; j < m; j++) {
                float pr = r1[j], pi = i1[j], qr = r2[j], qi = i2[j], sr = r3[j], si = i3[j];
                float ar, ai, br, bi, cr, ci, dr, di;
                if (m > 1) {
                    float t;
                    t = pr * w[j] + pi * w[m + j];
                    pi = pi * w[j] - pr * w[m + j]; pr = t;
                    t = qr * w[2 * m + j] + qi * w[3 * m + j];
                    qi = qi * w[2 * m + j] - qr * w[3 * m + j]; qr = t;
                    t = sr * w[4 * m + j] + si * w[5 * m + j];
                    si = si * w[4 * m + j] - sr * w[5 * m + j]; sr = t;
                }
                ar = r0[j] + qr; ai = i0[j] + qi;
                br = r0[j] - qr; bi = i0[j] - qi;
                cr = pr + sr; ci = pi + si;
                dr = si - pi; di = pr - sr;
                r0[j] = ar + cr; i0[j] = ai + ci;
                r2[j] = ar - cr; i2[j] = ai - ci;
                r1[j] = br + dr; i1[j] = bi + di;
                r3[j] = br - dr; i3[j] = bi - di;
            }
        }
    }
}

static void conv_init(conv *c)
{
    int j, e;
    memset(c, 0, sizeof *c);
    for (e = 0; e < 3; e++) {
        for (j = 0; j < 16; j++) {
            c->tw64[2 * e][j] = (float)cos(2.0 * PI * j * (e + 1) / 64.0);
            c->tw64[2 * e + 1][j] = (float)-sin(2.0 * PI * j * (e + 1) / 64.0);
        }
        for (j = 0; j < 4; j++) {
            c->tw16[2 * e][j] = (float)cos(2.0 * PI * j * (e + 1) / 16.0);
            c->tw16[2 * e + 1][j] = (float)-sin(2.0 * PI * j * (e + 1) / 16.0);
        }
    }
    for (j = 0; j < 64; j++) {
        c->rr[j] = (float)cos(PI * j / 128.0);
        c->ri[j] = (float)sin(PI * j / 128.0);
    }
}

static void conv_reset(conv *c)
{
    memset(c->xs, 0, sizeof c->xs);
    memset(c->acc, 0, sizeof c->acc);
    memset(c->buf, 0, sizeof c->buf);
    memset(c->tail, 0, sizeof c->tail);
    c->pos = c->cur = c->done = 0;
}

static void conv_load(const conv *c, kernel *kr, const float *h)
{
    int k, j;
    for (j = 0; j < 64; j++) kr->head[j] = h[63 - j];
    for (k = 0; k < PARTS; k++) {
        const float *p = h + 64 * (k + 1);
        for (j = 0; j < 64; j++) {      /* 1/64: scale of the inverse */
            kr->hs[k][0][j] = p[j] * c->rr[j] * (1.0f / 64.0f);
            kr->hs[k][1][j] = p[j] * c->ri[j] * (1.0f / 64.0f);
        }
        fft_fwd(c, kr->hs[k][0], kr->hs[k][1]);
    }
}

/* End of an input block: its spectrum, then the tail of the next one. */
static void conv_turn(conv *c)
{
    float (*x)[64];
    int j;
    c->cur = (c->cur + 1) & 15;
    x = c->xs[c->cur];
    for (j = 0; j < 64; j++) {
        float a = c->buf[j], b = c->buf[64 + j];
        x[0][j] = a * c->rr[j] - b * c->ri[j];
        x[1][j] = a * c->ri[j] + b * c->rr[j];
    }
    fft_fwd(c, x[0], x[1]);
    cmac64(c->acc, x, c->k->hs[0]);
    fft_inv(c, c->acc[0], c->acc[1]);
    for (j = 0; j < 64; j++)            /* imaginary part, untwisted */
        c->tail[j] = c->acc[1][j] * c->rr[j] - c->acc[0][j] * c->ri[j];
    memset(c->acc, 0, sizeof c->acc);
    memcpy(c->buf, c->buf + 64, 64 * sizeof(float));
    c->pos = 0;
    c->done = 0;
}

static void conv_run(conv *c, float *x, int n)
{
    int i;
    while (n > 0) {
        int m = 64 - c->pos, due;
        if (m > n) m = n;
        for (i = 0; i < m; i++) {
            int p = c->pos + i;
            c->buf[64 + p] = x[i];
            x[i] = dot64(c->k->head, c->buf + p + 1) + c->tail[p];
        }
        c->pos += m; x += m; n -= m;
        /* partition k + 1 of the next block uses the input k blocks back */
        due = (PARTS - 1) * c->pos / 64;
        for (; c->done < due; c->done++)
            cmac64(c->acc, c->xs[(c->cur - c->done) & 15], c->k->hs[c->done + 1]);
        if (c->pos == 64) conv_turn(c);
    }
}

/* ------------------------------------------------------------------ */
/* Cabinet: response + convolution                                     */
/* ------------------------------------------------------------------ */

typedef struct {
    float h[IR_N];          /* user response at 44100 Hz */
    float ir[IR_N], work[CAB_WORK];
    int x;                  /* rate of the loaded response, 0 = none */
    conv cv;
    kernel kr[2];           /* [live] plays, the other one is prepared */
    /* Worker. state: 0 idle, 1 it prepares the rate req, 2 ready to play.
     * The audio side moves 0 -> 1 and 2 -> 0. */
    int live, built, state, quit, started, pending, want, req;
    sem_t wake;
    pthread_t thread;
} cabinet;

static void cab_make(cabinet *c, int x, kernel *kr)
{
    cab_build(c->h, x, c->ir, c->work);
    conv_load(&c->cv, kr, c->ir);
}

static void *cab_main(void *arg)
{
    cabinet *c = arg;
    for (;;) {
        while (sem_wait(&c->wake) != 0) { }
        if (__atomic_load_n(&c->quit, __ATOMIC_ACQUIRE)) break;
        if (__atomic_load_n(&c->state, __ATOMIC_ACQUIRE) != 1) continue;
        cab_make(c, c->req, &c->kr[!c->live]);
        __atomic_store_n(&c->state, 2, __ATOMIC_RELEASE);
    }
    return NULL;
}

/* Without a worker the responses are made in place. */
static void cab_start(cabinet *c)
{
    pthread_attr_t at;
    struct sched_param sp;
    if (sem_init(&c->wake, 0, 0) != 0) return;
    memset(&sp, 0, sizeof sp);
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 256 * 1024);
    pthread_attr_setinheritsched(&at, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&at, SCHED_OTHER);
    pthread_attr_setschedparam(&at, &sp);
    c->started = pthread_create(&c->thread, &at, cab_main, c) == 0;
    pthread_attr_destroy(&at);
    if (!c->started) sem_destroy(&c->wake);
}

static void cab_stop(cabinet *c)
{
    if (!c->started) return;
    __atomic_store_n(&c->quit, 1, __ATOMIC_RELEASE);
    sem_post(&c->wake);
    pthread_join(c->thread, NULL);
    sem_destroy(&c->wake);
    c->started = 0;
}

/* Audio thread, once per block. */
static void cab_poll(cabinet *c)
{
    int st;
    if (!c->started) return;
    st = __atomic_load_n(&c->state, __ATOMIC_ACQUIRE);
    if (st == 2) {
        c->live = !c->live;
        c->cv.k = &c->kr[c->live];
        __atomic_store_n(&c->state, 0, __ATOMIC_RELEASE);
        st = 0;
    }
    if (st == 0 && c->pending) {
        c->pending = 0;
        c->req = c->want;
        __atomic_store_n(&c->state, 1, __ATOMIC_RELEASE);
        sem_post(&c->wake);
    }
}

static void cab_set(cabinet *c, double fs, double v)
{
    int x = (int)(fs * (0.75 + 0.5 * v));
    x -= x % 300;
    if (x == c->x) return;
    c->x = x;
    if (c->started) { c->want = x; c->pending = 1; return; }
    cab_make(c, x, &c->kr[c->live]);
    c->cv.k = &c->kr[c->live];
    if (!c->built) { c->built = 1; cab_start(c); }     /* the first one: not on the audio thread */
}

/* Mono result to both channels. */
static void cab_run(cabinet *c, const double *x, float *lr, int n)
{
    float y[BLK];
    int i;
    cab_poll(c);
    for (i = 0; i < n; i++) y[i] = fabs(x[i]) < 1e-20 ? 0.0f : (float)x[i];
    conv_run(&c->cv, y, n);
    for (i = 0; i < n; i++) lr[2 * i] = lr[2 * i + 1] = y[i];
}

/* ------------------------------------------------------------------ */
/* Parameters                                                          */
/* ------------------------------------------------------------------ */

enum { P_GAIN, P_BASS, P_MID, P_TREBLE, P_PRESENCE, P_SPRING, P_VOLUME, P_CAB, NPAR };

static const float def_raw[NPAR] = { 64, 64, 64, 64, 64, 64, 64, 64 };
static const float slew[NPAR] = {
    0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f, -1.0f
};
static const char *const pnames[NPAR] = {
    "Gain", "Bass", "Mid", "Treble", "Presence", "Spring", "Volume", "Cab Size"
};

static float law(int idx, float p) { (void)idx; return 10.0f * knob(p); }

/* (W + 58643.0625 G s + s^2) / (W + 58643.0625 s + s^2) */
static void presence_coef(bq_coef *c, double fs, double v)
{
    bq_bilinear(c, 2.0 * fs, 309510816.0, 58643.0625 * pow(10.0, v / 2.0), 1.0,
                309510816.0, 58643.0625, 1.0);
}

#define C1_N 1201

typedef struct {
    int ok;                 /* all the user data present */
    double fs;
    float v[NPAR];
    float c1[C1_N];

    bq_coef c_in[6], c_gain, c_pr, c_out;
    bq_state s_in[6], s_gain, s_pr, s_out;
    double tm[4][5], tc[4], td, tx[4], tu;
    float drive;

    spring sp;
    cabinet cab;
} amp;

static void destroy(void *st)
{
    amp *a = (amp *)st;
    if (!a) return;
    cab_stop(&a->cab);
    free(a->sp.mem);
    free(a);
}

static void *create(void)
{
    amp *a = (amp *)calloc(1, sizeof *a);
    if (!a) return NULL;
    conv_init(&a->cab.cv);
    a->cab.cv.k = &a->cab.kr[0];
    a->ok = fmt_st3_vpa_f32(0x898020, 0x55fc565fu, a->c1, C1_N) == 0
         && fmt_st3_vpa_f32(0x816060, 0x6e160ef0u, a->cab.h, IR_N) == 0;
    return a;
}

static void reset(void *st)
{
    amp *a = (amp *)st;
    memset(a->s_in, 0, sizeof a->s_in);
    memset(&a->s_gain, 0, sizeof a->s_gain);
    memset(&a->s_pr, 0, sizeof a->s_pr);
    memset(&a->s_out, 0, sizeof a->s_out);
    memset(a->tx, 0, sizeof a->tx);
    a->tu = 0.0;
    spring_clear(&a->sp);
    conv_reset(&a->cab.cv);
}

/* (s + w(z1)) (s + w(z2)) / ((s + w(p1)) (s + w(p2))), w(f) = 2 pi f */
static void two_corners(bq_coef *c, double k, double z1, double z2, double p1, double p2)
{
    const double w = 2.0 * PI;
    bq_bilinear(c, k, w * w * z1 * z2, w * (z1 + z2), 1.0,
                w * w * p1 * p2, w * (p1 + p2), 1.0);
}

static void setup(void *st, float fs, uint32_t mode)
{
    amp *a = (amp *)st;
    const double k = 2.0 * fs;
    (void)mode;
    a->fs = fs;
    if (!a->ok) return;
    two_corners(&a->c_in[0], k, 70.0, 100.0, 140.0, 140.0);
    two_corners(&a->c_in[1], k, 25.0, 70.0, 20.0, 110.0);
    two_corners(&a->c_in[2], k, 0.0, 0.0, 5.0, 25.0);
    bq_bilinear(&a->c_in[3], k, 124357020.0, 6597.3447, 0.0, 124357020.0, 22619.467, 1.0);
    a->c_in[4] = a->c_in[3];
    bq_bilinear(&a->c_in[5], k, 4441322000.0, 0.0, 0.0, 4441322000.0, 298451.3, 1.0);
    bq_ph1(&a->c_out, fs, 5.0);
    bq_scale(&a->c_out, 0.1369863 * db_gain(-3.6781597));
    spring_setup(&a->sp, fs);
}

static void gain_coef(amp *a)
{
    double q = a->v[P_GAIN], g, e, ed;
    if (q < 0.001) q = 0.001;
    g = taper(q);
    e = g * (1.0 - g);
    /* The s^2 term of the denominator vanishes at both ends of the travel,
     * which would leave an undamped mode at fs / 2. This floor (a pole above
     * 1e8 rad/s) damps it without any audible change. */
    ed = e > 1e-5 ? e : 1e-5;
    bq_bilinear(&a->c_gain, 2.0 * a->fs,
                1000000.0 * g, 1081.4833 * g + 1000.0 * e, 1.0814832 * e,
                1519444.5, 1600.92776 - 519.44446 * g + 1000.0 * e, 1.0814832 * ed);
}

static void tone_coef(amp *a)
{
    const double b = taper(a->v[P_BASS]), t = a->v[P_TREBLE];
    double m = a->v[P_MID], t2 = t * t, m2, q1, q2, A[4][4], B[4];
    int i;
    /* q2 vanishes at b = 0, m = 1: stay next to that corner */
    if (b < 2.5e-5 && m > 0.999) m = 0.999;
    m2 = m * m;
    q1 = 1.0 / (-0.6232695952 * m * t + 0.6311466622 * m - 9.614264876 * t2
                + 9.626730185 * t + 1.0);
    q2 = 1.0 / (-24.93078276 * b * m * t + 25.24586543 * b * m - 384.5705928 * b * t2
                + 385.0692084 * b * t + 39.99999811 * b + 0.6232696059 * m2 * t
                - 0.6311466724 * m2 + 9.614264529 * m * t2 - 10.24999953 * m * t
                - 0.3688533276 * m - 9.614264529 * t2 + 9.626729921 * t + 1.0);
    A[0][0] = -3705.294959 * m - 56554.50209 * t - 5517.512374;
    A[0][1] = -3705.294959 * m - 113109.0042 * t - 9183.804304;
    A[0][2] = -19501.55255 * m * t - 3666.291854 * m + 19891.5836 * t + 89.42175751;
    A[0][3] = -55175.12397 * t - 3576.870096;
    A[1][0] = 53.04422095 * b * m + 7503.816335 * b - 1.326105495 * m2
            - 186.2693038 * m + 187.5954092;
    A[1][1] = 53.04422095 * b * m + 76914.11626 * b * t - 69510.02306 * b
            - 1.326105495 * m2 - 676.3137901 * m * t + 476.7834311 * m
            + 19228.52907 * t2 - 17330.60691 * t - 3737.750557;
    A[1][2] = 26522.10937 * b * m * t - 26522.10937 * b * m - 76914.11626 * b * t
            + 81878.38241 * b - 663.0527349 * m2 * t + 663.0527349 * m2
            + 1339.366525 * m * t - 1447.719043 * m - 19228.52907 * t2
            + 17330.60691 * t + 4046.959545;
    A[1][3] = 75038.16218 * b * t - 75135.45304 * b - 1875.954084 * m * t
            + 1878.386355 * m + 1875.954084 * t - 1878.386355;
    A[2][0] = 530.4422098 * b * t - 4864.54301 * b - 13.26105524 * m * t
            + 121.6135734 * m + 13.26105524 * t - 121.6135734;
    A[2][1] = -49331.12248 * b * t + 45627.18702 * b - 13.26105524 * m * t
            + 121.6135734 * m - 19228.52907 * t2 + 18020.18159 * t + 3140.679634;
    A[2][2] = 265221.103 * b * t2 - 215359.5383 * b * t - 81231.50169 * b
            - 6630.527342 * m * t2 + 6630.527342 * m * t + 768.4942897 * m
            + 25859.05641 * t2 - 24637.44802 * t - 4030.787498;
    A[2][3] = -48645.42893 * b * t + 49260.22439 * b + 1216.135752 * m * t
            - 1231.505639 * m - 1216.135752 * t + 1231.505697;
    A[3][0] = -810.7572187 * m - 12506.36138 * t;
    A[3][1] = -810.7572187 * m - 12506.36138 * t - 13333.33419;
    A[3][2] = -5123.295647 * m - 8107.572187 * t + 13333.33419;
    A[3][3] = 202.6893047 * m * t - 205.2509526 * m + 3126.590346 * t2
            - 3130.644258 * t - 13333.33375;
    B[0] = 19501.55255 * m * t + 3666.291854 * m + 36662.91848 * t + 3576.870096;
    B[1] = -26522.10937 * b * m * t + 26522.10937 * b * m - 4864.54301 * b
         + 663.0527349 * m2 * t - 663.0527349 * m2 - 663.0527349 * m * t
         + 784.6663083 * m - 121.6135734;
    B[2] = -265221.103 * b * t2 + 265221.103 * b * t + 30739.77166 * b
         + 6630.527342 * m * t2 - 6630.527342 * m * t - 768.4942897 * m
         - 6630.527342 * t2 + 6630.527488 * t + 768.4942897;
    B[3] = 5123.295647 * m + 8107.572187 * t;
    for (i = 0; i < 4; i++) {
        A[0][i] *= q1; A[1][i] *= q2; A[2][i] *= q2; A[3][i] *= q1;
    }
    B[0] *= q1; B[1] *= q2; B[2] *= q2; B[3] *= q1;
    trapeze(4, 1, 2.0 * a->fs, A[0], B, a->tm[0]);
    a->tc[0] = (-0.06080678889 * m - 0.9379770753 * t) * q1;
    a->tc[1] = (-0.06080678889 * m - 0.9379770753 * t - 1.000000052) * q1;
    a->tc[2] = (-0.3842471586 * m - 0.608067898 * t + 1.000000052) * q1;
    a->tc[3] = (-0.608067898 * m * t + 0.6157528414 * m - 9.379770608 * t2
                + 9.391931789 * t) * q1;
    a->td = (0.3842471449 * m + 0.608067898 * t) * q1;
}

static void set_params(void *st, const float *p, uint32_t changed)
{
    amp *a = (amp *)st;
    int i;
    if (!a->ok) return;
    for (i = 0; i < NPAR; i++) if (changed >> i & 1u) a->v[i] = knob(p[i]);
    if (changed & (1u << P_GAIN)) gain_coef(a);
    if (changed & (1u << P_BASS | 1u << P_MID | 1u << P_TREBLE)) tone_coef(a);
    if (changed & (1u << P_PRESENCE)) {
        presence_coef(&a->c_pr, a->fs, a->v[P_PRESENCE]);
        bq_scale(&a->c_pr, 4.8780798);
    }
    if (changed & (1u << P_SPRING)) {
        a->sp.mix = a->v[P_SPRING] / 16.0f;
        if (a->sp.mix <= 0.0f) spring_clear(&a->sp);
    }
    if (changed & (1u << P_VOLUME))
        a->drive = (float)(0.25 * a->v[P_VOLUME] * a->v[P_VOLUME] * db_gain(-1.8390894));
    if (changed & (1u << P_CAB)) cab_set(&a->cab, a->fs, a->v[P_CAB]);
}

/* Tube curve, by pieces: y = 0.00625 f(5282.402 x) */
static inline float tube(float v)
{
    float h;
    if (v >= 0.0f) {
        if (v < 5.0f) return v * (19.0f + v * (0.446135f - v * 0.166907f));
        if (v < 10.0f) {
            h = v - 5.0f;
            return 85.29f + h * (10.943325f + h * (-2.05747f + h * 0.128641f));
        }
        if (v < 100.0f) return 104.65f + 0.016699981f * (v - 10.0f);
        return 106.153f;
    }
    v = -v;
    if (v <= 7.0f) return -v * (17.0f + v * (2.1935204f - v * 0.26047376f));
    if (v <= 10.0f) {
        h = v - 7.0f;
        return -(137.14f + h * (9.419643f + h * (-3.2764286f + h * 0.38218254f)));
    }
    if (v < 100.0f) return -(146.23f + 0.0887001f * (v - 10.0f));
    return -154.21301f;
}

static void tone_run(amp *a, double *x, int n)
{
    double x0 = a->tx[0], x1 = a->tx[1], x2 = a->tx[2], x3 = a->tx[3], u1 = a->tu;
    double (*m)[5] = a->tm;
    int i;
    for (i = 0; i < n; i++) {
        double u = x[i], e = u + u1, y0, y1, y2, y3;
        y0 = m[0][0] * x0 + m[0][1] * x1 + m[0][2] * x2 + m[0][3] * x3 + m[0][4] * e;
        y1 = m[1][0] * x0 + m[1][1] * x1 + m[1][2] * x2 + m[1][3] * x3 + m[1][4] * e;
        y2 = m[2][0] * x0 + m[2][1] * x1 + m[2][2] * x2 + m[2][3] * x3 + m[2][4] * e;
        y3 = m[3][0] * x0 + m[3][1] * x1 + m[3][2] * x2 + m[3][3] * x3 + m[3][4] * e;
        x0 = y0; x1 = y1; x2 = y2; x3 = y3; u1 = u;
        x[i] = a->tc[0] * x0 + a->tc[1] * x1 + a->tc[2] * x2 + a->tc[3] * x3 + a->td * u;
    }
    a->tx[0] = x0; a->tx[1] = x1; a->tx[2] = x2; a->tx[3] = x3; a->tu = u1;
}

/* Power stage curve: 1201 points on -0.25..0.25, volume included. */
static void power_run(const amp *a, double *x, int n)
{
    const float g = a->drive * 2400.0f;
    int i;
    for (i = 0; i < n; i++) {
        float u = (float)x[i] * g + 600.0f, f;
        int k;
        if (u < 0.0f) u = 0.0f;
        if (u > (float)(C1_N - 1)) u = (float)(C1_N - 1);
        k = (int)u;
        if (k > C1_N - 2) k = C1_N - 2;
        f = u - (float)k;
        x[i] = a->c1[k] + f * (a->c1[k + 1] - a->c1[k]);
    }
}

static void process(void *st, float *lr, int frames)
{
    amp *a = (amp *)st;
    double x[BLK];
    int i;
    if (!a->ok) return;
    for (i = 0; i < frames; i++) x[i] = 0.5 * ((double)lr[2 * i] + lr[2 * i + 1]);
    for (i = 0; i < 6; i++) bq_run(&a->c_in[i], &a->s_in[i], x, frames);
    bq_run(&a->c_gain, &a->s_gain, x, frames);
    for (i = 0; i < frames; i++) x[i] = 0.00625f * tube(5282.402f * (float)x[i]);
    tone_run(a, x, frames);
    bq_run(&a->c_pr, &a->s_pr, x, frames);
    spring_run(&a->sp, x, frames);
    power_run(a, x, frames);
    bq_run(&a->c_out, &a->s_out, x, frames);
    cab_run(&a->cab, x, lr, frames);

    for (i = 0; i < 6; i++) flush_tiny(&a->s_in[i].z1, 2);
    flush_tiny(&a->s_gain.z1, 2);
    flush_tiny(a->tx, 4);
    flush_tiny(&a->s_pr.z1, 2);
    flush_tiny(&a->sp.sbp.z1, 2);
    flush_tiny(&a->sp.spk.z1, 2);
    flush_tiny(&a->s_out.z1, 2);
}

const sp_fx_vt sp_fx_modern_lead = {
    0x4f9, "Modern Tube Lead", NPAR, def_raw, slew, pnames, NULL,
    create, destroy, setup, reset, set_params, NULL, process, law
};
