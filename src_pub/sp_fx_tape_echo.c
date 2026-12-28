/* sp_fx_tape_echo.c - effect 0x506, Tape Echo.
 *
 * Two independent mono tape echoes (A left, B right). Per track: input
 * shaping, a 7-state linear circuit (dry/echo mixer and record send), record
 * chain, a tape written through an interpolation kernel at a variable
 * distance and read at a fixed head, playback chain back into the circuit.
 *
 * The write distance is always far longer than a block, so each stage runs
 * over the whole block; the result does not depend on the block size.
 *
 * TE_STILL (tests): no wow, no flutter.
 * TE_ROUND_WRITE: see kernel_write().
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

#define PI_D  3.14159265358979323846
#define C4_N  2001
#define C4_ST 200               /* kernel points per sample */
#define TAPS  12
#define NX    7                 /* circuit states */

typedef struct { double c, a; } sec1;           /* (1 + c z^-1) / (1 - a z^-1) */
typedef struct { double c1, c2, a1, a2; } sec2; /* same, second order */

typedef struct {                /* gain smoother, bilinear with k = fs */
    double y, x1, x;
} smooth;

typedef struct {                /* one user curve, prepared for look-up */
    int n;
    float lo, hi, scale, slo, shi;
    float *y;
} curve;

typedef struct {
    /* settings */
    double dist;                /* D, samples */
    double vol, sus;            /* values the matrices were made for */
    double P[NX][NX], Qe[NX], Qr[NX];
    double Cy[NX], Cr[NX], Dy, Dr;
    /* audio state */
    double x[NX], e1, r1, r2;   /* circuit; last inputs (r1: next return) */
    double pre1, pre2[2];       /* input filters */
    double rec1[3], rec2[6], recb[2][2];
    double head[6], loop1;
    double ds, dx1;             /* smoothed distance */
    double dprev;
    double wow, wowx, wowx1;    /* wow: value, held draw */
    int wowcnt;
    float ph[2], dev[2], flut;  /* flutter */
    int hold;
    uint32_t rng;
    float *tape;
} track;

typedef struct {
    int ok;
    float *mem;                 /* the four curves */
    curve c1, c2, c3;
    const float *c4;
    float (*kern)[TAPS];        /* kernel by phase: kern[j][k] = C4[j + 200 k] */

    float fs;
    smooth gin;
    double sm_b, dist_b, wow_b;
    int wow_period;
    int dry_off;
    float vol[2];

    sec1 pre1; sec2 pre2; double pre_g;
    sec1 rec1[3]; double rec1_g;
    sec1 rec2[6]; sec2 recb[2]; double rec2_g;
    double hb[7], ha[7];        /* playback head */
    double lp_g; sec1 loop1;

    float *tapes;
    uint32_t mask, pos;         /* tape length - 1, frame counter */
    int snap;                   /* first block after a reset */
    track t[2];
} te_state;

/* ---- laws ------------------------------------------------------------- */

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

static double db(double x) { return pow(10.0, x / 20.0); }

static float te_law(int idx, float p)
{
    if (idx == 0) return 30.0f * knob(p) - 15.0f;
    if (idx <= 2) return 913.0f * knob(p) + 26.0f;
    if (idx <= 6) return 100.0f * knob(p);
    return (float)choice(p, 2);
}

/* ---- filter design ---------------------------------------------------- */

/* All sections are normalised to a first coefficient of 1; the removed gain
 * is accumulated in *g. */
static void norm1(sec1 *f, double b0, double b1, double a, double *g)
{
    f->c = b1 / b0;
    f->a = a;
    *g *= b0;
}

/* first-order shelves and low-pass, exact corner frequency */
static void lowshelf1(sec1 *f, double fs, double f0, double gain_db, double *g)
{
    double k = tan(PI_D * f0 / fs), n = 1.0 / (1.0 + k), a = db(gain_db);
    norm1(f, (1.0 + a * k) * n, (a * k - 1.0) * n, (1.0 - k) * n, g);
}

static void highshelf1(sec1 *f, double fs, double f0, double gain_db, double *g)
{
    double k = tan(PI_D * f0 / fs), n = 1.0 / (1.0 + k), a = db(gain_db);
    norm1(f, (k + a) * n, (k - a) * n, (1.0 - k) * n, g);
}

