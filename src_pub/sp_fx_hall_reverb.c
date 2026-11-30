/* sp_fx_hall_reverb.c - Hall Reverb (effect id 0x4c5), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4c5_reverb_hall.md only.
 * Two crossed delay lines in a loop, two chains of four Schroeder all-passes
 * (diffusion, weighted output sum -0.15 / -0.353 / +0.618 / -0.671), a
 * one-pole damping low-pass per line, output taps +-0.1 at head 1200, then
 * out = (1 - L) * in + 0.6 * L * wet. No modulation, no DC blocker.
 * Stereo path only (the chain is always stereo).
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sp_dsp.h"
#include "sp_fx.h"

#define HALL_LINE 32768      /* lines of the original (& 0x7fff) */
#define HALL_TAP0 1200

typedef struct {
    float fs;
    float T, w, D, L, S;
    int have;                /* parameters seen once */
    uint32_t cap, mask;      /* line capacity (32768 up to 96 kHz) */
    float *line[2];
    uint32_t wr[2], rd, tap;
    sp_onepole_t damp[2];
    sp_allpass_t ap[8];
    float A[64], B[64], y[64];
} hall_t;

/* Defaults: T 2.717 s, Color 10.15 kHz, D 0.164, L 0.219, Size 2 (fiche
 * section 1); raw knobs derived from the laws [INFERE]. */
static const float k_def[5] = {88, 100, 21, 28, 64};
static const char *const k_name[5] = {"Time", "Color", "Density", "Level", "Size"};
static const char *const k_unit[5] = {"s", "Hz", "", "", ""};

/* All-pass sizes at 44100 / 48000 (bench, section 11) and c_k for the
 * other rates. */
static const int k_ap441[8] = {1126, 1449, 2156, 2392, 1126, 1611, 1920, 2670};
static const int k_ap480[8] = {1226, 1578, 2346, 2603, 1226, 1754, 2089, 2906};
static const double k_apc[8] = {0.02554, 0.03287, 0.04889, 0.05424,
                                0.02554, 0.03655, 0.04354, 0.06055};
/* Line write heads (Size > 0 / Size = 0), 44100 / 48000, and L_k seconds. */
static const int k_ln441[2][2] = {{14448, 14040}, {3612, 3510}};
static const int k_ln480[2][2] = {{15726, 15281}, {3931, 3820}};
static const double k_lnc[2] = {0.163810, 0.159184};

static int ap_size(float fs, int k)
{
    if (fs == 44100.0f) return k_ap441[k];
    if (fs == 48000.0f) return k_ap480[k];
    return (int)floor(fs * k_apc[k] + 0.5);   /* round(fs * c_k) [INFERE c_k] */
}

static uint32_t line_head(float fs, float S, int ch)
{
    int small = S < 1.0f;
    if (fs == 44100.0f) return (uint32_t)k_ln441[small][ch];
    if (fs == 48000.0f) return (uint32_t)k_ln480[small][ch];
    return (uint32_t)floor(k_lnc[ch] * S * fs + 0.5);
}

static void hall_free_mem(hall_t *h)
{
    int k;
    free(h->line[0]);
    free(h->line[1]);
    h->line[0] = h->line[1] = NULL;
    for (k = 0; k < 8; k++) sp_allpass_free(&h->ap[k]);
}

static void *hall_create(void)
{
    hall_t *h = (hall_t *)calloc(1, sizeof *h);
    int k;
    if (!h) return NULL;
    h->fs = 44100.0f;
    h->S = 2.0f;
    for (k = 0; k < 8; k++) sp_allpass_init(&h->ap[k], 1);
    sp_onepole_init(&h->damp[0], h->fs);
    sp_onepole_init(&h->damp[1], h->fs);
    return h;
}

static void hall_destroy(void *st)
{
    hall_t *h = (hall_t *)st;
    if (!h) return;
    hall_free_mem(h);
    free(h);
}

static void hall_setup(void *st, float fs, uint32_t mode)
{
    hall_t *h = (hall_t *)st;
    uint32_t need, cap = HALL_LINE;
    int k;
    (void)mode;
    h->fs = fs;
    /* Above 96 kHz the longest head exceeds 32768: grow the ring [INFERE]. */
    need = line_head(fs, 2.0f, 0) + HALL_TAP0 + 2;
    while (cap < need) cap <<= 1;
    if (cap != h->cap || !h->line[0] || !h->line[1]) {
        free(h->line[0]);
        free(h->line[1]);
        h->line[0] = (float *)calloc(cap, sizeof(float));
        h->line[1] = (float *)calloc(cap, sizeof(float));
        h->cap = (h->line[0] && h->line[1]) ? cap : 0;
        h->mask = h->cap ? cap - 1 : 0;
    }
    for (k = 0; k < 8; k++) sp_allpass_set_size(&h->ap[k], ap_size(fs, k));
    sp_onepole_set_fs(&h->damp[0], fs);
    sp_onepole_set_fs(&h->damp[1], fs);
}

