/* sp_fx_csr_hall.c - 0x507 CSR Hall: two input all-pass chains feeding a
 * loop of six stages, with four slow LFOs that cross-fade moving output taps.
 *
 * Every delay inside the loop is longer than a block, so the network runs
 * stage by stage over whole blocks (short vector loops, few live pointers)
 * instead of frame by frame. The delay lines are single precision and hold
 * exactly the length they need.
 *
 * CSR_STILL (tests): the output taps never jump. */
/* Clean-room: written from a behaviour sheet and test measurements only, by an
 * author who had access neither to the original program nor to any earlier
 * version of this effect. */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "sp_fx.h"

#define MAXN SP_FX_BLOCK        /* longest run of frames handled at once */
#define TMPN (MAXN + 8)         /* temporaries: room for vector overshoot */
#define LFO_BITS 9
#define LFO_N (1 << LFO_BITS)
#define ROT_GAIN 0.98059

/* Four floats at any address (GCC/Clang vector extension; NEON on ARM).
 * Loops step by 4 and may overshoot by up to 3 frames: what they write past
 * the end is always overwritten before it is read. */
typedef float vf __attribute__((vector_size(16), aligned(4), may_alias));
#define V(p) (*(vf *)(p))
#define VC(p) (*(const vf *)(p))

/* ---- delay lines ----
 * Ring of len frames followed by a copy of its first MAXN frames, so that any
 * run of MAXN frames can be read (or written) through a plain pointer. */
typedef struct { float *b; int len, pos; } line;

/* Pointer to the run that starts d frames before the current one. */
static inline const float *rd(const line *l, int d)
{
    int i = l->pos - d;
    if (i < 0) i += l->len;
    return l->b + i;
}

static inline float *wr(line *l) { return l->b + l->pos; }

/* Make the n frames just written through wr() visible on both ring ends. */
static inline void commit(line *l, int n)
{
    int p = l->pos, e = p + n;
    if (e > l->len) memcpy(l->b, l->b + l->len, (size_t)(e - l->len) * sizeof(float));
    if (p < MAXN)
        memcpy(l->b + l->len + p, l->b + p, (size_t)((e < MAXN ? e : MAXN) - p) * sizeof(float));
}

static inline void advance(line *l, int n)
{
    l->pos += n;
    if (l->pos >= l->len) l->pos -= l->len;
}

/* ---- prime numbers: bit i of the sieve is set when 2 i + 1 is prime ---- */
typedef struct { uint32_t *bits; int limit; } sieve;

static int sieve_make(sieve *s, int limit)
{
    int words = limit / 64 + 1, n = words * 32, i, j;
    free(s->bits);
    s->bits = malloc((size_t)words * sizeof(uint32_t));
    s->limit = 0;
    if (!s->bits) return -1;
    memset(s->bits, 0xff, (size_t)words * sizeof(uint32_t));
    s->bits[0] &= ~1u;                              /* 1 is not prime */
    for (i = 1; 2 * i * (i + 1) < n; i++)
        if (s->bits[i >> 5] >> (i & 31) & 1u)
            for (j = 2 * i * (i + 1); j < n; j += 2 * i + 1)
                s->bits[j >> 5] &= ~(1u << (j & 31));
    s->limit = limit;
    return 0;
}

/* Smallest prime >= e; 1 when e <= 0. */
static int prime_from(const sieve *s, int e)
{
    int i, w;
    uint32_t m;
    if (e <= 0) return 1;
    if (e <= 2) return 2;
    if (e > s->limit - 128) e = s->limit - 128;     /* never reached */
    i = e >> 1;
    w = i >> 5;
    m = s->bits[w] & (0xffffffffu << (i & 31));
    while (!m) m = s->bits[++w];
    return 2 * (w * 32 + __builtin_ctz(m)) + 1;
}

/* Single precision products and sums, rounded one by one: -ffast-math must
 * not reorder or fuse them, a different truncation gives another delay. */
