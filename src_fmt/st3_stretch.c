/* st3_stretch.c - time stretch / pitch shift readers.
 *
 * Written from the behaviour sheet m4_etirement.md only.
 *
 * Voices. A reader lays windowed grains of the source on an intermediate
 * signal, which is then resampled to the output rate. Grains are never
 * rendered in one go: each one is a small cursor that produces only the
 * intermediate frames the current block needs, so the load stays even and the
 * pool needs no grain buffer. Every value depends on its rank in the grain
 * alone, hence with a steady period the result does not depend on how the
 * caller splits its blocks.
 *
 * Maps. Autocorrelation through a single precision real transform.
 */
#include "st3_stretch.h"

#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* four float lanes: NEON on ARM, SSE on x86, plain code elsewhere */
typedef float v4 __attribute__((vector_size(16)));

static inline v4 v4_load(const float *p) { v4 v; memcpy(&v, p, sizeof v); return v; }
static inline void v4_store(float *p, v4 v) { memcpy(p, &v, sizeof v); }
static inline v4 v4_set(float x) { v4 v = { x, x, x, x }; return v; }

/* nearest integer, halves away from zero */
static inline int64_t nearest(double x)
{
    return x >= 0 ? (int64_t)(x + 0.5) : -(int64_t)(0.5 - x);
}

/* -ffast-math lets the compiler drop NaN / Inf tests: look at the bits */
static inline int finite_bits(float x)
{
    uint32_t b;
    memcpy(&b, &x, sizeof b);
    return (b & 0x7f800000u) != 0x7f800000u;
}

static inline float clampf(float x, float lo, float hi)
{
    return x < lo ? lo : x > hi ? hi : x;
}

/* frame index i >= le brought back into the loop [ls, le) */
static inline int64_t loop_fold(int64_t i, int64_t ls, int64_t le)
{
    uint64_t d = (uint64_t)(i - ls), n = (uint64_t)(le - ls);
    if (!((d | n) >> 32))                       /* cheap divide on 32 bit CPUs */
        return ls + (int64_t)((uint32_t)d % (uint32_t)n);
    return ls + (int64_t)(d % n);
}

/* ------------------------------------------------------------------------ */
/* Real transform                                                           */
/* ------------------------------------------------------------------------ */

typedef struct {
    int    n, m;                    /* real size, complex size n / 2 */
    float *cs, *sn;                 /* cos, sin(2 pi k / n), k = 0..n-1 */
    float *re, *im;                 /* data in, data out */
    float *tr, *ti;                 /* work */
    void  *mem;
} rfft_t;

static int rfft_init(rfft_t *t, int n)
{
    int k;
    float *f = malloc((size_t)n * 4 * sizeof *f);
    if (!f)
        return -1;
    t->mem = f;
    t->n = n;
    t->m = n / 2;
    t->cs = f;
    t->sn = f + n;
    t->re = f + 2 * n;
    t->im = t->re + n / 2;
    t->tr = f + 3 * n;
    t->ti = t->tr + n / 2;
    for (k = 0; k < n; k++) {
        double a = 6.283185307179586477 * k / n;
        t->cs[k] = (float)cos(a);
        t->sn[k] = (float)sin(a);
    }
    return 0;
}

/* forward complex transform of size m, self sorting, radix 4 then 2 */
static void cfft(rfft_t *t)
{
    float *xr = t->re, *xi = t->im, *yr = t->tr, *yi = t->ti, *sw;
    int n = t->m, s = 1, p, q;

    for (; n >= 4; n >>= 2, s <<= 2) {
        const int q1 = n / 4 * s, ts = t->n / n;
        for (p = 0; p < n / 4; p++) {
            const float c1 = t->cs[p * ts], s1 = t->sn[p * ts];
            const float c2 = t->cs[2 * p * ts], s2 = t->sn[2 * p * ts];
            const float c3 = t->cs[3 * p * ts], s3 = t->sn[3 * p * ts];
            const float *ar = xr + s * p, *ai = xi + s * p;
            float *br = yr + 4 * s * p, *bi = yi + 4 * s * p;
/* one butterfly over type T; twiddles are exp(-i a) = c - i s */
#define BUTTERFLY(T, LD, ST, K)                                               \
            T r0 = LD(ar + q), r1 = LD(ar + q1 + q);                          \
            T r2 = LD(ar + 2 * q1 + q), r3 = LD(ar + 3 * q1 + q);             \
            T i0 = LD(ai + q), i1 = LD(ai + q1 + q);                          \
            T i2 = LD(ai + 2 * q1 + q), i3 = LD(ai + 3 * q1 + q);             \
            T apr = r0 + r2, api = i0 + i2, amr = r0 - r2, ami = i0 - i2;     \
            T bpr = r1 + r3, bpi = i1 + i3, bmr = r1 - r3, bmi = i1 - i3;     \
            T ur = amr + bmi, ui = ami - bmr;                                 \
            T vr = apr - bpr, vi = api - bpi;                                 \
            T wr = amr - bmi, wi = ami + bmr;                                 \
            ST(br + q, apr + bpr);                                            \
            ST(bi + q, api + bpi);                                            \
            ST(br + s + q, ur * K(c1) + ui * K(s1));                          \
            ST(bi + s + q, ui * K(c1) - ur * K(s1));                          \
            ST(br + 2 * s + q, vr * K(c2) + vi * K(s2));                      \
            ST(bi + 2 * s + q, vi * K(c2) - vr * K(s2));                      \
            ST(br + 3 * s + q, wr * K(c3) + wi * K(s3));                      \
            ST(bi + 3 * s + q, wi * K(c3) - wr * K(s3));
#define LD1(p) (*(p))
#define ST1(p, v) (*(p) = (v))
#define K1(c) (c)
            if (s >= 4) {
                for (q = 0; q < s; q += 4) { BUTTERFLY(v4, v4_load, v4_store, v4_set) }
            } else {
                for (q = 0; q < s; q++) { BUTTERFLY(float, LD1, ST1, K1) }
            }
#undef BUTTERFLY
#undef LD1
#undef ST1
#undef K1
        }
        sw = xr; xr = yr; yr = sw;
        sw = xi; xi = yi; yi = sw;
    }
    if (n == 2) {
        for (q = 0; q < s; q++) {
            float r0 = xr[q], r1 = xr[q + s], i0 = xi[q], i1 = xi[q + s];
            yr[q] = r0 + r1;
            yi[q] = i0 + i1;
            yr[q + s] = r0 - r1;
            yi[q + s] = i0 - i1;
        }
        sw = xr; xr = yr; yr = sw;
        sw = xi; xi = yi; yi = sw;
    }
    t->re = xr;
    t->im = xi;
    t->tr = yr;
    t->ti = yi;
}

