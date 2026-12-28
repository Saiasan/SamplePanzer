/* sp_fx_leslie147.c - effect 0x4f6, rotary cabinet: tube amplifier, then a
 * bass and a treble rotor convolved with responses measured at each angle.
 *
 * Signal path
 *   mono sum -> drive -> tube stage (table lookup + implicit supply solver)
 *     -> treble rotor at fs
 *     -> elliptic decimator by 4 -> bass rotor at fs/4 -> interpolator by 4
 *   -> balance -> stereo matrix.
 *
 * Cost and regularity
 *   - Rotors: uniformly partitioned FFT convolution without latency. Left and
 *     right responses are packed as one complex kernel, so an angle costs one
 *     complex inverse FFT. The input spectra are shared by all angles, hence
 *     every convolution always has the full past of the signal.
 *   - Partitions are 64 frames (treble) and 16 frames at fs/4 (bass). Calls of
 *     64 frames on that grid do one FFT per partition; smaller calls give the
 *     same result (up to rounding) with extra FFTs.
 *   - Resampling filters: H(z) = N(z)/D(z) is rewritten N(z)D(-z)/(D(z)D(-z)),
 *     whose denominator only holds even powers. This is the same transfer
 *     function, but the recursion runs at the low rate only.
 *
 * Needs GCC (>= 4.8) or clang for the portable vector types (NEON on ARM).
 */
/* Clean-room: written from a behaviour sheet and test measurements only, by an
 * author who had access neither to the original program nor to any earlier
 * version of this effect. */
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "sp_fx.h"
#include "fmt_region.h"

#define PI 3.14159265358979323846

typedef float v4 __attribute__((vector_size(16)));
typedef float v2 __attribute__((vector_size(8)));
/* The same, for memory accesses that are only float aligned. */
typedef float v4u __attribute__((vector_size(16), aligned(4), may_alias));
typedef float v2u __attribute__((vector_size(8), aligned(4), may_alias));

#define LD4(p) ((v4)*(const v4u *)(p))
#define ST4(p, v) (*(v4u *)(p) = (v4u)(v))
#define LD2(p) ((v2)*(const v2u *)(p))
#define ST2(p, v) (*(v2u *)(p) = (v2u)(v))

#if defined(__clang__)
#define SHUF(a, b, i, j, k, l) __builtin_shufflevector(a, b, i, j, k, l)
#else
typedef int32_t v4i __attribute__((vector_size(16)));
#define SHUF(a, b, i, j, k, l) __builtin_shuffle(a, b, (v4i){i, j, k, l})
#endif

static inline v4 dup4(float x) { return (v4){x, x, x, x}; }

/* ------------------------------------------------------------------ */
/* Complex FFT of 32 or 128 points, split format. The spectrum order is
 * scrambled, but it is the same for both directions and all signals, which
 * is all a convolution needs. */

#define FFT_MAX 128

typedef struct {
    float r128[8 * 24];  /* radix-4 twiddles W^j, W^2j, W^3j, size 128 */
    float r32[2 * 24];   /* the same, size 32 */
    float r8[8];         /* radix-2 twiddles, size 8 */
} fft_tab;

static void fft_twiddle(float *re, float *im, int k, int n)
{
    double a = -2.0 * PI * k / n;
    *re = (float)cos(a);
    *im = (float)sin(a);
}

static void fft_init(fft_tab *t)
{
    int j, m;
    for (j = 0; j < 32; j++)
        for (m = 0; m < 3; m++) {
            float *w = t->r128 + (j / 4) * 24 + 8 * m + (j & 3);
            fft_twiddle(w, w + 4, (m + 1) * j, 128);
        }
    for (j = 0; j < 8; j++)
        for (m = 0; m < 3; m++) {
            float *w = t->r32 + (j / 4) * 24 + 8 * m + (j & 3);
            fft_twiddle(w, w + 4, (m + 1) * j, 32);
        }
    for (j = 0; j < 4; j++) fft_twiddle(t->r8 + j, t->r8 + 4 + j, j, 8);
}

static void r4_fwd(float *re, float *im, int n, int m, const float *tw)
{
    int g, j, q = m / 4;
    for (g = 0; g < n; g += m) {
        const float *w = tw;
        for (j = g; j < g + q; j += 4, w += 24) {
            v4 ar = LD4(re + j), ai = LD4(im + j);
            v4 br = LD4(re + j + q), bi = LD4(im + j + q);
            v4 cr = LD4(re + j + 2 * q), ci = LD4(im + j + 2 * q);
            v4 dr = LD4(re + j + 3 * q), di = LD4(im + j + 3 * q);
            v4 s0r = ar + cr, s0i = ai + ci, d0r = ar - cr, d0i = ai - ci;
            v4 s1r = br + dr, s1i = bi + di, d1r = br - dr, d1i = bi - di;
            v4 y1r = d0r + d1i, y1i = d0i - d1r;
            v4 y2r = s0r - s1r, y2i = s0i - s1i;
            v4 y3r = d0r - d1i, y3i = d0i + d1r;
            v4 wr, wi;
            ST4(re + j, s0r + s1r);
            ST4(im + j, s0i + s1i);
            wr = LD4(w); wi = LD4(w + 4);
            ST4(re + j + q, y1r * wr - y1i * wi);
            ST4(im + j + q, y1r * wi + y1i * wr);
            wr = LD4(w + 8); wi = LD4(w + 12);
            ST4(re + j + 2 * q, y2r * wr - y2i * wi);
            ST4(im + j + 2 * q, y2r * wi + y2i * wr);
            wr = LD4(w + 16); wi = LD4(w + 20);
            ST4(re + j + 3 * q, y3r * wr - y3i * wi);
            ST4(im + j + 3 * q, y3r * wi + y3i * wr);
        }
    }
}

