/* sp_fx_crusher.c - Crusher (effect id 0x4ee), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4ee_crusher.md.
 * Bit reduction (mask on a 16-bit code), decimation by zero insertion,
 * then two second-order low-pass sections in series. 100 % wet.
 * Kept anomaly: y < 1e-20 -> 0 without absolute value (the negative half
 * wave of the quantised signal is zeroed).
 */
#include <math.h>
#include <stdlib.h>

#include "sp_dsp.h"
#include "sp_fx.h"

typedef struct {
    float b0, b1, b2, a1, a2;
    float x1, x2, y1, y2;
} cr_bq_t;

typedef struct {
    float fs;
    int D, ctr[2];
    unsigned mask;
    float gin, gout, reso, cut;
    cr_bq_t A[2], B[2];
} cr_t;

static const float k_def[6] = {12, 4, 95, 58, 105, 9};
static const float k_slew[6] = {-1.0f, -1.0f, 0.0002f, 0.0002f, 0.0002f, 0.0002f};
static const char *const k_name[6] = {"Resolution", "Decimation", "Gain", "Output", "Cutoff", "Reso"};
static const char *const k_unit[6] = {"bit", "", "dB", "dB", "", ""};

static float cr_tick(cr_bq_t *q, float x)
{
    float y = q->b2 * q->x2 + q->b0 * x;
    y = y + q->b1 * q->x1;
    y = y - q->a1 * q->y1;
    y = y - q->a2 * q->y2;
    y = sp_flush(y);
    q->x2 = q->x1;
    q->x1 = x;
    q->y2 = q->y1;
    q->y1 = y;
    return y;
}

static void cr_design(cr_t *c)
{
    double w = (c->cut * (double)c->fs * 0.5 + 100.0) / c->fs * (double)3.14f;
    float k = (float)(tan(w) * c->fs * (double)0.318471313f * (double)6.28f);
    float inv = (float)(1.0 / k);
    sp_biquad_t t;
    int ch, j;
    sp_biquad_init(&t, c->fs);
    sp_biquad_bilinear(&t, 0.0f, 0.0f, k, inv, 2.0f * c->reso, k);
    for (ch = 0; ch < 2; ch++) {
        cr_bq_t *q[2];
        q[0] = &c->A[ch];
        q[1] = &c->B[ch];
        for (j = 0; j < 2; j++) {
            q[j]->b0 = t.b0;
            q[j]->b1 = t.b1;
            q[j]->b2 = t.b2;
            q[j]->a1 = t.a1;
            q[j]->a2 = t.a2;
        }
    }
}

static void *cr_create(void)
{
    cr_t *c = (cr_t *)calloc(1, sizeof *c);
    if (!c) return NULL;
    c->fs = 44100.0f;
    c->D = 1;
    c->mask = 0xffffu;
    c->reso = 0.7f;
    c->cut = 0.5f;
    c->gin = c->gout = 1.0f;
    cr_design(c);
    return c;
}

static void cr_destroy(void *st) { free(st); }

static void cr_setup(void *st, float fs, uint32_t mode)
{
    cr_t *c = (cr_t *)st;
    (void)mode;
    c->fs = fs;
    cr_design(c);
}

static void cr_reset(void *st)
{
    cr_t *c = (cr_t *)st;
    int ch;
    for (ch = 0; ch < 2; ch++) {
        c->A[ch].x1 = c->A[ch].x2 = c->A[ch].y1 = c->A[ch].y2 = 0.0f;
        c->B[ch].x1 = c->B[ch].x2 = c->B[ch].y1 = c->B[ch].y2 = 0.0f;
    }
}

static float cr_gain(float p) { return (float)pow(10.0, (p - 0.5) * 80.0 * (double)0.05f); }

static float cr_law(int idx, float p)
{
    switch (idx) {
    case 0: return (float)(3 - (int)((double)p * (double)-13.2f)); /* bits kept */
    case 1: return (float)(int)(p * 50.0f + 1.0f);                 /* decimation factor */
    case 2:
    case 3: return (p - 0.5f) * 80.0f;                             /* dB */
    default: return p;
    }
}

static void cr_set_params(void *st, const float *p, uint32_t changed)
{
    cr_t *c = (cr_t *)st;
    int redo = 0;
    if (changed & 1u) {
        int ip = (int)((double)p[0] * (double)-13.2f);
        int sh = 16 - (3 - ip);
        if (sh < 0) sh = 0;
        if (sh > 16) sh = 16;
        c->mask = (0xffffu >> sh) << sh;
    }
    if (changed & 2u) {
        int d = (int)(p[1] * 50.0f + 1.0f);
        if (d != c->D) c->ctr[0] = c->ctr[1] = 0;
        c->D = d < 1 ? 1 : d;
    }
    if (changed & 4u) c->gin = cr_gain(p[2]);
    if (changed & 8u) c->gout = cr_gain(p[3]);
    if (changed & 16u) {
        c->cut = (float)pow(p[4], 4.0);
        redo = 1;
    }
    if (changed & 32u) {
        double v = pow(p[5], 0.25);
        c->reso = (float)(1.0 - ((double)0.78f * v + (double)0.21f) * v);
        redo = 1;
    }
    if (redo) cr_design(c);
}

static void cr_set_tempo(void *st, float spb) { (void)st; (void)spb; }

static void cr_process(void *st, float *lr, int frames)
{
    cr_t *c = (cr_t *)st;
    int i, ch;
    for (i = 0; i < frames; i++) {
        for (ch = 0; ch < 2; ch++) {
            float x = lr[2 * i + ch], y = 0.0f;
            c->ctr[ch] += 1;
            if (c->ctr[ch] >= c->D) {
                float v = x * c->gin;
                unsigned q;
                if (v > 1.0f) v = 1.0f;
                if (v < -1.0f) v = -1.0f;
                q = (unsigned)(int)(((double)v + 1.0) * 0.5 * 65535.0) & c->mask;
                y = (float)(((double)q - 32767.0) * (double)3.05185094e-05f * c->gout);
                c->ctr[ch] = 0;
                if (y < 1e-20f) y = 0.0f; /* original has no fabs here (kept) */
            }
            lr[2 * i + ch] = cr_tick(&c->B[ch], cr_tick(&c->A[ch], y));
        }
    }
}

const sp_fx_vt sp_fx_crusher = {
    0x4ee, "Crusher", 6, k_def, k_slew, k_name, k_unit,
    cr_create, cr_destroy, cr_setup, cr_reset, cr_set_params,
    cr_set_tempo, cr_process, cr_law,
};