/* In: windowed frame, even values in re, odd values in im. Out: ac[0..m],
 * the circular autocorrelation (scale left out: only ratios are used).
 * Bins from 'cut' up are cleared (cut > m: none). pw: m + 1 floats of work. */
static void autocorr(rfft_t *t, float *ac, float *pw, int cut)
{
    const int m = t->m;
    int k;

    cfft(t);
    {
        float a = t->re[0], b = t->im[0], dc = a + b, ny = a - b;
        pw[0] = dc * dc + ny * ny;      /* both end bins, summed into bin 0 */
        pw[m] = 0;
    }
    for (k = 1; k <= m / 2; k++) {
        const int j = m - k;
        /* even part e, odd part o of the packed spectrum; X = e + w o */
        float er = 0.5f * (t->re[k] + t->re[j]), ei = 0.5f * (t->im[k] - t->im[j]);
        float or = 0.5f * (t->im[k] + t->im[j]), oi = 0.5f * (t->re[j] - t->re[k]);
        float c = t->cs[k], s = t->sn[k];
        float wr = or * c + oi * s, wi = oi * c - or * s;
        float ar = er + wr, ai = ei + wi, br = er - wr, bi = ei - wi;
        pw[k] = ar * ar + ai * ai;
        pw[j] = br * br + bi * bi;
    }
    for (k = cut < 0 ? 0 : cut; k <= m; k++)
        pw[k] = 0;

    /* real even spectrum: same packing backwards, conjugated so that the
     * forward transform does the inverse */
    for (k = 0; k < m; k++) {
        float sum = pw[k] + pw[m - k], dif = pw[k] - pw[m - k];
        t->re[k] = sum - dif * t->sn[k];
        t->im[k] = -dif * t->cs[k];
    }
    cfft(t);
    for (k = 0; k < m / 2; k++) {
        ac[2 * k] = t->re[k];
        ac[2 * k + 1] = -t->im[k];
    }
    ac[m] = t->re[m / 2];
}

/* ------------------------------------------------------------------------ */
/* Pitch maps                                                               */
/* ------------------------------------------------------------------------ */

struct fmt_pmap {
    int     kind, chans, size, hop, count;
    int64_t frames, ls, le;             /* ls < 0: no loop */
    float  *per[2], *clar[2];
};

/* next local maximum of a, starting at lag i, lags up to hi (a[hi + 1] must
 * exist); middle of a plateau. Returns its lag or -1, *next = where to resume */
static int next_peak(const float *a, int i, int hi, int *next)
{
    while (i <= hi) {
        if (a[i] > a[i - 1]) {
            int j = i;
            while (j < hi && a[j + 1] == a[i])
                j++;
            if (a[j + 1] < a[i]) {
                *next = j + 1;
                return (i + j) / 2;
            }
            i = j + 1;
        } else {
            i++;
        }
    }
    *next = i;
    return -1;
}

static float parab(const float *a, int i)
{
    float d = 2 * (a[i - 1] - 2 * a[i] + a[i + 1]);
    return d < 0 ? (float)i + (a[i - 1] - a[i + 1]) / d : (float)i;
}

/* windowed analysis frame starting at source frame 'at', packed for cfft */
static void load_frame(const fmt_pmap_t *mp, rfft_t *t, const float *win,
                       const float *pcm, int ch, int64_t at)
{
    const int loop = mp->ls >= 0, n = t->n;
    const int64_t lim = loop ? mp->le : mp->frames;
    int i = 0;

    while (i < n) {
        int run, k;
        const float *x;
        if (at >= lim) {
            if (!loop)
                break;
            at = loop_fold(at, mp->ls, mp->le);
        }
        run = lim - at < n - i ? (int)(lim - at) : n - i;
        x = pcm + at * ch;
        at += run;
        k = i;
        i += run;
        if (k & 1) {
            t->im[k >> 1] = win[k] * x[0];
            x += ch;
            k++;
        }
        for (; k + 1 < i; k += 2, x += 2 * ch) {
            t->re[k >> 1] = win[k] * x[0];
            t->im[k >> 1] = win[k + 1] * x[ch];
        }
        if (k < i)
            t->re[k >> 1] = win[k] * x[0];
    }
    for (; i < n; i++)
        (i & 1 ? t->im : t->re)[i >> 1] = 0;
}

