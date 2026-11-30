/* sp_fx_stereo_chorus.c - Stereo Chorus (effect id 0x4bb), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4bb_stereo_chorus.md only (recipe section 8).
 * One modulated delay voice per channel, sine LFO (unipolar, delay never
 * below the 1 ms base), phases 0 / 0.25, no feedback; LFO stepped once per
 * 64-frame block (audible rate 2*rate, kept as the original).
 * out = wet*Level + dry*(1-Level).
 */
#include <math.h>
#include <stdlib.h>

#include "sp_dsp.h"
#include "sp_fx.h"

typedef struct {
    float fs;
    float depth;         /* samples */
    float rate;          /* 0.08*10^(2*raw1) */
    float dry;           /* 1 - raw2 */
    sp_modvoice_t v[2];
} cho_t;

static const float k_def[3] = {127, 36, 64};
static const char *const k_name[3] = {"Depth", "Rate", "Level"};
static const char *const k_unit[3] = {"%", "Hz", "%"};

static void cho_mod(cho_t *c)
{
    sp_modvoice_set_mod(&c->v[0], SP_LFO_SINE, c->rate, c->depth);
    sp_modvoice_set_mod(&c->v[1], SP_LFO_SINE, c->rate, c->depth);
}

static void cho_voices(cho_t *c, float fs)
{
    int i;
    for (i = 0; i < 2; i++) {
        sp_modvoice_setup(&c->v[i], fs);     /* feedback 0 */
        sp_modvoice_set_base(&c->v[i], 0.001f);
    }
}

static void *cho_create(void)
{
    cho_t *c = (cho_t *)calloc(1, sizeof *c);
    if (!c) return NULL;
    c->fs = 44100.0f;
    c->rate = 0.8f;
    c->dry = 0.5f;
    cho_voices(c, c->fs);
    return c;
}

static void cho_destroy(void *st)
{
    free(st);
}

static void cho_setup(void *st, float fs, uint32_t mode)
{
    cho_t *c = (cho_t *)st;
    (void)mode;                       /* .sth mode word not read */
    c->fs = fs;
    cho_voices(c, fs);
    cho_mod(c);
}

static void cho_reset(void *st)
{
    cho_t *c = (cho_t *)st;
    sp_modvoice_reset(&c->v[0], 0.0f);
    sp_modvoice_reset(&c->v[1], 0.25f);
}

static void cho_set_params(void *st, const float *p, uint32_t changed)
{
    cho_t *c = (cho_t *)st;
    if (changed & 1u) c->depth = c->fs * p[0] * 0.006f;
    if (changed & 2u) c->rate = (float)pow(10.0, 2.0 * p[1]) * 0.08f;
    if (changed & 4u) c->dry = 1.0f - p[2];
    if (changed & 3u) cho_mod(c);
}

static void cho_process(void *st, float *lr, int frames)
{
    cho_t *c = (cho_t *)st;
    float in[2][SP_FX_BLOCK], wet[2][SP_FX_BLOCK];
    int i;
    for (i = 0; i < frames; i++) {
        in[0][i] = lr[2 * i];
        in[1][i] = lr[2 * i + 1];
    }
    sp_modvoice_process(&c->v[0], wet[0], in[0], frames);
    sp_modvoice_process(&c->v[1], wet[1], in[1], frames);
    for (i = 0; i < frames; i++) {
        float wl = wet[0][i], wr = wet[1][i];
        lr[2 * i] = wl + (in[0][i] - wl) * c->dry;
        lr[2 * i + 1] = wr + (in[1][i] - wr) * c->dry;
    }
}

static float cho_law(int idx, float p)
{
    switch (idx) {
    case 0: return (float)(int)(p * 100.0f);
    case 1: return (float)pow(10.0, 2.0 * p) * 0.08f;
    case 2: return (float)(int)(p * 100.0f);
    default: return p;
    }
}

const sp_fx_vt sp_fx_stereo_chorus = {
    0x4bb, "Stereo Chorus", 3, k_def, NULL, k_name, k_unit,
    cho_create, cho_destroy, cho_setup, cho_reset, cho_set_params,
    NULL, cho_process, cho_law,
};
