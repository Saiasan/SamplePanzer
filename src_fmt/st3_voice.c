/* st3_voice.c - building blocks of a sampler voice (see st3_voice.h).
 *
 * C99 plus the GCC/clang vector extension: the two channels of a filter are
 * the two lanes of one 64 bit vector (one NEON D register on ARM), so stereo
 * costs the same as mono and both give the same bits.
 * No global is written after st3v_init().
 */
#include "st3_voice.h"
#include <math.h>
#include <string.h>

#define PI_F     3.14159265f
#define LN10_F   2.30258509f
#define DB_F     0.115129255f            /* ln(10) / 20 */
#define INLINE   static inline __attribute__((always_inline))

/* ---- shared tables, written by st3v_init() only -------------------------- */
#define SAT_N 800
static float sat_tab[SAT_N + 1];         /* tanh on -2..2 */
static float vel_tab[128];
static float rnd_tab[128];

/* ---- helpers ------------------------------------------------------------- */
INLINE float clampf(float x, float lo, float hi)
{
    return x < lo ? lo : x > hi ? hi : x;
}
INLINE int clampi(int x, int lo, int hi)
{
    return x < lo ? lo : x > hi ? hi : x;
}
INLINE float db_gain(float db) { return expf(DB_F * db); }

INLINE uint32_t lcg(uint32_t x) { return 1103515245u * x + 12345u; }
#define LCG_MASK 0x3fffffffu
INLINE float lcg_unit(uint32_t x) { return (float)(x & LCG_MASK) * (1.0f / 1073741824.0f); }

/* tan(x), 0 <= x <= 0.45 pi: continued fraction, about 1e-6 relative */
INLINE float tan_fast(float x)
{
    float s = x * x;
    return x * (10395.0f + s * (21.0f * s - 1260.0f))
             / (10395.0f + s * (s * (210.0f - s) - 4725.0f));
}

/* Signal memories after a block: tiny values become 0 (no denormals, true
 * silence), NaN and infinities become 0. Above 'lim' (only reached when the
 * cutoff jumps wildly at every call) all the memories are scaled together:
 * limiting them one by one could keep a filter oscillating. Done on the bits
 * because -ffast-math assumes that NaN does not exist. */
static void tidy(float *s, int n, float lim)
{
    uint32_t top = 0, l;
    int i;
    for (i = 0; i < n; i++) {
        uint32_t b;
        memcpy(&b, &s[i], 4);
        b &= 0x7fffffffu;
        if (b - 0x26901d7du >= 0x7f800000u - 0x26901d7du) s[i] = 0.0f;   /* < 1e-15, inf, NaN */
        else if (b > top) top = b;
    }
    memcpy(&l, &lim, 4);
    if (top > l) {
        float m;
        memcpy(&m, &top, 4);
        m = lim / m;
        for (i = 0; i < n; i++) s[i] *= m;
    }
}

void st3v_init(void)
{
    uint32_t x = 1;
    int i;
    for (i = 0; i <= SAT_N; i++) sat_tab[i] = (float)tanh((i - SAT_N / 2) * (4.0 / SAT_N));
    for (i = 0; i < 128; i++)
        vel_tab[i] = (float)(2.0 * (1.0 - pow(1.0 - i / 127.0, 1.0 / 0.65)) - 1.0);
    /* 128 evenly spaced values in a fixed shuffled order */
    for (i = 0; i < 128; i++) rnd_tab[i] = ((float)i + 0.5f) / 64.0f - 1.0f;
    for (i = 127; i > 0; i--) {
        int j;
        float t;
        x = lcg(x);
        j = (int)(((uint64_t)(x & LCG_MASK) * (uint32_t)(i + 1)) >> 30);
        t = rnd_tab[i]; rnd_tab[i] = rnd_tab[j]; rnd_tab[j] = t;
    }
}

/* ==== filters ============================================================= */

typedef float v2 __attribute__((vector_size(8)));
#define SPLAT(x) ((v2){ (x), (x) })

enum { T_NONE, T_LP, T_HP, T_BP };

/* layout of st3v_filt_t.u[] */
enum {
    F_FC = 0, F_Q, F_RATE, F_KIND,       /* settings behind the coefficients; */
    F_DRIVE, F_SIZE, F_STAGES,           /* F_KIND is kind + 1, 0 = never set */
    F_PRE, F_POST, F_GAIN,               /* saturation in/out, output gain */
    F_C  = 12,                           /* coefficients */
    F_S  = 32,                           /* signal memories, l r l r ... */
    F_NS = 72
};
#define PH_MAX 12                        /* 2 all-passes * 2 lanes each */

/* The phaser loop has unit gain at every frequency when its feedback is +-1
 * (resonance 0 or 40): it would ring for ever. Slightly less makes it decay. */
#ifndef PH_FB_MAX
#define PH_FB_MAX 0.98f
#endif

/* NOTCH at resonance 40 and low cutoffs: the loop loses less per frame than
 * single precision rounding can add. A hair less resonance makes it decay. */
#define NOTCH_R_MAX 0.998f

/* bound of the memories of LP1..BP4: a steady HP4 at full resonance, input 4,
 * needs about 1e4 */
#define MEM_MAX 2e4f

/* number of memory floats of each kind (phaser: from its stage count) */
static const unsigned char f_mem[15] = { 4, 4, 4, 4, 4, 8, 8, 8, 8, 8, 8, 12, 10, 12, 0 };

INLINE int mem_count(int kind, int stages)
{
    return kind == ST3V_PHASER ? 2 + 4 * stages : f_mem[kind];
}

