/* sp_fx_auto_pan.c - Auto Pan (effect id 0x4b6).
 *
 * Clean-room: handoff/specs_pub/0x4b6_auto_pan.md only (recipe section 12).
 * Triangle counter in frames sweeps an equal-power pan table (L^2+R^2 = 2,
 * centre 1/1); the gains are ramped linearly over each block. Depth == 0
 * switches to level-follow mode (width follows the mean |L| of the previous
 * block, as the original). 100 % wet, no delay.
 */
#include <math.h>
#include <stdlib.h>

#include "sp_dsp.h"
#include "sp_fx.h"

typedef struct {
    float fs;
    float spb;       /* B = fs*60/BPM (no factor 2, recipe 7) */
    float F;         /* beats per sweep */
    float Fk;        /* F from the Speed knob */
    float div;       /* ST3 tempo division in beats, 0 = none */
    int P;           /* sweep length in frames */
    int dir;         /* 1 = rising */
    int cnt;
    float W;         /* half width in index units */
    int automode;
    float gL, gR;
    float acc;       /* sum |L| of the previous block */
} pan_t;

static const float k_def[2] = {127, 26};
static const char *const k_name[2] = {"Depth", "Speed"};
static const char *const k_unit[2] = {"", "Hz"};

static void pan_table(int i, float *L, float *R)
{
    if (i <= 64) {
        *R = (float)i / 64.0f;
        *L = sqrtf(2.0f - *R * *R);
    } else {
        *L = (float)(127 - i) / 64.0f;
        *R = sqrtf(2.0f - *L * *L);
    }
}

static void pan_period(pan_t *a)
{
    a->P = (int)(a->spb * a->F);
    if (a->P < 1) a->P = 1;
}

/* LFO step of n frames, new gains (spec section 4). */
static void pan_lfo(pan_t *a, int n)
{
    int c, i;
    float p;
    if (a->dir == 1) {
        c = a->cnt + n;
        if (c > a->P) {
            c = 2 * a->P - c;
            a->dir = 1 - a->dir;
        }
    } else {
        c = a->cnt - n;
        if (c < 0) {
            c = -c;
            a->dir = 1;
        }
    }
    a->cnt = c;
    if (a->automode) {
        float lvl = n > 0 ? (a->acc / (float)(2 * n)) * 128.0f : -1.0f;
        if (lvl > a->W) a->W = lvl;
        else a->W *= 0.98f;
        a->acc = 0.0f;
    }
    p = (2.0f * ((float)a->cnt / (float)a->P) - 1.0f) * a->W;
    i = (int)lrintf(p) + 64;
    if (i < 0) i = 0;
    if (i > 127) i = 127;
    pan_table(i, &a->gL, &a->gR);
}

static void *pan_create(void)
{
    pan_t *a = (pan_t *)calloc(1, sizeof *a);
    if (!a) return NULL;
    a->fs = 44100.0f;
    a->spb = 22050.0f;
    a->F = a->Fk = 1.0f;
    a->gL = a->gR = 1.0f;
    pan_period(a);
    return a;
}

static void pan_destroy(void *st)
{
    free(st);
}

static void pan_setup(void *st, float fs, uint32_t mode)
{
    pan_t *a = (pan_t *)st;
    a->fs = fs;
    a->div = sp_fx_div_beats(mode);   /* sweep = division */
    a->F = a->div > 0.0f ? a->div : a->Fk;
    pan_period(a);
}

static void pan_reset(void *st)
{
    pan_t *a = (pan_t *)st;
    a->acc = 0.0f;
    a->dir = 1;
    a->cnt = a->P / 2;
    pan_lfo(a, 0);
}

static void pan_set_params(void *st, const float *p, uint32_t changed)
{
    pan_t *a = (pan_t *)st;
    if (changed & 1u) {
        if (p[0] == 0.0f) {
            a->W = 0.0f;
            a->automode = 1;
        } else {
            a->automode = 0;
            a->W = p[0] * 64.0f;
        }
    }
    if (changed & 2u) {
        a->Fk = 0.11f * (float)pow(7.0, 1.42 * (1.0 - p[1]));
        a->F = a->div > 0.0f ? a->div : a->Fk;
        pan_period(a);
    }
}

static void pan_set_tempo(void *st, float spb)
{
    pan_t *a = (pan_t *)st;
    a->spb = spb;
    pan_period(a);
}

static void pan_process(void *st, float *lr, int frames)
{
    pan_t *a = (pan_t *)st;
    float gL0 = a->gL, gR0 = a->gR, dL, dR;
    int k;
    pan_lfo(a, frames);
    dL = (a->gL - gL0) / (float)frames;
    dR = (a->gR - gR0) / (float)frames;
    for (k = 0; k < frames; k++) {
        float l = lr[2 * k];
        a->acc += fabsf(l);                /* left channel only (anomaly 13) */
        lr[2 * k] = l * gL0;
        lr[2 * k + 1] *= gR0;
        gL0 += dL;
        gR0 += dR;
    }
}

static float pan_law(int idx, float p)
{
    if (idx == 0) return (float)(int)(p * 100.0f);
    if (idx == 1) return 1.1f * powf(7.0f, 1.42f * p);   /* sweeps per second, display */
    return p;
}

const sp_fx_vt sp_fx_auto_pan = {
    0x4b6, "Auto Pan", 2, k_def, NULL, k_name, k_unit,
    pan_create, pan_destroy, pan_setup, pan_reset, pan_set_params,
    pan_set_tempo, pan_process, pan_law,
};
