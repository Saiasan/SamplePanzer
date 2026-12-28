/* sp_fx_conv.h - shared by the impulse response effects: WAV access, exact
 * rational rate change, and a zero latency stereo convolution whose cost is
 * the same in every block. Everything is static. GCC or clang (it uses their
 * portable vector types: SSE, NEON 32 and 64 bits, or plain scalar code).
 *
 * Convolution
 *   taps 0..63        direct form, so there is no latency;
 *   taps 64..         level 0, blocks of 64, computed as soon as the 64
 *                     samples are known;
 *   taps 2B..         levels 1..3, blocks of B = 512, 4096, 32768. The result
 *                     of an input block is only due B samples after the block
 *                     is complete, so its work is cut into B/64 slices of
 *                     equal cost, one per 64 samples.
 * All of it is locked to a 64 sample grid counted from the reset: the output
 * is bit exact whatever the block sizes of the caller.
 *
 * Transform
 *   Real blocks are multiplied modulo z^2B + 1 = (z^B - i)(z^B + i). Modulo
 *   z^B - i a real block of 2B samples is B complex numbers x[n] + i x[n+B],
 *   and that ring splits by radix 4 steps z^4q - c -> z^q - t i^r, t^4 = c,
 *   with one set of three twiddles per block. So there is neither a real/complex
 *   untangling pass nor a special bin, and any bin order will do as long as
 *   both directions agree. */
/* Clean-room: written from a behaviour sheet and test measurements only, by an
 * author who had access neither to the original program nor to any earlier
 * version of this effect. */
#ifndef SP_CONV_H
#define SP_CONV_H

#include <math.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "fmt_region.h"

#define SPC_PI 3.14159265358979323846
#define SPC_UNUSED __attribute__((unused))

/* ------------------------------------------------------------------------ */
/* Knobs                                                                     */

/* Continuous knob: 0..1, exactly 1 from raw 127.5 up. */
SPC_UNUSED static inline float spc_knob(float p)
{
    return p >= 0.99609375f ? 1.0f : p > 0.0f ? p : 0.0f;
}

/* n-way choice. */
SPC_UNUSED static inline int spc_choice(float p, int n)
{
    int i = (int)floorf(128.0f * p + 0.5f);
    return i < 0 ? 0 : i >= n ? n - 1 : i;
}

/* ------------------------------------------------------------------------ */
/* Vectors and memory                                                        */

typedef float spc_v4 __attribute__((vector_size(16), aligned(4), may_alias));

#define SPC_LD(p) (*(const spc_v4 *)(const void *)(p))
#define SPC_ST(p, v) (*(spc_v4 *)(void *)(p) = (v))

#if defined(__clang__)
#define SPC_ZIPLO(a, b) __builtin_shufflevector(a, b, 0, 4, 1, 5)
#define SPC_ZIPHI(a, b) __builtin_shufflevector(a, b, 2, 6, 3, 7)
#else
typedef int spc_i4 __attribute__((vector_size(16)));
#define SPC_ZIPLO(a, b) __builtin_shuffle(a, b, (spc_i4){0, 4, 1, 5})
#define SPC_ZIPHI(a, b) __builtin_shuffle(a, b, (spc_i4){2, 6, 3, 7})
#endif

static inline void spc_transpose(spc_v4 *a, spc_v4 *b, spc_v4 *c, spc_v4 *d)
{
    spc_v4 p = SPC_ZIPLO(*a, *c), q = SPC_ZIPHI(*a, *c);
    spc_v4 r = SPC_ZIPLO(*b, *d), s = SPC_ZIPHI(*b, *d);
    *a = SPC_ZIPLO(p, r); *b = SPC_ZIPHI(p, r);
    *c = SPC_ZIPLO(q, s); *d = SPC_ZIPHI(q, s);
}

static inline float spc_hsum(spc_v4 v) { return (v[0] + v[1]) + (v[2] + v[3]); }

/* n floats, zeroed (so the pages are really there before the audio thread
 * uses them), aligned to a cache line. */
static float *spc_alloc(size_t n)
{
    size_t bytes = n * sizeof(float) + 64 + sizeof(void *);
    char *raw = malloc(bytes), *p;
    if (!raw) return NULL;
    memset(raw, 0, bytes);
    p = raw + sizeof(void *);
    p += (64 - ((uintptr_t)p & 63)) & 63;
    memcpy(p - sizeof(void *), &raw, sizeof(void *));
    return (float *)(void *)p;
}

static void spc_free(float *p)
{
    void *raw;
    if (!p) return;
    memcpy(&raw, (char *)p - sizeof(void *), sizeof(void *));
    free(raw);
}

/* ------------------------------------------------------------------------ */
/* Transform of n complex points modulo z^n - i                              */

#define SPC_LEAF 256       /* blocks up to this size are done in one go */
#define SPC_MAXPASS 9
#define SPC_COST4 44       /* rough instruction counts per vector */
#define SPC_COST2 16

typedef struct { int radix, q; float *tw; } spc_pass;

/* One piece of work: nv vectors of one block of one pass, or (nv == 0) a
 * whole block from that pass down to the last one. */
typedef struct { int pass, m, j0, nv, cost; } spc_task;

typedef struct {
    int n, npass, ntask, cost;      /* cost: of all the tasks, one direction */
    spc_pass ps[SPC_MAXPASS];
    spc_task *task;
    float *mem;
} spc_plan;

static void spc_plan_tasks(spc_plan *pl, int pass, int m)
{
    const spc_pass *ps = &pl->ps[pass];
    int size = ps->radix * ps->q, j, r;
    spc_task t;
    t.pass = pass; t.m = m; t.j0 = 0; t.nv = 0;
    if (size <= SPC_LEAF) {
        t.cost = (pl->npass - pass) * (size / 16) * SPC_COST4;
        if (pl->task) pl->task[pl->ntask] = t;
        pl->ntask++; pl->cost += t.cost;
        return;
    }
    t.nv = ps->radix == 4 ? 64 : 128;
    if (t.nv > ps->q / 4) t.nv = ps->q / 4;
    t.cost = t.nv * (ps->radix == 4 ? SPC_COST4 : SPC_COST2);
    for (j = 0; j < ps->q / 4; j += t.nv) {
        t.j0 = 4 * j;
        if (pl->task) pl->task[pl->ntask] = t;
        pl->ntask++; pl->cost += t.cost;
    }
    for (r = 0; r < ps->radix; r++) spc_plan_tasks(pl, pass + 1, ps->radix * m + r);
}

static void spc_plan_free(spc_plan *pl)
{
    free(pl->task); spc_free(pl->mem);
    memset(pl, 0, sizeof *pl);
}