static int agreed(const float *per, const float *clar, int i, float rate)
{
    float a = per[i], b = per[i + 1], hi = a > b ? a : b;
    return fabsf(a - b) < 0.18f * hi && clar[i] > 0.67f && clar[i + 1] > 0.67f
        && a > 0.0005f * rate && a < 0.05f * rate;
}

static void smooth_phrase(float *per, float *clar, int n, float rate)
{
    int i = 0, k, last = -1;                    /* last: end of previous run */

    while (i + 1 < n) {
        int from = i;
        if (!agreed(per, clar, i, rate)) {
            i++;
            continue;
        }
        while (i + 1 < n && agreed(per, clar, i, rate))
            i++;
        if (last < 0) {
            for (k = 0; k < from; k++)
                per[k] = per[from];
        } else {
            /* cubic through the four frames around the gap */
            const double x[4] = { last - 1, last, from, from + 1 };
            const double y[4] = { per[last - 1], per[last], per[from], per[from + 1] };
            for (k = last + 1; k < from; k++) {
                double sum = 0;
                int a, b;
                for (a = 0; a < 4; a++) {
                    double w = y[a];
                    for (b = 0; b < 4; b++)
                        if (b != a)
                            w *= (k - x[b]) / (x[a] - x[b]);
                    sum += w;
                }
                per[k] = (float)sum;
            }
        }
        last = i;
        i += 2;
    }
    if (last >= 0)
        for (k = 0; k < n; k++)
            clar[k] = 1;
}

typedef struct { int lag; float per; } peak_t;

static int build_note(fmt_pmap_t *mp, rfft_t *t, const float *win, float *ac, float *pw,
                      const float *pcm, int ch, int c, float rate)
{
    const int half = mp->size / 2, hi = half - 2;
    /* smallest k with 2 k >= int(3200 N / rate) - 1 */
    const int lim = (int)(3200.0 * mp->size / rate) - 1;
    const int cut = lim <= 0 ? 0 : (lim + 1) / 2;
    float *sum = calloc((size_t)half + 1, sizeof *sum);
    int *first = malloc(((size_t)mp->count + 1) * sizeof *first);
    peak_t *pk = NULL;
    int npk = 0, cap = 0, i, j, k, l0 = -1, ok = -1;
    float top = 0;

    if (!sum || !first)
        goto done;
    for (k = 0; k < mp->count; k++) {
        load_frame(mp, t, win, pcm + c, ch, (int64_t)k * mp->hop);
        autocorr(t, ac, pw, cut);
        for (i = 0; i <= half; i++)
            sum[i] += ac[i];
        first[k] = npk;
        for (i = 35; (j = next_peak(ac, i, hi, &i)) >= 0;) {
            if (npk == cap) {
                peak_t *q = realloc(pk, (size_t)(cap = cap ? 2 * cap : 1024) * sizeof *pk);
                if (!q)
                    goto done;
                pk = q;
            }
            pk[npk].lag = j;
            pk[npk++].per = parab(ac, j);
        }
    }
    first[k] = npk;

    for (i = 35; (j = next_peak(sum, i, hi, &i)) >= 0;)
        if (l0 < 0 || sum[j] > top) {
            l0 = j;
            top = sum[j];
        }
    if (l0 >= 0)
        for (i = 35; (j = next_peak(sum, i, hi, &i)) >= 0;)
            if (sum[j] > 0.89f * top) {
                l0 = j;
                break;
            }
    for (k = 0; k < mp->count; k++) {
        float per = 100, clar = 0;
        if (l0 >= 0) {
            int best = -1;
            for (i = first[k]; i < first[k + 1]; i++)
                if (best < 0 || abs(pk[i].lag - l0) < abs(pk[best].lag - l0))
                    best = i;
            per = best >= 0 ? pk[best].per : parab(sum, l0);
            clar = 1;
        }
        mp->per[c][k] = per;
        mp->clar[c][k] = clar;
    }
    ok = 0;
done:
    free(pk);
    free(first);
    free(sum);
    return ok;
}

static void build_phrase(fmt_pmap_t *mp, rfft_t *t, const float *win, float *ac, float *pw,
                         const float *pcm, int ch, int c, float rate)
{
    const int half = mp->size / 2;
    float *per = mp->per[c], *clar = mp->clar[c];
    int i, j, k;

    /* frames 0 and 1 are overwritten by frame 2 when there is one */
    for (k = mp->count > 2 ? 2 : 0; k < mp->count; k++) {
        float top = 0;
        load_frame(mp, t, win, pcm + c, ch, (int64_t)k * mp->hop);
        autocorr(t, ac, pw, half + 1);
        /* lags above N / 2 mirror those below: half of them is enough */
        ac[half + 1] = ac[half - 1];
        per[k] = clar[k] = 0;
        for (i = 2; (j = next_peak(ac, i, half, &i)) >= 0;)
            if (ac[j] > top)
                top = ac[j];
        if (top <= 0 || ac[0] <= 0)
            continue;
        for (i = 2; (j = next_peak(ac, i, half, &i)) >= 0;)
            if (ac[j] > 0.9f * top) {
                per[k] = parab(ac, j);
                clar[k] = top / ac[0];
                break;
            }
    }
    if (mp->count > 2) {
        per[0] = per[1] = per[2];
        clar[0] = clar[1] = clar[2];
    }
    smooth_phrase(per, clar, mp->count, rate);
}