/* Two-pole RBJ section, transposed direct form 2 (imposed: it is heard when the
 * cutoff moves):  y = b0 x + s1;  s1 = b1 x - a1 y + s2;  s2 = b2 x - a2 y.
 * In single precision a1 + 2 and 1 + a1 + a2 drown in rounding at low cutoffs,
 * so the loops keep s1 and t = s1 + s2. This change of memories does not depend
 * on the coefficients: the output is exactly that of the imposed form, however
 * the cutoff moves.
 * With g = tan(w0 / 2), k = 1 / Q:
 * c[0] = b0, c[1] = 2 + a1, c[2] = 1 + a1 + a2, c[3] = output gain. */
static void bq_coef(float *c, int type, float g, float k)
{
    float d = 1.0f / (1.0f + g * (g + k));
    c[0] = type == T_LP ? g * g * d : type == T_HP ? d : g * k * d;
    c[1] = 2.0f * g * (2.0f * g + k) * d;
    c[2] = 4.0f * g * g * d;
    c[3] = 1.0f;
}

/* one-pole section: k / (1 + k) */
INLINE float pole_coef(float k) { return k / (1.0f + k); }

void st3v_filt_set(st3v_filt_t *f, const st3v_fmodel_t *m, float fc, float q, float rate)
{
    float *u = f->u, *c = u + F_C;
    int kind = clampi(m->kind, 0, ST3V_PHASER);
    int stages = clampi(m->stages, 1, PH_MAX);
    int fresh = u[F_KIND] != (float)(kind + 1);
    int model = kind >= ST3V_LADDER;
    int newq, newf;
    float w, top;

    if (!fresh && u[F_FC] == fc && u[F_Q] == q && u[F_RATE] == rate
        && (!model || (u[F_DRIVE] == m->drive && u[F_SIZE] == m->size
                       && u[F_STAGES] == (float)stages)))
        return;

    if (fresh) memset(u + F_S, 0, F_NS * sizeof *u);  /* other layout */
    else if (kind == ST3V_PHASER && (float)stages > u[F_STAGES]) {
        int old = 2 + 4 * (int)u[F_STAGES];      /* stages that were asleep */
        memset(u + F_S + old, 0, (size_t)(2 + 4 * stages - old) * sizeof *u);
    }
    newq = fresh || u[F_Q] != q;
    newf = fresh || u[F_FC] != fc || u[F_RATE] != rate;
    if (model && (fresh || u[F_DRIVE] != m->drive)) {
        float kd = (kind == ST3V_LADDER ? 15.0f : 12.0f) * m->drive;
        u[F_PRE] = db_gain(kd);
        u[F_POST] = db_gain(-0.6f * kd);
    }
    u[F_KIND] = (float)(kind + 1);
    u[F_FC] = fc;
    u[F_Q] = q;
    u[F_RATE] = rate;
    u[F_DRIVE] = m->drive;
    u[F_SIZE] = m->size;
    u[F_STAGES] = (float)stages;

    w = PI_F / rate;
    top = 0.45f * rate;

    switch (kind) {
    case ST3V_LP1:
    case ST3V_HP1:
        c[0] = pole_coef(w * clampf(fc, 20.0f, top));
        break;

    case ST3V_LP2:
    case ST3V_HP2:
    case ST3V_BP2:
        bq_coef(c, kind == ST3V_LP2 ? T_LP : kind == ST3V_HP2 ? T_HP : T_BP,
                tan_fast(w * clampf(fc, 10.0f, top)), q > 0.70710678f ? 1.0f / q : 1.41421356f);
        break;

    case ST3V_LP3:
    case ST3V_BP3: {
        float g = tan_fast(w * clampf(fc, 20.0f, top));
        c[4] = pole_coef(g);
        bq_coef(c, kind == ST3V_LP3 ? T_LP : T_BP, g, 0.70710678f / clampf(q, 0.3f, 30.0f));
        break;
    }
    case ST3V_HP3: {
        float x = clampf(fc, 20.0f, top), k = 1.0f / clampf(q, 0.3f, 30.0f);
        c[4] = pole_coef(tan_fast(w * clampf(2.0f * x, 20.0f, top)));
        bq_coef(c, T_LP, tan_fast(w * x), k);
        c[3] = 2.0f * k;                         /* output gain: 2 for the one-pole, 1 / Q */
        break;
    }
    case ST3V_LP4:
    case ST3V_HP4:
    case ST3V_BP4: {
        float x = clampf(fc, 20.0f, top), g = tan_fast(w * x);
        float k = 1.0f / clampf(q, 0.3f, 30.0f);
        int t = kind == ST3V_LP4 ? T_LP : kind == ST3V_HP4 ? T_HP : T_BP;
        bq_coef(c, t, g, k);
        bq_coef(c + 4, t, kind == ST3V_LP4 ? tan_fast(w * 0.9f * x) : g, 1.35f * k);
        break;
    }
    case ST3V_LADDER: {
        float k = clampf(q * (1.0f / 40.0f), 0.0f, fc <= 2000.0f ? 1.0f : fc <= 3000.0f ? 0.98f : 0.9f);
        if (newf)
            c[0] = 1.0f - expf(-2.0f * tan_fast(w * clampf(fc, 20.0f, 0.44f * rate)));
        if (fresh || c[1] != 4.0f * k) {
            c[1] = 4.0f * k;
            u[F_GAIN] = db_gain(8.0f * k);
        }
        break;
    }
    case ST3V_NOTCH: {
        float k = w * clampf(fc, 20.0f, 20000.0f);
        c[0] = (1.0f - k) / (1.0f + k);
        c[1] = 0.5f * clampf(q * (1.0f / 40.0f), 0.0f, NOTCH_R_MAX);
        break;
    }
    case ST3V_FORMANT: {
        static const float centre[3][5] = {
            { 300, 570, 730, 530, 270 },
            { 850, 850, 1100, 1850, 2290 },
            { 2250, 2400, 2450, 2500, 3010 }
        };
        float r = clampf(q * (1.0f / 40.0f), 0.0f, 1.0f);
        float k = 1.0f / (3.0f + 17.0f * r * r);
        float p = 4.0f * clampf(logf(clampf(fc, 20.0f, 20000.0f) * 0.05f) * 0.144764827f, 0.0f, 1.0f);
        float size = 0.75f + 0.5f * m->size;
        int i = clampi((int)p, 0, 3), j;
        p -= (float)i;
        for (j = 0; j < 3; j++) {
            float x = size * (centre[j][i] + p * (centre[j][i + 1] - centre[j][i]));
            bq_coef(c + 4 * j, T_BP, tan_fast(w * clampf(x, 10.0f, top)), k);
        }
        if (newq) u[F_GAIN] = db_gain(8.0f * r + 5.0f);
        break;
    }
    default: {                                   /* ST3V_PHASER */
        if (newf) {
            float p = clampf(logf(clampf(fc, 20.0f, 20000.0f) * 0.05f) * 0.144764827f, 0.0f, 1.0f);
            float v = clampf(-1.01541f - 0.75f * 1.33f * p * p, -2.2f, 0.0f);
            float s = v * v;
            float r1 = expf(5.6022372f + LN10_F * s * (0.60157216f + s * (0.088174663f * s - 0.26543498f)));
            float x = 1e-7f * rate * (20000.0f * r1 / (20000.0f + r1));
            c[0] = (x - 1.0f) / (x + 1.0f);
        }
        c[1] = clampf(2.0f * clampf(q * (1.0f / 40.0f), 0.0f, 1.0f) - 1.0f, -PH_FB_MAX, PH_FB_MAX);
        break;
    }
    }
}