/* n: power of two, 64 at least. */
static int spc_plan_init(spc_plan *pl, int n)
{
    int size = n, nb = 1, total = 0, i, m, r, k;
    double *th, *nx;
    float *tw;

    memset(pl, 0, sizeof *pl);
    pl->n = n;
    for (i = 0; size > 1; i++) {
        int lg = 0;
        while ((1 << lg) < size) lg++;
        pl->ps[i].radix = (lg & 1) ? 2 : 4;
        size /= pl->ps[i].radix;
        pl->ps[i].q = size;
        total += 6 * nb;
        nb *= pl->ps[i].radix;
    }
    pl->npass = i;
    pl->mem = spc_alloc((size_t)total);
    th = malloc(2 * (size_t)n * sizeof *th);
    if (!pl->mem || !th) { free(th); spc_plan_free(pl); return -1; }
    nx = th + n;
    tw = pl->mem;
    th[0] = SPC_PI / 2;
    for (i = 0, nb = 1; i < pl->npass; i++) {
        spc_pass *ps = &pl->ps[i];
        ps->tw = tw;
        for (m = 0; m < nb; m++) {
            double t = th[m] / ps->radix;
            for (k = 0; k < 3; k++) {
                float c = (float)cos((k + 1) * t), s = (float)sin((k + 1) * t);
                if (ps->q == 1) {   /* four blocks side by side */
                    float *g = tw + (m & ~3) * 6 + (m & 3);
                    g[8 * k] = c; g[8 * k + 4] = s;
                } else {
                    tw[6 * m + 2 * k] = c; tw[6 * m + 2 * k + 1] = s;
                }
            }
            for (r = 0; r < ps->radix; r++)
                nx[ps->radix * m + r] = t + r * (2 * SPC_PI / ps->radix);
        }
        tw += 6 * nb;
        nb *= ps->radix;
        memcpy(th, nx, (size_t)nb * sizeof *th);
    }
    free(th);
    spc_plan_tasks(pl, 0, 0);
    pl->task = malloc((size_t)pl->ntask * sizeof *pl->task);
    if (!pl->task) { spc_plan_free(pl); return -1; }
    pl->ntask = pl->cost = 0;
    spc_plan_tasks(pl, 0, 0);
    return 0;
}

/* Forward steps. (xr, xi) -> (yr, yi), both at the start of the block. */
static void spc_fwd4(const float *tw, int q, int j0, int nv,
                     const float *xr, const float *xi, float *yr, float *yi)
{
    const float c1 = tw[0], s1 = tw[1], c2 = tw[2], s2 = tw[3], c3 = tw[4], s3 = tw[5];
    int j, end = j0 + 4 * nv;
    for (j = j0; j < end; j += 4) {
        spc_v4 r0 = SPC_LD(xr + j), i0 = SPC_LD(xi + j);
        spc_v4 ur = SPC_LD(xr + j + q), ui = SPC_LD(xi + j + q);
        spc_v4 r1 = ur * c1 - ui * s1, i1 = ur * s1 + ui * c1;
        spc_v4 r2, i2, r3, i3, sr, si, dr, di, pr, pi, mr, mi;
        ur = SPC_LD(xr + j + 2 * q); ui = SPC_LD(xi + j + 2 * q);
        r2 = ur * c2 - ui * s2; i2 = ur * s2 + ui * c2;
        ur = SPC_LD(xr + j + 3 * q); ui = SPC_LD(xi + j + 3 * q);
        r3 = ur * c3 - ui * s3; i3 = ur * s3 + ui * c3;
        sr = r0 + r2; si = i0 + i2; dr = r0 - r2; di = i0 - i2;
        pr = r1 + r3; pi = i1 + i3; mr = r1 - r3; mi = i1 - i3;
        SPC_ST(yr + j, sr + pr);         SPC_ST(yi + j, si + pi);
        SPC_ST(yr + j + q, dr - mi);     SPC_ST(yi + j + q, di + mr);
        SPC_ST(yr + j + 2 * q, sr - pr); SPC_ST(yi + j + 2 * q, si - pi);
        SPC_ST(yr + j + 3 * q, dr + mi); SPC_ST(yi + j + 3 * q, di - mr);
    }
}

static void spc_fwd2(const float *tw, int q, int j0, int nv,
                     const float *xr, const float *xi, float *yr, float *yi)
{
    const float c = tw[0], s = tw[1];
    int j, end = j0 + 4 * nv;
    for (j = j0; j < end; j += 4) {
        spc_v4 r0 = SPC_LD(xr + j), i0 = SPC_LD(xi + j);
        spc_v4 ur = SPC_LD(xr + j + q), ui = SPC_LD(xi + j + q);
        spc_v4 r1 = ur * c - ui * s, i1 = ur * s + ui * c;
        SPC_ST(yr + j, r0 + r1);     SPC_ST(yi + j, i0 + i1);
        SPC_ST(yr + j + q, r0 - r1); SPC_ST(yi + j + q, i0 - i1);
    }
}

/* Last pass (q = 1), nv times four blocks of four points. The result stays
 * transposed: spc_inv1 expects it that way. */
static void spc_fwd1(const float *tw, int nv, float *wr, float *wi)
{
    int v;
    for (v = 0; v < nv; v++, wr += 16, wi += 16, tw += 24) {
        spc_v4 r0 = SPC_LD(wr), ar = SPC_LD(wr + 4), br = SPC_LD(wr + 8), cr = SPC_LD(wr + 12);
        spc_v4 i0 = SPC_LD(wi), ai = SPC_LD(wi + 4), bi = SPC_LD(wi + 8), ci = SPC_LD(wi + 12);
        spc_v4 c, s, r1, i1, r2, i2, r3, i3, sr, si, dr, di, pr, pi, mr, mi;
        spc_transpose(&r0, &ar, &br, &cr);
        spc_transpose(&i0, &ai, &bi, &ci);
        c = SPC_LD(tw); s = SPC_LD(tw + 4);
        r1 = ar * c - ai * s; i1 = ar * s + ai * c;
        c = SPC_LD(tw + 8); s = SPC_LD(tw + 12);
        r2 = br * c - bi * s; i2 = br * s + bi * c;
        c = SPC_LD(tw + 16); s = SPC_LD(tw + 20);
        r3 = cr * c - ci * s; i3 = cr * s + ci * c;
        sr = r0 + r2; si = i0 + i2; dr = r0 - r2; di = i0 - i2;
        pr = r1 + r3; pi = i1 + i3; mr = r1 - r3; mi = i1 - i3;
        SPC_ST(wr, sr + pr);      SPC_ST(wi, si + pi);
        SPC_ST(wr + 4, dr - mi);  SPC_ST(wi + 4, di + mr);
        SPC_ST(wr + 8, sr - pr);  SPC_ST(wi + 8, si - pi);
        SPC_ST(wr + 12, dr + mi); SPC_ST(wi + 12, di - mr);
    }
}

