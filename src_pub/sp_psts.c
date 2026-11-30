/* sp_psts.c - SamplePanzer public edition, PS-TS / STRETCH reader (lot L4).
 *
 * Clean-room implementation of handoff/specs_pub/engine_psts.md. Laws cited
 * by section number; every port decision not in the spec is tagged [INFERE].
 */
#include "sp_psts.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define RING_MASK   (SP_PSTS_RING - 1)
#define ITER_MAX    4096          /* grains per run() call, safety bound [INFERE] */
#define GMIN        0.25f         /* lower grain step bound [INFERE guard] */
#define PER_MIN     2.0           /* shortest period accepted [INFERE guard] */
#define RATIO_MIN   (1.0f / 16.0f)
#define RATIO_MAXV  16.0f

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ---- record fields (2) ------------------------------------------------ */

static uint32_t rec_u(const sp_fx_record_t *r, uint64_t w)
{
    return (r && r->w && w < r->nwords) ? r->w[w] : 0u;
}

static float rec_f(const sp_fx_record_t *r, uint64_t w)
{
    union { uint32_t u; float f; } c;
    c.u = rec_u(r, w);
    return c.f;
}

int sp_psts_mode(const sp_fx_record_t *r, int c)
{
    uint32_t m;
    if (c < 0 || c > 1) return 0;
    m = rec_u(r, 10u + (uint32_t)c);              /* fx +0x28 / +0x2c, u32 */
    return (m == 1u || m == 2u) ? (int)m : 0;
}

void sp_psts_params(const sp_fx_record_t *r, int c, sp_psts_prm_t *o)
{
    uint64_t na = rec_u(r, 42u);                  /* fx +0xa8 */
    int32_t tempo = (int32_t)rec_u(r, 16u + (uint32_t)(c & 1));   /* fx +0x40+4c */
    memset(o, 0, sizeof *o);
    o->mode = sp_psts_mode(r, c);
    o->fshift = (float)(int32_t)rec_u(r, 14u) * 0.1f;            /* fx +0x38 */
    o->tempo = tempo > 0 ? tempo : 1000;
    o->cls = rec_f(r, 28u + 6u * na) > 0.5f ? 0 : 1;             /* fx +0x70+24na */
    o->freq = rec_f(r, 34u + 6u * na);                           /* fx +0x88+24na */
    o->corr = rec_f(r, 40u + 6u * na) * 0.01f;                   /* fx +0xa0+24na */
    if (!isfinite(o->freq)) o->freq = 0.0f;
    if (!isfinite(o->corr)) o->corr = 0.0f;
}

/* ---- small laws ---------------------------------------------------------- */

static float g_hann[SP_PSTS_HANN];
static int g_hann_ready;

static void hann_build(void)
{
    const double N = SP_PSTS_HANN;
    int i;
    if (g_hann_ready) return;
    for (i = 0; i < SP_PSTS_HANN; i++)
        g_hann[i] = (float)(0.5 + 0.5 * cos((2.0 * i - 1.0 - N) * N /
                                             ((N - 1.0) * (N + 2.0)) * M_PI));
    g_hann_ready = 1;
}

float sp_psts_hann(int i)
{
    hann_build();
    if (i < 0) i = 0;
    if (i >= SP_PSTS_HANN) i = SP_PSTS_HANN - 1;
    return g_hann[i];
}

float sp_psts_grain_step(float corr, float fshift, float inv)
{
    float x;
    if (corr == 1.0f && fshift == 0.0f) return 1.0f;
    x = corr >= 0.0f ? 1.0f - inv : -(1.0f / inv - inv);
    return (float)(exp2((double)fshift * (-1.0 / 12.0)) * (double)(x * corr + inv));
}

static double clampg(double g)
{
    if (!(g >= GMIN)) g = GMIN;                   /* also catches NaN */
    if (g > SP_PSTS_GMAX) g = SP_PSTS_GMAX;
    return g;
}

/* Keys cubic a = -1/2 (Catmull-Rom) [INFERE: standard form]. */
static inline float keys4(float x0, float x1, float x2, float x3, float t)
{
    return x1 + 0.5f * t * (x2 - x0 + t * (2.0f * x0 - 5.0f * x1 + 4.0f * x2 - x3
                                         + t * (3.0f * (x1 - x2) + x3 - x0)));
}

