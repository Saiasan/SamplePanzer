/* sp_fx_plate_reverb.c - Plate Reverb (effect id 0x4c4), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4c4_reverb_plate.md, sections 5 and 6
 * (they replace sections 2-4 where they disagree).
 * Mono input L+R -> 4 Schroeder diffusers -> two crossed halves (figure of
 * eight): e_h = x + G * O(other half); AP1 g 0.7 in place in line A (read
 * head modulated by +-1 sample steps), Color one-pole low-pass, AP2 g 0.5 in
 * place in line B. Output = signed taps of the 4 lines, DC blocker,
 * out = (1 - L) * in + 0.1 * L * wet.
 * The CSR sub-network (0x4ef) is not part of this lot (bypassed).
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sp_dsp.h"
#include "sp_fx.h"

#define PL_LINE 32768
#define PL_NTAP 7
#define PL_STEP 1600         /* modulation period: 1600 + 1 samples */

/* Head set, distances in samples from the write position (section 5). */
typedef struct {
    int dif[4];              /* diffusers */
    int d1[2], d2[2];        /* AP1 / AP2 per half */
    int rj[2];               /* rj[h]: O of half h feeds the other half */
    int ls;                  /* low-pass read shift */
    int ta[2][3];            /* line A taps, per output channel */
    int tb[2][4];            /* line B taps (distance on the AP1 stream) */
} pl_heads_t;

/* Tap halves and signs (section 5, identical for both sets). */
static const int k_ta_h[2][3] = {{1, 0, 1}, {0, 1, 0}};
static const float k_ta_s[2][3] = {{1, -1, 1}, {1, -1, 1}};
static const int k_tb_h[2][4] = {{1, 1, 0, 0}, {1, 0, 0, 1}};
static const float k_tb_s[2][4] = {{1, -1, -1, -1}, {-1, 1, -1, -1}};

/* [set][fs 44100 / 48000] */
static const pl_heads_t k_heads[2][2] = {
    {   /* normal set */
        {{158, 210, 409, 560}, {998, 1343}, {2663, 3931}, {12094, 10921}, 17,
         {{1840, 3646, 5848}, {1222, 3116, 6069}},
         {{7968, 8090, 7853, 11818}, {6812, 8138, 10277, 10426}}},
        {{172, 228, 446, 610}, {1085, 1463}, {2899, 4279}, {13164, 11886}, 19,
         {{2002, 3967, 6365}, {1330, 3392, 6604}},
         {{8672, 8805, 8548, 12863}, {7413, 8859, 11187, 11347}}},
    },
    {   /* reduced set (Size 0) */
        {{158, 210, 409, 560}, {498, 671}, {1331, 1967}, {6046, 5457}, 8,
         {{917, 1823, 2951}, {611, 1556, 3035}},
         {{3981, 4041, 3927, 5908}, {3402, 4068, 5139, 5210}}},
        {{172, 228, 446, 610}, {541, 732}, {1449, 2141}, {6582, 5939}, 9,
         {{999, 1983, 3213}, {665, 1695, 3302}},
         {{4332, 4397, 4275, 6431}, {3702, 4430, 5595, 5670}}},
    },
};

typedef struct {
    float fs;
    int have, small;
    float G, r, r1m, dens, L;     /* float32 storage of the laws */
    pl_heads_t h;
    uint32_t cap, mask, n;
    float *A[2], *B[2];
    int roff;                     /* AP1 read head offset (modulation) */
    int cnt, pas, dir;            /* dir 0 = up */
    float lp[2];
    float dcx[2], dcy[2], dcr, dcg;
    sp_allpass_t dif[4];
    float x[SP_FX_BLOCK];
} plate_t;

static const float k_def[5] = {64, 64, 64, 34, 64};
static const float k_slew[5] = {SP_DEFAULT_SLEW, SP_DEFAULT_SLEW, -1.0f, SP_DEFAULT_SLEW, -1.0f};
static const char *const k_name[5] = {"Time", "Color", "Density", "Level", "Size"};
static const char *const k_unit[5] = {"s", "Hz", "", "", ""};

/* Heads for the current fs: measured at 44100 / 48000, else the 48000
 * values scaled by fs / 48000 [INFERE: the t intervals are not in the
 * public fiche]. */
static void pl_heads(plate_t *p)
{
    const int *src;
    int *dst = (int *)&p->h, i, nint = (int)(sizeof(pl_heads_t) / sizeof(int));
    if (p->fs == 44100.0f) { p->h = k_heads[p->small][0]; return; }
    src = (const int *)&k_heads[p->small][1];
    for (i = 0; i < nint; i++) dst[i] = (int)floor(src[i] * (double)p->fs / 48000.0 + 0.5);
}