static void r4_inv(float *re, float *im, int n, int m, const float *tw)
{
    int g, j, q = m / 4;
    for (g = 0; g < n; g += m) {
        const float *w = tw;
        for (j = g; j < g + q; j += 4, w += 24) {
            v4 ar = LD4(re + j), ai = LD4(im + j);
            v4 xr = LD4(re + j + q), xi = LD4(im + j + q);
            v4 wr = LD4(w), wi = LD4(w + 4);
            v4 br = xr * wr + xi * wi, bi = xi * wr - xr * wi;
            v4 cr, ci, dr, di, s0r, s0i, s1r, s1i, d0r, d0i, d1r, d1i;
            xr = LD4(re + j + 2 * q); xi = LD4(im + j + 2 * q);
            wr = LD4(w + 8); wi = LD4(w + 12);
            cr = xr * wr + xi * wi; ci = xi * wr - xr * wi;
            xr = LD4(re + j + 3 * q); xi = LD4(im + j + 3 * q);
            wr = LD4(w + 16); wi = LD4(w + 20);
            dr = xr * wr + xi * wi; di = xi * wr - xr * wi;
            s0r = ar + cr; s0i = ai + ci; d0r = ar - cr; d0i = ai - ci;
            s1r = br + dr; s1i = bi + di; d1r = br - dr; d1i = bi - di;
            ST4(re + j, s0r + s1r);
            ST4(im + j, s0i + s1i);
            ST4(re + j + q, d0r - d1i);
            ST4(im + j + q, d0i + d1r);
            ST4(re + j + 2 * q, s0r - s1r);
            ST4(im + j + 2 * q, s0i - s1i);
            ST4(re + j + 3 * q, d0r + d1i);
            ST4(im + j + 3 * q, d0i - d1r);
        }
    }
}

#define TRANSPOSE4(a, b, c, d) do { \
    v4 t0_ = SHUF(a, b, 0, 4, 2, 6), t1_ = SHUF(a, b, 1, 5, 3, 7); \
    v4 t2_ = SHUF(c, d, 0, 4, 2, 6), t3_ = SHUF(c, d, 1, 5, 3, 7); \
    a = SHUF(t0_, t2_, 0, 1, 4, 5); b = SHUF(t1_, t3_, 0, 1, 4, 5); \
    c = SHUF(t0_, t2_, 2, 3, 6, 7); d = SHUF(t1_, t3_, 2, 3, 6, 7); \
} while (0)

static void fft_fwd(const fft_tab *t, float *re, float *im, int n)
{
    v4 wr = LD4(t->r8), wi = LD4(t->r8 + 4);
    int j;
    if (n == 128) r4_fwd(re, im, n, 128, t->r128);
    r4_fwd(re, im, n, 32, t->r32);
    for (j = 0; j < n; j += 16) {
        v4 ar = LD4(re + j), ai = LD4(im + j);
        v4 br = LD4(re + j + 4), bi = LD4(im + j + 4);
        v4 cr = LD4(re + j + 8), ci = LD4(im + j + 8);
        v4 dr = LD4(re + j + 12), di = LD4(im + j + 12);
        v4 xr, xi, s0r, s0i, s1r, s1i, d0r, d0i, d1r, d1i;
        /* two radix-2 butterflies of size 8 */
        xr = ar - br; xi = ai - bi; ar += br; ai += bi;
        br = xr * wr - xi * wi; bi = xr * wi + xi * wr;
        xr = cr - dr; xi = ci - di; cr += dr; ci += di;
        dr = xr * wr - xi * wi; di = xr * wi + xi * wr;
        /* four radix-4 butterflies of size 4 */
        TRANSPOSE4(ar, br, cr, dr);
        TRANSPOSE4(ai, bi, ci, di);
        s0r = ar + cr; s0i = ai + ci; d0r = ar - cr; d0i = ai - ci;
        s1r = br + dr; s1i = bi + di; d1r = br - dr; d1i = bi - di;
        ST4(re + j, s0r + s1r);      ST4(im + j, s0i + s1i);
        ST4(re + j + 4, d0r + d1i);  ST4(im + j + 4, d0i - d1r);
        ST4(re + j + 8, s0r - s1r);  ST4(im + j + 8, s0i - s1i);
        ST4(re + j + 12, d0r - d1i); ST4(im + j + 12, d0i + d1r);
    }
}

static void fft_inv(const fft_tab *t, float *re, float *im, int n)
{
    v4 wr = LD4(t->r8), wi = LD4(t->r8 + 4);
    int j;
    for (j = 0; j < n; j += 16) {
        v4 ar = LD4(re + j), ai = LD4(im + j);
        v4 br = LD4(re + j + 4), bi = LD4(im + j + 4);
        v4 cr = LD4(re + j + 8), ci = LD4(im + j + 8);
        v4 dr = LD4(re + j + 12), di = LD4(im + j + 12);
        v4 s0r = ar + cr, s0i = ai + ci, d0r = ar - cr, d0i = ai - ci;
        v4 s1r = br + dr, s1i = bi + di, d1r = br - dr, d1i = bi - di;
        v4 xr, xi;
        ar = s0r + s1r; ai = s0i + s1i;
        br = d0r - d1i; bi = d0i + d1r;
        cr = s0r - s1r; ci = s0i - s1i;
        dr = d0r + d1i; di = d0i - d1r;
        TRANSPOSE4(ar, br, cr, dr);
        TRANSPOSE4(ai, bi, ci, di);
        xr = br * wr + bi * wi; xi = bi * wr - br * wi;
        ST4(re + j, ar + xr);      ST4(im + j, ai + xi);
        ST4(re + j + 4, ar - xr);  ST4(im + j + 4, ai - xi);
        xr = dr * wr + di * wi; xi = di * wr - dr * wi;
        ST4(re + j + 8, cr + xr);  ST4(im + j + 8, ci + xi);
        ST4(re + j + 12, cr - xr); ST4(im + j + 12, ci - xi);
    }
    r4_inv(re, im, n, 32, t->r32);
    if (n == 128) r4_inv(re, im, n, 128, t->r128);
}

/* acc += sum over p < np of x[p] * h[p]; a spectrum is n re then n im. */
static void spec_mac(float *acc, const float *x, const float *h, int n, int np)
{
    int j, p;
    for (j = 0; j < n; j += 8) {
        const float *xp = x + j, *hp = h + j;
        v4 r0 = LD4(acc + j), r1 = LD4(acc + j + 4);
        v4 i0 = LD4(acc + n + j), i1 = LD4(acc + n + j + 4);
        for (p = 0; p < np; p++, xp += 2 * n, hp += 2 * n) {
            v4 xr = LD4(xp), xi = LD4(xp + n), hr = LD4(hp), hi = LD4(hp + n);
            r0 += xr * hr; r0 -= xi * hi;
            i0 += xr * hi; i0 += xi * hr;
            xr = LD4(xp + 4); xi = LD4(xp + n + 4);
            hr = LD4(hp + 4); hi = LD4(hp + n + 4);
            r1 += xr * hr; r1 -= xi * hi;
            i1 += xr * hi; i1 += xi * hr;
        }
        ST4(acc + j, r0); ST4(acc + j + 4, r1);
        ST4(acc + n + j, i0); ST4(acc + n + j + 4, i1);
    }
}