fmt_pmap_t *fmt_pmap_build(const float *pcm, int ch, int64_t frames, float rate,
                           int64_t ls, int64_t le, int kind)
{
    fmt_pmap_t *mp;
    rfft_t t;
    float *win, *ac, *pw;
    int i, c, want, bad = 0;
    int64_t count;

    if (!pcm || ch < 1 || frames < 1 || !finite_bits(rate) || rate < 1 || rate > 1e6f
        || (kind != FMT_PMAP_NOTE && kind != FMT_PMAP_PHRASE))
        return NULL;
    mp = calloc(1, sizeof *mp);
    if (!mp)
        return NULL;
    want = (int)(2.0 * rate / (kind == FMT_PMAP_NOTE ? 30 : 40));
    for (mp->size = 16; mp->size < want;)
        mp->size *= 2;
    mp->kind = kind;
    mp->chans = ch > 1 ? 2 : 1;
    mp->hop = kind == FMT_PMAP_NOTE ? mp->size : mp->size / 4;
    mp->frames = frames;
    if (le > frames)
        le = frames;
    mp->ls = ls >= 0 && le > ls ? ls : -1;
    mp->le = le;
    count = frames / mp->hop + 1;
    if (count > 0x3fffffff / 4) {
        free(mp);
        return NULL;
    }
    mp->count = (int)count;
    mp->per[0] = malloc((size_t)count * 2 * (size_t)mp->chans * sizeof(float));
    win = malloc(((size_t)mp->size * 2 + 4) * sizeof *win);
    if (!mp->per[0] || !win || rfft_init(&t, mp->size)) {
        free(win);
        fmt_pmap_free(mp);
        return NULL;
    }
    mp->clar[0] = mp->per[0] + count;
    mp->per[1] = mp->per[0] + (mp->chans - 1) * 2 * count;      /* mono: same */
    mp->clar[1] = mp->per[1] + count;
    ac = win + mp->size;                /* size / 2 + 2 */
    pw = ac + mp->size / 2 + 2;         /* size / 2 + 1 */
    for (i = 0; i < mp->size; i++) {
        double u = (double)(i + 1 - mp->size / 2) / (mp->size / 2 + 1);
        win[i] = (float)(1 - u * u);
    }
    for (c = 0; c < mp->chans && !bad; c++) {
        if (kind == FMT_PMAP_NOTE)
            bad = build_note(mp, &t, win, ac, pw, pcm, ch, c, rate);
        else
            build_phrase(mp, &t, win, ac, pw, pcm, ch, c, rate);
    }
    if (kind == FMT_PMAP_PHRASE && mp->chans == 2)
        memcpy(mp->per[1], mp->per[0], (size_t)count * sizeof(float));
    free(t.mem);
    free(win);
    if (bad) {
        fmt_pmap_free(mp);
        return NULL;
    }
    return mp;
}

void fmt_pmap_free(fmt_pmap_t *m)
{
    if (m) {
        free(m->per[0]);
        free(m);
    }
}

int fmt_pmap_count(const fmt_pmap_t *m) { return m ? m->count : 0; }
int fmt_pmap_hop(const fmt_pmap_t *m) { return m ? m->hop : 0; }

void fmt_pmap_get(const fmt_pmap_t *m, int64_t pos, float per[2], float clar[2])
{
    int64_t k;
    int c;

    if (!m) {
        per[0] = per[1] = clar[0] = clar[1] = 0;
        return;
    }
    if (m->ls >= 0 && pos >= m->le)
        pos = loop_fold(pos, m->ls, m->le);
    if (pos > m->frames)
        pos = m->frames;
    if (pos < 0)
        pos = 0;
    if (m->kind == FMT_PMAP_NOTE) {
        k = pos / m->size;
    } else {                            /* hop is even: exact rounding */
        pos -= m->size / 2;
        k = pos <= 0 ? 0 : (pos + m->hop / 2) / m->hop;
    }
    if (k >= m->count)
        k = m->count - 1;
    for (c = 0; c < 2; c++) {
        per[c] = m->per[c][k];
        clar[c] = m->clar[c][k];
    }
}

/* ------------------------------------------------------------------------ */
/* Readers                                                                  */
/* ------------------------------------------------------------------------ */

#define CHUNK     32            /* most intermediate frames made at a time */
#define HIST      4             /* frames kept from what was made before */
#define MAXGRAINS 64            /* grains sounding at once, per channel */
#define SPAN      (4 * CHUNK + 8)       /* source frames gathered at once */
#define MAXSTEP   16.0          /* intermediate frames per output frame */
#define MAXPITCH  32.0f
#define MAXTEMPO  64.0f

typedef struct {
    int64_t  idx, idx0;         /* source frame under the cursor, at value 0 */
    uint32_t frac, frac0;       /* fraction of it, 1 / 2^32 */
    uint32_t stepf;             /* source step per value: fraction, integer */
    int32_t  stepi;
    int32_t  i, n;              /* next value, number of values */
    int32_t  turn;              /* value at which the cursor restarts (n: never) */
    int32_t  wait;              /* intermediate frames before the next value */
    int32_t  loop;              /* loop state when the grain was born */
    float    inv;               /* 1 / n */
} grain_t;

