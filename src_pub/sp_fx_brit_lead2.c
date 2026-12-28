/* sp_fx_brit_lead2.c - 0x4f8 British Lead 2 Amp: high gain preamp whose
 * filters follow the gain, tone stack, spring, power stage with a sagging
 * supply, cabinet. Mono effect. The curves and the cabinet response are read
 * from the program of the user; without them the effect is transparent. */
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

/* ------------------------------------------------------------------ */
/* Data of the user                                                    */
/* ------------------------------------------------------------------ */

#define C1_N 1001
#define C2_N 501
#define NU 1201             /* drive points of the power stage */
#define NCELL 27            /* 3 supply U x 3 supply P x (y, i, j) */
#define NRAW 32505

/* Buckets that give the first candidate segment of the rectifier curve:
 * fine ones around the knee, coarse ones above. */
#define KNEE_LO (-1.0f)
#define KNEE_HI 3.0f
#define KNEE_N 512
#define KNEE_R 128.0f       /* per volt */
#define HIGH_N 896
#define HIGH_R 2.0f

typedef struct {
    int ok;                 /* all the user data present */
    double fs;
    float v[NPAR];

    /* data */
    float tt[9][16];
    float c1[C1_N];
    float c2[C2_N];
    float *net;             /* NU rows of NCELL: [iU][iP][output] */

    /* preamp */
    bq_coef c_hp, c_sh, c_lp, c_pr;
    bq_state s_hp, s_sh, s_lp, s_pr;
    double g_lp;
    double tm[3][4], tc[3], td, tx[3], tu;

    /* power stage */
    float drive;
    double pm[3][5];        /* P, I, U: previous state, then the two inputs */
    double px[3];
    float pj, pi, pjj;      /* J, i, j of the previous frame */
    float kx[C2_N], ks[C2_N];   /* rectifier: warped abscissas, slopes */
    uint16_t bucket[KNEE_N + HIGH_N + 1];
    bq_coef c_out;
    bq_state s_out;

    spring sp;
    cabinet cab;
} amp;

static void destroy(void *st)
{
    amp *a = (amp *)st;
    if (!a) return;
    cab_stop(&a->cab);
    free(a->sp.mem);
    free(a->net);
    free(a);
}

static void *create(void)
{
    amp *a = (amp *)calloc(1, sizeof *a);
    float *raw;
    int i, s, u, p;
    if (!a) return NULL;
    conv_init(&a->cab.cv);
    a->cab.cv.k = &a->cab.kr[0];
    raw = (float *)malloc(NRAW * sizeof(float));
    a->net = (float *)malloc((size_t)NU * NCELL * sizeof(float));
    if (!raw || !a->net) { free(raw); destroy(a); return NULL; }
    a->ok = fmt_st3_vpa_f32(0x872890, 0xaf9cabb5u, a->tt[0], 144) == 0
         && fmt_st3_vpa_f32(0x8718e0, 0xc575ddc5u, a->c1, C1_N) == 0
         && fmt_st3_vpa_f32(0x872d20, 0x533a88b4u, raw, NRAW) == 0
         && fmt_st3_vpa_f32(0x892910, 0x5da79698u, a->c2, C2_N) == 0
         && fmt_st3_vpa_f32(0x814f70, 0x3cc2b7f1u, a->cab.h, IR_N) == 0;
    /* All that one frame needs sits in two neighbouring rows. */
    if (a->ok)
        for (i = 0; i < NU; i++)
            for (s = 0; s < 3; s++)
                for (u = 0; u < 3; u++)
                    for (p = 0; p < 3; p++)
                        a->net[i * NCELL + 9 * u + 3 * p + s] =
                            raw[1204 * (9 * s + 3 * u + p) + i];
    free(raw);
    return a;
}

static void reset(void *st)
{
    amp *a = (amp *)st;
    memset(&a->s_hp, 0, sizeof a->s_hp);
    memset(&a->s_sh, 0, sizeof a->s_sh);
    memset(&a->s_lp, 0, sizeof a->s_lp);
    memset(&a->s_pr, 0, sizeof a->s_pr);
    memset(&a->s_out, 0, sizeof a->s_out);
    memset(a->tx, 0, sizeof a->tx);
    a->tu = 0.0;
    a->px[0] = 470.0; a->px[1] = 0.004; a->px[2] = 468.0;
    a->pj = 0.0f; a->pi = -0.11f; a->pjj = 0.0f;
    spring_clear(&a->sp);
    conv_reset(&a->cab.cv);
}