static inline float fmulx(float a, float b) { volatile float r = a * b; return r; }
static inline float faddx(float a, float b) { volatile float r = a + b; return r; }
static inline float fdivx(float a, float b) { volatile float d = b, r = a / d; return r; }

/* ---- small tools ---- */
typedef struct { float x, target, step; } ramp;

/* Current value for each frame, then one constant step towards the target. */
static void ramp_fill(ramp *r, float *out, int n)
{
    float x = r->x, t = r->target, st = r->step;
    int i;
    for (i = 0; i < n && x != t; i++) {
        out[i] = x;
        if (x < t) { x += st; if (x > t) x = t; }
        else       { x -= st; if (x < t) x = t; }
    }
    for (; i < n; i++) out[i] = x;
    r->x = x;
}

static float knob(float p)
{
    if (p >= 0.99609375f) return 1.0f;
    return p > 0.0f ? p : 0.0f;
}

static float pole_k(float f, float fs) { return 1.0f - expf(-6.283f * f / fs); }

static inline uint32_t rnd(uint32_t *s) { return *s = *s * 1664525u + 1013904223u; }

/* Input rotation (0 to 45 degrees after a reset); the output one is the same. */
typedef struct {
    double c, s, dc, ds;
    int left, count;
    float vc[TMPN], vs[TMPN];       /* coefficients of the current run */
} rot;

static void rot_setup(rot *r, double fs)
{
    double step = 4.41 * 512.0 / fs, a = step * 3.14159265358979323846 / 180.0;
    r->count = (int)ceil(45.0 / step);
    r->dc = cos(a);
    r->ds = sin(a);
}

static void rot_reset(rot *r)
{
    r->c = r->s = ROT_GAIN * 0.70710678118654752440;
    r->left = r->count;
}

/* Fill the coefficients of n frames; 0 when the rotation is over. */
static int rot_fill(rot *r, int n)
{
    int i;
    if (!r->left) return 0;
    for (i = 0; i < n; i++) {
        double t = r->c;
        r->vc[i] = (float)t;
        r->vs[i] = (float)r->s;
        if (!r->left) continue;
        if (--r->left) {
            r->c = t * r->dc + r->s * r->ds;
            r->s = r->s * r->dc - t * r->ds;
        } else {
            r->c = ROT_GAIN;
            r->s = 0.0;
        }
    }
    return 1;
}

static void rot_apply(const rot *r, int moving, float *a, float *b, int n)
{
    int i;
    if (!moving) {
        for (i = 0; i < n; i += 4) {
            V(a + i) *= (float)ROT_GAIN;
            V(b + i) *= (float)ROT_GAIN;
        }
        return;
    }
    for (i = 0; i < n; i++) {
        float g = a[i], d = b[i];
        a[i] = r->vc[i] * g + r->vs[i] * d;
        b[i] = r->vc[i] * d + r->vs[i] * g;
    }
}

/* All-pass with a fixed gain; d >= n. The output goes to y, w to the line. */
static void ap_run(line *l, int d, float g, const float *x, float *y, int n)
{
    const float *r = rd(l, d);
    float *w = wr(l);
    int i;
    for (i = 0; i < n; i += 4) {
        vf in = VC(x + i), o = VC(r + i) - g * in;
        V(w + i) = g * o + in;
        V(y + i) = o;
    }
    commit(l, n);
}

/* Input all-pass: any d >= 1, moves its own line. x and y must differ. */
static void ap_in(line *l, int d, float g, const float *x, float *y, int n)
{
    while (n > 0) {
        int m = n < d ? n : d;
        ap_run(l, d, g, x, y, m);
        advance(l, m);
        x += m; y += m; n -= m;
    }
}