/* Source sample, float full scale 1.0; loop wrap; 0 outside (11). */
static inline float zsf(const sp_zone_t *z, int64_t i, int c)
{
    uint32_t nf = z->frames;
    if (i < 0) return 0.0f;
    if ((uint64_t)i >= nf) {
        if (z->loop_start == SP_NO_LOOP || z->loop_start >= nf) return 0.0f;
        i = (int64_t)z->loop_start + (i - (int64_t)z->loop_start) % (int64_t)(nf - z->loop_start);
    }
    return (float)(z->ch == 2 ? z->pcm[2 * i + c] : z->pcm[i]) * (1.0f / 32768.0f);
}

/* ---- overlap-add kernel (7, engine_voice.md 4.5) ----------------------- */

static void kern_reset(sp_psts_kern_t *k)
{
    memset(k->ring, 0, SP_PSTS_RING * sizeof *k->ring);
    k->pos = -1;                  /* pos 0 with frac -1 */
    k->frac = 0.0;
    k->wpos = 0;
    k->window = 0;
}

static void kern_prepare(sp_psts_kern_t *k, int n)
{
    k->window = k->pos + (int64_t)floor(k->frac + (double)n * k->rate) + 3;
}

static void kern_add(sp_psts_kern_t *k, const float *g, int cnt)
{
    int64_t start = k->wpos - cnt / 2, lo = k->pos - 1;
    int j = 0;
    if (start < lo) j = (int)(lo - start);        /* already consumed cells */
    for (; j < cnt; j++) {
        int64_t idx = start + j;
        if (idx >= lo + SP_PSTS_RING) break;
        k->ring[idx & RING_MASK] += g[j];
    }
    k->wpos += k->hop;
}

static void kern_produce(sp_psts_kern_t *k, float *out, int n)
{
    float *rg = k->ring;
    int i;
    for (i = 0; i < n; i++) {
        int64_t p = k->pos;
        double f;
        int64_t adv;
        out[i] = keys4(rg[(p - 1) & RING_MASK] + 1e-20f, rg[p & RING_MASK] + 1e-20f,
                       rg[(p + 1) & RING_MASK] + 1e-20f, rg[(p + 2) & RING_MASK] + 1e-20f,
                       (float)k->frac);
        f = k->frac + k->rate;
        adv = (int64_t)floor(f);
        if (adv > 0) {
            int64_t c, m = adv < SP_PSTS_RING ? adv : SP_PSTS_RING;
            for (c = 0; c < m; c++) rg[(p - 1 + c) & RING_MASK] = 0.0f;   /* read cells cleared */
            k->pos += adv;
        }
        k->frac = f - (double)adv;
    }
}

/* ---- segmenter (7) ------------------------------------------------------- */

void sp_psts_seg_init(sp_psts_seg_t *s, float *ring, double r)
{
    memset(s, 0, sizeof *s);
    s->k.ring = ring;
    kern_reset(&s->k);
    s->P = s->Po = 200.0;
    s->t = s->g = 1.0;
    s->r = r;
    s->x = 200.0;
    s->k.hop = 200;
    s->k.rate = r;
    s->lastR = -1e300;
}

void sp_psts_seg_set_hop(sp_psts_seg_t *s, double x)
{
    long n;
    if (!(x > 0.0)) x = 1.0;
    n = lrint(x);
    if (n < 1) n = 1;                             /* port guard (11) */
    s->x = x;
    s->k.hop = (int)n;
    s->k.rate = (double)n / x * s->r;
}

void sp_psts_seg_set_period(sp_psts_seg_t *s, double per)
{
    if (!(per >= PER_MIN)) per = PER_MIN;
    if (per > SP_PSTS_PMAX) per = SP_PSTS_PMAX;
    if (per != s->P) {
        s->L = s->maxend;
        s->Po = s->P;
        s->P = per;
    }
}

void sp_psts_seg_seek(sp_psts_seg_t *s, double pos)
{
    s->p = s->L = s->maxend = pos;
    s->Po = s->P;
    s->lastR = -1e300;
    s->tail = 0;
    kern_reset(&s->k);
}