typedef struct {
    double  p;                  /* source position */
    double  L;                  /* anchor of the marks */
    double  E;                  /* furthest source frame aimed at */
    double  P, Q;               /* period, previous period */
    double  H;                  /* output step wanted */
    int32_t mark;               /* next output mark, from the next frame to make */
    int32_t fill;               /* valid frames in buf */
    int32_t idx;                /* read cursor in buf */
    uint32_t frac;
    int32_t stepi;
    uint32_t stepf;
    int32_t count;              /* sounding grains */
    int32_t ended;              /* last grain read touched the end */
    int32_t kept;               /* 'last' can be taken again */
    double  from;               /* start of its piece, before the clamp to 1 */
    grain_t last;               /* last grain read, laid or not, at value 0 */
    float   buf[HIST + CHUNK];
    grain_t g[MAXGRAINS];
} chan_t;

typedef struct {
    int     used, mode, chans, looping;
    const fmt_pmap_t *map;
    fmt_psrc_t src;             /* checked copy; le = 0: no usable loop */
    double  rate, ratio;        /* source rate, source rate / output rate */
    double  maxper;
    float   pitch, tempo, corr, formant, freq;
    double  g;                  /* grain length ratio */
    chan_t  c[2];
} reader_t;

struct fmt_ppool {
    int maxper;
    reader_t r[FMT_PSTS_SLOTS];
};

fmt_ppool_t *fmt_ppool_create(int maxper)
{
    fmt_ppool_t *p;
    if (maxper < 1 || maxper > 1 << 20)
        return NULL;
    p = calloc(1, sizeof *p);
    if (p)
        p->maxper = maxper;
    return p;
}

void fmt_ppool_free(fmt_ppool_t *p) { free(p); }

static void set_period(const reader_t *r, chan_t *c, double per)
{
    per = per < 1 ? 1 : per > r->maxper ? r->maxper : per;
    if (per != c->P) {
        c->L = c->E;
        c->Q = c->P;
        c->P = per;
    }
}

static void update_grain_ratio(reader_t *r)
{
    double h = r->pitch, c = r->corr, g;
    if (r->mode == 1)
        g = 1 / h;
    else if (r->corr == 1 && r->formant == 0)
        g = 1;
    else
        g = exp2(-r->formant / 12.0) * (c * (c >= 0 ? 1 - 1 / h : 1 / h - h) + 1 / h);
    r->g = g < 0.001 ? 0.001 : g > 4 ? 4 : g;
}

int fmt_psts_start(fmt_psts_t *ps, fmt_ppool_t *pool, int mode, const fmt_pmap_t *map,
                   const fmt_psrc_t *src, float zrate, float out_rate, int64_t pos)
{
    reader_t *r;
    fmt_psrc_t s;
    int k, c;

    if (!ps)
        return -1;
    if (src)
        s = *src;                       /* src may point into *ps */
    memset(ps, 0, sizeof *ps);
    ps->slot = -1;
    if (!pool || !src || !s.pcm || s.ch < 1 || s.end < 1 || (mode != 1 && mode != 2)
        || (mode == 2 && !map) || !finite_bits(zrate) || !finite_bits(out_rate)
        || !(zrate >= 1) || !(out_rate >= 1))
        return -1;
    for (k = 0; k < FMT_PSTS_SLOTS && pool->r[k].used; k++)
        ;
    if (k == FMT_PSTS_SLOTS)
        return -1;
    r = &pool->r[k];
    ps->mode = mode;
    ps->src = s;
    ps->slot = k;
    ps->rd = r;

    if (s.le > s.end)
        s.le = s.end;
    if (s.ls < 0 || s.le <= s.ls)
        s.ls = s.le = 0;
    r->used = 1;
    r->mode = mode;
    r->chans = s.ch > 1 ? 2 : 1;
    r->src = s;
    r->looping = s.looping && s.le > 0;
    r->map = map;
    r->rate = zrate;
    r->ratio = (double)zrate / out_rate;
    r->maxper = pool->maxper;
    r->pitch = r->tempo = r->corr = 1;
    r->formant = 0;
    r->freq = 80;
    update_grain_ratio(r);

    pos = pos < 0 ? 0 : pos > s.end ? s.end : pos;
    for (c = 0; c < r->chans; c++) {
        chan_t *ch = &r->c[c];
        ch->P = ch->Q = 200;
        ch->L = ch->E = 0;
        if (mode == 1) {
            set_period(r, ch, r->rate / r->freq);
        } else {
            float per[2], clar[2];
            fmt_pmap_get(map, pos, per, clar);
            set_period(r, ch, clar[0] > 0.7f && (r->chans == 1 || clar[1] > 0.7f)
                              ? per[c] : ch->P);
        }
        ch->p = ch->L = ch->E = (double)pos;
        ch->Q = ch->P;
        ch->H = ch->P;
        ch->mark = 0;
        ch->idx = ch->fill = HIST;      /* output 0 reads the first frame made */
        ch->frac = 0;
        ch->count = 0;
        ch->ended = ch->kept = 0;
        memset(ch->buf, 0, sizeof ch->buf);
    }
    return k;
}

void fmt_psts_stop(fmt_psts_t *ps, fmt_ppool_t *pool)
{
    if (!ps)
        return;
    if (pool && ps->slot >= 0 && ps->slot < FMT_PSTS_SLOTS && ps->rd == &pool->r[ps->slot])
        pool->r[ps->slot].used = 0;
    ps->mode = 0;
    ps->slot = -1;
    ps->rd = NULL;
}