/* Inverse steps, not scaled. yr == NULL: only the imaginary part is wanted. */
static inline __attribute__((always_inline)) void
spc_inv4_body(const float *tw, int q, int j0, int nv, const float *xr, const float *xi,
              float *yr, float *yi, int full)
{
    const float c1 = tw[0], s1 = tw[1], c2 = tw[2], s2 = tw[3], c3 = tw[4], s3 = tw[5];
    int j, end = j0 + 4 * nv;
    for (j = j0; j < end; j += 4) {
        spc_v4 r0 = SPC_LD(xr + j), i0 = SPC_LD(xi + j);
        spc_v4 r1 = SPC_LD(xr + j + q), i1 = SPC_LD(xi + j + q);
        spc_v4 r2 = SPC_LD(xr + j + 2 * q), i2 = SPC_LD(xi + j + 2 * q);
        spc_v4 r3 = SPC_LD(xr + j + 3 * q), i3 = SPC_LD(xi + j + 3 * q);
        spc_v4 sr = r0 + r2, si = i0 + i2, dr = r0 - r2, di = i0 - i2;
        spc_v4 pr = r1 + r3, pi = i1 + i3, mr = r1 - r3, mi = i1 - i3;
        spc_v4 ar = dr + mi, ai = di - mr;      /* d - i m */
        spc_v4 br = sr - pr, bi = si - pi;
        spc_v4 cr = dr - mi, ci = di + mr;      /* d + i m */
        SPC_ST(yi + j, si + pi);
        SPC_ST(yi + j + q, ai * c1 - ar * s1);
        SPC_ST(yi + j + 2 * q, bi * c2 - br * s2);
        SPC_ST(yi + j + 3 * q, ci * c3 - cr * s3);
        if (full) {
            SPC_ST(yr + j, sr + pr);
            SPC_ST(yr + j + q, ar * c1 + ai * s1);
            SPC_ST(yr + j + 2 * q, br * c2 + bi * s2);
            SPC_ST(yr + j + 3 * q, cr * c3 + ci * s3);
        }
    }
}

static void spc_inv4(const float *tw, int q, int j0, int nv,
                     const float *xr, const float *xi, float *yr, float *yi)
{
    if (yr) spc_inv4_body(tw, q, j0, nv, xr, xi, yr, yi, 1);
    else spc_inv4_body(tw, q, j0, nv, xr, xi, yr, yi, 0);
}

static void spc_inv2(const float *tw, int q, int j0, int nv,
                     const float *xr, const float *xi, float *yr, float *yi)
{
    const float c = tw[0], s = tw[1];
    int j, end = j0 + 4 * nv;
    for (j = j0; j < end; j += 4) {
        spc_v4 r0 = SPC_LD(xr + j), i0 = SPC_LD(xi + j);
        spc_v4 r1 = SPC_LD(xr + j + q), i1 = SPC_LD(xi + j + q);
        spc_v4 dr = r0 - r1, di = i0 - i1;
        SPC_ST(yi + j, i0 + i1);
        SPC_ST(yi + j + q, di * c - dr * s);
        if (yr) {
            SPC_ST(yr + j, r0 + r1);
            SPC_ST(yr + j + q, dr * c + di * s);
        }
    }
}

static void spc_inv1(const float *tw, int nv, float *wr, float *wi)
{
    int v;
    for (v = 0; v < nv; v++, wr += 16, wi += 16, tw += 24) {
        spc_v4 r0 = SPC_LD(wr), r1 = SPC_LD(wr + 4), r2 = SPC_LD(wr + 8), r3 = SPC_LD(wr + 12);
        spc_v4 i0 = SPC_LD(wi), i1 = SPC_LD(wi + 4), i2 = SPC_LD(wi + 8), i3 = SPC_LD(wi + 12);
        spc_v4 sr = r0 + r2, si = i0 + i2, dr = r0 - r2, di = i0 - i2;
        spc_v4 pr = r1 + r3, pi = i1 + i3, mr = r1 - r3, mi = i1 - i3;
        spc_v4 ar = dr + mi, ai = di - mr, br = sr - pr, bi = si - pi;
        spc_v4 cr = dr - mi, ci = di + mr, c, s;
        r0 = sr + pr; i0 = si + pi;
        c = SPC_LD(tw); s = SPC_LD(tw + 4);
        r1 = ar * c + ai * s; i1 = ai * c - ar * s;
        c = SPC_LD(tw + 8); s = SPC_LD(tw + 12);
        r2 = br * c + bi * s; i2 = bi * c - br * s;
        c = SPC_LD(tw + 16); s = SPC_LD(tw + 20);
        r3 = cr * c + ci * s; i3 = ci * c - cr * s;
        spc_transpose(&r0, &r1, &r2, &r3);
        spc_transpose(&i0, &i1, &i2, &i3);
        SPC_ST(wr, r0); SPC_ST(wr + 4, r1); SPC_ST(wr + 8, r2); SPC_ST(wr + 12, r3);
        SPC_ST(wi, i0); SPC_ST(wi + 4, i1); SPC_ST(wi + 8, i2); SPC_ST(wi + 12, i3);
    }
}

/* Forward task: the first pass reads (xr, xi), all the rest is in (wr, wi). */
static void spc_fwd_task(const spc_plan *pl, const spc_task *t, const float *xr,
                         const float *xi, float *wr, float *wi)
{
    const spc_pass *ps = &pl->ps[t->pass];
    int o = t->m * ps->radix * ps->q, p, i, nb = 1;
    const float *sr = t->pass ? wr : xr, *si = t->pass ? wi : xi;
    if (t->nv) {
        (ps->radix == 4 ? spc_fwd4 : spc_fwd2)(ps->tw + 6 * t->m, ps->q, t->j0, t->nv,
                                               sr + o, si + o, wr + o, wi + o);
        return;
    }
    for (p = t->pass; p < pl->npass; p++, nb *= 4) {    /* radix 4 only here */
        ps = &pl->ps[p];
        if (ps->q == 1) {
            spc_fwd1(ps->tw + 6 * t->m * nb, nb / 4, wr + o, wi + o);
            break;
        }
        for (i = 0; i < nb; i++) {
            int k = o + 4 * i * ps->q;
            spc_fwd4(ps->tw + 6 * (t->m * nb + i), ps->q, 0, ps->q / 4,
                     sr + k, si + k, wr + k, wi + k);
        }
        sr = wr; si = wi;
    }
}

/* Inverse task (run the list backwards): pass 0 writes (yr, yi). */
static void spc_inv_task(const spc_plan *pl, const spc_task *t, float *wr, float *wi,
                         float *yr, float *yi)
{
    const spc_pass *ps = &pl->ps[t->pass];
    int o = t->m * ps->radix * ps->q, p, i, nb = 1;
    if (t->nv) {
        float *dr = t->pass ? wr + o : yr, *di = t->pass ? wi + o : yi;
        (ps->radix == 4 ? spc_inv4 : spc_inv2)(ps->tw + 6 * t->m, ps->q, t->j0, t->nv,
                                               wr + o, wi + o, dr, di);
        return;
    }
    for (p = t->pass; p < pl->npass - 1; p++) nb *= 4;
    for (p = pl->npass - 1; p >= t->pass; p--, nb /= 4) {
        ps = &pl->ps[p];
        if (ps->q == 1) {
            spc_inv1(ps->tw + 6 * t->m * nb, nb / 4, wr + o, wi + o);
            continue;
        }
        for (i = 0; i < nb; i++) {
            int k = o + 4 * i * ps->q;
            float *dr = p ? wr + k : yr, *di = p ? wi + k : yi;
            spc_inv4(ps->tw + 6 * (t->m * nb + i), ps->q, 0, ps->q / 4,
                     wr + k, wi + k, dr, di);
        }
    }
}

static void spc_fwd(const spc_plan *pl, const float *xr, const float *xi, float *wr, float *wi)
{
    int i;
    for (i = 0; i < pl->ntask; i++) spc_fwd_task(pl, &pl->task[i], xr, xi, wr, wi);
}