/* ---- sample loops -------------------------------------------------------- */
/* mono: the caller passes r = l; both lanes then hold the same signal, and the
 * left lane is written last */
#define LOAD(i)     ((v2){ l[i], r[i] })
#define STORE(i, y) do { r[i] = (y)[1]; l[i] = (y)[0]; } while (0)
#define GET(k)      ((v2){ s[2 * (k)], s[2 * (k) + 1] })
#define PUT(k, y)   do { s[2 * (k)] = (y)[0]; s[2 * (k) + 1] = (y)[1]; } while (0)

typedef struct { v2 b0, d1, a; } bq_c;

INLINE bq_c bq_load(const float *c)
{
    bq_c o = { SPLAT(c[0]), SPLAT(c[1]), SPLAT(c[2]) };
    return o;
}

/* The imposed form with s2 = t - s1, s1 = y - b0 x and B = b0 + b1 + b2:
 *   s1 = y - (2 + a1) y + (b0 + b1) x + t;   t += B x - (1 + a1 + a2) y
 * B is 1 + a1 + a2 = 4 b0 for the low-pass, 0 for the two others. */
INLINE v2 biquad(const bq_c c, int type, v2 x, v2 *s1, v2 *t)
{
    v2 p = c.b0 * x, y = p + *s1, n = y - c.d1 * y + *t;
    if (type == T_LP) { *s1 = n + (p + p + p); *t += c.a * (x - y); }
    else              { *s1 = type == T_HP ? n - p : n + p; *t -= c.a * y; }
    return y;
}

/* y = b0 x + b1 x[-1] - a1 y[-1], memories x[-1] and y[-1]; g = k / (1 + k) */
INLINE v2 pole(v2 g, int hp, v2 x, v2 *x1, v2 *y1)
{
    v2 y;
    if (hp) {
        v2 d = x - *x1;
        y = *y1 + d - g * (d + *y1 + *y1);
    } else
        y = *y1 + g * (x + *x1 - *y1 - *y1);
    *x1 = x;
    *y1 = y;
    return y;
}

/* LP1..BP4: an optional one-pole, then up to two 2-pole sections. All the int
 * arguments are constants: one specialised loop per kind. */
INLINE void poly(const float *c, float *s, float *l, float *r, int n,
                 const int np, const int hp, const int ta, const int tb, const int gain)
{
    const bq_c ca = bq_load(c), cb = bq_load(c + 4);
    const v2 g = SPLAT(ta == T_NONE ? c[0] : c[4]), vol = SPLAT(c[3]);
    v2 p0 = GET(0), p1 = GET(1), a1, a2, b1, b2;
    int i;
    a1 = GET(2 * np); a2 = GET(2 * np + 1); b1 = GET(2); b2 = GET(3);
    for (i = 0; i < n; i++) {
        v2 x = LOAD(i);
        if (np) x = pole(g, hp, x, &p0, &p1);
        if (ta != T_NONE) x = biquad(ca, ta, x, &a1, &a2);
        if (tb != T_NONE) x = biquad(cb, tb, x, &b1, &b2);
        if (gain) x *= vol;
        STORE(i, x);
    }
    if (np) { PUT(0, p0); PUT(1, p1); }
    if (ta != T_NONE) { PUT(2 * np, a1); PUT(2 * np + 1, a2); }
    if (tb != T_NONE) { PUT(2, b1); PUT(3, b2); }
}

