/* sp_fx_csr_plate.c - 0x508 CSR Plate: two input all-pass chains feeding a
 * loop of five stages, three of them with a slowly moving gain.
 *
 * Every delay inside the loop is longer than a block, so the network runs
 * stage by stage over whole blocks (short vector loops, few live pointers)
 * instead of frame by frame. The delay lines are single precision and hold
 * exactly the length they need. */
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
    L_AG0, L_AG1, L_AG2, L_AD0, L_AD1, L_AD2,   /* input all-passes */
    L_P, L_Q,                                   /* loop feeds */
    L_U1, L_U2, L_U3, L_U4, L_U5,               /* stage outputs */
    L_W1, L_W2, L_W3, L_W4, L_W5,               /* all-pass memories */
    L_C4, L_C5,                                 /* combs of stages 4 and 5 */
    NLINES
};

/* Longest nominal delay of each line at 44100 Hz (Size at maximum). */
static const int line_max[NLINES] = {
    80, 270, 460, 130, 230, 350,
    3060, 2130,
    8560, 3501, 7220, 6250, 5240,
    1220, 4410, 1110, 2320, 3890,
    2320, 3890
};

/* Delays of the form N(k). */
enum {
    D_U5, D_AP1, D_U1, D_AP2, D_U2, D_AP3, D_U3, D_AP4, D_U4, D_AP5,
    A_U1A, A_U1B, A_C2A, A_U3A, A_U3B, A_C5, A_U1C, A_U2, A_C2B, A_U3C, A_U4A, A_U4B, A_U5,
    B_U1A, B_C2, B_U3A, B_C4, B_C5, B_U1B, B_U1C, B_U2, B_U3B, B_U4A, B_U4B, B_U5,
    ND
};
static const short delay_k[ND] = {
    5240, 1220, 8560, 4410, 3501, 1110, 7220, 2320, 6250, 3890,
    650, 3100, 590, 1460, 3860, 2580, 5860, 1530, 3170, 6740, 3050, 5780, 1540,
    2070, 1710, 2720, 870, 810, 4840, 7410, 2880, 5450, 1460, 4550, 2880
};

typedef struct {
    float fs, r;                    /* rate, rate / 44100 */
    int maxn;                       /* longest run of frames */
    float *mem;
    size_t mem_len;
    line l[NLINES];
    sieve primes;

    float z;                        /* Size factor; < 0: not set yet */
    int e_in[6];                    /* input all-pass delays */
    int d[ND];
    int p1, p2, q1, q2, q3;         /* taps of P and Q */

    float diff, t;                  /* Diffusion, loop gain */
    float hk, hg, lk, lg;           /* damping: poles and gains */
    float ok;                       /* output low-pass pole */
    float hm[2], lm[2], om[2];      /* filter memories */

    ramp in, out, wet, dry;
    rot rt;
    uint32_t inc, ph;               /* LFO phase, 2^32 = one cycle */
    uint32_t noise;
    float lfo[LFO_N + 1];           /* g(phase) */
} plate;

static int prime_z(const plate *s, int k)
{
    return prime_from(&s->primes, (int)fmulx(fmulx(s->z, (float)k), s->r));
}

static int prime_i(const plate *s, int c, int k)
{
    int n = prime_from(&s->primes, (int)fmulx(s->z, (float)k));
    return prime_from(&s->primes, (int)fmulx((float)(c + 1 + n), s->r));
}

/* All delays, from the Size factor. */
static void set_delays(plate *s)
{
    static const short ek[6] = { 80, 270, 460, 130, 230, 350 };
    int i, pre = (int)fmulx(5.0f, s->r);
    for (i = 0; i < 6; i++) {
        int e = (int)fmulx(fmulx(s->z, (float)ek[i]), s->r);
        s->e_in[i] = e > 1 ? e : 1;
    }
    for (i = 0; i < ND; i++) s->d[i] = prime_z(s, delay_k[i]);
    s->p1 = prime_i(s, 443, 1000);
    s->p2 = prime_i(s, 2044, 1000);
    s->q1 = pre + prime_i(s, 239, 470);     /* pre-delay of Q added here */
    s->q2 = pre + prime_i(s, 1638, 470);
    s->q3 = pre + prime_i(s, 809, 300);
}

/* The slow wave, x in 0..1. */
static double wave(double x)
{
    const double pi = 3.14159265358979323846, p = 0.4998;
    if (x < 0.10422) return -p * sin(0.5 * pi * x / 0.10422);
    if (x < 0.39920) return -p;
    if (x < 0.60671) return -p * cos(pi * (x - 0.39920) / 0.20751);
    if (x < 0.89564) return p;
    return p * cos(0.5 * pi * (x - 0.89564) / 0.10436);
}