/* s / (s + pi F), bilinear with k = fs */
static void phk(sec1 *f, double fs, double F, double *g)
{
    double w = PI_D * F;
    norm1(f, fs / (fs + w), -fs / (fs + w), (fs - w) / (fs + w), g);
}

static void norm2(sec2 *f, double b0, double b1, double b2, double a0, double a1, double a2, double *g)
{
    f->c1 = b1 / b0; f->c2 = b2 / b0;
    f->a1 = a1 / a0; f->a2 = a2 / a0;
    *g *= b0 / a0;
}

static void rbj_bell(sec2 *f, double fs, double f0, double q, double gain_db, double *g)
{
    double A = pow(10.0, gain_db / 40.0), w = 2.0 * PI_D * f0 / fs;
    double al = sin(w) / (2.0 * q), c = -2.0 * cos(w);
    norm2(f, 1.0 + al * A, c, 1.0 - al * A, 1.0 + al / A, c, 1.0 - al / A, g);
}

static void rbj_highshelf(sec2 *f, double fs, double f0, double S, double gain_db, double *g)
{
    double A = pow(10.0, gain_db / 40.0), w = 2.0 * PI_D * f0 / fs, c = cos(w);
    double al = 0.5 * sin(w) * sqrt((A + 1.0 / A) * (1.0 / S - 1.0) + 2.0);
    double h = 2.0 * sqrt(A) * al, p = A + 1.0, m = A - 1.0;
    norm2(f, A * (p + m * c + h), -2.0 * A * (m + p * c), A * (p + m * c - h),
          p - m * c + h, 2.0 * (m - p * c), p - m * c - h, g);
}

/* Playback head, order 6: expand sum c_i s^i with s = 2 fs (1-z)/(1+z). */
static void head_design(te_state *s, double fs)
{
    static const double N[7] = { 0.0, 3.394679057e-3, 3.601729255e-6, 0.0, 0.0, 0.0, 0.0 };
    static const double M[7] = { 1.0, 3.742943754e-3, 3.150052852e-6, 7.029069237e-10,
                                 5.14553505e-14, 1.4236e-18, 1.287135986e-23 };
    double kp = 1.0;
    int i, j, l;
    memset(s->hb, 0, sizeof s->hb);
    memset(s->ha, 0, sizeof s->ha);
    for (i = 0; i <= 6; i++, kp *= 2.0 * fs) {
        double p[7] = { 1.0 };
        for (j = 0; j < 6; j++) {               /* (1-z)^i (1+z)^(6-i) */
            double sg = j < i ? -1.0 : 1.0;
            for (l = j + 1; l > 0; l--) p[l] += sg * p[l - 1];
        }
        for (l = 0; l <= 6; l++) {
            s->hb[l] += N[i] * kp * p[l];
            s->ha[l] += M[i] * kp * p[l];
        }
    }
    for (l = 6; l >= 0; l--) {
        s->hb[l] /= s->ha[0];
        if (l) s->ha[l] /= s->ha[0];
    }
    s->ha[0] = 1.0;
}

/* ---- circuit ---------------------------------------------------------- */