void fmt_psts_set(fmt_psts_t *ps, float pitch, float tempo, float corr, float formant, float freq)
{
    reader_t *r = ps && ps->slot >= 0 ? ps->rd : NULL;
    if (!r)
        return;
    pitch = finite_bits(pitch) && pitch > 0 ? clampf(pitch, 1 / MAXPITCH, MAXPITCH) : 1;
    tempo = finite_bits(tempo) && tempo > 0 ? clampf(tempo, 0, MAXTEMPO) : 1;
    corr = finite_bits(corr) ? clampf(corr, -100, 100) : 1;
    formant = finite_bits(formant) ? clampf(formant, -120, 120) : 0;
    r->tempo = tempo;
    if (finite_bits(freq) && freq > 0)
        r->freq = freq;
    if (pitch != r->pitch || corr != r->corr || formant != r->formant) {
        r->pitch = pitch;
        r->corr = corr;
        r->formant = formant;
        update_grain_ratio(r);
    }
}

double fmt_psts_pos(const fmt_psts_t *ps)
{
    const reader_t *r = ps && ps->slot >= 0 ? ps->rd : NULL;
    return r ? r->c[0].p : 0;
}

/* number of values i = 0, 1, ... with i / g strictly before len; the small
 * margin keeps rounding noise from adding one when len * g is whole */
static inline int32_t value_count(double len, double g)
{
    double x = len * g - 1e-6;
    int32_t n = (int32_t)x;
    return x <= 0 ? 0 : n + (x > n);
}

/* reads (sets up) the grain of the piece [from, to), values and window */
static void read_grain(const reader_t *r, chan_t *c, double from, double to)
{
    const double g = r->g, step = 1 / g, len = to - from;
    grain_t *q = &c->last;

    c->kept = 1;
    c->from = from;
    c->ended = !r->looping && to >= (double)r->src.end;
    if (from < 0) {                     /* first half read twice, from frame 1 */
        q->turn = value_count(0.5 * len - 1, g);
        q->n = 2 * q->turn;
    } else {
        q->turn = q->n = value_count(len, g);
    }
    if (from < 1)
        from = 1;
    q->idx = q->idx0 = (int64_t)from;
    q->frac = q->frac0 = (uint32_t)((from - (double)q->idx0) * 4294967296.0);
    q->stepi = (int32_t)step;
    q->stepf = (uint32_t)((step - q->stepi) * 4294967296.0);
    q->loop = r->looping;
    q->inv = q->n ? 1.0f / (float)q->n : 0;
    q->i = q->wait = 0;
}

/* Chooses the next grain and lays it if its first value falls in the 'room'
 * frames about to be made. Returns 0 when it does not; with 'ahead' set that
 * grain, chosen again later, still counts in E and in the end signal. */
static int next_grain(reader_t *r, chan_t *c, int room, int ahead)
{
    double b, from, to;
    int32_t lead;

    /* quick way out: a new grain is no longer than twice the longest period,
     * and the last one may be taken again */
    if (!ahead) {
        int32_t half = (int32_t)((c->P > c->Q ? c->P : c->Q) * r->g) + 2;
        if (c->kept && c->last.n / 2 > half)
            half = c->last.n / 2;
        if (c->mark - half >= room)
            return 0;
    }

    if (c->p <= c->L) {
        int64_t k = nearest((c->L - c->p) / c->Q);
        b = c->L - (double)k * c->Q;
        from = b - c->Q;
        to = k ? b + c->Q : b + c->P;
    } else {
        int64_t k = nearest((c->p - c->L) / c->P);
        b = c->L + (double)k * c->P;
        from = k ? b - c->P : b - c->Q;
        to = b + c->P;
    }
    if (to > c->E)
        c->E = to;
    /* same start as the last grain read: that very grain again, whatever the
     * settings are now (the margin covers rounding on another grid) */
    if (!c->kept || fabs(from - c->from) > 1e-5)
        read_grain(r, c, from, to);

    lead = c->mark - c->last.n / 2;     /* where value 0 falls */
    if (lead >= room)
        return 0;
    if (c->last.n > 0 && lead + c->last.n > 0 && c->count < MAXGRAINS
        && (c->last.loop || c->last.idx0 <= r->src.end)) {
        grain_t *q = &c->g[c->count++];
        *q = c->last;
        if (lead >= 0) {
            q->wait = lead;
        } else {                        /* the start is already behind */
            uint32_t k = (uint32_t)-lead;
            uint64_t f;
            q->i = -lead;
            if (q->i >= q->turn)
                k -= (uint32_t)q->turn;
            f = (uint64_t)k * q->stepf + q->frac0;
            q->idx = q->idx0 + (int64_t)k * q->stepi + (int64_t)(f >> 32);
            q->frac = (uint32_t)f;
        }
    }
    {
        int64_t adv = nearest(c->H);
        c->mark += adv < 1 ? 1 : (int32_t)adv;
    }
    c->p += c->H * r->tempo;
    return 1;
}

/* copies 'span' source frames of one channel from frame 'at' (0 <= at), going
 * around the loop; 'lim' is the end of the loop or of the source */