static void *plate_create(void)
{
    plate *s = calloc(1, sizeof *s);
    int i;
    if (!s) return NULL;
    for (i = 0; i <= LFO_N; i++) s->lfo[i] = (float)wave((double)i / LFO_N);
    s->z = -1.0f;
    s->t = 0.5f;
    s->hk = s->lk = s->hg = s->lg = 1.0f;
    return s;
}

static void plate_destroy(void *st)
{
    plate *s = st;
    if (!s) return;
    free(s->mem);
    free(s->primes.bits);
    free(s);
}

static void plate_reset(void *st)
{
    plate *s = st;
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
    s->ph = 0;
    s->noise = 0x12345678u;
}

static void plate_setup(void *st, float fs, uint32_t mode)
{
    plate *s = st;
    size_t total = 0;
    int i;
    (void)mode;
    s->fs = fs;
    s->r = fdivx(fs, 44100.0f);
    s->maxn = s->r >= 1.0f ? MAXN : 8;      /* must stay below the loop delays */
    free(s->mem);
    s->mem = NULL;
    if (sieve_make(&s->primes, (int)(8600.0f * s->r) + 1536) != 0) return;
    for (i = 0; i < NLINES; i++) {
        /* + 72: more than the widest gap between primes in this range */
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
    s->in.target = s->out.target = 1.0f;
    s->in.step = s->out.step = s->wet.step = s->dry.step = 4.41f / fs;
    rot_setup(&s->rt, fs);
    s->inc = (uint32_t)(0.3869816 / fs * 4294967296.0 + 0.5);
    s->ok = pole_k(10840.0f, fs);
    s->z = -1.0f;
    plate_reset(s);
}

static float mix_law(float x)
{
    if (x <= 0.0f) return 1.0f;
    if (x >= 1.0f) return 0.0f;
    return (float)(int)(256.0f * cosf(1.57079633f * x)) * (1.0f / 256.0f);
}

static void plate_set_params(void *st, const float *p, uint32_t changed)
{
    plate *s = st;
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
        s->hg = v5 >= 1.0f ? 0.0f : v5 <= 0.0f ? 1.0f : powf(10.0f, -1.2f * v5);
        /* At 0 dB the memory follows the input: same as a pole gain of 1. */
        s->hk = s->hg == 1.0f ? 1.0f : pole_k(20.0f * powf(1000.0f, knob(p[4])), s->fs);
    }
    if (changed & 0x0cu) {
        float v2 = knob(p[2]), b = 3.8f * knob(p[3]) + 0.2f;
        float db = v2 >= 1.0f ? 0.0f : -40.0f * log10f(v2 > 0.1f ? v2 : 0.1f);
        if (b < db) db = b;
        s->lg = db == 0.0f ? 1.0f : powf(10.0f, 0.05f * db);
        s->lk = db == 0.0f ? 1.0f : pole_k(219.0f, s->fs);
    }
    if (changed & 0x40u) {
        float z = fdivx(faddx(knob(p[6]), 0.111111119f), 1.11111116f);
        if (z != s->z) {
            s->z = z;
            set_delays(s);
        }
    }
}

/* Two damping filters side by side. */
static void damp2(plate *s, const float *a, const float *b, float *ya, float *yb, int n)
{
    float h0 = s->hm[0], h1 = s->hm[1], l0 = s->lm[0], l1 = s->lm[1];
    const float hk = s->hk, hg = s->hg, lk = s->lk, lg = s->lg - 1.0f;
    int i;
    for (i = 0; i < n; i++) {
        float x = a[i], y = b[i];
        h0 += hk * (x - h0);
        h1 += hk * (y - h1);
        x = h0 + hg * (x - h0);
        y = h1 + hg * (y - h1);
        l0 += lk * (x - l0);
        l1 += lk * (y - l1);
        ya[i] = x + lg * l0;
        yb[i] = y + lg * l1;
    }
    s->hm[0] = h0; s->hm[1] = h1;
    s->lm[0] = l0; s->lm[1] = l1;
}

/* All-pass with a moving gain, d >= n. */
static void ap_mod(line *l, int d, const float *g, const float *x, float *y, int n)
{
    const float *r = rd(l, d);
    float *w = wr(l);
    int i;
    for (i = 0; i < n; i += 4) {
        vf in = VC(x + i), k = VC(g + i), o = VC(r + i) - k * in;
        V(w + i) = k * o + in;
        V(y + i) = o;
    }
    commit(l, n);
}