/* Elements equal to (n0 + n1 g) / G; row and column from 1. */
typedef struct { char m; signed char l, c; double n0, n1; } elem;
static const elem ELEMS[] = {
    { 'A', 1, 1, -309.944862005, -2164.28448428 },
    { 'A', 1, 2, -273.6248515, -2052.18638586 },
    { 'A', 1, 3, -6.82136088291, -51.1602066357 },
    { 'A', 1, 4, -6.82136088291, -51.1602066357 },
    { 'A', 1, 5, -223.754195549, -1678.15646707 },
    { 'A', 1, 7, 0, -80.150990401 },
    { 'A', 2, 1, -13681.242575, -102609.319293 },
    { 'A', 2, 2, -17431.9565308, -115620.937848 },
    { 'A', 2, 3, -425.762831472, -2819.41236515 },
    { 'A', 2, 4, -425.762831472, -2819.41236515 },
    { 'A', 2, 5, -13965.8671455, -92482.32962 },
    { 'A', 2, 7, 0, 7497.28672636 },
    { 'A', 3, 1, -454.757392162, -3410.68044214 },
    { 'A', 3, 2, -567.683775397, -3759.21648754 },
    { 'A', 3, 3, -1397.23070168, -9980.8184372 },
    { 'A', 3, 4, -1397.23070168, -9980.8184372 },
    { 'A', 3, 5, 695.697814261, 5217.73360837 },
    { 'A', 3, 7, 0, 249.205914072 },
    { 'A', 4, 1, -6821.36088291, -51160.2066357 },
    { 'A', 4, 2, -8515.25663045, -56388.2473097 },
    { 'A', 4, 3, -20958.4605202, -149712.276522 },
    { 'A', 4, 5, 10435.4672101, 78266.0040971 },
    { 'A', 5, 1, -223.754195549, -1678.15646707 },
    { 'A', 5, 2, -279.317342911, -1849.6465924 },
    { 'A', 5, 3, 10.4354672101, 78.2660040971 },
    { 'A', 5, 4, 10.4354672101, 78.2660040971 },
    { 'A', 5, 5, -355.610564023, -2421.84575085 },
    { 'A', 5, 7, 0, 122.616739774 },
    { 'A', 7, 1, 0, -17053.4022113 },
    { 'A', 7, 2, 0, 31903.347766 },
    { 'A', 7, 3, 0, 795.338023634 },
    { 'A', 7, 5, 0, 26088.6680481 },
    { 'B', 1, 1, 309.944862005, 2164.28448428 },
    { 'B', 2, 1, 13681.242575, 102609.319293 },
    { 'B', 3, 1, 454.757392162, 3410.68044214 },
    { 'B', 4, 1, 6821.36088291, 51160.2066357 },
    { 'B', 5, 1, 223.754195549, 1678.15646707 },
    { 'B', 7, 1, 0, 17053.4022113 },
    { 'C', 1, 1, 0, -0.80150990401 },
    { 'C', 1, 2, 0, 1.49945734527 },
    { 'C', 1, 3, 0, 0.037380887103 },
    { 'C', 1, 4, 0, 0.037380887103 },
    { 'C', 1, 5, 0, 1.22616739774 },
    { 'C', 1, 7, 0.499999999778, 4.82430982818 },
    { 'C', 2, 1, -0.320603961501, -2.40452971191 },
    { 'C', 2, 2, -0.400217061626, -2.65024762363 },
    { 'C', 2, 3, 0.0149523548431, 0.112142661354 },
    { 'C', 2, 4, 0.0149523548431, 0.112142661354 },
    { 'C', 2, 5, -0.509533040492, -3.47011746524 },
    { 'C', 2, 7, 0, 0.175690169423 },
    { 'D', 1, 1, 0, 0.80150990401 },
    { 'D', 2, 1, 0.320603961501, 2.40452971191 },
};

/* Trapezoidal discretisation for one volume / sustain pair. Runs on the audio
 * thread when a knob moves: fixed cost, no allocation. The states are the
 * physical ones, so they stay valid when the matrices change. */