static void run_ladder(const float *c, float *s, const float *mix, float gain, float *l, float *r, int n)
{
    const v2 g = SPLAT(c[0]), k4 = SPLAT(c[1]), b0 = SPLAT(0.7692308f), b1 = SPLAT(0.23076925f);
    const v2 m0 = SPLAT(gain * mix[0]), m1 = SPLAT(gain * mix[1]), m2 = SPLAT(gain * mix[2]);
    const v2 m3 = SPLAT(gain * mix[3]), m4 = SPLAT(gain * mix[4]);
    v2 u0 = GET(0), y1 = GET(1), y2 = GET(2), y3 = GET(3), y4 = GET(4), fb = GET(5);
    int i;
    for (i = 0; i < n; i++) {
        v2 x0 = LOAD(i) - fb;
        v2 x1 = y1 + g * (b0 * x0 + b1 * u0 - y1);
        v2 x2 = y2 + g * (b0 * x1 + b1 * y1 - y2);
        v2 x3 = y3 + g * (b0 * x2 + b1 * y2 - y3);
        v2 x4 = y4 + g * (b0 * x3 + b1 * y3 - y4);
        v2 y = m0 * x0 + m1 * x1 + m2 * x2 + m3 * x3 + m4 * x4;
        fb = k4 * x4;
        u0 = x0; y1 = x1; y2 = x2; y3 = x3; y4 = x4;
        STORE(i, y);
    }
    PUT(0, u0); PUT(1, y1); PUT(2, y2); PUT(3, y3); PUT(4, y4); PUT(5, fb);
}

/* all-pass (a - z^-1) / (1 - a z^-1), transposed form */
INLINE v2 allpass(v2 a, v2 x, v2 *s)
{
    v2 y = a * x + *s;
    *s = a * y - x;
    return y;
}

static void run_notch(const float *c, float *s, float *l, float *r, int n)
{
    const v2 a = SPLAT(c[0]), hr = SPLAT(c[1]);
    v2 s0 = GET(0), s1 = GET(1), s2 = GET(2), s3 = GET(3), w = GET(4);
    int i;
    for (i = 0; i < n; i++) {
        v2 x = LOAD(i), h = hr * w, t;
        t = allpass(a, allpass(a, x + h, &s0), &s1) - h;
        w = allpass(a, allpass(a, t, &s2), &s3);
        x += w;
        STORE(i, x);
    }
    PUT(0, s0); PUT(1, s1); PUT(2, s2); PUT(3, s3); PUT(4, w);
}

static void run_formant(const float *c, float *s, float *l, float *r, int n)
{
    const bq_c ca = bq_load(c), cb = bq_load(c + 4), cc = bq_load(c + 8);
    v2 a1 = GET(0), a2 = GET(1), b1 = GET(2), b2 = GET(3), c1 = GET(4), c2 = GET(5);
    int i;
    for (i = 0; i < n; i++) {
        v2 x = LOAD(i);
        v2 y = biquad(ca, T_BP, x, &a1, &a2) + biquad(cb, T_BP, x, &b1, &b2) + biquad(cc, T_BP, x, &c1, &c2);
        STORE(i, y);
    }
    PUT(0, a1); PUT(1, a2); PUT(2, b1); PUT(3, b2); PUT(4, c1); PUT(5, c2);
}

static void run_phaser(const float *c, float *s, int stages, float *l, float *r, int n)
{
    const v2 a = SPLAT(c[0] * c[0]), b = SPLAT(2.0f * c[0]), fb = SPLAT(c[1]);
    v2 z[2 * PH_MAX], w = GET(0);
    int i, j;
    for (j = 0; j < 2 * stages; j++) z[j] = GET(j + 1);
    for (i = 0; i < n; i++) {
        w = LOAD(i) + fb * w;
        for (j = 0; j < 2 * stages; j += 2) {    /* double all-pass, imposed form */
            v2 y = a * w + z[j];
            z[j] = b * (y - w) + z[j + 1];
            z[j + 1] = w - a * y;
            w = y;
        }
        STORE(i, w);
    }
    PUT(0, w);
    for (j = 0; j < 2 * stages; j++) PUT(j + 1, z[j]);
}

/* saturation stage: interpolated tanh table */
static void run_sat(float *x, int n, float pre, float post)
{
    int i;
    pre *= SAT_N / 4;
    for (i = 0; i < n; i++) {
        float p = clampf(x[i] * pre + (float)(SAT_N / 2), 0.0f, (float)SAT_N);
        unsigned j = (unsigned)(int)p;
        if (j > SAT_N - 1) j = SAT_N - 1;        /* also catches a NaN input */
        x[i] = post * (sat_tab[j] + (p - (float)(int)j) * (sat_tab[j + 1] - sat_tab[j]));
    }
}