/* Power supply: trapezoidal step of (P, I, U), and the rectifier relation
 * J = K(w - r J) turned into a direct curve J(w), w = 483.5 - P without J. */
static void supply_setup(amp *a)
{
    static const double A[9] = {
        0.0, -10000.0, 0.0,
        0.1, -50.0, -0.1,
        0.0, 20000.0, -0.17857143
    };
    static const double B[6] = { 10000.0, 0.0,  0.0, 0.0,  0.0, 20000.0 };
    double r;
    int i, k;
    trapeze(3, 2, 2.0 * a->fs, A, B, a->pm[0]);
    r = a->pm[0][3] + 50.042;
    for (i = 0; i < C2_N; i++)
        a->kx[i] = (float)(-1.0 + 2.0 * i / (C2_N - 1) + r * a->c2[i]);
    for (i = 0; i < C2_N - 1; i++)
        a->ks[i] = (a->c2[i + 1] - a->c2[i]) / (a->kx[i + 1] - a->kx[i]);
    a->ks[C2_N - 1] = 0.0f;
    for (i = 0, k = 0; k <= KNEE_N + HIGH_N; k++) {
        float x = k < KNEE_N ? KNEE_LO + (float)k / KNEE_R
                             : KNEE_HI + (float)(k - KNEE_N) / HIGH_R;
        while (i < C2_N - 2 && a->kx[i + 1] <= x) i++;
        a->bucket[k] = (uint16_t)i;
    }
}

static inline float rectifier(const amp *a, float w)
{
    int i, k;
    if (w <= a->kx[0]) return a->c2[0];
    if (w >= a->kx[C2_N - 1]) return a->c2[C2_N - 1];
    if (w < KNEE_HI) {
        k = (int)((w - KNEE_LO) * KNEE_R);
        if (k < 0) k = 0;
    } else {
        k = KNEE_N + (int)((w - KNEE_HI) * HIGH_R);
        if (k > KNEE_N + HIGH_N) k = KNEE_N + HIGH_N;
    }
    i = a->bucket[k];
    while (i < C2_N - 2 && w >= a->kx[i + 1]) i++;  /* a few steps at most */
    return a->c2[i] + a->ks[i] * (w - a->kx[i]);
}

static void setup(void *st, float fs, uint32_t mode)
{
    amp *a = (amp *)st;
    (void)mode;
    a->fs = fs;
    if (!a->ok) return;
    spring_setup(&a->sp, fs);
    supply_setup(a);
    bq_ph1(&a->c_out, fs, 5.0);
    bq_scale(&a->c_out, db_gain(-5.35625) / 45.0);
}

/* Table of 8 (abscissa, value) pairs, constant outside. */
static double pairs(const float *t, double x)
{
    int i;
    if (x <= t[0]) return t[1];
    for (i = 0; i < 7; i++)
        if (x < t[2 * i + 2])
            return t[2 * i + 1] + (t[2 * i + 3] - t[2 * i + 1])
                 * (x - t[2 * i]) / (t[2 * i + 2] - t[2 * i]);
    return t[15];
}

static void gain_coef(amp *a)
{
    const double v = a->v[P_GAIN], k = 2.0 * a->fs;
    double t[9], w[7], z, q, c, al, i0;
    int i;
    for (i = 0; i < 9; i++) t[i] = pairs(a->tt[i], 20.0 * v);
    for (i = 1; i < 7; i++) w[i] = 2.0 * PI * t[i];
    bq_bilinear(&a->c_hp, k, 0.0, 0.0, 1.0, w[1] * w[2], w[1] + w[2], 1.0);
    bq_scale(&a->c_hp, taper(v) * db_gain(26.634));
    bq_bilinear(&a->c_sh, k, w[3] * w[5], w[3] + w[5], 1.0, w[4] * w[6], w[4] + w[6], 1.0);
    /* RBJ low-pass, resonance of t[8] dB */
    z = 1.0 - pow(10.0, -t[8] / 10.0);
    z = sqrt((1.0 - sqrt(z > 0.0 ? z : 0.0)) / 2.0);
    q = 1.0 / (2.0 * z);
    c = cos(2.0 * PI * t[7] / a->fs);
    al = sin(2.0 * PI * t[7] / a->fs) / (2.0 * q);
    i0 = 1.0 / (1.0 + al);
    a->c_lp.b0 = a->c_lp.b2 = 0.5 * (1.0 - c) * i0;
    a->c_lp.b1 = (1.0 - c) * i0;
    a->c_lp.a1 = -2.0 * c * i0;
    a->c_lp.a2 = (1.0 - al) * i0;
    a->g_lp = db_gain(t[0]);
}