static void circuit_design(track *t, double fs, double vol, double sus)
{
    double A[NX][NX], B[NX][2], M[NX][2 * NX + 2];
    double g = vol < 1.0 ? pow(1.0 - vol, 0.150515005) : 0.0;
    double s = sus < 0.001 ? 0.001 : sus > 1.0 ? 1.0 : sus;
    double G, S, k2 = 2.0 * fs, den;
    size_t e;
    int i, j, k;

    t->vol = vol;
    t->sus = sus;
    G = 1.0 + 7.14861965888 * g;
    S = 1.0 - 0.982009692 * s;
    memset(A, 0, sizeof A);
    memset(B, 0, sizeof B);
    memset(t->Cy, 0, sizeof t->Cy);
    memset(t->Cr, 0, sizeof t->Cr);
    t->Dy = t->Dr = 0.0;
    for (e = 0; e < sizeof ELEMS / sizeof *ELEMS; e++) {
        const elem *q = &ELEMS[e];
        double v = (q->n0 + q->n1 * g) / G;
        i = q->l - 1;
        j = q->c - 1;
        switch (q->m) {
        case 'A': A[i][j] = v; break;
        case 'B': B[i][j] = v; break;
        case 'C': if (i) t->Cr[j] = v; else t->Cy[j] = v; break;
        default:  if (i) t->Dr = v; else t->Dy = v; break;
        }
    }
    A[3][3] = (-3584.57334444 - 3756.3569481 * s + 3688.77893141 * s * s
               + g * (-25624.7514839 - 26832.7317987 * s + 26350.0026986 * s * s))
            / (0.179228667148 * s - 0.176004288407 * s * s
               + g * (1.28123757417 * s - 1.25818771617 * s * s));
    A[3][5] = -18004.7113343 / S;
    B[3][1] = -A[3][5];
    A[3][6] = (817.741252767 + g * (9583.80990716 - 3670.83934448 * s)) / (G * S);
    A[5][3] = -90.0235566814 / S;
    A[5][5] = (-499.221541753 + 409.197984928 * s) / S;
    B[5][1] = -A[5][5];
    A[5][6] = -204.598992476 * (1.0 - s) / S;
    A[6][3] = (173.987500701 + g * (2039.10849221 - 781.029648266 * s)) / (G * S);
    A[6][5] = -8706.34010417 * (1.0 - s) / S;
    B[6][1] = -A[6][5];
    den = 1.0 - 0.982009692476 * s + g * (6.14861965969 - 6.03800410048 * s)
        + g * g * (-7.14861965913 + 7.02001379295 * s);
    A[6][6] = (-45445.9664906 + 44621.2657407 * s + g * (-257089.537632 + 252420.677499 * s)
               + g * g * (267860.526852 - 262990.779469 * s)) / den;
    if (vol < 1e-3) {
        /* A77 has a pole at g = 1: its limit is minus infinity, which pins the
         * seventh state to zero. The bilinear form would ring at fs/2 instead,
         * so the limit is imposed directly. */
        for (j = 0; j < NX; j++) A[6][j] = 0.0;
        B[6][0] = B[6][1] = 0.0;
        t->x[6] = 0.0;
    }

    /* Gauss-Jordan with row pivoting on [2fs I - A | 2fs I + A | B] */
    for (i = 0; i < NX; i++) {
        for (j = 0; j < NX; j++) {
            M[i][j] = (i == j ? k2 : 0.0) - A[i][j];
            M[i][NX + j] = (i == j ? k2 : 0.0) + A[i][j];
        }
        M[i][2 * NX] = B[i][0];
        M[i][2 * NX + 1] = B[i][1];
    }
    for (k = 0; k < NX; k++) {
        int p = k;
        double d;
        for (i = k + 1; i < NX; i++) if (fabs(M[i][k]) > fabs(M[p][k])) p = i;
        if (p != k)
            for (j = k; j < 2 * NX + 2; j++) { d = M[k][j]; M[k][j] = M[p][j]; M[p][j] = d; }
        d = 1.0 / M[k][k];
        for (j = k; j < 2 * NX + 2; j++) M[k][j] *= d;
        for (i = 0; i < NX; i++) {
            double m = M[i][k];
            if (i == k) continue;
            for (j = k; j < 2 * NX + 2; j++) M[i][j] -= m * M[k][j];
        }
    }
    for (i = 0; i < NX; i++) {
        for (j = 0; j < NX; j++) t->P[i][j] = M[i][NX + j];
        t->Qe[i] = M[i][2 * NX];
        t->Qr[i] = M[i][2 * NX + 1];
    }
}

/* ---- audio helpers ---------------------------------------------------- */

static inline double run1(const sec1 *f, double *s, double x)
{
    double y = x + *s;
    *s = f->c * x + f->a * y;
    return y;
}

static inline double run2(const sec2 *f, double *s, double x)
{
    double y = x + s[0];
    s[0] = f->c1 * x - f->a1 * y + s[1];
    s[1] = f->c2 * x - f->a2 * y;
    return y;
}

static inline float look(const curve *c, float x)
{
    float p;
    int i;
    if (x <= c->lo) return c->y[0] + (x - c->lo) * c->slo;
    if (x >= c->hi) return c->y[c->n - 1] + (x - c->hi) * c->shi;
    p = (x - c->lo) * c->scale;
    i = (int)p;
    if (i > c->n - 2) i = c->n - 2;
    return c->y[i] + (p - (float)i) * (c->y[i + 1] - c->y[i]);
}