enum {
    L_AG0, L_AG1, L_AD0, L_AD1,             /* input all-passes */
    L_P, L_Q,                               /* loop feeds */
    L_S1, L_S2, L_S3, L_S4, L_S5, L_S6,     /* stage outputs */
    L_W1, L_W2, L_J3, L_M3, L_W4, L_W5, L_J6, L_M6,
    NLINES
};

/* Longest nominal delay of each line at 44100 Hz (Size at maximum). */
static const int line_max[NLINES] = {
    390, 610, 450, 740,
    15213 + 441, 11617 + 441,
    7960, 5950, 4471, 7610, 5680, 5201,
    1170, 2260, 901, 3379, 1290, 2280, 701, 2149
};

/* Delays of the form N(k). */
enum {
    D_S6, D_AP1, D_S1, D_AP2, D_S2, D_J3, D_M3, D_S3, D_AP4, D_S4, D_AP5, D_S5,
    D_J6, D_M6, D_Q110,
    A_J6, A_M3, A_S2, A_S3, A_S5, A_S6,
    B_W2, B_M3, B_W5, B_S4, B_S2, B_S6, B_S2B, B_S3, B_S5, B_S6B,
    ND
};
static const short delay_k[ND] = {
    5201, 1170, 7960, 2260, 5950, 901, 3379, 4471, 1290, 7610, 2280, 5680,
    701, 2149, 110,
    451, 770, 1330, 3240, 5400, 3430,
    480, 2430, 1530, 5900, 2220, 1640, 5290, 1770, 3230, 4320
};

/* Taps moved by an LFO. */
enum { J_S4A, J_S1A, J_S4B, J_S1B, J_S2, J_S5, J_S1C, J_S4C, NJ };
static const struct { short k; short lfo; } jump_k[NJ] = {
    { 1820, 0 }, { 7390, 1 }, { 4470, 1 }, { 2070, 2 },
    { 1330, 3 }, { 790, 3 }, { 5610, 3 }, { 3020, 3 }
};

typedef struct {
    float fs, r;                    /* rate, rate / 44100 */
    int maxn;                       /* longest run of frames */
    float *mem;
    size_t mem_len;
    line l[NLINES];
    sieve primes;

    float z;                        /* Size factor; < 0: not set yet */
    int e_in[4];                    /* input all-pass delays */
    int d[ND], j[NJ];
    int p1, p2, p3, p4;             /* taps of P */
    int q1, q2, q3;                 /* taps of Q */

    float diff, t;                  /* Diffusion, loop gain */
    float hk, hg, lk, lg;           /* damping: poles and gains */
    float ok;                       /* output low-pass pole */
    float hm[4], lm[4], om[2];      /* filter memories */

    ramp in, out, wet, dry;
    rot rt;
    uint32_t inc, ph[4];            /* LFO phases, 2^32 = one cycle */
    uint32_t wrap[4];               /* frames left before each LFO wraps */
    uint32_t noise, jumps;          /* random generators */
    float lfo[LFO_N + 1];           /* l(phase) */
    float inv[LFO_N + 1];           /* 1 / (1 - (l / 2)^2) */
} hall;

static const uint32_t phase0[4] = { 0u, 0x80000000u, 0xd5555555u, 0x55555555u };

static int prime_z(const hall *s, int k)
{
    return prime_from(&s->primes, (int)fmulx(fmulx(s->z, (float)k), s->r));
}

static int prime_q(const hall *s, int a, int b, int c)
{
    float v = fmulx(fmulx(0.66f, s->z), (float)a);
    v = faddx(faddx(v, fmulx(s->z, (float)b)), (float)c);
    return prime_from(&s->primes, (int)fmulx(v, s->r));
}

static void still_taps(hall *s)
{
    int i;
    for (i = 0; i < NJ; i++) s->j[i] = prime_z(s, jump_k[i].k);
}