/* Hann-windowed grain: cubic read from R over span at source step 1/g. */
static void grain(const sp_zone_t *z, int c, double R, double step, int cnt, float *out)
{
    int i;
    double hs = (double)SP_PSTS_HANN / (double)cnt;
    hann_build();
    for (i = 0; i < cnt; i++) {
        double u = R + (double)i * step;
        double fl = floor(u);
        int64_t i0 = (int64_t)fl;
        float t = (float)(u - fl);
        float y = keys4(zsf(z, i0 - 1, c), zsf(z, i0, c), zsf(z, i0 + 1, c), zsf(z, i0 + 2, c), t);
        int w = (int)((double)i * hs);
        out[i] = y * g_hann[w < SP_PSTS_HANN ? w : SP_PSTS_HANN - 1];
    }
}

double sp_psts_seg_run(sp_psts_seg_t *s, const sp_zone_t *z, int c,
                       float *scratch, float *out, int n)
{
    int it;
    kern_prepare(&s->k, n);
    for (it = 0; it < ITER_MAX; it++) {
        double R, span, b, kk;
        int cnt;
        if (s->p <= s->L) {
            kk = rint((s->L - s->p) / s->Po);
            b = s->L - kk * s->Po;
            R = b - s->Po;
            span = (b != s->L) ? 2.0 * s->Po : s->P + s->Po;
        } else {
            kk = rint((s->p - s->L) / s->P);
            b = kk * s->P + s->L;
            if (b == s->L) {
                R = b - s->Po;
                span = s->Po + s->P;
            } else {
                R = b - s->P;
                span = 2.0 * s->P;
            }
        }
        if (R + span > s->maxend) s->maxend = R + span;
        cnt = (int)(span * s->g);
        if (cnt < 1) cnt = 1;
        if (cnt > SP_PSTS_GRAIN) cnt = SP_PSTS_GRAIN;  /* port guard [INFERE] */
        if (s->k.wpos - cnt / 2 > s->k.window) break;  /* kernel full: produce */
        s->lastR = R;
        if (R < (double)z->frames || (z->loop_start != SP_NO_LOOP && z->loop_start < z->frames)) {
            grain(z, c, R, span / (double)cnt, cnt, scratch);
            s->tail = s->k.wpos - cnt / 2 + cnt;
            kern_add(&s->k, scratch, cnt);
        } else {
            s->k.wpos += s->k.hop;                /* silent grain past the end (11) */
        }
        s->p += s->x / s->t;
    }
    kern_produce(&s->k, out, n);
    return s->lastR;
}

/* ---- FFT (port: complex radix-2, double) -------------------------------- */