static void spc_inv(const spc_plan *pl, float *wr, float *wi, float *yr, float *yi)
{
    int i;
    for (i = pl->ntask - 1; i >= 0; i--) spc_inv_task(pl, &pl->task[i], wr, wi, yr, yi);
}

/* ------------------------------------------------------------------------ */
/* Convolution                                                               */

#define SPC_Q 64                /* grid */
#define SPC_LEVELS 4
#define SPC_BSIZE(l) (64 << (3 * (l)))
#define SPC_BSUM (64 + 512 + 4096 + 32768)
#define SPC_PMAX 30             /* longer than this: worth one more level */
#define SPC_SILENT 1e-12f       /* inputs below -240 dB count as zero */

typedef struct {
    int B, P;                   /* block size, number of partitions */
    int cur;                    /* ring slot of the newest input block */
    int full;                   /* the ring has gone round */
    float *H[2], *X[2];         /* per 8 bins: P times {re[8], im[8]} */
    float *wr, *wi, *out[2][2]; /* work area; result [buffer][channel] */
    int front, valid;           /* buffer being played, and if there is one */
    int busy, stage, unit;      /* job in progress */
    int gcost;                  /* cost of 8 bins */
    int64_t total, done;
    unsigned at;                /* ring position of the job's input block */
} spc_level;

typedef struct {
    int nmax, len;              /* taps allocated / in use */
    int nlev, idle;
    float head[2][SPC_Q];       /* taps 0..63, reversed */
    float hist[2][2 * SPC_Q];   /* previous and current 64 inputs */
    float tail[2][SPC_Q];       /* taps 64.. for the current 64 outputs */
    int pos;                    /* 0..63 in the current 64 */
    unsigned nblk, quiet, mask;
    float *ring[2];             /* input, 4 blocks of the largest level */
    float *pool[2], *work, *zero;
    size_t poolsize;
    spc_level lv[SPC_LEVELS];
    spc_plan plan[SPC_LEVELS];
    int guest;                  /* borrows ring, pool[1], zero and plan */
} spc_conv;

static void spc_conv_reset(spc_conv *c)
{
    int l, ch;
    memset(c->hist, 0, sizeof c->hist);
    memset(c->tail, 0, sizeof c->tail);
    c->pos = 0; c->nblk = 0; c->quiet = 0; c->idle = 1;
    /* Only the block "before the first one" is read before it is written;
     * the spectra are not read before they are written either. */
    if (c->nlev > 1) {
        size_t b = (size_t)SPC_BSIZE(c->nlev - 1);
        for (ch = 0; ch < 2; ch++)
            memset(c->ring[ch] + 3 * b, 0, b * sizeof(float));
    }
    for (l = 0; l < SPC_LEVELS; l++) {
        spc_level *v = &c->lv[l];
        v->cur = -1; v->full = 0; v->front = 0; v->valid = 0; v->busy = 0;
    }
}

static void spc_conv_free(spc_conv *c)
{
    int i;
    if (!c->guest) {
        for (i = 0; i < SPC_LEVELS; i++) spc_plan_free(&c->plan[i]);
        for (i = 0; i < 2; i++) spc_free(c->ring[i]);
        spc_free(c->pool[1]); spc_free(c->zero);
    }
    spc_free(c->pool[0]); spc_free(c->work);
    memset(c, 0, sizeof *c);
}

/* Levels and partitions for len taps. */
static void spc_conv_layout(spc_conv *c, int len)
{
    int l, start = SPC_Q;
    float *h = c->pool[0], *x = c->pool[1], *w = c->work;
    c->len = len; c->nlev = 0;
    for (l = 0; l < SPC_LEVELS && len > start; l++) {
        spc_level *v = &c->lv[l];
        int b = SPC_BSIZE(l), p = (len - start + b - 1) / b, ch, k;
        if (p > SPC_PMAX && l + 1 < SPC_LEVELS) p = (2 * SPC_BSIZE(l + 1) - start) / b;
        /* 16 instructions per partition; more for the large levels, whose
         * spectra stream from memory instead of a cache. */
        v->B = b; v->P = p; v->gcost = (l < 2 ? 16 : l == 2 ? 20 : 36) * p + 24;
        v->total = 2 * (2 * (int64_t)c->plan[l].cost + (int64_t)(b / 8) * v->gcost);
        for (ch = 0; ch < 2; ch++) {
            v->H[ch] = h; h += 2 * (size_t)p * b;
            v->X[ch] = x; x += 2 * (size_t)p * b;
            for (k = 0; k < 2; k++) { v->out[k][ch] = w; w += b; }
        }
        v->wr = w; v->wi = w + b; w += 2 * b;
        c->nlev = l + 1;
        start += p * b;
    }
    c->mask = c->nlev ? 4u * (unsigned)SPC_BSIZE(c->nlev - 1) - 1 : 0;
}

/* Room for nmax taps. Not real-time. */
static int spc_conv_alloc(spc_conv *c, int nmax)
{
    int l, top;
    spc_conv_free(c);
    c->nmax = nmax;
    c->poolsize = 4 * ((size_t)nmax + SPC_BSUM);
    c->pool[0] = spc_alloc(c->poolsize);
    c->pool[1] = spc_alloc(c->poolsize);
    c->work = spc_alloc(6 * (size_t)SPC_BSUM);
    c->zero = spc_alloc((size_t)SPC_BSIZE(SPC_LEVELS - 1));
    if (!c->pool[0] || !c->pool[1] || !c->work || !c->zero) goto fail;
    for (l = 0; l < SPC_LEVELS; l++)
        if (spc_plan_init(&c->plan[l], SPC_BSIZE(l)) != 0) goto fail;
    spc_conv_layout(c, nmax);
    top = 4 * SPC_BSIZE(c->nlev ? c->nlev - 1 : 0);
    c->ring[0] = spc_alloc((size_t)top);
    c->ring[1] = spc_alloc((size_t)top);
    if (!c->ring[0] || !c->ring[1]) goto fail;
    spc_conv_layout(c, 0);
    spc_conv_reset(c);
    return 0;
fail:
    spc_conv_free(c);
    return -1;
}

/* A second convolution for the same nmax, to prepare a kernel while the host
 * one plays. Only the one that plays touches what they share. */
static int spc_conv_alloc_guest(spc_conv *c, const spc_conv *host)
{
    int i;
    spc_conv_free(c);
    c->guest = 1;
    c->nmax = host->nmax;
    c->poolsize = host->poolsize;
    c->pool[0] = spc_alloc(c->poolsize);
    c->work = spc_alloc(6 * (size_t)SPC_BSUM);
    if (!c->pool[0] || !c->work) { spc_conv_free(c); return -1; }
    c->pool[1] = host->pool[1];
    c->zero = host->zero;
    for (i = 0; i < 2; i++) c->ring[i] = host->ring[i];
    for (i = 0; i < SPC_LEVELS; i++) c->plan[i] = host->plan[i];
    spc_conv_layout(c, 0);
    return 0;
}

/* New kernel of len <= nmax taps (0: silent), read through get(ctx, first,
 * count, left, right). To be followed by spc_conv_reset. No allocation. */
typedef void (*spc_get)(void *ctx, int first, int count, float *l, float *r);