static inline double dot7(const double *a, const double *x)
{
    return a[0] * x[0] + a[1] * x[1] + a[2] * x[2] + a[3] * x[3]
         + a[4] * x[4] + a[5] * x[5] + a[6] * x[6];
}

#ifndef TE_STILL
static inline uint32_t rnd(track *t)
{
    uint32_t x = t->rng;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return t->rng = x;
}

static float gauss(track *t)
{
    float u = ((float)(rnd(t) >> 8) + 1.0f) * (1.0f / 16777217.0f);
    float v = (float)(rnd(t) >> 8) * (6.28318531f / 16777216.0f);
    return sqrtf(-2.0f * logf(u)) * cosf(v);
}

/* sin(2 pi p), 0 <= p < 1, error < 4e-6 */
static inline float fsin1(float p)
{
    float x, x2;
    p = p > 0.75f ? p - 1.0f : p > 0.25f ? 0.5f - p : p;
    x = p * 6.28318531f;
    x2 = x * x;
    return x * (1.0f + x2 * (-1.66666667e-1f + x2 * (8.33333333e-3f
             + x2 * (-1.98412698e-4f + x2 * 2.75573192e-6f))));
}

/* Relative speed deviation of the next frame. */
static inline double wobble(const te_state *s, track *t)
{
    static const float rate[2] = { 1.54f, 14.92f };
    static const float sd[2] = { 0.232379001f, 0.198997487f };  /* sqrt(.054), sqrt(.0396) */
    int k;
    if (t->wowcnt == 0) {
        t->wowx = 6.48074070e-3 * gauss(t);     /* sqrt(4.2e-5) */
        t->wowcnt = s->wow_period;
    }
    t->wowcnt--;
    t->wow += s->wow_b * (t->wowx + t->wowx1 - 2.0 * t->wow);
    t->wowx1 = t->wowx;
    if (t->hold == 0) {
        t->flut = 6e-5f * fsin1(t->ph[0]) + 3.6e-5f * fsin1(t->ph[1]);
        for (k = 0; k < 2; k++) {
            t->ph[k] += 4.0f * rate[k] * (1.0f + t->dev[k]) / s->fs;
            if (t->ph[k] >= 1.0f) {
                t->ph[k] -= 1.0f;
                t->dev[k] = fabsf(sd[k] * gauss(t));
            }
        }
    }
    t->hold = (t->hold + 1) & 3;
    return t->wow + t->flut;
}
#endif

/* Adds r on the tape around frame n + d through the kernel; q = d(n)/d(n-1).
 *
 * As specified, the centre index is floor(5 q): it drops from 5 to 4 as soon
 * as q < 1, which moves the write point back by one sample.
 * TE_ROUND_WRITE uses the nearest integer instead (no jump). */
static inline void kernel_write(const te_state *s, float *tape, uint32_t n, double d, double q, float r)
{
    double q5 = 5.0 * q;
    int I = (int)d, k, cnt = (int)ceil(2.0 * q5);
#ifdef TE_ROUND_WRITE
    uint32_t w = n + (uint32_t)(I + (int)(q5 + 0.5));
#else
    uint32_t w = n + (uint32_t)(I + (int)q5);
#endif
    float pos = (float)((5.0 - q5 + (d - (double)I) * q) * C4_ST);

    if (pos >= 0.0f && pos < (float)C4_ST && cnt <= TAPS) {
        int j = (int)pos;
        const float *a = s->kern[j], *b = s->kern[j + 1];
        float f1 = (pos - (float)j) * r, f0 = r - f1;
        for (k = 0; k < cnt; k++) tape[(w - (uint32_t)k) & s->mask] += f0 * a[k] + f1 * b[k];
    } else {
        for (k = 0; k < cnt; k++, pos += (float)C4_ST) {
            float v;
            int j = (int)pos;
            if (pos <= 0.0f) v = s->c4[0];
            else if (j >= C4_N - 1) v = s->c4[C4_N - 1];
            else v = s->c4[j] + (pos - (float)j) * (s->c4[j + 1] - s->c4[j]);
            tape[(w - (uint32_t)k) & s->mask] += v * r;
        }
    }
}