static void fetch(const reader_t *r, const float *pcm, int loop, int64_t lim,
                  int64_t at, int span, float *out)
{
    const int ch = r->src.ch;
    while (span > 0) {
        int run, k;
        const float *x;
        if (at >= lim) {
            if (!loop) {
                memset(out, 0, (size_t)span * sizeof *out);
                return;
            }
            at = loop_fold(at, r->src.ls, lim);
        }
        run = lim - at < span ? (int)(lim - at) : span;
        x = pcm + at * ch;
        for (k = 0; k < run; k++)
            out[k] = x[k * ch];
        out += run;
        at += run;
        span -= run;
    }
}

/* sin(pi t)^2 = cos(pi (t - 1/2))^2, series good to 5e-7 on 0 <= t <= 1 */
#define WINDOW(T, K, t, w) do {                                               \
        T u_ = (t) - K(0.5f), z_ = u_ * u_;                                   \
        w = K(1.0f) + z_ * (K(-4.9348022f) + z_ * (K(4.0587121f)              \
          + z_ * (K(-1.3352628f) + z_ * (K(0.23533063f)                       \
          + z_ * K(-0.025806891f)))));                                        \
        w = w * w;                                                            \
    } while (0)
#define K1(x) (x)

/* adds y * window to out; the last values go through the same lanes, so that a
 * value does not depend on where the run was cut */
static inline void add_lanes(float *out, v4 v, int left)
{
    if (left >= 4) {
        v4_store(out, v4_load(out) + v);
    } else {
        float t[4];
        int k;
        v4_store(t, v);
        for (k = 0; k < left; k++)
            out[k] += t[k];
    }
}

/* adds m values (1..CHUNK) of grain q to out, no restart inside */
static void run_grain(const reader_t *r, const float *pcm, grain_t *q, float *out, int m)
{
    const int64_t lim = q->loop ? r->src.le : r->src.end;
    const v4 ramp = { 0, 1, 2, 3 };
    const float inv = q->inv;
    const int mr = (m + 3) & ~3;        /* m in whole lanes */
    float tmp[SPAN];
    int64_t at;
    int k;

    if (q->loop && q->idx - 1 >= lim)
        q->idx = loop_fold(q->idx - 1, r->src.ls, lim) + 1;
    at = q->idx - 1;

    if (q->stepi == 1 && q->stepf == 0) {
        /* original timbre: constant fraction, a four tap filter */
        const float f = (float)q->frac * (1.0f / 4294967296.0f);
        const float w0 = ((-0.5f * f + 1.0f) * f - 0.5f) * f;
        const float w1 = (1.5f * f - 2.5f) * f * f + 1.0f;
        const float w2 = ((-1.5f * f + 2.0f) * f + 0.5f) * f;
        const float w3 = (0.5f * f - 0.5f) * f * f;
        const float *x = tmp;
        q->idx += m;
        if (!q->loop && at >= lim)
            return;
        if (r->src.ch == 1 && at + mr + 3 <= lim)
            x = pcm + at;
        else
            fetch(r, pcm, q->loop, lim, at, mr + 3, tmp);
        for (k = 0; k < m; k += 4) {
            v4 w, y = v4_load(x + k) * v4_set(w0) + v4_load(x + k + 1) * v4_set(w1)
                    + v4_load(x + k + 2) * v4_set(w2) + v4_load(x + k + 3) * v4_set(w3);
            WINDOW(v4, v4_set, (v4_set((float)(q->i + k)) + ramp) * v4_set(inv), w);
            add_lanes(out + k, y * w, m - k);
        }
    } else {
        float x0[CHUNK], x1[CHUNK], x2[CHUNK], x3[CHUNK], fr[CHUNK];
        const uint64_t adv = (uint64_t)(uint32_t)(m - 1) * q->stepf + q->frac;
        const int span = (m - 1) * q->stepi + (int)(adv >> 32) + 4;
        const float *x = tmp;
        int o = 0, st = 1;
        uint32_t f = q->frac;

        if (span <= SPAN || at + span <= lim) {
            if (at + span <= lim) {
                x = pcm + at * r->src.ch;
                st = r->src.ch;
            } else {
                fetch(r, pcm, q->loop, lim, at, span, tmp);
            }
            for (k = 0; k < m; k++) {
                const float *y = x + (ptrdiff_t)o * st;
                x0[k] = y[0];
                x1[k] = y[st];
                x2[k] = y[2 * st];
                x3[k] = y[3 * st];
                fr[k] = (float)f * (1.0f / 4294967296.0f);
                f += q->stepf;
                o += q->stepi + (f < q->stepf);
            }
        } else {                        /* huge step across an end */
            for (k = 0; k < m; k++) {
                fetch(r, pcm, q->loop, lim, at + o, 4, tmp);
                x0[k] = tmp[0];
                x1[k] = tmp[1];
                x2[k] = tmp[2];
                x3[k] = tmp[3];
                fr[k] = (float)f * (1.0f / 4294967296.0f);
                f += q->stepf;
                o += q->stepi + (f < q->stepf);
            }
        }
        q->idx += o;
        q->frac = f;
#define CUBIC(T, K, a, b, c, d, f)                                            \
        ((((K(0.5f) * (d - a) + K(1.5f) * (b - c)) * f                        \
           + a - K(2.5f) * b + K(2.0f) * c - K(0.5f) * d) * f                 \
          + K(0.5f) * (c - a)) * f + b)
        for (k = m; k < mr; k++)
            x0[k] = x1[k] = x2[k] = x3[k] = fr[k] = 0;
        for (k = 0; k < m; k += 4) {
            v4 a = v4_load(x0 + k), b = v4_load(x1 + k), c = v4_load(x2 + k);
            v4 d = v4_load(x3 + k), t = v4_load(fr + k), w;
            WINDOW(v4, v4_set, (v4_set((float)(q->i + k)) + ramp) * v4_set(inv), w);
            add_lanes(out + k, CUBIC(v4, v4_set, a, b, c, d, t) * w, m - k);
        }
    }
}