/* ------------------------------------------------------------------ */
/* Rotor: convolution at the current and next angles, with crossfade. */

#define WTAB 1024
#define NSLOT 3

typedef struct {
    const char *dir;
    int nang;           /* number of angles */
    int file_rate;
    int file_len;       /* useful length at the file rate */
    int div;            /* fs / working rate */
    int block;          /* partition, working rate frames */
    int tmin;           /* shortest segment */
    double speed[3];    /* rev/s: Stop, Slow, Fast */
    double t_slow_up, t_fast, t_slow_down, t_stop; /* transitions, s */
} rotor_def;

static const rotor_def k_treble = {
    "FX/Leslie147/TweeterBack", 88, 44100, 256, 1, 64, 512,
    {0.0, 0.7, 6.0}, 5.5, 2.2, 0.8, 5.5
};
static const rotor_def k_bass = {
    "FX/Leslie147/WooferClosed", 27, 11025, 512, 4, 16, 180,
    {0.0, 0.58, 5.4}, 5.0, 5.0, 3.5, 8.0
};

typedef struct {
    int ang;                    /* angle, -1 = free */
    int tail_ok, out_ok;
    float tail[2 * FFT_MAX];    /* spectrum of the partitions >= 1 */
    float out[2 * FFT_MAX];     /* left in re, right in im */
} rot_slot;

typedef struct {
    const rotor_def *def;
    const fft_tab *fft;
    const float *wtab;
    double rate;                /* working rate */
    int len;                    /* kernel length N */
    int nb, nfft, np;           /* partition, FFT size, partition count */
    float *kern;                /* nang * np spectra */
    float *hist;                /* np input spectra, newest at head */
    int head, fill;
    float win[FFT_MAX];         /* last partition, then the current one */
    rot_slot slot[NSLOT];

    int moving, cur, next;
    int lead;                   /* starting segments left, see rotor_start */
    int seg_len, seg_pos;
    float seg_inv;
    double pos, step;           /* position at the start of the segment */
    double v0, v1, age, dur;    /* speed glide, in working rate frames */
} rotor;

static double rotor_glide(const rotor *r, double age)
{
    double t = r->dur > 0.0 ? age / r->dur : 1.0;
    if (t >= 1.0) return r->v1;
    return r->v0 + (r->v1 - r->v0) * sin(sqrt(t) * (PI / 2));
}

static int rotor_wrap(const rotor *r, double pos)
{
    int a = (int)floor(pos + 1e-7);     /* exact ranks may round down */
    a %= r->def->nang;
    return a < 0 ? a + r->def->nang : a;
}

/* Segment length and angle step for the speed v > 0. The length is cut to a
 * whole number of frames, then rounded up to a multiple of 4. */
static void rotor_segment(rotor *r, double v)
{
    int nang = r->def->nang, d, t, need = (r->len + 1) / 2;
    double f = r->rate / v;
    if (need < r->def->tmin) need = r->def->tmin;
    need = (need + 3) & ~3;
    /* No larger d can reach `need`: skip these (bounded work here). */
    d = nang;
    if (f < (double)nang * (need - 3)) d = (int)(f / (need - 3)) + 1;
    if (d > nang) d = nang;
    if (d < 5) d = 5;
    for (;;) {
        t = ((int)(f / d + 1e-9) + 3) & ~3;
        if (t >= need || d <= 5) break;
        d--;
    }
    if (t < r->nb) t = r->nb;
    r->seg_len = t;
    r->seg_inv = 1.0f / (float)t;
    r->step = (double)nang / d;
}

/* Begin a segment at r->pos, or stop there when the glide to 0 is over. */
static void rotor_begin(rotor *r)
{
    double v = rotor_glide(r, r->age);
    r->seg_pos = 0;
    r->cur = rotor_wrap(r, r->pos);
    if (r->age < r->dur) {
        if (v < 0.01) v = 0.01;
    } else if (v <= 0.0) {
        r->moving = 0;
        return;
    }
    r->moving = 1;
    rotor_segment(r, v);
    if (r->lead > 0) r->step = --r->lead ? 1.0 : 0.0;
    r->next = rotor_wrap(r, r->pos + r->step);
}

/* State right after a reset: the wanted speed is reached already. The rotor
 * leaves its rest angle (rank 1, file 02): segment 0 goes to rank 2, segment 1
 * stays there, and segment n >= 2 starts at 2 + (n - 2) * step. */
static void rotor_start(rotor *r, int speed)
{
    r->v0 = r->v1 = r->def->speed[speed];
    r->age = r->dur = 0.0;
    r->pos = 1.0;
    r->lead = r->v1 > 0.0 ? 2 : 0;
    rotor_begin(r);
}

static void rotor_speed(rotor *r, int speed)
{
    const rotor_def *d = r->def;
    double v = rotor_glide(r, r->age), s;
    if (speed == 0) s = d->t_stop;
    else if (speed == 2) s = d->t_fast;
    else s = v > d->speed[1] ? d->t_slow_down : d->t_slow_up;
    r->v0 = v;
    r->v1 = d->speed[speed];
    r->age = 0.0;
    r->dur = s * r->rate;
    if (!r->moving && r->v1 > 0.0) rotor_begin(r);
}

static void rotor_reset(rotor *r)
{
    int i;
    memset(r->hist, 0, sizeof(float) * 2 * (size_t)r->nfft * (size_t)r->np);
    memset(r->win, 0, sizeof r->win);
    r->head = r->fill = 0;
    for (i = 0; i < NSLOT; i++) r->slot[i].ang = -1;
}

/* Convolution output of one angle for the current call; m = its frames. */
static const float *rotor_angle(rotor *r, int ang, int m)
{
    size_t n = (size_t)r->nfft, sz = 2 * n;
    const float *k = r->kern + (size_t)ang * (size_t)r->np * sz;
    int i, h = r->head, older = r->np - 1 - h;
    rot_slot *s = NULL;

    for (i = 0; i < NSLOT; i++)
        if (r->slot[i].ang == ang) s = &r->slot[i];
    if (!s) {
        for (i = 0; i < NSLOT; i++)
            if (r->slot[i].ang != r->cur && r->slot[i].ang != r->next) s = &r->slot[i];
        if (!s) s = &r->slot[0];
        s->ang = ang;
        s->tail_ok = s->out_ok = 0;
    }
    if (s->out_ok) return s->out;

    if (!s->tail_ok) {
        memset(s->tail, 0, sz * sizeof(float));
        spec_mac(s->tail, r->hist + (size_t)(h + 1) * sz, k + sz, (int)n, older);
        spec_mac(s->tail, r->hist, k + (size_t)(1 + older) * sz, (int)n, h);
        s->tail_ok = m < r->nb;     /* a full partition uses it once */
    }
    memcpy(s->out, s->tail, sz * sizeof(float));
    spec_mac(s->out, r->hist + (size_t)h * sz, k, (int)n, 1);
    fft_inv(r->fft, s->out, s->out + n, (int)n);
    s->out_ok = 1;
    return s->out;
}