static void tiny0(double *x, int n)
{
    int i;
    for (i = 0; i < n; i++) if (fabs(x[i]) < 1e-30) x[i] = 0.0;
}

/* ---- effect table ----------------------------------------------------- */

static void curve_init(curve *c, float *y, int n, float lo, float hi, float slo, float shi)
{
    c->y = y; c->n = n; c->lo = lo; c->hi = hi; c->slo = slo; c->shi = shi;
    c->scale = (float)(n - 1) / (hi - lo);
}

static void te_destroy(void *st)
{
    te_state *s = st;
    if (!s) return;
    free(s->mem);
    free(s->kern);
    free(s->tapes);
    free(s);
}

static void *te_create(void)
{
    te_state *s = calloc(1, sizeof *s);
    float *m;
    int j, k;
    if (!s) return NULL;
    s->mem = m = malloc(sizeof(float) * (1001 + 2201 + 1001 + C4_N));
    s->kern = malloc(sizeof(float) * TAPS * (C4_ST + 1));
    if (!m || !s->kern) { te_destroy(s); return NULL; }
    curve_init(&s->c1, m, 1001, -2.0f, 3.0f, 0.0f, -0.0237936303f);
    curve_init(&s->c2, m + 1001, 2201, -0.5f, 0.6f, -0.59891516f, 0.367385864f);
    curve_init(&s->c3, m + 3202, 1001, -0.08f, 0.08f, 0.581140876f, 0.13112922f);
    s->c4 = m + 4203;
    s->ok = fmt_st3_vpa_f32(0x8de460L, 0xa9f8b02du, m, 1001) == 0
         && fmt_st3_vpa_f32(0x8df410L, 0xe17361f1u, m + 1001, 2201) == 0
         && fmt_st3_vpa_f32(0x8e35d0L, 0x6899a8ffu, m + 3202, 1001) == 0
         && fmt_st3_vpa_f32(0x8e6380L, 0x2c259874u, m + 4203, C4_N) == 0;
    if (s->ok)
        for (j = 0; j <= C4_ST; j++)
            for (k = 0; k < TAPS; k++) {
                int i = j + C4_ST * k;
                s->kern[j][k] = s->c4[i < C4_N ? i : C4_N - 1];
            }
    return s;
}

static void te_reset(void *st)
{
    te_state *s = st;
    int c;
    s->gin.y = s->gin.x1 = 0.0;
    s->pos = 0;
    s->snap = 1;
    for (c = 0; c < 2; c++) {
        track *t = &s->t[c];
        memset(t->x, 0, sizeof t->x);
        t->e1 = t->r1 = t->r2 = t->pre1 = t->loop1 = 0.0;
        memset(t->pre2, 0, sizeof t->pre2);
        memset(t->rec1, 0, sizeof t->rec1);
        memset(t->rec2, 0, sizeof t->rec2);
        memset(t->recb, 0, sizeof t->recb);
        memset(t->head, 0, sizeof t->head);
        t->wow = t->wowx = t->wowx1 = 0.0;
        t->wowcnt = t->hold = 0;
        t->ph[0] = t->ph[1] = t->dev[0] = t->dev[1] = t->flut = 0.0f;
        t->rng = c ? 0x9e3779b9u : 0x2545f491u;
        if (t->tape) memset(t->tape, 0, sizeof(float) * ((size_t)s->mask + 1));
    }
}