void st3v_filt_run(st3v_filt_t *f, const st3v_fmodel_t *m, float *l, float *r, int n)
{
    float *u = f->u, *c = u + F_C, *s = u + F_S, *rr = r ? r : l;
    int kind = (int)u[F_KIND] - 1, i;            /* the kind the coefficients are for */

    switch (kind) {
    case ST3V_LP1: poly(c, s, l, rr, n, 1, 0, T_NONE, T_NONE, 0); break;
    case ST3V_HP1: poly(c, s, l, rr, n, 1, 1, T_NONE, T_NONE, 0); break;
    case ST3V_LP2: poly(c, s, l, rr, n, 0, 0, T_LP, T_NONE, 0); break;
    case ST3V_HP2: poly(c, s, l, rr, n, 0, 0, T_HP, T_NONE, 0); break;
    case ST3V_BP2: poly(c, s, l, rr, n, 0, 0, T_BP, T_NONE, 0); break;
    case ST3V_LP3: poly(c, s, l, rr, n, 1, 0, T_LP, T_NONE, 0); break;
    case ST3V_BP3: poly(c, s, l, rr, n, 1, 1, T_BP, T_NONE, 0); break;
    case ST3V_HP3: poly(c, s, l, rr, n, 1, 1, T_LP, T_NONE, 1); break;
    case ST3V_LP4: poly(c, s, l, rr, n, 0, 0, T_LP, T_LP, 0); break;
    case ST3V_HP4: poly(c, s, l, rr, n, 0, 0, T_HP, T_HP, 0); break;
    case ST3V_BP4: poly(c, s, l, rr, n, 0, 0, T_BP, T_BP, 0); break;
    case ST3V_LADDER:  run_ladder(c, s, m->mix, u[F_GAIN], l, rr, n); break;
    case ST3V_NOTCH:   run_notch(c, s, l, rr, n); break;
    case ST3V_FORMANT: run_formant(c, s, l, rr, n); break;
    case ST3V_PHASER:  run_phaser(c, s, (int)u[F_STAGES], l, rr, n); break;
    default: return;                             /* never set: pass through */
    }
    tidy(s, mem_count(kind, (int)u[F_STAGES]), kind >= ST3V_LADDER ? 1e3f : MEM_MAX);

    if (kind >= ST3V_LADDER && m->sat) {
        float post = u[F_POST];
        if (kind == ST3V_FORMANT) post *= u[F_GAIN];
        run_sat(l, n, u[F_PRE], post);
        if (r) run_sat(r, n, u[F_PRE], post);
    } else if (kind == ST3V_FORMANT) {
        float g = u[F_GAIN];
        for (i = 0; i < n; i++) l[i] *= g;
        if (r) for (i = 0; i < n; i++) r[i] *= g;
    }
}

float st3v_cut_follow(float current, float target, int n, float rate)
{
    float d = current - target, x;
    if (fabsf(d) <= 1e-5f * fabsf(target)) return target;    /* lets filt_set() exit early */
    x = 100.0f * PI_F * (float)n / rate;
    if (x < 0.5f)                                /* series of exp(-x), error < 3e-6 */
        x = 1.0f - x * (1.0f - x * (0.5f - x * (1.0f / 6.0f - x * (1.0f / 24.0f - x * (1.0f / 120.0f)))));
    else
        x = expf(-x);
    return target + d * x;
}

/* ==== waveshaper ========================================================== */

/* y = x between the knees kn and kp, parabola up to the ceilings cn and cp */
INLINE float soft(float x, float kp, float cp, float kn, float cn)
{
    if (x > kp) {
        float d = 2.0f * cp - kp - x;
        return d > 0.0f ? cp - d * d * (0.25f / (cp - kp)) : cp;
    }
    if (x < kn) {
        float d = 2.0f * cn - kn - x;
        return d < 0.0f ? cn - d * d * (0.25f / (cn - kn)) : cn;
    }
    return x;
}

static void ws_channel(float *mem, int curve, float g, float *x, int n)
{
    int i;
    float s;
    switch (curve) {
    case ST3V_WS_CLIP1:    for (i = 0; i < n; i++) x[i] = clampf(x[i], -0.5f, 0.5f); return;
    case ST3V_WS_CLIP2:    for (i = 0; i < n; i++) x[i] = clampf(x[i], -1.0f, 1.0f); return;
    case ST3V_WS_SOFTSYM:  for (i = 0; i < n; i++) x[i] = soft(x[i], 0.3f, 1.0f, -0.3f, -1.0f); return;
    case ST3V_WS_SOFTASYM: for (i = 0; i < n; i++) x[i] = soft(x[i], 0.2f, 0.7f, -1.5f, -2.5f); return;
    case ST3V_WS_RECT1:    for (i = 0; i < n; i++) x[i] = x[i] > 0.0f ? x[i] : 0.0f; break;
    case ST3V_WS_RECT2:    for (i = 0; i < n; i++) x[i] = fabsf(x[i]); break;
    case ST3V_WS_SQUARE:   for (i = 0; i < n; i++) x[i] = x[i] * x[i]; break;
    default:               for (i = 0; i < n; i++) x[i] = 0.0f; return;
    }
    s = *mem;                                    /* DC removal: s / (s + 150) */
    for (i = 0; i < n; i++) {
        float v = g * (x[i] - s), y = s + v;
        s = y + v;
        x[i] -= y;
    }
    *mem = s;
    tidy(mem, 1, 1e6f);
}

void st3v_ws_run(st3v_ws_t *w, int curve, float rate, float *l, float *r, int n)
{
    float g = 0.0f;
    if (curve >= ST3V_WS_RECT1 && curve <= ST3V_WS_SQUARE) g = 75.0f / (rate + 75.0f);
    else w->u[0] = w->u[1] = 0.0f;               /* memory-less curve */
    ws_channel(&w->u[0], curve, g, l, n);
    if (r) ws_channel(&w->u[1], curve, g, r, n);
    else w->u[1] = w->u[0];
}

/* ==== envelope ============================================================ */

enum { E_REST = 0, E_ATTACK, E_HOLD, E_DECAY, E_SUSTAIN, E_RELEASE };
enum { EI_PHASE = 0, EI_POS, EI_LEN, EI_REM, EI_HOLD, EI_DECAY, EI_REL };
enum { EU_FROM = 0, EU_SLOPE, EU_MUL, EU_SUS };