/* Comb with a moving gain, d >= n. */
static void comb_mod(line *l, int d, const float *g, const float *x, int n)
{
    const float *r = rd(l, d);
    float *y = wr(l);
    int i;
    for (i = 0; i < n; i += 4) V(y + i) = VC(x + i) + VC(g + i) * VC(r + i);
    commit(l, n);
}

/* n <= maxn frames. */
static void run(plate *s, float *lr, int n)
{
    /* The combs c1 and c2 share gain, delay and input with the all-passes of
     * their stage: with a fixed gain g they are w / (1 - g^2). */
    const float cw = 1.0f / 0.75f;
    line *l = s->l;
    const int *d = s->d;
    const float t = s->t, h = -0.65608001f * s->diff;
    float a[TMPN], b[TMPN], c[TMPN], gn[TMPN], wet[TMPN], dry[TMPN];
    float x1[TMPN], x2[TMPN], x3[TMPN], x4[TMPN], x5[TMPN], g[TMPN];
    int i, k, moving = rot_fill(&s->rt, n);

    /* LFO */
    for (i = 0; i < n; i++, s->ph += s->inc) {
        const float *q = s->lfo + (s->ph >> (32 - LFO_BITS));
        float f = (float)(int32_t)(s->ph & ((1u << (32 - LFO_BITS)) - 1u)) * (1.0f / (1u << (32 - LFO_BITS)));
        g[i] = q[0] + f * (q[1] - q[0]);
    }

    /* Input */
    ramp_fill(&s->in, gn, n);
    for (i = 0; i < n; i++) {
        float w = (float)(int32_t)rnd(&s->noise) * (1e-7f / 2147483648.0f);
        a[i] = lr[2 * i] * gn[i] + w;
        b[i] = lr[2 * i + 1] * gn[i] + w;
    }
    rot_apply(&s->rt, moving, a, b, n);
    ap_in(&l[L_AG0], s->e_in[0], h, a, c, n);
    ap_in(&l[L_AG1], s->e_in[1], h, c, a, n);
    ap_in(&l[L_AG2], s->e_in[2], h, a, c, n);
    ap_in(&l[L_AD0], s->e_in[3], -0.75f * s->diff, b, a, n);
    ap_in(&l[L_AD1], s->e_in[4], h, a, b, n);
    ap_in(&l[L_AD2], s->e_in[5], h, b, a, n);
    {
        float *p = wr(&l[L_P]), *q = wr(&l[L_Q]);
        for (i = 0; i < n; i += 4) {
            V(p + i) = 0.3093f * VC(c + i);
            V(q + i) = 0.3093f * VC(a + i);
        }
        commit(&l[L_P], n);
        commit(&l[L_Q], n);
    }

    /* Stage inputs: they only read frames older than this block. The feedback
     * closes the loop with one more frame (+ 1). */
    damp2(s, rd(&l[L_U5], d[D_U5] + 1), rd(&l[L_U2], d[D_U2]), x1, x3, n);
    {
        const float *u = rd(&l[L_P], s->p1), *v = rd(&l[L_P], s->p2);
        for (i = 0; i < n; i += 4)
            V(x1 + i) = t * VC(x1 + i) + 0.358806f * VC(u + i) + 0.8181f * VC(v + i);
        u = rd(&l[L_U1], d[D_U1]);
        for (i = 0; i < n; i += 4) V(x2 + i) = t * VC(u + i);
        u = rd(&l[L_Q], s->q1); v = rd(&l[L_Q], s->q2);
        for (i = 0; i < n; i += 4)
            V(x3 + i) = t * VC(x3 + i) + 0.358806f * VC(u + i) + 0.8181f * VC(v + i);
        u = rd(&l[L_U3], d[D_U3]); v = rd(&l[L_Q], s->q3);
        for (i = 0; i < n; i += 4) V(x4 + i) = t * VC(u + i) + 0.6363f * VC(v + i);
        u = rd(&l[L_U4], d[D_U4]);
        for (i = 0; i < n; i += 4) V(x5 + i) = t * VC(u + i);
    }

    /* Stages */
    ap_run(&l[L_W1], d[D_AP1], 0.5f, x1, wr(&l[L_U1]), n);
    ap_run(&l[L_W2], d[D_AP2], 0.5f, x2, wr(&l[L_U2]), n);
    ap_mod(&l[L_W3], d[D_AP3], g, x3, wr(&l[L_U3]), n);
    ap_mod(&l[L_W4], d[D_AP4], g, x4, wr(&l[L_U4]), n);
    comb_mod(&l[L_C4], d[D_AP4], g, x4, n);
    ap_mod(&l[L_W5], d[D_AP5], g, x5, wr(&l[L_U5]), n);
    comb_mod(&l[L_C5], d[D_AP5], g, x5, n);
    for (k = L_U1; k <= L_U5; k++) commit(&l[k], n);

    /* Outputs, a few taps at a time */
    {
        const float *u = rd(&l[L_U1], d[A_U1A]), *v = rd(&l[L_U1], d[A_U1B]);
        const float *w = rd(&l[L_W2], d[A_C2A]), *x = rd(&l[L_U3], d[A_U3A]);
        const float *y = rd(&l[L_U3], d[A_U3B]);
        for (i = 0; i < n; i += 4)
            V(a + i) = VC(v + i) - VC(u + i) + cw * VC(w + i) - VC(x + i) + VC(y + i);
        u = wr(&l[L_U4]); v = rd(&l[L_C5], d[A_C5]);
        w = rd(&l[L_U1], d[A_U1C]); x = rd(&l[L_U2], d[A_U2]); y = rd(&l[L_W2], d[A_C2B]);
        for (i = 0; i < n; i += 4)
            V(a + i) += VC(v + i) - VC(u + i)
                      + 0.75f * (VC(w + i) + VC(x + i) - cw * VC(y + i));
        u = rd(&l[L_U3], d[A_U3C]); v = rd(&l[L_U4], d[A_U4A]);
        w = rd(&l[L_U4], d[A_U4B]); x = rd(&l[L_U5], d[A_U5]);
        for (i = 0; i < n; i += 4)
            V(a + i) += 0.75f * (VC(u + i) + VC(v + i) - VC(w + i) + VC(x + i));

        u = wr(&l[L_W1]); v = rd(&l[L_U1], d[B_U1A]); w = rd(&l[L_W2], d[B_C2]);
        x = wr(&l[L_U3]); y = rd(&l[L_U3], d[B_U3A]);
        for (i = 0; i < n; i += 4)
            V(b + i) = cw * (VC(u + i) - VC(w + i)) + VC(v + i) + VC(x + i) - VC(y + i);
        u = rd(&l[L_C4], d[B_C4]); v = rd(&l[L_C5], d[B_C5]);
        w = rd(&l[L_U1], d[B_U1B]); x = rd(&l[L_U1], d[B_U1C]); y = wr(&l[L_U2]);
        for (i = 0; i < n; i += 4)
            V(b + i) += VC(v + i) - VC(u + i) + 0.75f * (VC(x + i) - VC(w + i) + VC(y + i));
        u = rd(&l[L_U2], d[B_U2]); v = rd(&l[L_U3], d[B_U3B]); w = rd(&l[L_U4], d[B_U4A]);
        for (i = 0; i < n; i += 4) V(b + i) += 0.75f * (VC(u + i) + VC(v + i) + VC(w + i));
        u = rd(&l[L_U4], d[B_U4B]); v = wr(&l[L_U5]); w = rd(&l[L_U5], d[B_U5]);
        for (i = 0; i < n; i += 4) V(b + i) += 0.75f * (VC(u + i) - VC(v + i) + VC(w + i));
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

static void plate_process(void *st, float *lr, int frames)
{
    plate *s = st;
    if (!s->mem || s->z < 0.0f) return;
    while (frames > 0) {
        int n = frames < s->maxn ? frames : s->maxn;
        run(s, lr, n);
        lr += 2 * n;
        frames -= n;
    }
}

static float plate_law(int idx, float p)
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

static const float plate_def[7] = { 128.0f, 128.0f, 89.0f, 13.0f, 111.0f, 128.0f, 37.0f };
static const float plate_slew[7] = { 0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f };
static const char *const plate_names[7] = {
    "Mix", "Diffusion", "Rev Time", "Low Time", "High Freq", "High Damp", "Size"
};
static const char *const plate_units[7] = { "%", "%", "s", "x", "Hz", "dB", "m" };

const sp_fx_vt sp_fx_csr_plate = {
    0x508, "Plate Reverb", 7, plate_def, plate_slew, plate_names, plate_units,
    plate_create, plate_destroy, plate_setup, plate_reset, plate_set_params, NULL, plate_process, plate_law
};