static void te_setup(void *st, float fs, uint32_t mode)
{
    te_state *s = st;
    double w, f = fs, fc;
    uint32_t len = 1024;
    int c;
    (void)mode;
    s->fs = fs;
    w = PI_D * 100.0;  s->sm_b = w / (f + w);
    w = PI_D * 2.0;    s->dist_b = w / (f + w);
    w = PI_D * 0.28;   s->wow_b = w / (f + w);
    s->wow_period = (int)(f / 1.1218);

    fc = 17200.0 < 0.45 * f ? 17200.0 : 0.45 * f;
    s->pre_g = 1.0;
    w = tan(PI_D * fc / f);
    norm1(&s->pre1, w / (1.0 + w), w / (1.0 + w), (1.0 - w) / (1.0 + w), &s->pre_g);
    rbj_highshelf(&s->pre2, f, 10100.0, 0.25, -10.0, &s->pre_g);

    s->rec1_g = 1.0;
    phk(&s->rec1[0], f, 13.0, &s->rec1_g);
    highshelf1(&s->rec1[1], f, 90.0, -1.4, &s->rec1_g);
    highshelf1(&s->rec1[2], f, 8820.0, -5.5, &s->rec1_g);
    s->rec2_g = 1.0;
    phk(&s->rec2[0], f, 15.0, &s->rec2_g);
    lowshelf1(&s->rec2[1], f, 6620.0, -10.0, &s->rec2_g);
    lowshelf1(&s->rec2[2], f, 53.0, -2.2, &s->rec2_g);
    highshelf1(&s->rec2[3], f, 165.0, -43.7, &s->rec2_g);
    highshelf1(&s->rec2[4], f, 15600.0, 6.4, &s->rec2_g);
    phk(&s->rec2[5], f, 2250.0, &s->rec2_g);
    rbj_bell(&s->recb[0], f, 5020.0, 0.7, 10.0, &s->rec2_g);
    rbj_bell(&s->recb[1], f, 6600.0, 0.25, 15.0, &s->rec2_g);
    head_design(s, f);
    s->lp_g = 1.0;
    lowshelf1(&s->loop1, f, 220.0, 45.0, &s->lp_g);

    /* The sheet's 8 s of tape only have to exceed the longest write distance
     * (0.939 s plus wow): a shorter ring gives the same samples. */
    while ((double)len < 1.1 * f + 256.0) len *= 2;
    free(s->tapes);
    s->tapes = malloc(sizeof(float) * 2 * (size_t)len);
    s->mask = len - 1;
    for (c = 0; c < 2; c++) {
        s->t[c].tape = s->tapes ? s->tapes + (size_t)c * len : NULL;
        s->t[c].vol = -1.0;             /* force a new design */
    }
    te_reset(s);
}

static void te_set_params(void *st, const float *p, uint32_t changed)
{
    te_state *s = st;
    int c;
    if (changed & 1u) s->gin.x = db(te_law(0, p[0]) - 9.0);
    if (changed & 0x80u) s->dry_off = choice(p[7], 2);
    for (c = 0; c < 2; c++) {
        track *t = &s->t[c];
        double v, u;
        if (changed & (2u << c)) t->dist = (double)s->fs * te_law(1 + c, p[1 + c]) / 1000.0;
        s->vol[c] = knob(p[3 + c]);
        v = s->dry_off ? 1.0 : s->vol[c];
        u = knob(p[5 + c]);
        if (v != t->vol || u != t->sus) circuit_design(t, s->fs, v, u);
    }
}