static void tone_coef(amp *a)
{
    const double b = taper(a->v[P_BASS]), t = a->v[P_TREBLE];
    double m = a->v[P_MID], r, q, A[9], B[3];
    /* q is singular at b = 0, m = 1: stay next to that corner */
    if (b < 2.5e-5 && m > 0.999) m = 0.999;
    r = 1.0 / (1.071366458 + 0.9333874443 * m);
    q = 1.0 / (0.4405878426 + 17.6235137 * b - 0.05674237367 * m
               + 15.35381876 * b * m - 0.3838454689 * m * m);
    A[0] = -16954.63288 * r * (1.148912529 + 0.8703882798 * m);
    A[1] = r * (19479.39014 + 14757.11375 * m);
    A[2] = -19479.39014 * r;
    A[3] = r * (221.3567062 + 167.6944744 * m);
    A[4] = -501.1066633 * q * (1.780258408 + 7.26636085 * b + 1.348680612 * m
                               + 5.504818826 * b * m - 0.1376204706 * m * m);
    A[5] = q * (892.0993506 + 3641.221839 * b + 606.8703066 * m);
    A[6] = -221.3567062 * r;
    A[7] = A[5];
    A[8] = -6468.793402 * q * (0.2317232232 + 4.315493226 * b);
    B[0] = r * 19479.39014;
    B[1] = r * -221.3567062;
    B[2] = r * 1697.068081;
    trapeze(3, 1, 2.0 * a->fs, A, B, a->tm[0]);
    a->tc[0] = -0.3611575593 * r * (0.3370999312 * m + 2.966479395 * t + 2.247332875 * m * t);
    a->tc[1] = -0.9325048082 * r * (1.0 - t) * (1.148912529 + 0.8703882798 * m);
    a->tc[2] = 1.071366458 * r * (1.0 - t);
    a->td = r * (1.071366458 * t + 0.9333874443 * m);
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
        bq_scale(&a->c_pr, db_gain(-32.24631));
    }
    if (changed & (1u << P_SPRING)) {
        a->sp.mix = a->v[P_SPRING] / 16.0f;
        if (a->sp.mix <= 0.0f) spring_clear(&a->sp);
    }
    if (changed & (1u << P_VOLUME))
        a->drive = 4.001124f * a->v[P_VOLUME] * a->v[P_VOLUME];
    if (changed & (1u << P_CAB)) cab_set(&a->cab, a->fs, a->v[P_CAB]);
}

/* Curve C1: 1001 points, step 0.002 from -0.998. Input gain included. */
static void clip_run(const amp *a, double *x, int n)
{
    const float g = (float)(a->g_lp * 500.0);
    int i;
    for (i = 0; i < n; i++) {
        float u = (float)x[i] * g + 499.0f, f;
        int k;
        if (u < 0.0f) u = 0.0f;
        if (u > (float)(C1_N - 1)) u = (float)(C1_N - 1);
        k = (int)u;
        if (k > C1_N - 2) k = C1_N - 2;
        f = u - (float)k;
        x[i] = a->c1[k] + f * (a->c1[k + 1] - a->c1[k]);
    }
}

static void tone_run(amp *a, double *x, int n)
{
    double x0 = a->tx[0], x1 = a->tx[1], x2 = a->tx[2], u1 = a->tu;
    double (*m)[4] = a->tm;
    int i;
    for (i = 0; i < n; i++) {
        double u = x[i], e = u + u1, y0, y1, y2;
        y0 = m[0][0] * x0 + m[0][1] * x1 + m[0][2] * x2 + m[0][3] * e;
        y1 = m[1][0] * x0 + m[1][1] * x1 + m[1][2] * x2 + m[1][3] * e;
        y2 = m[2][0] * x0 + m[2][1] * x1 + m[2][2] * x2 + m[2][3] * e;
        x0 = y0; x1 = y1; x2 = y2; u1 = u;
        x[i] = a->tc[0] * x0 + a->tc[1] * x1 + a->tc[2] * x2 + a->td * u;
    }
    a->tx[0] = x0; a->tx[1] = x1; a->tx[2] = x2; a->tu = u1;
}