static void hall_reset(void *st)
{
    hall_t *h = (hall_t *)st;
    int k;
    for (k = 0; k < 8; k++) sp_allpass_reset(&h->ap[k]);
    sp_onepole_reset(&h->damp[0]);
    sp_onepole_reset(&h->damp[1]);
    if (h->cap) {
        memset(h->line[0], 0, h->cap * sizeof(float));
        memset(h->line[1], 0, h->cap * sizeof(float));
    }
    h->wr[0] = line_head(h->fs, h->S, 0) & h->mask;
    h->wr[1] = line_head(h->fs, h->S, 1) & h->mask;
    h->rd = 0;
    h->tap = HALL_TAP0;
}

/* Section 4: damping filters and the 8 all-pass gains. */
static void hall_gains(hall_t *h)
{
    double alpha = pow(0.001, 0.3 / h->T) * (1.0 - 0.3 * h->D) * 0.2;
    double f[4];
    int k;
    f[0] = 0.35 * h->D + 0.16;
    f[1] = 0.37 * h->D + 0.16;
    f[2] = 0.36 + 0.2 * h->D;
    f[3] = 0.46 + 0.1 * h->D;
    sp_onepole_bilinear(&h->damp[0], 0.0f, (float)(alpha * h->w), 1.0f, h->w);
    sp_onepole_bilinear(&h->damp[1], 0.0f, (float)(alpha * h->w), 1.0f, h->w);
    for (k = 0; k < 8; k++) {
        double c = (double)h->ap[k].size / h->fs;   /* c_k = size / fs (bench) */
        h->ap[k].a = (float)(pow(0.001, c / (0.8 * h->T)) * f[k & 3]);
    }
}

static void hall_set_params(void *st, const float *p, uint32_t changed)
{
    hall_t *h = (hall_t *)st;
    if (changed & 1u) h->T = (float)(0.6 * pow(3.0, 2.0 * p[0]));
    if (changed & 2u) h->w = (float)(pow(2.0, 3.0 * p[1]) * 2000.0 * 2.0 * SP_PI);
    if (changed & 4u) h->D = p[2];
    if (changed & 8u) h->L = p[3];
    if (changed & 16u) {
        float S = p[4] > 0.0f ? 2.0f : 0.5f;   /* binary Size (anomaly 8.1) */
        if (S != h->S || !h->have) {
            h->S = S;
            hall_reset(h);                      /* vt9 + vt8 on a Size change */
        }
    }
    if (changed & 7u) hall_gains(h);
    h->have = 1;
}

static void hall_process(void *st, float *lr, int frames)
{
    hall_t *h = (hall_t *)st;
    const float wet = 0.6f * h->L, dry = 1.0f - h->L;
    uint32_t m = h->mask;
    float *lL = h->line[0], *lR = h->line[1];
    int i;
    if (!h->cap) return;
    /* 1. read the lines, inject the input */
    for (i = 0; i < frames; i++) {
        uint32_t p = (h->rd + (uint32_t)i) & m;
        h->A[i] = lR[p] - lL[p] + lr[2 * i];
        h->B[i] = lL[p] - lR[p] + lr[2 * i + 1];
    }
    h->rd = (h->rd + (uint32_t)frames) & m;
    /* 2-3. chain A into out L, write line L */
    {
        static const float wgt[4] = {-0.15f, -0.353f, 0.618f, -0.671f};
        float *src[2] = {h->A, h->B};
        int c, k;
        for (c = 0; c < 2; c++) {
            float acc[64];
            float *y = h->y;
            uint32_t w = h->wr[c];
            float *ln = h->line[c];
            sp_allpass_process(&h->ap[4 * c], y, src[c], frames);
            for (i = 0; i < frames; i++) acc[i] = wgt[0] * y[i];
            for (k = 1; k < 4; k++) {
                sp_allpass_process(&h->ap[4 * c + k], y, y, frames);
                for (i = 0; i < frames; i++) acc[i] += wgt[k] * y[i];
            }
            for (i = 0; i < frames; i++) ln[(w + (uint32_t)i) & m] = sp_onepole_tick(&h->damp[c], 0, y[i]);
            h->wr[c] = (w + (uint32_t)frames) & m;
            for (i = 0; i < frames; i++) {
                float t = ln[(h->tap + (uint32_t)i) & m];
                acc[i] += c ? -0.1f * t : 0.1f * t;
                lr[2 * i + c] = dry * lr[2 * i + c] + wet * acc[i];
            }
        }
    }
    h->tap = (h->tap + (uint32_t)frames) & m;
}

static float hall_law(int idx, float p)
{
    switch (idx) {
    case 0: return (float)(0.6 * pow(9.0, p));
    case 1: return (float)(2000.0 * pow(2.0, 3.0 * p));
    case 4: return p > 0.0f ? 2.0f : 0.5f;
    default: return p;
    }
}

const sp_fx_vt sp_fx_hall_reverb = {
    0x4c5, "Hall Reverb", 5, k_def, NULL, k_name, k_unit,
    hall_create, hall_destroy, hall_setup, hall_reset, hall_set_params,
    NULL, hall_process, hall_law,
};