static int env_steps(float t, float rate)
{
    return (int)clampf(t * rate * (1.0f / 64.0f), 0.0f, 1e9f);
}

static void env_line(st3v_env_t *e, int phase, float to, int len)
{
    e->i[EI_PHASE] = phase;
    e->i[EI_POS] = 0;
    e->i[EI_LEN] = len;
    e->u[EU_FROM] = e->val;
    e->u[EU_SLOPE] = (to - e->val) / (float)len;
}

/* enters the first phase of non zero length after the attack or the hold */
static void env_next(st3v_env_t *e, int phase)
{
    e->val = 0.0f;
    e->i[EI_POS] = 0;
    if (phase == E_HOLD && e->i[EI_HOLD] > 0) {
        e->i[EI_PHASE] = E_HOLD;
        e->i[EI_LEN] = e->i[EI_HOLD];
    } else if (e->i[EI_DECAY] > 0)
        env_line(e, E_DECAY, e->u[EU_SUS], e->i[EI_DECAY]);
    else {
        e->i[EI_PHASE] = E_SUSTAIN;
        e->val = e->u[EU_SUS];
    }
}

void st3v_env_start(st3v_env_t *e, const float p[5], float rate)
{
    int n = env_steps(p[0], rate);
    e->i[EI_REM] = 0;
    e->i[EI_HOLD] = env_steps(p[1], rate);
    e->i[EI_DECAY] = env_steps(p[2], rate);
    e->i[EI_REL] = env_steps(p[4] > 0.003f ? p[4] : 0.003f, rate);
    e->u[EU_SUS] = clampf(p[3], -1.0f, 0.0f);
    if (n > 0) {
        e->val = -0.666f;
        e->i[EI_PHASE] = E_ATTACK;
        e->i[EI_POS] = 0;
        e->i[EI_LEN] = n;
        e->u[EU_MUL] = expf(-3.0f * LN10_F / (float)n);
    } else
        env_next(e, E_HOLD);
}

void st3v_env_release(st3v_env_t *e)
{
    if (e->i[EI_PHASE] == E_REST || e->i[EI_PHASE] == E_RELEASE) return;
    if (e->i[EI_REL] < 1) {
        e->i[EI_PHASE] = E_REST;
        e->val = -1.0f;
    } else
        env_line(e, E_RELEASE, -1.0f, e->i[EI_REL]);
}

float st3v_env_step(st3v_env_t *e, int n)
{
    int k = e->i[EI_REM] + n;
    e->i[EI_REM] = k & 63;
    for (k >>= 6; k > 0; k--) {
        int phase = e->i[EI_PHASE], pos;
        if (phase == E_SUSTAIN) break;
        if (phase == E_REST) { e->val = -1.0f; break; }
        pos = ++e->i[EI_POS];
        if (pos >= e->i[EI_LEN]) {
            if (phase == E_ATTACK) env_next(e, E_HOLD);
            else if (phase == E_HOLD) env_next(e, E_DECAY);
            else if (phase == E_DECAY) { e->i[EI_PHASE] = E_SUSTAIN; e->val = e->u[EU_SUS]; }
            else { e->i[EI_PHASE] = E_REST; e->val = -1.0f; }
        } else if (phase == E_ATTACK)
            e->val *= e->u[EU_MUL];
        else if (phase != E_HOLD)
            e->val = e->u[EU_FROM] + e->u[EU_SLOPE] * (float)pos;
    }
    return e->val;
}

/* ==== LFO ================================================================= */

/* x[0]: phase, 2^32 = one cycle; x[1]: random generator */
enum { LU_HELD = 0, LU_FADE, LU_GAIN };
enum { LI_TIME = 0, LI_FADING, LI_INVERT };

void st3v_lfo_start(st3v_lfo_t *o, int shape, int invert, int free_run, float phase, float fade_s,
                    float rate, uint32_t seed)
{
    if (free_run) {
        seed = lcg(seed);
        phase = lcg_unit(seed);
    }
    phase -= floorf(phase);
    o->x[0] = (uint32_t)(uint64_t)(phase * 4294967296.0f);
    if (invert && shape != ST3V_SAW) o->x[0] += 0x80000000u;
    o->x[1] = seed;
    o->u[LU_HELD] = -1.0f;
    o->u[LU_FADE] = fade_s * rate;
    o->i[LI_TIME] = 0;
    o->i[LI_FADING] = o->u[LU_FADE] > 0.0f;
    o->u[LU_GAIN] = o->i[LI_FADING] ? 0.01f : 1.0f;
    o->i[LI_INVERT] = invert;
    o->bip = 0.0f;
}

static void lfo_advance(st3v_lfo_t *o, int shape, float hz, int n, float rate)
{
    float cyc = clampf(hz * (float)n / rate, 0.0f, 32.0f);
    uint32_t old = o->x[0], turns = 0, inc;
    if (cyc >= 0.5f) {                           /* very fast: split the whole cycles off */
        turns = (uint32_t)(int)cyc;
        inc = (uint32_t)(uint64_t)((cyc - (float)(int)turns) * 4294967296.0f);
    } else
        inc = (uint32_t)(int32_t)(cyc * 4294967296.0f);
    o->x[0] = old + inc;
    if (shape == ST3V_RANDOM) {
        turns += o->x[0] < old;
        if (turns) {
            while (turns--) o->x[1] = lcg(o->x[1]);
            o->u[LU_HELD] = lcg_unit(o->x[1]) - 1.0f;
        }
    }
}