/* All delays, from the Size factor. */
static void set_delays(hall *s)
{
    static const short ek[4] = { 390, 610, 450, 740 };
    int i, pre = (int)(s->fs / 100.0f);
    for (i = 0; i < 4; i++) {
        int e = (int)fmulx(fmulx(s->z, (float)ek[i]), s->r);
        s->e_in[i] = e > 1 ? e : 1;
    }
    for (i = 0; i < ND; i++) s->d[i] = prime_z(s, delay_k[i]);
    /* The common pre-delay of P and Q is added to their taps. */
    s->p1 = pre + prime_q(s, 4038, 880, 443);
    s->p2 = pre + prime_q(s, 18618, 880, 2044);
    s->p3 = pre + prime_q(s, 12111, 290, 1329);
    s->p4 = pre + prime_from(&s->primes, (int)fmulx(86.0f, s->r));
    s->q1 = pre + prime_q(s, 2146, 250, 235);
    s->q2 = pre + prime_q(s, 14765, 250, 1621);
    s->q3 = pre + prime_q(s, 7322, 650, 803);
    still_taps(s);
}

/* LFO i has just wrapped: its taps go to new random places. */
static void jump(hall *s, int i)
{
#ifndef CSR_STILL
    float q = (float)(int32_t)rnd(&s->jumps) * (1.0f / 2147483648.0f);
    int t;
    for (t = 0; t < NJ; t++)
        if (jump_k[t].lfo == i) {
            int d = (int)((111.44828f * q + (float)jump_k[t].k) * s->z * s->r);
            s->j[t] = d > 1 ? d : 1;
        }
#else
    (void)s; (void)i;
#endif
}

static uint32_t frames_to_wrap(const hall *s, int i)
{
    return (0xffffffffu - s->ph[i]) / s->inc + 1u;
}

static void *hall_create(void)
{
    static const double a[10] = { 0.26496, -0.89515, -0.22149, -0.08227, -0.03124,
                                  -0.01493, -0.0074, -0.00421, -0.00243, -0.00162 };
    hall *s = calloc(1, sizeof *s);
    int i, k;
    if (!s) return NULL;
    for (i = 0; i <= LFO_N; i++) {
        double x = 2.0 * 3.14159265358979323846 * i / LFO_N, y = a[0];
        for (k = 1; k < 10; k++) y += a[k] * cos(k * x);
        y = 0.5 * (y + 1.0);
        s->lfo[i] = (float)y;
        s->inv[i] = (float)(1.0 / (1.0 - 0.25 * y * y));
    }
    s->z = -1.0f;
    s->t = 0.5f;
    s->hk = s->lk = s->hg = s->lg = 1.0f;
    return s;
}

static void hall_destroy(void *st)
{
    hall *s = st;
    if (!s) return;
    free(s->mem);
    free(s->primes.bits);
    free(s);
}

static void hall_reset(void *st)
{
    hall *s = st;
    int i;
    if (!s->mem) return;
    memset(s->mem, 0, s->mem_len * sizeof(float));
    for (i = 0; i < NLINES; i++) s->l[i].pos = 0;
    memset(s->hm, 0, sizeof s->hm);
    memset(s->lm, 0, sizeof s->lm);
    memset(s->om, 0, sizeof s->om);
    s->in.x = s->out.x = 0.0f;
    s->wet.x = s->dry.x = 0.707f;
    rot_reset(&s->rt);
    for (i = 0; i < 4; i++) {
        s->ph[i] = phase0[i];
        s->wrap[i] = frames_to_wrap(s, i);
    }
    s->noise = 0x12345678u;
    s->jumps = 0x2545f491u;
    if (s->z >= 0.0f) still_taps(s);
}