static void spc_conv_kernel(spc_conv *c, int len, spc_get get, void *ctx)
{
    int l, ch, p, g, i, start = SPC_Q;
    float hd[2][SPC_Q];

    spc_conv_layout(c, len);
    memset(hd, 0, sizeof hd);
    if (len > 0) get(ctx, 0, len < SPC_Q ? len : SPC_Q, hd[0], hd[1]);
    for (ch = 0; ch < 2; ch++)
        for (i = 0; i < SPC_Q; i++) c->head[ch][i] = hd[ch][SPC_Q - 1 - i];
    for (l = 0; l < c->nlev; l++) {
        spc_level *v = &c->lv[l];
        const float scale = 1.0f / (float)v->B;
        float *t[2];
        t[0] = v->out[0][0]; t[1] = v->out[0][1];
        for (p = 0; p < v->P; p++, start += v->B) {
            int n = len - start < v->B ? len - start : v->B;
            get(ctx, start, n, t[0], t[1]);
            for (ch = 0; ch < 2; ch++) {
                float *h = v->H[ch] + 16 * (size_t)(v->P - 1 - p);
                for (i = 0; i < n; i++) t[ch][i] *= scale;
                for (; i < v->B; i++) t[ch][i] = 0.0f;
                spc_fwd(&c->plan[l], t[ch], c->zero, v->wr, v->wi);
                for (g = 0; g < v->B; g += 8, h += 16 * (size_t)v->P) {
                    memcpy(h, v->wr + g, 8 * sizeof(float));
                    memcpy(h + 8, v->wi + g, 8 * sizeof(float));
                }
            }
        }
    }
}

/* n partitions of 8 bins: a += sum x h. */
static inline void spc_mac(const float *x, const float *h, int n, spc_v4 a[4])
{
    spc_v4 r0 = a[0], r1 = a[1], i0 = a[2], i1 = a[3];
    const float *end = x + 16 * n;
    for (; x < end; x += 16, h += 16) {
        spc_v4 xr0 = SPC_LD(x), xr1 = SPC_LD(x + 4), xi0 = SPC_LD(x + 8), xi1 = SPC_LD(x + 12);
        spc_v4 hr0 = SPC_LD(h), hr1 = SPC_LD(h + 4), hi0 = SPC_LD(h + 8), hi1 = SPC_LD(h + 12);
        r0 += xr0 * hr0; r1 += xr1 * hr1;
        i0 += xr0 * hi0; i1 += xr1 * hi1;
        r0 -= xi0 * hi0; r1 -= xi1 * hi1;
        i0 += xi0 * hr0; i1 += xi1 * hr1;
    }
    a[0] = r0; a[1] = r1; a[2] = i0; a[3] = i1;
}

/* Bins 8g..8g+7: file the new input spectrum, replace it by the product sum. */
static inline void spc_group(spc_level *v, int ch, int g)
{
    float *x = v->X[ch] + 16 * (size_t)v->P * g, *n = x + 16 * v->cur;
    const float *h = v->H[ch] + 16 * (size_t)v->P * g;
    float *wr = v->wr + 8 * g, *wi = v->wi + 8 * g;
    int older = v->P - 1 - v->cur;
    spc_v4 a[4] = {{0}, {0}, {0}, {0}};
    SPC_ST(n, SPC_LD(wr)); SPC_ST(n + 4, SPC_LD(wr + 4));
    SPC_ST(n + 8, SPC_LD(wi)); SPC_ST(n + 12, SPC_LD(wi + 4));
    if (v->full) spc_mac(n + 16, h, older, a);
    spc_mac(x, h + 16 * older, v->cur + 1, a);
    SPC_ST(wr, a[0]); SPC_ST(wr + 4, a[1]); SPC_ST(wi, a[2]); SPC_ST(wi + 4, a[3]);
}

static inline void spc_push(spc_level *v)
{
    if (++v->cur == v->P) { v->cur = 0; v->full = 1; }
}

/* Go on with the job of a level until its cost reaches target (rounded to the
 * nearest unit), or to its end. */
static void spc_job(spc_conv *c, int l, int64_t target, int finish)
{
    spc_level *v = &c->lv[l];
    const spc_plan *pl = &c->plan[l];
    while (v->stage < 6) {
        int ch = v->stage / 3, kind = v->stage % 3, n, cost;
        if (kind == 1) { n = v->B / 8; cost = v->gcost; }
        else {
            n = pl->ntask;
            cost = pl->task[kind ? n - 1 - v->unit : v->unit].cost;
        }
        if (!finish && v->done + cost / 2 > target) return;
        if (kind == 0) {
            const float *r = c->ring[ch];
            spc_fwd_task(pl, &pl->task[v->unit], r + ((v->at - (unsigned)v->B) & c->mask),
                         r + v->at, v->wr, v->wi);
        } else if (kind == 1) {
            spc_group(v, ch, v->unit);
        } else {
            spc_inv_task(pl, &pl->task[n - 1 - v->unit], v->wr, v->wi, NULL,
                         v->out[v->front ^ 1][ch]);
        }
        v->done += cost;
        if (++v->unit == n) { v->unit = 0; v->stage++; }
    }
}

/* 64 more inputs are in hist: prepare the tail of the next 64 outputs. */
static void spc_boundary(spc_conv *c)
{
    int l, ch, i;
    unsigned at = (c->nblk * SPC_Q) & c->mask;
    float any = 0.0f;

    for (ch = 0; ch < 2; ch++)
        for (i = SPC_Q; i < 2 * SPC_Q; i++) any += fabsf(c->hist[ch][i]);
    c->nblk++;
    if (any > 0.0f) c->quiet = 0;
    else {
        c->quiet += SPC_Q;
        if (c->quiet > (unsigned)c->len + c->mask + 2 * SPC_Q) {
            /* Everything that can still be read is zero: sleep. This is a
             * reset, without the clearing that is already done. */
            for (l = 0; l < c->nlev; l++) {
                spc_level *v = &c->lv[l];
                v->cur = -1; v->full = 0; v->front = 0; v->valid = 0; v->busy = 0;
            }
            memset(c->hist, 0, sizeof c->hist);
            memset(c->tail, 0, sizeof c->tail);
            c->nblk = 0; c->quiet = 0; c->idle = 1;
            return;
        }
    }
    if (c->nlev > 0) {
        spc_level *v = &c->lv[0];
        spc_push(v);
        for (ch = 0; ch < 2; ch++) {
            if (c->nlev > 1)
                memcpy(c->ring[ch] + at, c->hist[ch] + SPC_Q, SPC_Q * sizeof(float));
            spc_fwd(&c->plan[0], c->hist[ch], c->hist[ch] + SPC_Q, v->wr, v->wi);
            for (i = 0; i < SPC_Q / 8; i++) spc_group(v, ch, i);
            spc_inv(&c->plan[0], v->wr, v->wi, NULL, c->tail[ch]);
        }
    }
    for (l = 1; l < c->nlev; l++) {
        spc_level *v = &c->lv[l];
        int per = v->B / SPC_Q, ph = (int)(c->nblk % (unsigned)per);
        if (ph == 0) {
            if (v->busy) { v->front ^= 1; v->valid = 1; }
            v->busy = 1; v->stage = 0; v->unit = 0; v->done = 0;
            v->at = (c->nblk * SPC_Q - (unsigned)v->B) & c->mask;
            spc_push(v);
        }
        if (v->busy) spc_job(c, l, v->total * (ph + 1) / per, ph == per - 1);
        if (v->valid)
            for (ch = 0; ch < 2; ch++) {
                const float *o = v->out[v->front][ch] + ph * SPC_Q;
                float *t = c->tail[ch];
                for (i = 0; i < SPC_Q; i += 4) SPC_ST(t + i, SPC_LD(t + i) + SPC_LD(o + i));
            }
    }
    for (ch = 0; ch < 2; ch++)
        memcpy(c->hist[ch], c->hist[ch] + SPC_Q, SPC_Q * sizeof(float));
}