static void track_run(te_state *s, track *t, float *io, const float *gain, float vol, int frames)
{
    double ret[SP_FX_BLOCK];
    float rec[SP_FX_BLOCK];
    uint32_t n0 = s->pos;
    int n, i;
    const double out = 1.7782794100389228;                      /* dB(5) */
    const float rd = 9.12010839e-3f;                            /* dB(-40.8) */

    /* playback: tape -> head -> low shelf -> C3 */
    {
        const double *b = s->hb, *a = s->ha;
        double *h = t->head;
        for (n = 0; n < frames; n++) {
            double x, y;
            t->tape[(n0 + (uint32_t)n) & s->mask] = 0.0f;
            x = t->tape[(n0 + (uint32_t)n + 1u) & s->mask] * rd;
            y = b[0] * x + h[0];
            for (i = 0; i < 5; i++) h[i] = b[i + 1] * x - a[i + 1] * y + h[i + 1];
            h[5] = b[6] * x - a[6] * y;
            ret[n] = look(&s->c3, (float)(s->lp_g * run1(&s->loop1, &t->loop1, y)));
        }
    }

    /* input shaping and circuit */
    {
        double x[NX], z[NX], e1 = t->e1, r1 = t->r1, r2 = t->r2;
        memcpy(x, t->x, sizeof x);
        for (n = 0; n < frames; n++) {
            double e, ue, ur, y;
            float in = io[2 * n];
            e = run2(&s->pre2, t->pre2, run1(&s->pre1, &t->pre1, (double)(in * gain[n])));
            e = look(&s->c1, (float)(s->pre_g * e));
            ue = e + e1;
            ur = r1 + r2;               /* r1: return of the previous frame */
            for (i = 0; i < NX; i++) z[i] = dot7(t->P[i], x) + t->Qe[i] * ue + t->Qr[i] * ur;
            memcpy(x, z, sizeof x);
            e1 = e;
            r2 = r1;
            r1 = ret[n];
            y = (dot7(t->Cy, x) + t->Dy * e) * out;
            rec[n] = (float)(dot7(t->Cr, x) + t->Dr * e);
            io[2 * n] = s->dry_off ? vol * (float)y + (1.0f - vol) * in : (float)y;
        }
        memcpy(t->x, x, sizeof x);
        t->e1 = e1; t->r1 = r1; t->r2 = r2;
    }

    /* record chain */
    for (n = 0; n < frames; n++) {
        double r = rec[n];
        for (i = 0; i < 3; i++) r = run1(&s->rec1[i], &t->rec1[i], r);
        r = look(&s->c2, (float)(r * s->rec1_g));
        for (i = 0; i < 6; i++) r = run1(&s->rec2[i], &t->rec2[i], r);
        r = run2(&s->recb[1], t->recb[1], run2(&s->recb[0], t->recb[0], r));
        rec[n] = (float)(r * s->rec2_g);
    }

    /* write at the moving distance */
    for (n = 0; n < frames; n++) {
        double d, q = 1.0;
        t->ds += s->dist_b * (t->dist + t->dx1 - 2.0 * t->ds);
        t->dx1 = t->dist;
#ifdef TE_STILL
        d = t->ds;
#else
        /* Scaled by the smoothed distance: the same thing once settled, but
         * the write point does not jump when the time knob moves. */
        d = t->ds * (1.0 + wobble(s, t));
#endif
        if (d != t->dprev && t->dprev > 0.0) q = d / t->dprev;
        t->dprev = d;
        kernel_write(s, t->tape, n0 + (uint32_t)n, d, q, rec[n]);
    }

    tiny0(t->x, NX);
    tiny0(&t->pre1, 1);
    tiny0(t->pre2, 2);
    tiny0(t->rec1, 3);
    tiny0(t->rec2, 6);
    tiny0(&t->recb[0][0], 4);
    tiny0(t->head, 6);
    tiny0(&t->loop1, 1);
}

static void te_process(void *st, float *lr, int frames)
{
    te_state *s = st;
    float gain[SP_FX_BLOCK];
    int n, c;

    if (!s->ok || !s->tapes) return;
    if (s->snap) {
        for (c = 0; c < 2; c++) {
            track *t = &s->t[c];
            t->ds = t->dx1 = t->dist;
            t->dprev = 0.0;             /* q = 1 on the first frame */
        }
        s->snap = 0;
    }
    while (frames > 0) {
        int m = frames < SP_FX_BLOCK ? frames : SP_FX_BLOCK;
        for (n = 0; n < m; n++) {
            s->gin.y += s->sm_b * (s->gin.x + s->gin.x1 - 2.0 * s->gin.y);
            s->gin.x1 = s->gin.x;
            gain[n] = (float)s->gin.y;
        }
        for (c = 0; c < 2; c++) track_run(s, &s->t[c], lr + c, gain, s->vol[c], m);
        s->pos += (uint32_t)m;
        lr += 2 * m;
        frames -= m;
    }
}

static const float te_def[8] = { 64.0f, 66.0f, 66.0f, 64.0f, 64.0f, 64.0f, 64.0f, 0.0f };
static const float te_slew[8] = { -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f };
static const char *const te_names[8] = {
    "Input", "A Time", "B Time", "A Volume", "B Volume", "A Sustain", "B Sustain", "Dry Filter"
};
static const char *const te_units[8] = { "dB", "ms", "ms", "", "", "", "", "" };

const sp_fx_vt sp_fx_tape_echo = {
    0x506, "Tape Echo", 8, te_def, te_slew, te_names, te_units,
    te_create, te_destroy, te_setup, te_reset, te_set_params, NULL, te_process, te_law
};