static void hall_setup(void *st, float fs, uint32_t mode)
{
    hall *s = st;
    size_t total = 0;
    int i;
    (void)mode;
    s->fs = fs;
    s->r = fdivx(fs, 44100.0f);
    s->maxn = s->r >= 1.0f ? MAXN : 8;      /* must stay below the loop delays */
    free(s->mem);
    s->mem = NULL;
    if (sieve_make(&s->primes, (int)(15300.0f * s->r) + 512) != 0) return;
    for (i = 0; i < NLINES; i++) {
        /* + 72: widest gap between primes in this range */
        s->l[i].len = (int)((float)line_max[i] * s->r) + 72 + 2 * MAXN;
        total += (size_t)s->l[i].len + TMPN;
    }
    s->mem = malloc(total * sizeof(float));
    if (!s->mem) return;
    s->mem_len = total;
    for (total = 0, i = 0; i < NLINES; i++) {
        s->l[i].b = s->mem + total;
        total += (size_t)s->l[i].len + TMPN;
    }
    s->in.target = 0.758577585f;
    s->out.target = 1.0f;
    s->in.step = s->out.step = s->wet.step = s->dry.step = 4.41f / fs;
    rot_setup(&s->rt, fs);
    s->inc = (uint32_t)(1.307211 / fs * 4294967296.0 + 0.5);
    s->ok = pole_k(4100.0f, fs);
    s->z = -1.0f;
    hall_reset(s);
}

static float mix_law(float x)
{
    return x <= 0.0f ? 1.0f : x >= 1.0f ? 0.0f : cosf(1.57079633f * x);
}

static void hall_set_params(void *st, const float *p, uint32_t changed)
{
    hall *s = st;
    if (!s->mem) return;
    if (changed & 1u) {
        float v = knob(p[0]);
        s->wet.target = mix_law(1.0f - v);
        s->dry.target = mix_law(v);
    }
    if (changed & 2u) s->diff = knob(p[1]);
    if (changed & 4u) s->t = 0.98f * knob(p[2]);
    if (changed & 0x30u) {
        float v5 = knob(p[5]);
        s->hg = v5 >= 1.0f ? 0.0f : v5 <= 0.0f ? 1.0f : powf(10.0f, -0.6f * v5);
        /* At 0 dB the memory follows the input: same as a pole gain of 1. */
        s->hk = s->hg == 1.0f ? 1.0f : pole_k(20.0f * powf(1000.0f, knob(p[4])), s->fs);
    }
    if (changed & 0x0cu) {
        float b = 3.8f * knob(p[3]) + 0.2f, g;
        if (b >= 1.0f) {
            float t = (b - 1.0f) * (1.0f / 3.0f);
            g = t / (s->t > 0.1f ? s->t : 0.1f) + 1.0f - t;
        } else {
            float u = (5.0f * b - 1.0f) * 0.25f;
            if (u < 0.0f) u = 0.0f;
            g = u + 1e-9f * (1.0f - u);
        }
        s->lg = g < 1e-5f ? 0.0f : g;
        s->lk = g == 1.0f ? 1.0f : pole_k(219.0f, s->fs);
    }
    if (changed & 0x40u) {
        float z = fdivx(faddx(knob(p[6]), 0.111111119f), 1.11111116f);
        if (z != s->z) {
            s->z = z;
            set_delays(s);
        }
    }
}

/* Four damping filters side by side, in place. */
static void damp4(hall *s, float *a, float *b, float *c, float *d, int n)
{
    vf hm = VC(s->hm), lm = VC(s->lm);
    const float hk = s->hk, hg = s->hg, lk = s->lk, lg = s->lg;
    int i;
    for (i = 0; i < n; i++) {
        vf x = { a[i], b[i], c[i], d[i] };
        x -= hm;
        hm += hk * x;
        x = hm + hg * (x - hk * x);         /* x - new hm */
        lm += lk * (x - lm);
        x += (lg - 1.0f) * lm;
        a[i] = x[0]; b[i] = x[1]; c[i] = x[2]; d[i] = x[3];
    }
    V(s->hm) = hm;
    V(s->lm) = lm;
}