/* raw value, -1..0 */
static float lfo_value(const st3v_lfo_t *o, int shape, int invert)
{
    uint32_t p = o->x[0];
    float x;
    switch (shape) {
    case ST3V_TRI:
        return 2.0f * fabsf((float)p * (1.0f / 4294967296.0f) - 0.5f) - 1.0f;
    case ST3V_SQUARE:
        return p & 0x80000000u ? 0.0f : -1.0f;
    case ST3V_SAW:
        x = (float)p * (1.0f / 4294967296.0f);
        return invert ? -x : x - 1.0f;
    case ST3V_SINE: {
        /* fold to a quarter cycle, then the series of sin(2 pi x) */
        float s;
        x = (float)(int32_t)p * (1.0f / 4294967296.0f);
        if (x > 0.25f) x = 0.5f - x;
        else if (x < -0.25f) x = -0.5f - x;
        x *= 2.0f * PI_F;
        s = x * x;
        s = x * (1.0f + s * (-1.0f / 6.0f + s * (1.0f / 120.0f + s * (-1.0f / 5040.0f + s * (1.0f / 362880.0f)))));
        return 0.5f * s - 0.5f;
    }
    default:
        return o->u[LU_HELD];
    }
}

float st3v_lfo_step(st3v_lfo_t *o, int shape, int invert, int sym, float hz, float depth, int n, float rate)
{
    float v, g;
    lfo_advance(o, shape, hz, n, rate);
    if (o->i[LI_FADING]) {
        float t = (float)(o->i[LI_TIME] += n);
        if (t >= o->u[LU_FADE]) {
            o->i[LI_FADING] = 0;
            o->u[LU_GAIN] = 1.0f;
        } else
            o->u[LU_GAIN] = expf(2.0f * LN10_F * (t / o->u[LU_FADE] - 1.0f));
    }
    g = o->u[LU_GAIN];
    v = lfo_value(o, shape, invert);
    o->bip = (2.0f * v + 1.0f) * g;
    return depth * (sym ? o->bip : v * g);
}

float st3v_lfo2_step(st3v_lfo_t *o, int shape, float hz, float depth, int n, float rate)
{
    o->bip = 2.0f * lfo_value(o, shape, o->i[LI_INVERT]) + 1.0f;
    lfo_advance(o, shape, hz, n, rate);
    return o->bip * depth;
}

/* ==== modulation matrix =================================================== */

float st3v_vel(int vel) { return vel_tab[clampi(vel, 0, 127)]; }
float st3v_rnd(int i) { return rnd_tab[i & 127]; }

float st3v_curve(int curve, int asym, float x, int wheel)
{
    float a;
    if (asym) x = 0.5f * (x - 1.0f);
    a = fabsf(x);
    switch (curve) {
    case ST3V_C_COMPRESS: return wheel ? -x * x : x * a;
    case ST3V_C_EXPAND:   return wheel ? x * (x + 2.0f) : copysignf(sqrtf(a), x);
    case ST3V_C_RANDOM:   return st3v_rnd((int)(127.0f * x));
    case ST3V_C_LOG:      return x >= 1.0f ? 1.0f : logf(1.0f - x) * (-1.0f / (2.4f * LN10_F));
    case ST3V_C_POW:      return a > 0.0f ? copysignf(powf(a, 0.7f), x) : 0.0f;
    default:              return x;
    }
}

void st3v_sources(st3v_src_t *s, int vel, int key, float press, float expr, int bend, int wheel,
                  float env1, float env2, float lfo1, float lfo2)
{
    float *v = s->v;
    s->wheel_raw = (float)wheel * (1.0f / 127.0f);
    v[ST3V_S_VEL] = st3v_vel(vel);
    v[ST3V_S_NOTE] = (float)key * (1.0f / 12.0f) - 5.0f;
    v[ST3V_S_PRESS] = 2.0f * press - 1.0f;
    v[ST3V_S_BEND] = (float)bend * (1.0f / 8192.0f);
    v[ST3V_S_WHEEL] = s->wheel_raw - 1.0f;
    v[ST3V_S_ENV2] = env2;
    v[ST3V_S_LFO1] = lfo1;
    v[ST3V_S_RAND] = st3v_rnd(key);
    v[ST3V_S_LFO2] = lfo2;
    v[ST3V_S_ENV1] = 2.0f * env1 + 1.0f;
    v[ST3V_S_ONE] = 1.0f;
    v[ST3V_S_EXPR] = 2.0f * expr - 1.0f;
}

float st3v_sum(const st3v_conn_t *c, int n, const st3v_src_t *s)
{
    float sum = 0.0f;
    for (; n > 0; n--, c++) {
        float a = c->amt, x;
        if (c->src >= ST3V_S_N) continue;
        if (c->ctl < ST3V_S_N) {
            float k = c->ctl == ST3V_S_WHEEL && (c->ctl_mode & ST3V_CTL_RAW) ? s->wheel_raw : s->v[c->ctl];
            if (c->ctl_mode & ST3V_CTL_MINUS1) k -= 1.0f;
            a += c->ctlamt * k;
        }
        if (a == 0.0f) continue;
        x = s->v[c->src];
        if (c->curve != ST3V_C_LIN || c->asym) {
            int wheel = c->src == ST3V_S_WHEEL;
            if (wheel && c->curve == ST3V_C_LOG) x = s->wheel_raw;
            x = st3v_curve(c->curve, c->asym, x, wheel);
        }
        sum += a * x;
    }
    return sum;
}

/* ==== gains, pan, reader settings ========================================= */

float st3v_vca_gain(float base_db, float add_db)
{
    float d = clampf(base_db + add_db, -90.0f, 40.0f) - base_db;
    return d == 0.0f ? 1.0f : db_gain(d);
}