static void pl_free(plate_t *p)
{
    int h;
    for (h = 0; h < 2; h++) {
        free(p->A[h]);
        free(p->B[h]);
        p->A[h] = p->B[h] = NULL;
    }
    p->cap = 0;
}

static void *plate_create(void)
{
    plate_t *p = (plate_t *)calloc(1, sizeof *p);
    int k;
    if (!p) return NULL;
    p->fs = 44100.0f;
    for (k = 0; k < 4; k++) sp_allpass_init(&p->dif[k], 1);
    return p;
}

static void plate_destroy(void *st)
{
    plate_t *p = (plate_t *)st;
    int k;
    if (!p) return;
    pl_free(p);
    for (k = 0; k < 4; k++) sp_allpass_free(&p->dif[k]);
    free(p);
}

/* Lines and diffusers for fs and the Size set, then a full clear. */
static void plate_build(plate_t *p)
{
    uint32_t cap = PL_LINE, need;
    int k, h, big = 0;
    pl_heads(p);
    for (h = 0; h < 2; h++) {
        if (p->h.rj[h] > big) big = p->h.rj[h];
        for (k = 0; k < 4; k++) if (p->h.tb[h][k] > big) big = p->h.tb[h][k];
        for (k = 0; k < 3; k++) if (p->h.ta[h][k] > big) big = p->h.ta[h][k];
    }
    need = (uint32_t)big + 64;   /* + modulation range */
    while (cap < need) cap <<= 1;   /* above 96 kHz only [INFERE] */
    if (cap != p->cap || !p->A[0]) {
        pl_free(p);
        for (h = 0; h < 2; h++) {
            p->A[h] = (float *)calloc(cap, sizeof(float));
            p->B[h] = (float *)calloc(cap, sizeof(float));
        }
        if (p->A[0] && p->A[1] && p->B[0] && p->B[1]) {
            p->cap = cap;
            p->mask = cap - 1;
        } else {
            pl_free(p);
        }
    }
    for (k = 0; k < 4; k++) sp_allpass_set_size(&p->dif[k], p->h.dif[k]);
    p->dcr = (float)exp(-2.0 * SP_PI * 60.0 / p->fs);
    p->dcg = (1.0f + p->dcr) * 0.5f;
}

static void plate_clear(plate_t *p)
{
    int h, k;
    for (h = 0; h < 2 && p->cap; h++) {
        memset(p->A[h], 0, p->cap * sizeof(float));
        memset(p->B[h], 0, p->cap * sizeof(float));
    }
    for (k = 0; k < 4; k++) sp_allpass_reset(&p->dif[k]);
    p->n = 0;
    p->roff = 0;
    p->cnt = 0;
    p->pas = 16;
    p->dir = 0;
    p->lp[0] = p->lp[1] = 0.0f;
    p->dcx[0] = p->dcx[1] = p->dcy[0] = p->dcy[1] = 0.0f;
}

static void plate_dens(plate_t *p)
{
    double a = 0.6 * p->dens + 0.3;
    p->dif[0].a = p->dif[1].a = (float)(a * 0.75);
    p->dif[2].a = p->dif[3].a = (float)(a * 0.625);
}

static void plate_setup(void *st, float fs, uint32_t mode)
{
    plate_t *p = (plate_t *)st;
    (void)mode;
    p->fs = fs;
    plate_build(p);
    plate_dens(p);
}

static void plate_reset(void *st) { plate_clear((plate_t *)st); }

static void plate_set_params(void *st, const float *v, uint32_t changed)
{
    plate_t *p = (plate_t *)st;
    if (changed & 1u) {
        double T = 0.8 * pow(3.0, 2.6 * v[0]);
        p->G = (float)pow(0.001, 0.3 / (double)(float)T);
    }
    if (changed & 2u) {
        double c = cos(pow(2.0, 3.0 * v[1]) * 2000.0 / p->fs * 3.1415);
        double y = (c - 1.4142) * 2.41429281;
        double r = -y - sqrt(y * y - 1.0);
        p->r = (float)r;
        p->r1m = (float)(1.0 - r);
    }
    if (changed & 4u) {
        p->dens = v[2];
        plate_dens(p);
    }
    if (changed & 8u) p->L = v[3];
    if (changed & 16u) {
        int small = (int)(v[4] * 128.0f) == 0;
        if (small != p->small || !p->have) {
            p->small = small;
            plate_build(p);            /* a set change clears everything */
            plate_dens(p);
            plate_clear(p);
        }
    }
    p->have = 1;
}