static inline float spc_fir64(const float *x, const float *h)
{
    spc_v4 a = SPC_LD(x) * SPC_LD(h), b = SPC_LD(x + 4) * SPC_LD(h + 4);
    spc_v4 d = SPC_LD(x + 8) * SPC_LD(h + 8), e = SPC_LD(x + 12) * SPC_LD(h + 12);
    int i;
    for (i = 16; i < SPC_Q; i += 16) {
        a += SPC_LD(x + i) * SPC_LD(h + i);
        b += SPC_LD(x + i + 4) * SPC_LD(h + i + 4);
        d += SPC_LD(x + i + 8) * SPC_LD(h + i + 8);
        e += SPC_LD(x + i + 12) * SPC_LD(h + i + 12);
    }
    return spc_hsum((a + b) + (d + e));
}

/* l, r: n frames of left and right, replaced by their convolution. */
static void spc_conv_process(spc_conv *c, float *l, float *r, int n)
{
    float *io[2];
    int i = 0, ch, k, m;
    io[0] = l; io[1] = r;
    if (c->len <= 0) {
        memset(l, 0, (size_t)n * sizeof(float));
        memset(r, 0, (size_t)n * sizeof(float));
        return;
    }
    while (i < n) {
        if (c->idle) {
            if (fabsf(l[i]) < SPC_SILENT && fabsf(r[i]) < SPC_SILENT) {
                l[i] = r[i] = 0.0f; i++;
                continue;
            }
            c->idle = 0;
        }
        m = SPC_Q - c->pos;
        if (m > n - i) m = n - i;
        for (ch = 0; ch < 2; ch++) {
            float *x = c->hist[ch] + SPC_Q + c->pos, *y = io[ch] + i;
            const float *t = c->tail[ch] + c->pos;
            for (k = 0; k < m; k++) x[k] = fabsf(y[k]) < SPC_SILENT ? 0.0f : y[k];
            for (k = 0; k < m; k++) y[k] = t[k] + spc_fir64(x + k - (SPC_Q - 1), c->head[ch]);
        }
        c->pos += m; i += m;
        if (c->pos == SPC_Q) { c->pos = 0; spc_boundary(c); }
    }
}

/* ------------------------------------------------------------------------ */
/* Impulse responses                                                         */

#define SPC_IR_RATE 44100
#define SPC_TAPS 32             /* 16 zero crossings on each side */
#define SPC_MAXPHASE 400        /* 1.25 * 96000 / 300 */
#define SPC_LPN 1024
#define SPC_LPHOP 896

typedef struct {
    uint8_t *file;
    const int16_t *s;           /* interleaved stereo */
    int n;                      /* frames */
    int used;                   /* frames up to the last non-zero one */
} spc_wav;

typedef struct {
    int nir;
    spc_wav *ir;
    int fs, ntap;               /* rate; common kernel length N */
    spc_plan lp;                /* 1024 points, for the low-pass */
    float *lpk, *lpw;           /* its spectrum; work area */
    float *phase;               /* interpolator, SPC_MAXPHASE * SPC_TAPS */
    int up, down, use_lp;       /* step 3: output k is at input k down / up */
    float *cache[2];            /* step 1 result for ir[cached], fs != 44100 */
    int cached, cur, curlen;
    float *tmp[2];
    spc_conv conv[2];           /* [live] plays, the other one is prepared */
    int live, built;            /* built: a kernel was made since the setup */
    /* Kernel worker. state: 0 idle, 1 the worker prepares (req_i, req_x),
     * 2 ready to play. The audio side moves 0 -> 1 and 2 -> 0. */
    int state, quit, started, pending, want_i, want_x, req_i, req_x;
    sem_t wake;
    pthread_t thread;
} spc_bank;

/* The convolution that plays. */
static inline spc_conv *spc_bank_conv(spc_bank *k) { return &k->conv[k->live]; }

static unsigned spc_le32(const uint8_t *p)
{
    return p[0] | (unsigned)p[1] << 8 | (unsigned)p[2] << 16 | (unsigned)p[3] << 24;
}

/* PCM 16 bit stereo WAV of the user. 0 = done. */
static int spc_wav_load(spc_wav *w, const char *name)
{
    size_t len = 0, at = 12;
    uint8_t *b = NULL;
    int ok = 0, i;
    memset(w, 0, sizeof *w);
    if (fmt_st3_app_file(name, &b, &len) != 0 || !b) return -1;
    if (len < 12 || memcmp(b, "RIFF", 4) || memcmp(b + 8, "WAVE", 4)) goto bad;
    while (len - at >= 8) {
        size_t sz = spc_le32(b + at + 4), left = len - at - 8;
        uint8_t *d = b + at + 8;
        if (!memcmp(b + at, "fmt ", 4) && sz >= 16 && left >= 16)
            ok = d[0] == 1 && d[1] == 0 && d[2] == 2 && d[3] == 0 && d[14] == 16;
        if (!memcmp(b + at, "data", 4)) {
            if (!ok) goto bad;
            if (sz > left) sz = left;
            if ((uintptr_t)d & 1) { memmove(b, d, sz); d = b; }
            w->file = b; w->s = (const int16_t *)(const void *)d;
            w->n = (int)(sz / 4);
            for (i = w->n; i > 0 && !w->s[2 * i - 1] && !w->s[2 * i - 2]; i--) { }
            w->used = i;
            if (w->n > 0) return 0;
            memset(w, 0, sizeof *w);
            goto bad;
        }
        if (sz + (sz & 1) > left) break;
        at += 8 + sz + (sz & 1);
        if (at > len) break;
    }
bad:
    free(b);
    return -1;
}

static int spc_gcd(int a, int b) { while (b) { int t = a % b; a = b; b = t; } return a; }

/* Interpolator for a -> b with b / a = up / down in lowest terms: a windowed
 * sine for each of the up positions between two inputs, gain a / b. */
static void spc_phases(spc_bank *k, int a, int b)
{
    int g = spc_gcd(a, b), i, j;
    k->up = b / g; k->down = a / g;
    for (i = 0; i < k->up; i++) {
        double f = (double)i / k->up, s = sin(SPC_PI * f) / SPC_PI * a / b;
        double cw = cos(SPC_PI * f / 16), sw = sin(SPC_PI * f / 16);
        float *o = k->phase + SPC_TAPS * i;
        for (j = 0; j < SPC_TAPS; j++) {        /* input at -15 + j */
            double m = j - 15, u = f - m;
            double win = 0.5 + 0.5 * (cw * cos(SPC_PI * m / 16) + sw * sin(SPC_PI * m / 16));
            double v = i == 0 ? (j == 15 ? (double)a / b : 0.0)
                              : ((j & 1) ? s : -s) / u;
            o[j] = (float)(v * win);
        }
    }
}