/* Nested all-pass with moving gains ge / 2 (outer) and gi / 2 (inner). */
static void ap2_run(line *lj, line *lm, int de, int di, const float *ge, const float *gi,
                    const float *x, float *y, int n)
{
    const float *rj = rd(lj, de), *rm = rd(lm, di);
    float *wj = wr(lj), *wm = wr(lm);
    int i;
    for (i = 0; i < n; i += 4) {
        vf a = 0.5f * VC(ge + i), b = 0.5f * VC(gi + i), in = VC(x + i);
        vf o = VC(rj + i) - a * in, w = a * o + in, jn = VC(rm + i) - b * w;
        V(wj + i) = jn;
        V(wm + i) = b * jn + w;
        V(y + i) = o;
    }
    commit(lj, n);
    commit(lm, n);
}

/* n <= maxn frames, no LFO wrap inside. */
static void run(hall *s, float *lr, int n)
{
    line *l = s->l;
    const int *d = s->d, *j = s->j;
    const float t = s->t, g = -0.6574f * s->diff;
    float a[TMPN], b[TMPN], c[TMPN], gn[TMPN], wet[TMPN], dry[TMPN];
    float x1[TMPN], x2[TMPN], x3[TMPN], x4[TMPN], x5[TMPN], x6[TMPN];
    float lf[4][TMPN], inv[TMPN];
    int i, k, moving = rot_fill(&s->rt, n);

    /* LFOs */
    for (k = 0; k < 4; k++) {
        uint32_t ph = s->ph[k];
        for (i = 0; i < n; i++, ph += s->inc) {
            const float *q = s->lfo + (ph >> (32 - LFO_BITS));
            float f = (float)(int32_t)(ph & ((1u << (32 - LFO_BITS)) - 1u)) * (1.0f / (1u << (32 - LFO_BITS)));
            lf[k][i] = q[0] + f * (q[1] - q[0]);
            if (k == 2) {
                q += s->inv - s->lfo;
                inv[i] = q[0] + f * (q[1] - q[0]);
            }
        }
        s->ph[k] = ph;
    }

    /* Input */
    ramp_fill(&s->in, gn, n);
    for (i = 0; i < n; i++) {
        float w = (float)(int32_t)rnd(&s->noise) * (1e-7f / 2147483648.0f);
        a[i] = lr[2 * i] * gn[i] + w;
        b[i] = lr[2 * i + 1] * gn[i] + w;
    }
    rot_apply(&s->rt, moving, a, b, n);
    ap_in(&l[L_AG0], s->e_in[0], g, a, c, n);
    ap_in(&l[L_AG1], s->e_in[1], g, c, a, n);
    ap_in(&l[L_AD0], s->e_in[2], -0.75f * s->diff, b, c, n);
    ap_in(&l[L_AD1], s->e_in[3], g, c, b, n);
    {
        float *p = wr(&l[L_P]), *q = wr(&l[L_Q]);
        for (i = 0; i < n; i += 4) {
            V(p + i) = 0.4314f * VC(a + i);
            V(q + i) = 0.4314f * VC(b + i);
        }
        commit(&l[L_P], n);
        commit(&l[L_Q], n);
    }

    /* Stage inputs: they only read frames older than this block. The feedback
     * closes the loop with one more frame (+ 1). */
    {
        const float *f = rd(&l[L_S6], d[D_S6] + 1), *u = rd(&l[L_P], s->p1), *v = rd(&l[L_P], s->p2);
        for (i = 0; i < n; i += 4)
            V(x1 + i) = t * VC(f + i) + 0.909046710f * VC(u + i) + 0.1818f * VC(v + i);
        f = rd(&l[L_S1], d[D_S1]); u = rd(&l[L_P], s->p3);
        for (i = 0; i < n; i += 4) V(x2 + i) = t * VC(f + i) + 0.6363f * VC(u + i);
        f = rd(&l[L_S2], d[D_S2]); u = rd(&l[L_P], s->p4);
        for (i = 0; i < n; i += 4) V(x3 + i) = t * VC(f + i) + 0.0909f * VC(u + i);
        f = rd(&l[L_S3], d[D_S3]); u = rd(&l[L_Q], s->q1); v = rd(&l[L_Q], s->q2);
        for (i = 0; i < n; i += 4)
            V(x4 + i) = t * VC(f + i) + 0.909046710f * VC(u + i) + 0.1818f * VC(v + i);
        f = rd(&l[L_S4], d[D_S4]); u = rd(&l[L_Q], s->q3);
        for (i = 0; i < n; i += 4) V(x5 + i) = t * VC(f + i) + 0.6363f * VC(u + i);
        f = rd(&l[L_S5], d[D_S5]); u = rd(&l[L_Q], d[D_Q110] + (int)(s->fs / 100.0f));
        for (i = 0; i < n; i += 4) V(x6 + i) = t * VC(f + i) + 0.0909f * VC(u + i);
    }
    damp4(s, x1, x2, x4, x5, n);

    /* Stages */
    ap_run(&l[L_W1], d[D_AP1], -0.5f, x1, wr(&l[L_S1]), n);
    ap_run(&l[L_W2], d[D_AP2], 0.5f, x2, wr(&l[L_S2]), n);
    ap2_run(&l[L_J3], &l[L_M3], d[D_J3], d[D_M3], lf[3], lf[2], x3, wr(&l[L_S3]), n);
    ap_run(&l[L_W4], d[D_AP4], -0.5f, x4, wr(&l[L_S4]), n);
    ap_run(&l[L_W5], d[D_AP5], 0.5f, x5, wr(&l[L_S5]), n);
    ap2_run(&l[L_J6], &l[L_M6], d[D_J6], d[D_M6], lf[2], lf[3], x6, wr(&l[L_S6]), n);
    for (k = L_S1; k <= L_S6; k++) commit(&l[k], n);

    /* Outputs, a few taps at a time */
    {
        const float *u = rd(&l[L_J6], d[A_J6]), *v = wr(&l[L_S3]), *w = rd(&l[L_M3], d[A_M3]);
        const float *x = wr(&l[L_W5]), *y = rd(&l[L_S2], d[A_S2] + d[D_AP2]);
        for (i = 0; i < n; i += 4)
            V(a + i) = 0.75f * (VC(u + i) * VC(inv + i) + VC(v + i)) + VC(w + i)
                     + VC(lf[2] + i) * (1.08f * VC(x + i) + 0.81f * VC(y + i));
        u = wr(&l[L_S1]); v = rd(&l[L_S4], j[J_S4A]);
        w = rd(&l[L_S1], j[J_S1A]); x = rd(&l[L_S4], j[J_S4B]);
        for (i = 0; i < n; i += 4)
            V(a + i) += 0.81f * (VC(lf[0] + i) * (VC(u + i) + VC(v + i))
                               + VC(lf[1] + i) * (VC(w + i) + VC(x + i)));
        u = rd(&l[L_S2], j[J_S2]); v = rd(&l[L_S5], j[J_S5]);
        for (i = 0; i < n; i += 4)
            V(a + i) += 0.81f * VC(lf[3] + i) * (VC(u + i) + VC(v + i));
        u = wr(&l[L_S2]); v = rd(&l[L_S3], d[A_S3]);
        w = rd(&l[L_S5], d[A_S5]); x = rd(&l[L_S6], d[A_S6]);
        for (i = 0; i < n; i += 4)
            V(a + i) += 0.5625f * (VC(u + i) + VC(v + i) + VC(w + i) + VC(x + i));

        u = rd(&l[L_W2], d[B_W2]); v = rd(&l[L_M3], d[B_M3]); w = rd(&l[L_W5], d[B_W5]);
        x = wr(&l[L_M6]); y = rd(&l[L_S4], d[B_S4]);
        for (i = 0; i < n; i += 4)
            V(b + i) = VC(u + i) + VC(v + i) + VC(w + i) + VC(x + i) + 0.64f * VC(y + i);
        u = rd(&l[L_S1], j[J_S1B]); v = wr(&l[L_S4]);
        w = rd(&l[L_S1], j[J_S1C]); x = rd(&l[L_S4], j[J_S4C]);
        for (i = 0; i < n; i += 4)
            V(b + i) += 0.81f * (VC(lf[2] + i) * (VC(u + i) + VC(v + i))
                               + VC(lf[3] + i) * (VC(w + i) + VC(x + i)));
        u = rd(&l[L_S2], d[B_S2]); v = rd(&l[L_S6], d[B_S6]);
        for (i = 0; i < n; i += 4) V(b + i) += 0.75f * (VC(u + i) + VC(v + i));
        u = rd(&l[L_S2], d[B_S2B]); v = rd(&l[L_S3], d[B_S3]);
        w = rd(&l[L_S5], d[B_S5]); x = rd(&l[L_S6], d[B_S6B]);
        for (i = 0; i < n; i += 4)
            V(b + i) += 0.5625f * (VC(u + i) + VC(v + i) + VC(w + i) + VC(x + i));
    }
    for (k = L_P; k < NLINES; k++) advance(&l[k], n);

    /* Output gain, rotation, low-pass, mix */
    ramp_fill(&s->out, gn, n);
    for (i = 0; i < n; i += 4) {
        V(a + i) *= VC(gn + i);
        V(b + i) *= VC(gn + i);
    }
    rot_apply(&s->rt, moving, a, b, n);
    ramp_fill(&s->wet, wet, n);
    ramp_fill(&s->dry, dry, n);
    {
        float ma = s->om[0], mb = s->om[1];
        const float ok = s->ok;
        for (i = 0; i < n; i++) {
            ma += ok * (a[i] - ma);
            mb += ok * (b[i] - mb);
            lr[2 * i] = wet[i] * ma + dry[i] * lr[2 * i];
            lr[2 * i + 1] = wet[i] * mb + dry[i] * lr[2 * i + 1];
        }
        s->om[0] = ma;
        s->om[1] = mb;
    }
}