/* makes the next m (1..CHUNK) intermediate frames of a channel */
static void make_frames(reader_t *r, int ci, int m)
{
    chan_t *c = &r->c[ci];
    const float *pcm = r->src.pcm + ci;
    float *out = c->buf + HIST;
    int k, kept = 0;

    memmove(c->buf, c->buf + c->fill - HIST, HIST * sizeof *c->buf);
    memset(out, 0, (size_t)m * sizeof *out);
    c->fill = HIST + m;
    while (next_grain(r, c, m, 0))
        ;
    c->mark -= m;
    for (k = 0; k < c->count; k++) {
        grain_t *q = &c->g[k];
        int at = q->wait;
        q->wait = 0;
        while (at < m && q->i < q->n) {
            int run = (q->i < q->turn ? q->turn : q->n) - q->i;
            if (run > m - at)
                run = m - at;
            run_grain(r, pcm, q, out + at, run);
            q->i += run;
            at += run;
            if (q->i == q->turn) {
                q->idx = q->idx0;
                q->frac = q->frac0;
            }
        }
        if (q->i < q->n) {              /* order kept: same sums, same rounding */
            if (kept != k)
                c->g[kept] = *q;
            kept++;
        }
    }
    c->count = kept;
}

static void render_chan(reader_t *r, int ci, float *out, int n)
{
    chan_t *c = &r->c[ci];
    const int32_t si = c->stepi;
    const uint32_t sf = c->stepf;
    /* F: frame of the first value of the next block. The signal is made up to
     * F + 2, no further: later grains wait for the settings of their block. */
    const uint64_t adv = (uint64_t)n * (((uint64_t)(uint32_t)si << 32) | sf) + c->frac;
    int left = c->idx + (int)(adv >> 32) + 3 - c->fill;
    int k = 0;

    for (;;) {
        int32_t i = c->idx;
        uint32_t f = c->frac;
        int m;
        for (; k < n && i + 2 < c->fill; k++) {
            const float *x = c->buf + i - 1;
            const float t = (float)f * (1.0f / 4294967296.0f);
            out[k] = CUBIC(float, K1, x[0], x[1], x[2], x[3], t);
            f += sf;
            i += si + (f < sf);
        }
        c->idx = i;
        c->frac = f;
        if (left <= 0)
            break;
        m = left < CHUNK ? left : CHUNK;
        c->idx -= c->fill - HIST;
        make_frames(r, ci, m);
        left -= m;
    }
    /* one grain ahead (and any that new settings made start earlier) */
    while (next_grain(r, c, 0, 1))
        ;
}

int fmt_psts_render(fmt_psts_t *ps, float *L, float *R, int n)
{
    reader_t *r = ps && ps->slot >= 0 ? ps->rd : NULL;
    float per[2] = { 0, 0 }, clar[2] = { 0, 0 };
    int c, held = 0, looping;

    if (n < 1)
        return 0;
    if (!r) {
        memset(L, 0, (size_t)n * sizeof *L);
        memset(R, 0, (size_t)n * sizeof *R);
        return -1;
    }

    looping = ps->src.looping && r->src.le > 0;
    if (r->looping && !looping) {
        /* loop released: carry on from the matching place of the last turn.
         * Sounding grains keep the loop they were born with. */
        const double ls = (double)r->src.ls, len = (double)(r->src.le - r->src.ls);
        for (c = 0; c < r->chans; c++) {
            chan_t *ch = &r->c[c];
            if (ch->p >= (double)r->src.le) {
                double back = (double)(int64_t)((ch->p - ls) / len) * len;
                ch->p -= back;
                ch->L -= back;
                ch->E -= back;
            }
        }
    }
    if (r->looping != looping)          /* the source reads differently now */
        for (c = 0; c < r->chans; c++)
            r->c[c].kept = 0;
    r->looping = looping;

    if (r->mode == 2) {
        const float lo = (float)(r->rate / 1200), hi = (float)(r->rate / 30);
        fmt_pmap_get(r->map, (int64_t)r->c[0].p, per, clar);
        held = 1;
        for (c = 0; c < r->chans; c++)
            held = held && clar[c] > 0.7f && per[c] >= lo && per[c] <= hi;
    }
    for (c = 0; c < r->chans; c++) {
        chan_t *ch = &r->c[c];
        double step;
        int64_t adv;
        if (r->mode == 1)
            set_period(r, ch, r->rate / r->freq);
        else if (held)
            set_period(r, ch, per[c]);
        ch->H = r->mode == 1 || held ? ch->P / r->pitch : ch->P;
        adv = nearest(ch->H);
        step = (double)(adv < 1 ? 1 : adv) / ch->H * r->ratio;
        if (step > MAXSTEP)
            step = MAXSTEP;
        ch->stepi = (int32_t)step;
        ch->stepf = (uint32_t)((step - ch->stepi) * 4294967296.0);
        render_chan(r, c, c ? R : L, n);
    }
    if (r->chans == 1)
        memcpy(R, L, (size_t)n * sizeof *R);
    return r->c[0].ended || (r->chans == 2 && r->c[1].ended) ? -1 : 0;
}