static void plate_process(void *st, float *lr, int frames)
{
    plate_t *p = (plate_t *)st;
    const uint32_t m = p->mask;
    const pl_heads_t *H = &p->h;
    const float wet = 0.1f * p->L, dry = 1.0f - p->L;
    const float G = p->G, r = p->r, r1m = p->r1m;
    int i, h, c, k;
    if (!p->cap) return;
    if (frames > SP_FX_BLOCK) frames = SP_FX_BLOCK;
    for (i = 0; i < frames; i++) p->x[i] = lr[2 * i] + lr[2 * i + 1];
    for (k = 0; k < 4; k++) sp_allpass_process(&p->dif[k], p->x, p->x, frames);
    for (i = 0; i < frames; i++) {
        const uint32_t n = p->n;
        double e[2];
        int step = 0;
        float o[2];
        /* 1. feedback, read before any write of this sample */
        e[0] = (double)p->x[i] + (double)G * p->B[1][(n - (uint32_t)H->rj[1]) & m];
        e[1] = (double)p->x[i] + (double)G * p->B[0][(n - (uint32_t)H->rj[0]) & m];
        /* 2. AP1 of both halves, with the modulation step (6.4) */
        if (p->cnt < PL_STEP) {
            p->cnt++;
        } else {
            p->cnt = 0;
            step = 1;
            if (++p->pas > 32) {
                p->pas = 0;
                p->dir ^= 1;
            }
        }
        if (step && !p->dir) p->roff++;
        else if (step) p->roff--;
        for (h = 0; h < 2; h++) {
            float *A = p->A[h];
            uint32_t w = n & m, rd = (n - (uint32_t)H->d1[h] + (uint32_t)p->roff) & m;
            if (!step) {
                A[rd] = (float)(A[rd] - 0.7f * e[h]);
            } else if (!p->dir) {
                uint32_t r0 = (rd - 1u) & m;
                A[r0] = (float)(A[r0] - 0.7f * e[h]);
                A[rd] = (float)(A[rd] - 0.7f * e[h]);
            }
            A[w] = (float)(A[rd] * 0.7f + e[h]);
        }
        /* 3. Color low-pass then AP2, both halves */
        for (h = 0; h < 2; h++) {
            float *B = p->B[h];
            float s = (float)((double)p->lp[h] * r + (double)p->A[h][(n - (uint32_t)(H->d1[h] + H->ls)) & m] * r1m);
            uint32_t r2 = (n - (uint32_t)H->d2[h]) & m;
            float O;
            p->lp[h] = sp_flush(s);
            O = (float)(B[r2] + 0.5f * s);
            B[r2] = O;
            B[n & m] = (float)(s - 0.5f * O);
        }
        /* 4. output taps */
        for (c = 0; c < 2; c++) {
            double acc = 0.0, y;
            for (k = 0; k < 3; k++)
                acc += k_ta_s[c][k] * p->A[k_ta_h[c][k]][(n - (uint32_t)H->ta[c][k]) & m];
            for (k = 0; k < 4; k++)   /* B read at L - LS [INFERE, see hand-over] */
                acc += k_tb_s[c][k] * p->B[k_tb_h[c][k]][(n - (uint32_t)(H->tb[c][k] - H->ls)) & m];
            y = (double)p->dcg * (acc - p->dcx[c]) + (double)p->dcr * p->dcy[c];
            p->dcx[c] = (float)acc;
            p->dcy[c] = sp_flush((float)y);
            o[c] = (float)y;
        }
        lr[2 * i] = dry * lr[2 * i] + wet * o[0];
        lr[2 * i + 1] = dry * lr[2 * i + 1] + wet * o[1];
        /* 5. all heads advance */
        p->n = (n + 1u) & m;
    }
}

static float plate_law(int idx, float v)
{
    switch (idx) {
    case 0: return (float)(0.8 * pow(3.0, 2.6 * v));
    case 1: return (float)(2000.0 * pow(2.0, 3.0 * v));
    case 4: return (int)(v * 128.0f) == 0 ? 0.0f : 1.0f;
    default: return v;
    }
}

const sp_fx_vt sp_fx_plate_reverb = {
    0x4c4, "Plate Reverb", 5, k_def, k_slew, k_name, k_unit,
    plate_create, plate_destroy, plate_setup, plate_reset, plate_set_params,
    NULL, plate_process, plate_law,
};