/* Power stage with its sagging supply. */
static void power_run(amp *a, double *x, int n)
{
    double P = a->px[0], I = a->px[1], U = a->px[2];
    float J = a->pj, i1 = a->pi, j1 = a->pjj;
    double (*m)[5] = a->pm;
    const float g = a->drive * 150.0f;
    int k;
    for (k = 0; k < n; k++) {
        float u = (float)x[k] * g + 600.0f, f, wp, wu, w[4], o[3];
        const float *r0, *r1;
        double e1, e2, p, i, uu;
        int q, s, c;

        /* tube network: linear in the drive, bilinear in the two supplies */
        if (u < 0.0f) u = 0.0f;
        if (u > (float)(NU - 1)) u = (float)(NU - 1);
        q = (int)u;
        if (q > NU - 2) q = NU - 2;
        f = u - (float)q;
        c = 0;
        if (P < 470.0) wp = (float)(P - 415.0) * (1.0f / 55.0f);
        else { wp = (float)(P - 470.0) * (1.0f / 30.0f); c = 3; }
        if (U < 468.0) wu = (float)(U - 410.0) * (1.0f / 58.0f);
        else { wu = (float)(U - 468.0) * (1.0f / 22.0f); c += 9; }
        wp = wp < 0.0f ? 0.0f : wp > 1.0f ? 1.0f : wp;
        wu = wu < 0.0f ? 0.0f : wu > 1.0f ? 1.0f : wu;
        w[3] = wp * wu; w[2] = wu - w[3]; w[1] = wp - w[3]; w[0] = 1.0f - wp - w[2];
        r0 = a->net + q * NCELL + c;
        r1 = r0 + NCELL;
        for (s = 0; s < 3; s++) {
            float v0 = w[0] * r0[s] + w[1] * r0[s + 3] + w[2] * r0[s + 9] + w[3] * r0[s + 12];
            float v1 = w[0] * r1[s] + w[1] * r1[s + 3] + w[2] * r1[s + 9] + w[3] * r1[s + 12];
            o[s] = v0 + f * (v1 - v0);
        }

        /* supply: advance without the new J, solve J, add its share */
        e1 = (double)(J + o[1] + i1);
        e2 = (double)(o[2] + j1);
        p = m[0][0] * P + m[0][1] * I + m[0][2] * U + m[0][3] * e1 + m[0][4] * e2;
        i = m[1][0] * P + m[1][1] * I + m[1][2] * U + m[1][3] * e1 + m[1][4] * e2;
        uu = m[2][0] * P + m[2][1] * I + m[2][2] * U + m[2][3] * e1 + m[2][4] * e2;
        J = rectifier(a, (float)(483.5 - p));
        P = p + m[0][3] * J;
        I = i + m[1][3] * J;
        U = uu + m[2][3] * J;
        i1 = o[1]; j1 = o[2];
        x[k] = o[0];
    }
    a->px[0] = P; a->px[1] = I; a->px[2] = U;
    a->pj = J; a->pi = i1; a->pjj = j1;
}

static void process(void *st, float *lr, int frames)
{
    amp *a = (amp *)st;
    double x[BLK];
    int i;
    if (!a->ok) return;
    for (i = 0; i < frames; i++) x[i] = 0.5 * ((double)lr[2 * i] + lr[2 * i + 1]);
    bq_run(&a->c_hp, &a->s_hp, x, frames);
    bq_run(&a->c_sh, &a->s_sh, x, frames);
    bq_run(&a->c_lp, &a->s_lp, x, frames);
    clip_run(a, x, frames);
    tone_run(a, x, frames);
    bq_run(&a->c_pr, &a->s_pr, x, frames);
    spring_run(&a->sp, x, frames);
    power_run(a, x, frames);
    bq_run(&a->c_out, &a->s_out, x, frames);
    cab_run(&a->cab, x, lr, frames);

    flush_tiny(&a->s_hp.z1, 2);
    flush_tiny(&a->s_sh.z1, 2);
    flush_tiny(&a->s_lp.z1, 2);
    flush_tiny(a->tx, 3);
    flush_tiny(&a->s_pr.z1, 2);
    flush_tiny(&a->sp.sbp.z1, 2);
    flush_tiny(&a->sp.spk.z1, 2);
    flush_tiny(&a->s_out.z1, 2);
}

const sp_fx_vt sp_fx_brit_lead2 = {
    0x4f8, "British Tube Lead", NPAR, def_raw, slew, pnames, NULL,
    create, destroy, setup, reset, set_params, NULL, process, law
};