/* Outputs first..first+count-1 from inputs whose sample 0 is x[-base]. */
static void spc_interp(const spc_bank *k, const float *xl, const float *xr, int base,
                       int first, int count, float *l, float *r)
{
    uint64_t at = (uint64_t)first * (unsigned)k->down;
    int i = (int)(at / (unsigned)k->up) - base, ph = (int)(at % (unsigned)k->up);
    int di = k->down / k->up, dp = k->down % k->up, n, j;
    for (n = 0; n < count; n++) {
        const float *h = k->phase + SPC_TAPS * ph, *a = xl + i - 15, *b = xr + i - 15;
        spc_v4 h0 = SPC_LD(h), h1 = SPC_LD(h + 4);
        spc_v4 l0 = SPC_LD(a) * h0, l1 = SPC_LD(a + 4) * h1;
        spc_v4 r0 = SPC_LD(b) * h0, r1 = SPC_LD(b + 4) * h1;
        for (j = 8; j < SPC_TAPS; j += 8) {
            h0 = SPC_LD(h + j); h1 = SPC_LD(h + j + 4);
            l0 += SPC_LD(a + j) * h0; l1 += SPC_LD(a + j + 4) * h1;
            r0 += SPC_LD(b + j) * h0; r1 += SPC_LD(b + j + 4) * h1;
        }
        l[n] = spc_hsum(l0 + l1);
        r[n] = spc_hsum(r0 + r1);
        i += di; ph += dp;
        if (ph >= k->up) { ph -= k->up; i++; }
    }
}

/* The original file, zero outside of it. */
static void spc_raw(const spc_wav *w, int first, int count, float *l, float *r)
{
    const float g = 1.0f / 32768.0f;
    int i = 0, end = w->used - first;
    for (; i < count && first + i < 0; i++) l[i] = r[i] = 0.0f;
    if (end > count) end = count;
    for (; i < end; i++) {
        l[i] = g * w->s[2 * (first + i)];
        r[i] = g * w->s[2 * (first + i) + 1];
    }
    for (; i < count; i++) l[i] = r[i] = 0.0f;
}

/* The response at rate fs (after step 1), zero outside of it. */
static void spc_src(const spc_bank *k, int first, int count, float *l, float *r)
{
    int i = 0, end = k->curlen - first;
    if (k->fs == SPC_IR_RATE) { spc_raw(&k->ir[k->cur], first, count, l, r); return; }
    for (; i < count && first + i < 0; i++) l[i] = r[i] = 0.0f;
    if (end > count) end = count;
    if (end > i) {
        memcpy(l + i, k->cache[0] + first + i, (size_t)(end - i) * sizeof(float));
        memcpy(r + i, k->cache[1] + first + i, (size_t)(end - i) * sizeof(float));
        i = end;
    }
    for (; i < count; i++) l[i] = r[i] = 0.0f;
}

/* The same through the 128 point low-pass, centred on its point 64. Left and
 * right are the two halves of one complex signal. */
static void spc_src_lp(const spc_bank *k, int first, int count, float *l, float *r)
{
    float *xr = k->lpw, *xi = xr + SPC_LPN, *wr = xi + SPC_LPN, *wi = wr + SPC_LPN;
    int o, i;
    for (o = 0; o < count; o += SPC_LPHOP) {
        int n = count - o < SPC_LPHOP ? count - o : SPC_LPHOP;
        spc_src(k, first + o - 63, SPC_LPN, xr, xi);
        spc_fwd(&k->lp, xr, xi, wr, wi);
        for (i = 0; i < SPC_LPN; i += 4) {
            spc_v4 a = SPC_LD(wr + i), b = SPC_LD(wi + i);
            spc_v4 c = SPC_LD(k->lpk + i), s = SPC_LD(k->lpk + SPC_LPN + i);
            SPC_ST(wr + i, a * c - b * s);
            SPC_ST(wi + i, a * s + b * c);
        }
        spc_inv(&k->lp, wr, wi, xr, xi);
        memcpy(l + o, xr + 127, (size_t)n * sizeof(float));
        memcpy(r + o, xi + 127, (size_t)n * sizeof(float));
    }
}

/* spc_get of the final kernel. */
static void spc_bank_get(void *ctx, int first, int count, float *l, float *r)
{
    spc_bank *k = ctx;
    int i0, i1;
    if (k->up == k->down) { spc_src(k, first, count, l, r); return; }
    i0 = (int)((uint64_t)first * (unsigned)k->down / (unsigned)k->up) - 15;
    i1 = (int)((uint64_t)(first + count - 1) * (unsigned)k->down / (unsigned)k->up) + 17;
    (k->use_lp ? spc_src_lp : spc_src)(k, i0, i1 - i0, k->tmp[0], k->tmp[1]);
    spc_interp(k, k->tmp[0], k->tmp[1], i0, first, count, l, r);
}

/* Step 1 for response i, in the cache. */
static void spc_bank_cache(spc_bank *k, int i)
{
    const spc_wav *w = &k->ir[i];
    int n = (int)((int64_t)w->n * k->fs / SPC_IR_RATE), o, m;
    int lim = (int)(((int64_t)w->used + 16) * k->fs / SPC_IR_RATE) + 1;
    if (n > lim) n = lim;           /* only zeros after that */
    if (k->cached == i) { k->curlen = n; return; }
    spc_phases(k, SPC_IR_RATE, k->fs);
    for (o = 0; o < n; o += m) {
        int i0 = (int)((uint64_t)o * (unsigned)k->down / (unsigned)k->up) - 15, i1;
        m = n - o < 4096 ? n - o : 4096;
        i1 = (int)((uint64_t)(o + m - 1) * (unsigned)k->down / (unsigned)k->up) + 17;
        spc_raw(w, i0, i1 - i0, k->tmp[0], k->tmp[1]);
        spc_interp(k, k->tmp[0], k->tmp[1], i0, o, m, k->cache[0] + o, k->cache[1] + o);
    }
    k->cached = i;
    k->curlen = n;
}

/* Rate X of step 3 for a stretch position t (0..1). */
static int spc_bank_rate(const spc_bank *k, float t)
{
    double x = k->fs * (0.75 + 0.5 * (double)t);
    return (int)floor(x / 300.0 + 1e-6) * 300;
}

/* Kernel of response i stretched to X, in c. No allocation. */
static void spc_bank_build(spc_bank *k, spc_conv *c, int i, int X)
{
    int64_t len;
    k->cur = i;
    if (k->ir[i].used <= 0) { spc_conv_kernel(c, 0, NULL, NULL); return; }
    k->curlen = k->ir[i].used;
    if (k->fs != SPC_IR_RATE) spc_bank_cache(k, i);
    len = k->curlen;
    spc_phases(k, k->fs, X);
    k->use_lp = X < k->fs;
    if (k->use_lp) {
        double fc = 0.45 * X / k->fs;
        float *xr = k->lpw, *xi = xr + SPC_LPN;
        int j;
        memset(xr, 0, 2 * SPC_LPN * sizeof(float));
        for (j = 0; j < 128; j++) {
            double u = SPC_PI * (j - 64);
            double s = j == 64 ? 2 * fc : sin(2 * fc * u) / u;
            xr[j] = (float)(s * (0.5 - 0.5 * cos(2 * SPC_PI * j / 128)) / SPC_LPN);
        }
        spc_fwd(&k->lp, xr, xi, k->lpk, k->lpk + SPC_LPN);
        len += 64;
    }
    if (k->up != k->down) len = (len + 16) * k->up / k->down + 1;
    if (len > k->ntap) len = k->ntap;
    spc_conv_kernel(c, (int)len, spc_bank_get, k);
}