/* n mono frames in, n stereo frames out (interleaved). */
static void rotor_run(rotor *r, const float *in, float *out, int n)
{
    const int nb = r->nb, nfft = r->nfft;
    int i;
    while (n > 0) {
        int m = nb - r->fill, done = 0;
        float *spec = r->hist + (size_t)r->head * 2 * (size_t)nfft;
        if (m > n) m = n;
        memcpy(r->win + nb + r->fill, in, (size_t)m * sizeof(float));
        memcpy(spec, r->win, (size_t)nfft * sizeof(float));
        memset(spec + nfft, 0, (size_t)nfft * sizeof(float));
        fft_fwd(r->fft, spec, spec + nfft, nfft);
        for (i = 0; i < NSLOT; i++) r->slot[i].out_ok = 0;

        while (done < m) {
            int run = m - done, at = nb + r->fill + done;
            const float *a = rotor_angle(r, r->cur, m) + at;
            if (!r->moving) {
                for (i = 0; i < run; i++) {
                    out[2 * i] = a[i];
                    out[2 * i + 1] = a[i + nfft];
                }
            } else {
                const float *b = rotor_angle(r, r->next, m) + at;
                const float scale = r->seg_inv * WTAB;
                if (run > r->seg_len - r->seg_pos) run = r->seg_len - r->seg_pos;
                for (i = 0; i < run; i++) {
                    float u = (float)(r->seg_pos + i) * scale, w;
                    int k = (int)u;
                    w = r->wtab[k] + (u - (float)k) * (r->wtab[k + 1] - r->wtab[k]);
                    out[2 * i] = a[i] + w * (b[i] - a[i]);
                    out[2 * i + 1] = a[i + nfft] + w * (b[i + nfft] - a[i + nfft]);
                }
                r->seg_pos += run;
                if (r->age < r->dur) r->age += run;
                if (r->seg_pos >= r->seg_len) {
                    r->pos += r->step;
                    if (r->pos >= r->def->nang - 1e-7) r->pos -= r->def->nang;
                    rotor_begin(r);
                }
            }
            done += run;
            out += 2 * run;
        }

        in += m;
        n -= m;
        r->fill += m;
        if (r->fill == nb) {
            memcpy(r->win, r->win + nb, (size_t)nb * sizeof(float));
            memset(r->win + nb, 0, (size_t)nb * sizeof(float));
            r->fill = 0;
            r->head = r->head ? r->head - 1 : r->np - 1;
            for (i = 0; i < NSLOT; i++) r->slot[i].tail_ok = 0;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Response files and kernel preparation (never on the audio thread). */

/* The files are read once and shared by every instance. */
static pthread_mutex_t g_wav_lock = PTHREAD_MUTEX_INITIALIZER;
static int16_t *g_wav_t, *g_wav_b;
static int g_wav_n;

#define WAV_MAX 1024
#define SINC_HALF 16

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Mono 16-bit PCM WAV into out[WAV_MAX], zero filled. 0 = done. */
static int wav_load(const char *name, int16_t *out)
{
    uint8_t *b = NULL;
    size_t len = 0, i = 12;
    int fmt = 0, ret = -1;
    memset(out, 0, WAV_MAX * sizeof *out);
    if (fmt_st3_app_file(name, &b, &len) != 0 || !b) return -1;
    if (len >= 12 && !memcmp(b, "RIFF", 4) && !memcmp(b + 8, "WAVE", 4)) {
        while (len - i >= 8) {
            const uint8_t *c = b + i + 8;
            size_t avail = len - i - 8, sz = rd32(b + i + 4);
            if (!memcmp(b + i, "fmt ", 4) && sz >= 16 && avail >= 16) {
                fmt = c[0] == 1 && !c[1] && c[2] == 1 && !c[3] && c[14] == 16 && !c[15];
            } else if (!memcmp(b + i, "data", 4)) {
                size_t j, n = (sz < avail ? sz : avail) / 2;
                if (n > WAV_MAX) n = WAV_MAX;
                if (fmt) {
                    for (j = 0; j < n; j++)
                        out[j] = (int16_t)(uint16_t)(c[2 * j] | c[2 * j + 1] << 8);
                    ret = 0;
                }
                break;
            }
            if (sz >= avail) break;
            i += 8 + sz;
            if ((sz & 1) && i < len) i++;
        }
    }
    free(b);
    return ret;
}

/* Kernels of one rotor at the rate fs. 0 = done. The working rate is never
 * below the file rate at the four supported fs, so the anti-alias step of a
 * downward rate change is not needed. */
static int rotor_setup(rotor *r, const rotor_def *d, const fft_tab *fft,
                       const float *wtab, const int16_t *wav, double fs)
{
    int n, i, j, c, a, p, fade;
    float *taps = NULL, *h = NULL;
    int *first = NULL;
    double ratio;

    free(r->kern);
    free(r->hist);
    memset(r, 0, sizeof *r);
    r->def = d;
    r->fft = fft;
    r->wtab = wtab;
    r->rate = fs / d->div;
    ratio = d->file_rate / r->rate;
    n = (int)floor(d->file_len / ratio + 1e-9);
    if (n < 2) return -1;
    r->len = n;
    r->nb = d->block;
    r->nfft = 2 * r->nb;
    r->np = (n + r->nb - 1) / r->nb;
    r->kern = calloc((size_t)d->nang * (size_t)r->np * 2 * (size_t)r->nfft, sizeof(float));
    r->hist = calloc((size_t)r->np * 2 * (size_t)r->nfft, sizeof(float));
    taps = malloc((size_t)n * 2 * SINC_HALF * sizeof *taps);
    first = malloc((size_t)n * sizeof *first);
    h = malloc((size_t)n * 2 * sizeof *h);
    if (!r->kern || !r->hist || !taps || !first || !h) {
        free(taps); free(first); free(h);
        return -1;
    }

    /* Interpolation weights, shared by all files; fade and scale included.
     * The fade covers the points before the last one, which is left as is. */
    fade = (int)(0.2 * n);
    for (j = 0; j < n; j++) {
        double t = j * ratio, g = ratio;
        int base = (int)floor(t + 1e-9);
        int k = j - (n - 1 - fade);
        if (k > 0 && k < fade) g *= 0.5 * (1.0 + cos(PI * k / fade));
        first[j] = base - SINC_HALF + 1;
        for (i = 0; i < 2 * SINC_HALF; i++) {
            double u = t - (first[j] + i), s;
            if (fabs(u) < 1e-9) s = 1.0;
            else if (fabs(u) >= SINC_HALF) s = 0.0;
            else s = sin(PI * u) / (PI * u) * (0.5 + 0.5 * cos(PI * u / SINC_HALF));
            taps[j * 2 * SINC_HALF + i] = (float)(s * g / 32768.0);
        }
    }

    for (a = 0; a < d->nang; a++) {
        for (c = 0; c < 2; c++) {
            const int16_t *src = wav + (size_t)(2 * a + c) * WAV_MAX;
            for (j = 0; j < n; j++) {
                const float *w = taps + j * 2 * SINC_HALF;
                float sum = 0.0f;
                for (i = 0; i < 2 * SINC_HALF; i++) {
                    int k = first[j] + i;
                    if (k >= 0 && k < WAV_MAX) sum += w[i] * (float)src[k];
                }
                h[c * n + j] = sum;
            }
        }
        for (p = 0; p < r->np; p++) {
            float *s = r->kern + ((size_t)a * (size_t)r->np + (size_t)p) * 2 * (size_t)r->nfft;
            for (j = 0; j < r->nb && p * r->nb + j < n; j++) {
                s[j] = h[p * r->nb + j] / (float)r->nfft;
                s[r->nfft + j] = h[n + p * r->nb + j] / (float)r->nfft;
            }
            fft_fwd(fft, s, s + r->nfft, r->nfft);
        }
    }
    free(taps); free(first); free(h);
    rotor_reset(r);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Elliptic low-pass E and rate changes by 2. */

typedef struct {
    float down[17];         /* N(z) D(-z), oldest sample first */
    float up0[18], up1[16]; /* even and odd phases, doubled for stereo */
    float c1[4], c2[4];     /* D(z) D(-z) in powers of z^-2 */
} ell_tab;

typedef struct { float x[16], s[8]; } ell_down;     /* mono */
typedef struct { float x[18], s[16]; } ell_up;      /* stereo */

static void ell_init(ell_tab *e)
{
    static const double sec[4][3] = {   /* w/f, z/f, q */
        {0.988371909, 8.49723339, 0.562399983},
        {1.2748481, 3.58349204, 1.0941},
        {1.49369609, 2.27415872, 2.62080002},
        {1.58915198, 2.02550578, 9.73449993}
    };
    double p[17] = {1.0};
    int i, j, k;
    for (i = 0; i < 4; i++) {
        double w = sec[i][0], r = w / sec[i][1], q = sec[i][2];
        double a0 = w * w + 2.0 * w / q + 4.0;
        double a1 = (2.0 * w * w - 8.0) / a0, a2 = (w * w - 2.0 * w / q + 4.0) / a0;
        double b0 = (w * w + 4.0 * r * r) / a0, b1 = (2.0 * w * w - 8.0 * r * r) / a0;
        double f[2][3], t[17];
        f[0][0] = b0; f[0][1] = b1; f[0][2] = b0;
        f[1][0] = 1.0; f[1][1] = -a1; f[1][2] = a2;
        for (j = 0; j < 2; j++) {
            for (k = 0; k < 17; k++)
                t[k] = f[j][0] * p[k] + (k > 0 ? f[j][1] * p[k - 1] : 0.0)
                     + (k > 1 ? f[j][2] * p[k - 2] : 0.0);
            memcpy(p, t, sizeof p);
        }
        e->c1[i] = (float)(2.0 * a2 - a1 * a1);
        e->c2[i] = (float)(a2 * a2);
    }
    /* The gain of 2 of each interpolator makes up for the added zeros. */
    for (k = 0; k < 17; k++) e->down[k] = (float)p[16 - k];
    for (k = 0; k < 9; k++) e->up0[2 * k] = e->up0[2 * k + 1] = (float)(2.0 * p[16 - 2 * k]);
    for (k = 0; k < 8; k++) e->up1[2 * k] = e->up1[2 * k + 1] = (float)(2.0 * p[15 - 2 * k]);
}

/* n frames in; keeps those of even absolute rank (odd = parity of the first
 * one). Returns the number written. */
static int ell_down_run(const ell_tab *e, ell_down *d, const float *in, float *out, int n, int odd)
{
    float b[16 + SP_FX_BLOCK];
    v4 t0 = LD4(e->down), t1 = LD4(e->down + 4), t2 = LD4(e->down + 8), t3 = LD4(e->down + 12);
    float s[8];
    int i, k, m = 0;
    memcpy(b, d->x, sizeof d->x);
    memcpy(b + 16, in, (size_t)n * sizeof(float));
    memcpy(s, d->s, sizeof s);
    for (i = odd; i < n; i += 2) {
        const float *x = b + i;
        v4 a = LD4(x) * t0 + LD4(x + 4) * t1 + LD4(x + 8) * t2 + LD4(x + 12) * t3;
        float y = a[0] + a[1] + a[2] + a[3] + x[16] * e->down[16];
        for (k = 0; k < 4; k++) {
            y -= e->c1[k] * s[2 * k] + e->c2[k] * s[2 * k + 1];
            s[2 * k + 1] = s[2 * k];
            s[2 * k] = y;
        }
        out[m++] = y;
    }
    memcpy(d->s, s, sizeof s);
    memcpy(d->x, b + n, sizeof d->x);
    return m;
}

/* n stereo frames out; one stereo frame of `in` is used at each output of
 * even absolute rank. */
static void ell_up_run(const ell_tab *e, ell_up *u, const float *in, float *out, int n, int odd)
{
    float b[18 + SP_FX_BLOCK + 2];
    int i, k, m = (n + 1 - odd) / 2;
    const float *x;
    v2 s[8], c1[4], c2[4];
    for (k = 0; k < 8; k++) s[k] = LD2(u->s + 2 * k);
    for (k = 0; k < 4; k++) {
        c1[k] = (v2){e->c1[k], e->c1[k]};
        c2[k] = (v2){e->c2[k], e->c2[k]};
    }
    memcpy(b, u->x, sizeof u->x);
    for (i = 0; i < m; i++) {
        v2 y = LD2(in + 2 * i);
        for (k = 0; k < 4; k++) {
            y -= c1[k] * s[2 * k] + c2[k] * s[2 * k + 1];
            s[2 * k + 1] = s[2 * k];
            s[2 * k] = y;
        }
        ST2(b + 18 + 2 * i, y);
    }
    for (k = 0; k < 8; k++) ST2(u->s + 2 * k, s[k]);

    x = b;                  /* the 9 newest frames before the next input */
    for (i = 0; i < n; i++) {
        const float *t;
        v4 a;
        float l = 0.0f, r = 0.0f;
        if (((i + odd) & 1) == 0) {
            x += 2;
            l = x[0] * e->up0[0];
            r = x[1] * e->up0[1];
            t = e->up0 + 2;
        } else {
            t = e->up1;
        }
        a = LD4(x + 2) * LD4(t) + LD4(x + 6) * LD4(t + 4)
          + LD4(x + 10) * LD4(t + 8) + LD4(x + 14) * LD4(t + 12);
        out[2 * i] = l + a[0] + a[2];
        out[2 * i + 1] = r + a[1] + a[3];
    }
    memcpy(u->x, b + 2 * m, sizeof u->x);
}

/* Keep decaying recursions away from denormal numbers. */
static void flush_tiny(float *s, int n)
{
    int i;
    for (i = 0; i < n; i++)
        if (fabsf(s[i]) < 1e-15f) s[i] = 0.0f;
}

/* ------------------------------------------------------------------ */
/* Tube amplifier. */

#define TUBE_OFF 0x82cc50
#define TUBE_HASH 0xe5f87db2u
#define TUBE_N 32508
#define TUBE_ROW 1204
#define TUBE_X 1201
#define RECT_OFF 0x82c470
#define RECT_HASH 0x2ba478eau
#define RECT_N 501
#define RECT_BINS 1024

#define AMP_A 7.35294151
#define AMP_B 14.705883
#define AMP_C1 50000.0
#define AMP_C2 100000.0

typedef struct {
    float *tab;                 /* [x][plate2][plate1][y, i1, i2, 0] */
    float rect[RECT_N];

    /* Solver of the implicit supply equation. With p1 = a + b s, it reads
     * v + (b + 25) F(v) = 330 - a; the left side grows with v and is linear
     * between the nodes of F, so a direct lookup inverts it exactly. */
    float node[RECT_N], slope[RECT_N];
    uint16_t bin[RECT_BINS];
    float bin_scale;
    double k, kb, inv_kb, inv_det, gain_s;

    float hp_g, hp_a;

    double p1, p2, q1, q2;      /* states and their previous derivatives */
    float hp_x, hp_y;
} amp;

static int amp_setup(amp *m, double fs)
{
    double k = 2.0 * fs, det = (k + AMP_A) * (k + AMP_B) - AMP_A * AMP_B;
    double g, width = 1e9, t = tan(PI * 25.0 / fs);
    int i, j;
    m->k = k;
    m->kb = k + AMP_B;
    m->inv_kb = 1.0 / m->kb;
    m->inv_det = 1.0 / det;
    m->gain_s = m->kb * AMP_C1 / det;
    g = m->gain_s + 25.0;
    for (i = 0; i < RECT_N; i++)
        m->node[i] = (float)(490.0 * i / (RECT_N - 1) + g * m->rect[i]);
    for (i = 0; i < RECT_N - 1; i++) {
        double d = (double)m->node[i + 1] - m->node[i];
        if (d < width) width = d;
        if (d <= 0.0) return -1;
        m->slope[i] = (float)((m->rect[i + 1] - m->rect[i]) / d);
    }
    /* Bins narrower than any interval hold one node at most. */
    width *= 0.99;
    if ((m->node[RECT_N - 1] - m->node[0]) / width >= RECT_BINS - 1) return -1;
    m->bin_scale = (float)(1.0 / width);
    for (i = j = 0; i < RECT_BINS; i++) {
        while (j < RECT_N - 2 && m->node[j + 1] <= m->node[0] + i * width) j++;
        m->bin[i] = (uint16_t)j;
    }
    m->hp_g = (float)(1.0 / (1.0 + t));
    m->hp_a = (float)((1.0 - t) / (1.0 + t));
    return 0;
}

static void amp_reset(amp *m)
{
    m->p1 = 300.0;
    m->p2 = 270.0;
    m->q1 = -AMP_A * 30.0 - AMP_C1 * 0.035;
    m->q2 = AMP_B * 30.0 - AMP_C2 * 0.004;
    m->hp_x = m->hp_y = 0.0f;
}

/* In place: tube input in, high-passed plate signal out. */
static void amp_run(amp *m, float *x, int n)
{
    const float x0 = -99.9979935f, xs = 1200.0f / (99.9930573f + 99.9979935f);
    const float *node = m->node;
    const float lo = node[0], hi = node[RECT_N - 1];
    double p1 = m->p1, p2 = m->p2, q1 = m->q1, q2 = m->q2;
    float hx = m->hp_x, hy = m->hp_y;
    int i;
    for (i = 0; i < n; i++) {
        float u = (x[i] - x0) * xs, f1 = (float)p1, f2 = (float)p2, c, s;
        const float *r;
        v4 fx, a0, a1, a2, a3, o;
        double r1, r2, a, d;
        int k;

        u = u > 0.0f ? u : 0.0f;
        u = u < 1200.0f ? u : 1200.0f;
        k = (int)u;
        if (k > TUBE_X - 2) k = TUBE_X - 2;
        r = m->tab + 36 * k;
        fx = dup4(u - (float)k);

        f1 = f1 < 220.0f ? 220.0f : f1 > 380.0f ? 380.0f : f1;
        f2 = f2 < 15.0f ? 15.0f : f2 > 380.0f ? 380.0f : f2;
        if (f1 >= 305.0f) { r += 4; f1 = (f1 - 305.0f) * (1.0f / 75.0f); }
        else f1 = (f1 - 220.0f) * (1.0f / 85.0f);
        if (f2 >= 280.0f) { r += 12; f2 = (f2 - 280.0f) * (1.0f / 100.0f); }
        else f2 = (f2 - 15.0f) * (1.0f / 265.0f);

        a0 = LD4(r);      a0 += fx * (LD4(r + 36) - a0);
        a1 = LD4(r + 4);  a1 += fx * (LD4(r + 40) - a1);
        a2 = LD4(r + 12); a2 += fx * (LD4(r + 48) - a2);
        a3 = LD4(r + 16); a3 += fx * (LD4(r + 52) - a3);
        a0 += dup4(f1) * (a1 - a0);
        a2 += dup4(f1) * (a3 - a2);
        o = a0 + dup4(f2) * (a2 - a0);

        /* Trapezoidal step; r1 leaves out the implicit current s. */
        d = AMP_C1 * o[1];
        a = AMP_C2 * o[2];
        r1 = m->k * p1 + q1 - d;
        r2 = m->k * p2 + q2 - a;
        p1 = (m->kb * r1 + AMP_A * r2) * m->inv_det;
        c = (float)(330.0 - p1);
        c = c > lo ? c : lo;
        c = c < hi ? c : hi;
        k = m->bin[(int)((c - lo) * m->bin_scale)];
        k += (k < RECT_N - 2) & (c >= node[k + 1]);
        s = m->rect[k] + (c - node[k]) * m->slope[k];
        p1 += m->gain_s * s;
        p2 = (r2 + AMP_B * p1) * m->inv_kb;
        q1 = -AMP_A * (p1 - p2) - d + AMP_C1 * s;
        q2 = AMP_B * (p1 - p2) - a;

        hy = m->hp_g * (o[0] - hx) + m->hp_a * hy;
        hx = o[0];
        x[i] = hy;
    }
    m->p1 = p1; m->p2 = p2; m->q1 = q1; m->q2 = q2;
    m->hp_x = hx;
    m->hp_y = fabsf(hy) < 1e-15f ? 0.0f : hy;
}

/* ------------------------------------------------------------------ */
/* Effect. */

enum { G_DRIVE, G_POST, G_BASS, G_TREBLE, G_CROSS, G_COUNT };

#define RAMP SP_FX_BLOCK    /* gains reach a new value in 64 frames */

typedef struct {
    int ok_data, ok;
    int16_t *wav_t, *wav_b;     /* responses as read, [angle][L, R][1024] */
    fft_tab fft;
    ell_tab ell;
    float wtab[WTAB + 2];
    amp amp;
    rotor treble, bass;

    ell_down d1, d2;
    ell_up u1, u2;
    int phase;                  /* frame count modulo 4 */

    int fresh;                  /* nothing processed since the reset */
    int speed;
    float gain[G_COUNT], target[G_COUNT], step[G_COUNT];
    int ramp;
} rotary;

static const float k_def[4] = {64, 64, 64, 1};
static const float k_slew[4] = {0.0002f, 0.0002f, 0.0002f, -1.0f};
static const char *const k_pname[4] = {"Drive", "Balance", "Stereo", "Speed"};
static const char *const k_units[4] = {"", "", "", ""};

static float knob(float p)
{
    return p >= 0.99609375f ? 1.0f : p > 0.0f ? p : 0.0f;
}

static int speed_index(float p)
{
    int i = (int)floorf(128.0f * p + 0.5f);
    return i < 0 ? 0 : i > 2 ? 2 : i;
}

static float rot_law(int idx, float p)
{
    return idx == 3 ? (float)speed_index(p) : 10.0f * knob(p);
}

/* Reads one set of responses; returns the number of files found. */
static int load_set(const rotor_def *d, int16_t *wav)
{
    char name[64];
    size_t n = strlen(d->dir);
    int a, c, found = 0;
    memcpy(name, d->dir, n);
    for (a = 0; a < d->nang; a++)
        for (c = 0; c < 2; c++) {
            char *q = name + n;
            *q++ = '/';
            *q++ = (char)('0' + (a + 1) / 10);
            *q++ = (char)('0' + (a + 1) % 10);
            *q++ = c ? 'R' : 'L';
            memcpy(q, ".wav", 5);
            found += wav_load(name, wav + (size_t)(2 * a + c) * WAV_MAX) == 0;
        }
    return found;
}

static int load_tubes(amp *m)
{
    float *raw = malloc(TUBE_N * sizeof *raw);
    int x, c, l, q, ret = -1;
    m->tab = calloc(TUBE_X * 36, sizeof *m->tab);
    if (raw && m->tab
        && fmt_st3_vpa_f32(TUBE_OFF, TUBE_HASH, raw, TUBE_N) == 0
        && fmt_st3_vpa_f32(RECT_OFF, RECT_HASH, m->rect, RECT_N) == 0) {
        for (x = 0; x < TUBE_X; x++)
            for (c = 0; c < 3; c++)
                for (l = 0; l < 3; l++)
                    for (q = 0; q < 3; q++)
                        m->tab[36 * x + 12 * c + 4 * l + q] =
                            raw[(9 * q + 3 * c + l) * TUBE_ROW + x];
        ret = 0;
    }
    free(raw);
    return ret;
}

static void rot_set_params(void *p, const float *v, uint32_t changed);

static void *rot_create(void)
{
    rotary *st = calloc(1, sizeof *st);
    float p[4];
    int i;
    if (!st) return NULL;
    fft_init(&st->fft);
    ell_init(&st->ell);
    for (i = 0; i <= WTAB + 1; i++) {
        double z = PI / 2 + PI * (i < WTAB ? i : WTAB) / WTAB;
        st->wtab[i] = (float)(0.5 * (1.0 - sin(sin(z) * (PI / 2))));
    }
    if (load_tubes(&st->amp) == 0) {
        pthread_mutex_lock(&g_wav_lock);
        if (!g_wav_t) g_wav_t = malloc((size_t)k_treble.nang * 2 * WAV_MAX * sizeof(int16_t));
        if (!g_wav_b) g_wav_b = malloc((size_t)k_bass.nang * 2 * WAV_MAX * sizeof(int16_t));
        /* nothing found: the next instance tries again */
        if (g_wav_n <= 0 && g_wav_t && g_wav_b)
            g_wav_n = load_set(&k_treble, g_wav_t) + load_set(&k_bass, g_wav_b);
        st->ok_data = g_wav_n > 0;
        st->wav_t = g_wav_t;
        st->wav_b = g_wav_b;
        pthread_mutex_unlock(&g_wav_lock);
    }
    st->fresh = 1;
    for (i = 0; i < 4; i++) p[i] = k_def[i] / 128.0f;
    rot_set_params(st, p, 0xf);
    return st;
}

static void rot_destroy(void *p)
{
    rotary *st = p;
    if (!st) return;
    free(st->amp.tab);
    free(st->treble.kern);
    free(st->treble.hist);
    free(st->bass.kern);
    free(st->bass.hist);
    free(st);
}

static void rot_reset(void *p)
{
    rotary *st = p;
    if (!st->ok) return;
    amp_reset(&st->amp);
    rotor_reset(&st->treble);
    rotor_reset(&st->bass);
    memset(&st->d1, 0, sizeof st->d1);
    memset(&st->d2, 0, sizeof st->d2);
    memset(&st->u1, 0, sizeof st->u1);
    memset(&st->u2, 0, sizeof st->u2);
    st->phase = 0;
    st->fresh = 1;
}

static void rot_setup(void *p, float fs, uint32_t mode)
{
    rotary *st = p;
    (void)mode;                 /* no tempo sync */
    st->ok = 0;
    if (!st->ok_data || !(fs >= 8000.0f)) return;
    if (amp_setup(&st->amp, fs) != 0
        || rotor_setup(&st->treble, &k_treble, &st->fft, st->wtab, st->wav_t, fs) != 0
        || rotor_setup(&st->bass, &k_bass, &st->fft, st->wtab, st->wav_b, fs) != 0)
        return;
    st->ok = 1;
    rot_reset(st);
}

static void rot_set_params(void *p, const float *v, uint32_t changed)
{
    rotary *st = p;
    int i;
    if (changed & 1u) {
        float d = powf(10.0f, (24.0f * knob(v[0]) - 6.0f) / 20.0f);
        float post = 0.5f / (d < 2.0f ? d : 0.2f * d + 1.6f);
        /* 0.5: mono sum; 50 dB(0.8): tube input; 0.1 dB(-0.4935): output */
        st->target[G_DRIVE] = 0.5f * d * 50.0f * 1.09647820f;
        st->target[G_POST] = post * 0.1f * powf(10.0f, -0.493497849f / 20.0f);
    }
    if (changed & 2u) {
        float k = knob(v[1]), b = k > 0.0f ? powf(k, 0.17f) : 0.0f;
        st->target[G_BASS] = sqrtf(b < 1.0f ? 1.0f - b : 0.0f);
        st->target[G_TREBLE] = sqrtf(b);
    }
    if (changed & 4u) st->target[G_CROSS] = 1.0f - 2.0f * knob(v[2]);
    if (changed & 7u) {
        for (i = 0; i < G_COUNT; i++)
            st->step[i] = (st->target[i] - st->gain[i]) * (1.0f / RAMP);
        st->ramp = RAMP;
    }
    if (changed & 8u) {
        int s = speed_index(v[3]);
        if (s != st->speed) {
            st->speed = s;
            if (st->ok && !st->fresh) {
                rotor_speed(&st->treble, s);
                rotor_speed(&st->bass, s);
            }
        }
    }
}

/* Gains of the next n frames. The ramp avoids steps when a knob turns. */
static void fill_gains(rotary *st, float g[G_COUNT][SP_FX_BLOCK], int n)
{
    int i, j, m = st->ramp < n ? st->ramp : n;
    for (i = 0; i < G_COUNT; i++) {
        float a = st->gain[i], d = st->step[i];
        for (j = 0; j < m; j++) g[i][j] = a + d * (float)(j + 1);
        a = st->ramp <= n ? st->target[i] : a + d * (float)m;
        for (; j < n; j++) g[i][j] = a;
        st->gain[i] = a;
    }
    st->ramp -= m;
}

static void rot_process(void *p, float *lr, int frames)
{
    rotary *st = p;
    float g[G_COUNT][SP_FX_BLOCK];
    float x[SP_FX_BLOCK], half[SP_FX_BLOCK / 2 + 1], low[SP_FX_BLOCK / 4 + 1];
    float ylow[2 * (SP_FX_BLOCK / 4 + 1)], yhalf[2 * (SP_FX_BLOCK / 2 + 1)];
    float bass[2 * SP_FX_BLOCK], treble[2 * SP_FX_BLOCK];
    int i, nh, nl, odd1, odd2;

    if (!st->ok || frames <= 0) return;
    if (st->fresh) {
        st->fresh = 0;
        memcpy(st->gain, st->target, sizeof st->gain);
        st->ramp = 0;
        rotor_start(&st->treble, st->speed);
        rotor_start(&st->bass, st->speed);
    }
    fill_gains(st, g, frames);

    for (i = 0; i < frames; i++) x[i] = (lr[2 * i] + lr[2 * i + 1]) * g[G_DRIVE][i];
    amp_run(&st->amp, x, frames);
    for (i = 0; i < frames; i++) x[i] *= g[G_POST][i];

    rotor_run(&st->treble, x, treble, frames);

    odd1 = st->phase & 1;                   /* parity of the first frame */
    odd2 = ((st->phase + odd1) >> 1) & 1;   /* and of the first one kept */
    nh = ell_down_run(&st->ell, &st->d1, x, half, frames, odd1);
    nl = nh ? ell_down_run(&st->ell, &st->d2, half, low, nh, odd2) : 0;
    if (nl) rotor_run(&st->bass, low, ylow, nl);
    if (nh) ell_up_run(&st->ell, &st->u2, ylow, yhalf, nh, odd2);
    ell_up_run(&st->ell, &st->u1, yhalf, bass, frames, odd1);
    st->phase = (st->phase + frames) & 3;
    flush_tiny(st->d1.s, 8);
    flush_tiny(st->d2.s, 8);
    flush_tiny(st->u1.s, 16);
    flush_tiny(st->u2.s, 16);

    for (i = 0; i < frames; i++) {
        float l = g[G_BASS][i] * bass[2 * i] + g[G_TREBLE][i] * treble[2 * i];
        float r = g[G_BASS][i] * bass[2 * i + 1] + g[G_TREBLE][i] * treble[2 * i + 1];
        lr[2 * i] = l + g[G_CROSS][i] * r;
        lr[2 * i + 1] = r + g[G_CROSS][i] * l;
    }
}

const sp_fx_vt sp_fx_leslie147 = {
    0x4f6, "Rotary", 4,
    k_def, k_slew, k_pname, k_units,
    rot_create, rot_destroy, rot_setup, rot_reset, rot_set_params,
    NULL, rot_process, rot_law
};