float st3v_balance_gain(int osc, float b0, float add)
{
    float b = clampf(b0 + add, 0.0f, 1.0f);
    return osc ? b : 1.0f - b;
}

void st3v_pan_mono(float pan, float *gl, float *gr)
{
    int i = clampi((int)(128.0f * (clampf(pan, -100.0f, 100.0f) * (1.0f / 200.0f) + 0.5f)), 0, 127);
    float a = (float)(i <= 64 ? i : 127 - i) * (1.0f / 64.0f);
    float b = sqrtf(2.0f - a * a);
    *gl = i <= 64 ? b : a;
    *gr = i <= 64 ? a : b;
}

void st3v_reader(const float base[4], const float add[4], float out[4])
{
    out[0] = clampf(base[0] + add[0], 100.0f, 10000.0f) * 0.001f;
    out[1] = clampf(base[1] + add[1], 20.0f, 800.0f);
    out[2] = clampf(base[2] + add[2], -100.0f, 100.0f) * 0.01f;
    out[3] = clampf(base[3] + add[3], -240.0f, 240.0f) * 0.1f;
}

int64_t st3v_start_frame(float t, float rate, int grid)
{
    if (!(t > 0.0f)) return 0;
    if (grid) {
        int j = (int)clampf(500.0f * t, 0.0f, 63.0f);
        return (int64_t)(rate * (float)j / 500.0f);
    }
    return (int64_t)(rate * t);
}

/* ==== notes =============================================================== */

float st3v_zone_gain(float v, float lo, float hi, float fade_lo, float fade_hi)
{
    float d = v < lo ? lo - v : v > hi ? v - hi : 0.0f;
    float w = v < lo ? fade_lo : fade_hi;
    if (d == 0.0f) return 1.0f;
    return d < w ? 1.0f - d / w : 0.0f;
}

int st3v_next_take(int last, int n, int random, uint32_t *seed)
{
    int known = last >= 0 && last < n, k;
    if (n <= 1) return 0;
    if (!random) return known && last + 1 < n ? last + 1 : 0;
    *seed = lcg(*seed);
    k = (int)(((uint64_t)(*seed & LCG_MASK) * (uint32_t)(n - known)) >> 30);
    return known && k >= last ? k + 1 : k;
}

enum { GU_FROM = 0, GU_TO, GU_CURVE };
enum { GI_POS = 0, GI_LEN };                     /* GI_LEN 0: arrived */

void st3v_glide_to(st3v_glide_t *g, float to, float ms, int per_octave, float curve, float rate)
{
    int len;
    if (per_octave) ms *= fabsf(to - g->cur) * (1.0f / 12.0f);
    len = (int)clampf(ms * rate / 1000.0f, 0.0f, 1e9f);
    g->i[GI_LEN] = ((len + 63) & ~63) + 64;
    g->i[GI_POS] = 0;
    g->u[GU_FROM] = g->cur;
    g->u[GU_TO] = to;
    g->u[GU_CURVE] = curve;
}

float st3v_glide_step(st3v_glide_t *g, int n)
{
    float x, c;
    if (g->i[GI_LEN] == 0) return g->cur;
    g->i[GI_POS] += n;
    if (g->i[GI_POS] >= g->i[GI_LEN]) {
        g->i[GI_LEN] = 0;
        return g->cur = g->u[GU_TO];
    }
    x = (float)g->i[GI_POS] / (float)g->i[GI_LEN];
    c = g->u[GU_CURVE];
    if (c != 1.0f && x > 0.0f) x = c == 2.0f ? x * x : powf(x, c);
    return g->cur = g->u[GU_FROM] + (g->u[GU_TO] - g->u[GU_FROM]) * x;
}

static int highest_key(const st3v_keys_t *k)
{
    int w;
    for (w = 3; w >= 0; w--)
        if (k->held[w]) return 32 * w + 31 - __builtin_clz(k->held[w]);
    return -1;
}

void st3v_keys_reset(st3v_keys_t *k)
{
    memset(k->held, 0, sizeof k->held);
    k->last_key = -1;
    k->last_vel = 127;
}

int st3v_key_on(st3v_keys_t *k, int mode, int key, int vel)
{
    int first;
    if (mode == ST3V_POLY) return ST3V_RESTART;
    if (key < 0 || key > 127) return ST3V_NOTHING;
    first = highest_key(k) < 0;
    k->held[key >> 5] |= 1u << (key & 31);
    k->last_key = key;
    k->last_vel = vel;
    return mode == ST3V_LEGATO && !first ? ST3V_GLIDE : ST3V_RESTART;
}

int st3v_key_off(st3v_keys_t *k, int mode, int key, int *key2, int *vel2)
{
    int top;
    if (mode == ST3V_POLY || key < 0 || key > 127) return ST3V_NOTHING;
    if (!(k->held[key >> 5] >> (key & 31) & 1u)) return ST3V_NOTHING;    /* not held */
    k->held[key >> 5] &= ~(1u << (key & 31));
    top = highest_key(k);
    if (top < 0) {
        k->last_key = -1;
        k->last_vel = 127;
        return mode == ST3V_LEGATO ? ST3V_RELEASE : ST3V_NOTHING;
    }
    if (mode == ST3V_MONO && top == k->last_key) return ST3V_NOTHING;
    k->last_key = top;
    *key2 = top;
    *vel2 = k->last_vel;
    return mode == ST3V_LEGATO ? ST3V_GLIDE : ST3V_RESTART;
}