static void *spc_bank_main(void *arg)
{
    spc_bank *k = arg;
    for (;;) {
        while (sem_wait(&k->wake) != 0) { }
        if (__atomic_load_n(&k->quit, __ATOMIC_ACQUIRE)) break;
        if (__atomic_load_n(&k->state, __ATOMIC_ACQUIRE) != 1) continue;
        spc_bank_build(k, &k->conv[!k->live], k->req_i, k->req_x);
        __atomic_store_n(&k->state, 2, __ATOMIC_RELEASE);
    }
    return NULL;
}

/* Audio thread, once per block: plays a kernel that is ready (1: the
 * convolution was cleared), hands the next request to the worker. */
static int spc_bank_poll(spc_bank *k)
{
    int st, swapped = 0;
    if (!k->started) return 0;
    st = __atomic_load_n(&k->state, __ATOMIC_ACQUIRE);
    if (st == 2) {
        k->live = !k->live;
        spc_conv_reset(spc_bank_conv(k));
        __atomic_store_n(&k->state, 0, __ATOMIC_RELEASE);
        st = 0; swapped = 1;
    }
    if (st == 0 && k->pending) {
        k->pending = 0;
        k->req_i = k->want_i; k->req_x = k->want_x;
        __atomic_store_n(&k->state, 1, __ATOMIC_RELEASE);
        sem_post(&k->wake);
    }
    return swapped;
}

/* Asks for a kernel. The first one after a setup is made at once (not on the
 * audio thread: the chain sets the parameters right after the setup); the
 * next ones by the worker, while the current kernel goes on playing. */
static void spc_bank_select(spc_bank *k, int i, int X)
{
    if (!k->built || !k->started) {
        spc_bank_build(k, spc_bank_conv(k), i, X);
        spc_conv_reset(spc_bank_conv(k));
        k->built = 1;
        return;
    }
    k->want_i = i; k->want_x = X;
    k->pending = 1;
}

static void spc_bank_stop(spc_bank *k)
{
    if (!k->started) return;
    __atomic_store_n(&k->quit, 1, __ATOMIC_RELEASE);
    sem_post(&k->wake);
    pthread_join(k->thread, NULL);
    sem_destroy(&k->wake);
    k->started = 0;
}

/* Without a worker the kernels are made in place. */
static void spc_bank_start(spc_bank *k)
{
    pthread_attr_t at;
    struct sched_param sp;
    k->quit = k->state = k->pending = 0;
    if (sem_init(&k->wake, 0, 0) != 0) return;
    memset(&sp, 0, sizeof sp);
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 256 * 1024);
    pthread_attr_setinheritsched(&at, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&at, SCHED_OTHER);
    pthread_attr_setschedparam(&at, &sp);
    k->started = pthread_create(&k->thread, &at, spc_bank_main, k) == 0;
    pthread_attr_destroy(&at);
    if (!k->started) sem_destroy(&k->wake);
}

static void spc_bank_drop(spc_bank *k)
{
    int i;
    spc_bank_stop(k);
    k->live = k->built = 0;
    for (i = 0; i < 2; i++) {
        spc_free(k->cache[i]); spc_free(k->tmp[i]);
        k->cache[i] = k->tmp[i] = NULL;
    }
    spc_free(k->lpk); spc_free(k->lpw); spc_free(k->phase);
    k->lpk = k->lpw = k->phase = NULL;
    spc_plan_free(&k->lp);
    spc_conv_free(&k->conv[1]);
    spc_conv_free(&k->conv[0]);
    k->fs = 0;
}

static void spc_bank_close(spc_bank *k)
{
    spc_bank_drop(k);
    k->ir = NULL;               /* shared, stays loaded */
}

/* The files are read once and shared by every instance (each effect has one
 * list, and its own copy of these statics). */
static pthread_mutex_t spc_wav_lock = PTHREAD_MUTEX_INITIALIZER;
static spc_wav *spc_wav_all;
static int spc_wav_got;

/* Load the files FX/ST4/<name>.wav. Returns how many are there, -1 when out
 * of memory. */
static int spc_bank_open(spc_bank *k, const char *const *name, int n)
{
    char path[128];
    int i, got = 0;
    memset(k, 0, sizeof *k);
    pthread_mutex_lock(&spc_wav_lock);
    if (!spc_wav_all) spc_wav_all = calloc((size_t)n, sizeof *spc_wav_all);
    k->ir = spc_wav_all;
    k->nir = n;
    /* nothing found: the next instance tries again */
    for (i = 0; k->ir && !spc_wav_got && i < n; i++) {
        size_t m = strlen(name[i]);
        if (m > 100) continue;
        memcpy(path, "FX/ST4/", 7);
        memcpy(path + 7, name[i], m);
        memcpy(path + 7 + m, ".wav", 5);
        if (spc_wav_load(&k->ir[i], path) == 0) got++;
    }
    if (k->ir && !spc_wav_got) spc_wav_got = got;
    got = k->ir ? spc_wav_got : -1;
    pthread_mutex_unlock(&spc_wav_lock);
    return got;
}

/* Everything that depends on the rate. Not real-time. 0 = done. */
static int spc_bank_rate_init(spc_bank *k, int fs)
{
    int i, n = 0, big = SPC_BSIZE(SPC_LEVELS - 1);
    spc_bank_drop(k);
    for (i = 0; i < k->nir; i++) {
        int m = (int)((int64_t)k->ir[i].n * fs / SPC_IR_RATE);
        if (m > n) n = m;
    }
    if (n < 1024) n = 1024;
    k->ntap = n & ~3;
    k->cached = -1;
    k->lpk = spc_alloc(2 * SPC_LPN);
    k->lpw = spc_alloc(4 * SPC_LPN);
    k->phase = spc_alloc(SPC_MAXPHASE * SPC_TAPS);
    for (i = 0; i < 2; i++) {
        k->tmp[i] = spc_alloc((size_t)big * 3 / 2 + 64);
        if (fs != SPC_IR_RATE) k->cache[i] = spc_alloc((size_t)n);
    }
    if (!k->lpk || !k->lpw || !k->phase || !k->tmp[0] || !k->tmp[1] ||
        (fs != SPC_IR_RATE && (!k->cache[0] || !k->cache[1])) ||
        spc_plan_init(&k->lp, SPC_LPN) != 0 || spc_conv_alloc(&k->conv[0], k->ntap) != 0 ||
        spc_conv_alloc_guest(&k->conv[1], &k->conv[0]) != 0) {
        spc_bank_drop(k);
        return -1;
    }
    k->fs = fs;
    spc_bank_start(k);
    return 0;
}

#endif