static void hall_process(void *st, float *lr, int frames)
{
    hall *s = st;
    if (!s->mem || s->z < 0.0f) return;
    while (frames > 0) {
        int n = frames < s->maxn ? frames : s->maxn, i;
        for (i = 0; i < 4; i++)
            if (s->wrap[i] < (uint32_t)n) n = (int)s->wrap[i];
        run(s, lr, n);
        for (i = 0; i < 4; i++)
            if (!(s->wrap[i] -= (uint32_t)n)) {
                s->wrap[i] = frames_to_wrap(s, i);
                jump(s, i);
            }
        lr += 2 * n;
        frames -= n;
    }
}

static float hall_law(int idx, float p)
{
    float v = knob(p);
    switch (idx) {
    case 0: case 1: return 100.0f * v;
    case 3: return 3.8f * v + 0.2f;
    case 4: return 20.0f * powf(1000.0f, v);
    case 5: return 24.0f * v;
    case 6: return 36.0f * v + 4.0f;
    default: return v;
    }
}

static const float hall_def[7] = { 128.0f, 83.0f, 69.0f, 34.0f, 97.0f, 124.0f, 119.0f };
static const float hall_slew[7] = { 0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f };
static const char *const hall_names[7] = {
    "Mix", "Diffusion", "Rev Time", "Low Time", "High Freq", "High Damp", "Size"
};
static const char *const hall_units[7] = { "%", "%", "s", "x", "Hz", "dB", "m" };

const sp_fx_vt sp_fx_csr_hall = {
    0x507, "Hall Reverb", 7, hall_def, hall_slew, hall_names, hall_units,
    hall_create, hall_destroy, hall_setup, hall_reset, hall_set_params, NULL, hall_process, hall_law
};