static void fft(double *re, double *im, int n, int inv)
{
    int i, j, len;
    for (i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            double t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (len = 2; len <= n; len <<= 1) {
        double a = (inv ? 2.0 : -2.0) * M_PI / (double)len;
        double wr = cos(a), wi = sin(a);
        for (i = 0; i < n; i += len) {
            double cr = 1.0, ci = 0.0;
            for (j = 0; j < len / 2; j++) {
                int u = i + j, v = i + j + len / 2;
                double xr = re[v] * cr - im[v] * ci, xi = re[v] * ci + im[v] * cr;
                double nr;
                re[v] = re[u] - xr; im[v] = im[u] - xi;
                re[u] += xr; im[u] += xi;
                nr = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = nr;
            }
        }
    }
}

static int pow2_ceil(double x)
{
    int n = 1;
    while ((double)n < x && n < (1 << 20)) n <<= 1;
    return n;
}

/* Autocorrelation of one Welch-windowed frame starting at pos (8.1/8.2).
 * cutbin > 0 zeroes the power above that bin (class B low-pass).
 * Result: ac[0..nlag-1]. */
static void frame_ac(const sp_zone_t *z, int c, int64_t pos, int N, int cutbin,
                     double *re, double *im, double *ac, int nlag)
{
    int i;
    double h = (double)N * 0.5;
    for (i = 0; i < N; i++) {
        double q = ((double)i - h) / (h + 1.0);
        re[i] = (double)zsf(z, pos + i, c) * (1.0 - q * q);
        im[i] = 0.0;
    }
    /* frames past a non-looped end read as 0: zsf already does it (11) */
    fft(re, im, N, 0);
    for (i = 0; i < N; i++) {
        re[i] = re[i] * re[i] + im[i] * im[i];
        im[i] = 0.0;
    }
    if (cutbin > 0)
        for (i = cutbin; i <= N - cutbin; i++) re[i] = 0.0;
    fft(re, im, N, 1);
    for (i = 0; i < nlag; i++) ac[i] = re[i];
}

static double parab(const double *a, int i, int n)
{
    double d;
    if (i < 1 || i >= n - 1) return (double)i;
    d = a[i - 1] - 2.0 * a[i] + a[i + 1];
    if (d == 0.0 || !isfinite(d)) return (double)i;
    d = (double)i + 0.5 * (a[i - 1] - a[i + 1]) / d;
    return isfinite(d) ? d : (double)i;
}

static int is_peak(const double *a, int i)
{
    return a[i] > a[i - 1] && a[i] >= a[i + 1];
}

/* Class B (8.2). */
static int build_b(sp_psts_map_t *m, const sp_zone_t *z)
{
    double rate = (double)z->rate;
    int N = pow2_ceil(2.0 * rate / 30.0), half = N / 2;
    int cut = (int)((double)N / (rate * 0.5) * 1600.0);
    int cutbin = (cut - 1) / 2;                   /* NR a[cut] -> bin [INFERE] */
    int n = (int)(((uint64_t)z->frames + (uint64_t)N - 1) / (uint64_t)N), c, i, f;
    double *re, *im, *ac, *S;
    if (n < 1) n = 1;
    m->nfft = N;
    m->hop = N;
    m->n = n;
    m->pt = (sp_psts_pt_t *)calloc((size_t)n * (size_t)m->nch, sizeof *m->pt);
    re = (double *)malloc((size_t)N * sizeof *re);
    im = (double *)malloc((size_t)N * sizeof *im);
    S = (double *)malloc((size_t)half * sizeof *S);
    ac = (double *)malloc((size_t)n * (size_t)half * sizeof *ac);
    if (!m->pt || !re || !im || !S || !ac) {
        free(re); free(im); free(S); free(ac);
        return -1;
    }
    if (cutbin < 1) cutbin = 1;
    for (c = 0; c < m->nch; c++) {
        double mx = 0.0;
        int l0 = -1, last = -1, any = 0;
        memset(S, 0, (size_t)half * sizeof *S);
        for (f = 0; f < n; f++) {
            double *a = ac + (size_t)f * (size_t)half;
            frame_ac(z, c, (int64_t)f * N, N, cutbin, re, im, a, half);
            for (i = 0; i < half; i++) S[i] += a[i];
        }
        /* peaks of S from lag 35, middle of a plateau */
        for (i = 35; i < half - 1; i++) {
            int e = i;
            if (!(S[i] > S[i - 1])) continue;
            while (e + 1 < half - 1 && S[e + 1] == S[i]) e++;
            if (e + 1 < half && S[e + 1] < S[i]) {
                int pk = (i + e) / 2;
                if (!any || S[pk] > mx) mx = S[pk];
                any = 1;
            }
            i = e;
        }
        if (any) {
            for (i = 35; i < half - 1; i++) {
                int e = i;
                if (!(S[i] > S[i - 1])) continue;
                while (e + 1 < half - 1 && S[e + 1] == S[i]) e++;
                if (e + 1 < half && S[e + 1] < S[i]) {
                    int pk = (i + e) / 2;
                    last = pk;
                    if (l0 < 0 && S[pk] > 0.89 * mx) l0 = pk;
                }
                i = e;
            }
            if (l0 < 0) l0 = last;
        }
        for (f = 0; f < n; f++) {
            sp_psts_pt_t *pt = &m->pt[(size_t)f * (size_t)m->nch + (size_t)c];
            const double *a = ac + (size_t)f * (size_t)half;
            int best = -1, bd = 0;
            if (!any) {
                pt->per = 100.0f;
                pt->clar = 0.0f;
                continue;
            }
            for (i = 1; i < half - 1; i++) {
                int d;
                if (!is_peak(a, i)) continue;
                d = abs(i - l0);
                if (best < 0 || d < bd) { best = i; bd = d; }   /* tie -> earlier */
            }
            pt->per = (float)(best < 0 ? (double)l0 : parab(a, best, half));
            pt->clar = 1.0f;
        }
    }
    free(re); free(im); free(S); free(ac);
    return 0;
}

/* Class A (8.1). */
static int build_a(sp_psts_map_t *m, const sp_zone_t *z)
{
    double rate = (double)z->rate;
    int N = pow2_ceil(2.0 * rate / 40.0), half = N / 2, hop = N / 4;
    int n = (int)(z->frames / (uint32_t)hop) + 1, f, i, s, nsg = 0;
    double *re, *im, *a;
    double *per, *clar;
    int *sg0, *sg1;
    m->nfft = N;
    m->hop = hop;
    m->n = n;
    m->pt = (sp_psts_pt_t *)calloc((size_t)n * (size_t)m->nch, sizeof *m->pt);
    re = (double *)malloc((size_t)N * sizeof *re);
    im = (double *)malloc((size_t)N * sizeof *im);
    a = (double *)malloc((size_t)(half + 1) * sizeof *a);
    per = (double *)malloc((size_t)n * sizeof *per);
    clar = (double *)malloc((size_t)n * sizeof *clar);
    sg0 = (int *)malloc((size_t)n * sizeof *sg0);
    sg1 = (int *)malloc((size_t)n * sizeof *sg1);
    if (!m->pt || !re || !im || !a || !per || !clar || !sg0 || !sg1) {
        free(re); free(im); free(a); free(per); free(clar); free(sg0); free(sg1);
        return -1;
    }
    /* analysis on channel 0; stereo right = left (8.1) */
    for (f = 0; f < n; f++) {
        double mx = 0.0;
        int any = 0, pk = -1, last = -1;
        frame_ac(z, 0, (int64_t)f * hop, N, 0, re, im, a, half + 1);
        for (i = 2; i < half; i++)
            if (is_peak(a, i) && (!any || a[i] > mx)) { mx = a[i]; any = 1; }
        if (any)
            for (i = 2; i < half; i++)
                if (is_peak(a, i)) {
                    last = i;
                    if (pk < 0 && a[i] > 0.9 * mx) pk = i;
                }
        if (pk < 0) pk = last;
        per[f] = pk < 0 ? 100.0 : parab(a, pk, half + 1);
        clar[f] = (any && a[0] > 0.0) ? mx / a[0] : 0.0;
    }
    if (n > 2) {
        per[0] = per[1] = per[2];
        clar[0] = clar[1] = clar[2];
    }
    /* voiced segments (8.1, S1853) */
    for (f = 0; f < n; f++) {
        int v = clar[f] > 0.67 && per[f] > rate * 0.0005 && per[f] < rate * 0.05;
        if (!v) continue;
        if (nsg > 0 && sg1[nsg - 1] == f - 1 &&
            fabs(per[f] - per[f - 1]) / per[f - 1] < 0.18) {
            sg1[nsg - 1] = f;
        } else {
            sg0[nsg] = sg1[nsg] = f;
            nsg++;
        }
    }
    if (nsg > 0) {
        for (f = 0; f < sg0[0]; f++) per[f] = per[sg0[0]];
        for (s = 1; s < nsg; s++) {
            int e = sg1[s - 1], b = sg0[s];
            double x[4], y[4];
            int k, j;
            x[0] = e - 1; x[1] = e; x[2] = b; x[3] = b + 1;
            for (k = 0; k < 4; k++) {
                int q = (int)x[k];
                if (q < 0) q = 0;
                if (q >= n) q = n - 1;
                y[k] = per[q];
            }
            for (f = e + 1; f < b; f++) {
                double acc = 0.0;
                for (k = 0; k < 4; k++) {
                    double l = 1.0;
                    for (j = 0; j < 4; j++)
                        if (j != k) l *= ((double)f - x[j]) / (x[k] - x[j]);
                    acc += l * y[k];
                }
                per[f] = acc;
            }
        }
        for (f = sg1[nsg - 1] + 1; f < n; f++) per[f] = per[sg1[nsg - 1]];   /* [INFERE] */
        for (f = 0; f < n; f++) clar[f] = 1.0;
    }
    for (f = 0; f < n; f++)
        for (i = 0; i < m->nch; i++) {
            sp_psts_pt_t *pt = &m->pt[(size_t)f * (size_t)m->nch + (size_t)i];
            pt->per = isfinite(per[f]) ? (float)per[f] : 100.0f;
            pt->clar = (float)clar[f];
        }
    free(re); free(im); free(a); free(per); free(clar); free(sg0); free(sg1);
    return 0;
}

int sp_psts_map_build(sp_psts_map_t *m, const sp_zone_t *z, int cls)
{
    int rc;
    memset(m, 0, sizeof *m);
    if (!z || !z->pcm || z->frames == 0 || z->rate == 0 || (z->ch != 1 && z->ch != 2))
        return -1;
    hann_build();
    m->cls = cls ? 1 : 0;
    m->nch = (int)z->ch;
    m->frames = z->frames;
    m->loop_start = z->loop_start;
    rc = m->cls ? build_b(m, z) : build_a(m, z);
    if (rc) sp_psts_map_free(m);
    return rc;
}

void sp_psts_map_free(sp_psts_map_t *m)
{
    if (!m) return;
    free(m->pt);
    memset(m, 0, sizeof *m);
}

sp_psts_pt_t sp_psts_map_at(const sp_psts_map_t *m, double pos, int c)
{
    sp_psts_pt_t z = {100.0f, 0.0f};
    long idx;
    if (!m || !m->pt || m->n < 1) return z;
    if (c >= m->nch) c = m->nch - 1;
    if (!(pos >= 0.0)) pos = 0.0;
    if (pos >= (double)m->frames) {               /* into the loop, else end [INFERE for B] */
        if (m->loop_start != SP_NO_LOOP && m->loop_start < m->frames)
            pos = (double)m->loop_start + fmod(pos - (double)m->loop_start,
                                               (double)(m->frames - m->loop_start));
        else
            pos = (double)m->frames - 1.0;
    }
    if (m->cls)
        idx = (long)(pos / (double)m->nfft);
    else
        idx = pos <= (double)(m->nfft / 2) ? 0 : lrint((pos - (double)(m->nfft / 2)) / (double)m->hop);
    if (idx < 0) idx = 0;
    if (idx >= m->n) idx = m->n - 1;
    return m->pt[(size_t)idx * (size_t)m->nch + (size_t)c];
}

/* ---- bank ---------------------------------------------------------------- */

struct sp_psts_bank {
    const sp_preset_t *p;
    float fs;
    int nvoice;
    int need[2];                  /* segmenters reserved per voice for reader 0/1 */
    int pervoice;
    sp_psts_seg_t *seg;
    float *ring;
    float *scratch;
    sp_psts_map_t *map;           /* 2 * nzone: [zone * 2 + cls] */
    size_t bytes;
};

static const sp_fx_record_t *layer_rec(const sp_preset_t *p, const sp_layer_t *l)
{
    if (!p->fxrec || l->fx_index >= p->nfxrec) return NULL;
    return &p->fxrec[l->fx_index];
}

sp_psts_bank_t *sp_psts_bank_create(const sp_preset_t *p, int nvoice, float fs)
{
    sp_psts_bank_t *b;
    uint32_t li;
    int c, any = 0, i, nseg;
    if (!p || !p->layers || !p->zones || nvoice < 1) return NULL;
    b = (sp_psts_bank_t *)calloc(1, sizeof *b);
    if (!b) return NULL;
    b->p = p;
    b->fs = fs > 0.0f ? fs : 44100.0f;
    b->nvoice = nvoice;
    b->bytes = sizeof *b;
    b->map = (sp_psts_map_t *)calloc((size_t)p->nzone * 2u, sizeof *b->map);
    if (!b->map) goto fail;
    b->bytes += (size_t)p->nzone * 2u * sizeof *b->map;
    hann_build();
    for (li = 0; li < p->nlayer; li++) {
        const sp_layer_t *l = &p->layers[li];
        const sp_fx_record_t *r = layer_rec(p, l);
        for (c = 0; c < SP_LAYER_CH && (uint32_t)c < l->nch; c++) {
            sp_psts_prm_t prm;
            unsigned s;
            sp_psts_params(r, c, &prm);
            if (!prm.mode) continue;
            for (s = 0; s < SP_SPLITS; s++) {
                const sp_zone_t *z = sp_layer_zone(p, l, (unsigned)c, s);
                size_t zi;
                if (!z || !z->pcm || z->frames == 0 || (z->ch != 1 && z->ch != 2)) continue;
                any = 1;
                if ((int)z->ch > b->need[c]) b->need[c] = (int)z->ch;
                if (prm.mode != 2) continue;
                zi = (size_t)(z - p->zones) * 2u + (size_t)prm.cls;
                if (b->map[zi].pt) continue;
                if (sp_psts_map_build(&b->map[zi], z, prm.cls) == 0)
                    b->bytes += (size_t)b->map[zi].n * (size_t)b->map[zi].nch * sizeof(sp_psts_pt_t);
            }
        }
    }
    if (!any) goto fail;
    b->pervoice = b->need[0] + b->need[1];
    nseg = b->pervoice * nvoice;
    b->seg = (sp_psts_seg_t *)calloc((size_t)nseg, sizeof *b->seg);
    b->ring = (float *)calloc((size_t)nseg * SP_PSTS_RING, sizeof *b->ring);
    b->scratch = (float *)calloc(SP_PSTS_GRAIN, sizeof *b->scratch);
    if (!b->seg || !b->ring || !b->scratch) goto fail;
    b->bytes += (size_t)nseg * (sizeof *b->seg + SP_PSTS_RING * sizeof(float))
                + SP_PSTS_GRAIN * sizeof(float);
    for (i = 0; i < nseg; i++)
        sp_psts_seg_init(&b->seg[i], b->ring + (size_t)i * SP_PSTS_RING, 1.0);
    return b;
fail:
    sp_psts_bank_free(b);
    return NULL;
}

void sp_psts_bank_free(sp_psts_bank_t *b)
{
    uint32_t i;
    if (!b) return;
    if (b->map && b->p)
        for (i = 0; i < b->p->nzone * 2u; i++) sp_psts_map_free(&b->map[i]);
    free(b->map);
    free(b->seg);
    free(b->ring);
    free(b->scratch);
    free(b);
}

size_t sp_psts_bank_bytes(const sp_psts_bank_t *b)
{
    return b ? b->bytes : 0;
}

/* ---- reader -------------------------------------------------------------- */

static int per_ok(float per, float zr)
{
    return per > zr / 1200.0f && per < zr / 30.0f;
}

int sp_psts_start(sp_psts_bank_t *b, sp_psts_rd_t *rd, int voice, int reader,
                  const sp_zone_t *z, const sp_psts_prm_t *prm, float fs)
{
    int c, base;
    memset(rd, 0, sizeof *rd);
    if (!b || !prm || !prm->mode || !z || !z->pcm || z->frames == 0) return 0;
    if (voice < 0 || voice >= b->nvoice || reader < 0 || reader > 1) return 0;
    if ((int)z->ch > b->need[reader] || (z->ch != 1 && z->ch != 2)) return 0;
    if (z < b->p->zones || z >= b->p->zones + b->p->nzone) return 0;
    if (prm->mode == 2) {
        const sp_psts_map_t *m = &b->map[(size_t)(z - b->p->zones) * 2u + (size_t)prm->cls];
        if (!m->pt) return 0;                     /* no map: PCM fallback (5) */
        rd->map = m;
    }
    base = voice * b->pervoice + (reader ? b->need[0] : 0);
    rd->mode = prm->mode;
    rd->nseg = (int)z->ch;
    rd->z = z;
    rd->zr = (float)z->rate;
    rd->inv = 1.0f;
    rd->corr = prm->corr;
    rd->fshift = prm->fshift;
    rd->freq = SP_PSTS_FREQ0;
    /* PART SYNC scales the stretch tempo only, not the pitch (engine_psts.md 3) */
    rd->t = (float)(1.0 / ((double)prm->tempo * (double)0.001f * (double)(prm->sync > 0.0f ? prm->sync : 1.0f)));
    for (c = 0; c < rd->nseg; c++) {
        sp_psts_seg_t *s = &b->seg[base + c];
        rd->seg[c] = s;
        s->r = (double)rd->zr / (double)(fs > 0.0f ? fs : b->fs);
        s->t = rd->t;
        if (prm->mode == 2) {
            sp_psts_pt_t pt = sp_psts_map_at(rd->map, 0.0, c);   /* start at 0 (11) */
            if (pt.clar > SP_PSTS_CLAR) sp_psts_seg_set_period(s, pt.per);
            sp_psts_seg_set_hop(s, s->P);
        } else {
            double per = (double)rd->zr / (double)SP_PSTS_FREQ0;
            sp_psts_seg_set_period(s, per);
            sp_psts_seg_set_hop(s, per);          /* inv = 1 */
        }
        sp_psts_seg_seek(s, 0.0);
    }
    /* mode 1 frequency of the record, applied from the first block (6) */
    if (prm->mode == 1 && prm->freq > 0.0f) rd->freq = prm->freq;
    return 1;
}

int sp_psts_render(sp_psts_bank_t *b, sp_psts_rd_t *rd, float ratio,
                   float *yl, float *yr, int n)
{
    const sp_zone_t *z = rd->z;
    float inv;
    int c, done = 1;
    if (!b || !rd->mode || !z || rd->ended) {
        memset(yl, 0, (size_t)n * sizeof *yl);
        memset(yr, 0, (size_t)n * sizeof *yr);
        return rd->ended ? -1 : 0;
    }
    if (!(ratio >= RATIO_MIN)) ratio = RATIO_MIN;
    if (ratio > RATIO_MAXV) ratio = RATIO_MAXV;
    inv = (float)(1.0 / (double)ratio);
    rd->inv = inv;
    if (rd->mode == 2) {
        double g = clampg(sp_psts_grain_step(rd->corr, rd->fshift, inv));
        sp_psts_pt_t pt[2];
        int voiced = 1;
        for (c = 0; c < rd->nseg; c++) {
            rd->seg[c]->g = g;
            pt[c] = sp_psts_map_at(rd->map, rd->seg[0]->p, c);
            if (!(pt[c].clar > SP_PSTS_CLAR && per_ok(pt[c].per, rd->zr))) voiced = 0;
        }
        for (c = 0; c < rd->nseg; c++) {
            sp_psts_seg_t *s = rd->seg[c];
            if (voiced) {
                sp_psts_seg_set_period(s, pt[c].per);
                sp_psts_seg_set_hop(s, (double)inv * s->P);
            } else {
                sp_psts_seg_set_hop(s, s->P);
            }
            s->t = rd->t;
        }
    } else {
        double per = (double)rd->zr / (double)rd->freq;
        double g = clampg(inv);
        for (c = 0; c < rd->nseg; c++) {
            sp_psts_seg_t *s = rd->seg[c];
            sp_psts_seg_set_period(s, per);                 /* set_freq */
            sp_psts_seg_set_hop(s, (double)inv * s->P);
            s->g = g;                                       /* set_inv */
            sp_psts_seg_set_hop(s, (double)inv * s->P);
            s->t = rd->t;
        }
    }
    sp_psts_seg_run(rd->seg[0], z, 0, b->scratch, yl, n);
    if (rd->nseg == 2) sp_psts_seg_run(rd->seg[1], z, 1, b->scratch, yr, n);
    else memcpy(yr, yl, (size_t)n * sizeof *yr);
    /* end of a non-looped zone: every segmenter is past the end by more than
     * two periods and the ring tail has been read [INFERE] */
    if (z->loop_start == SP_NO_LOOP || z->loop_start >= z->frames) {
        for (c = 0; c < rd->nseg; c++) {
            const sp_psts_seg_t *s = rd->seg[c];
            if (s->p < (double)z->frames + 2.0 * s->P || s->k.pos <= s->tail + 2) done = 0;
        }
        if (done) rd->ended = 1;
    }
    return rd->ended ? -1 : 0;
}
