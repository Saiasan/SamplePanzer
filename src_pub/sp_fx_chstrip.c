/* sp_fx_chstrip.c - Channel Strip (effect id 0x4c7), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4c7_channel_strip.md.
 * Chain: feed-forward compressor (if Comp > 0) -> 70 Hz / 10 kHz shelves
 * -> bell -> output gain. The compressor runs at block scale: detector
 * 1/(1+det) (exact division; the original may use a 12-bit reciprocal,
 * declared deviation -118 dB), attack 5 ms / release 200 ms follower, then a
 * first-order bilinear smoother (H = 200 / (s + 200)).
 */
#include <math.h>
#include <stdlib.h>

#include "sp_dsp.h"
#include "sp_fx.h"

typedef struct {
    float fs;
    float H, M, F, L, gain;
    int comp;
    float g1, mk;
    float att, rel, st;
    float sb0, sb1, sa1, sx1, sy1; /* mono smoother */
    float env[SP_FX_BLOCK];
    sp_biquad_t shelf, bell;
} cs_t;

static const float k_def[6] = {64, 64, 64, 64, 0, 64};
static const float k_slew[6] = {0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f};
static const char *const k_name[6] = {"High Gain", "Mid Gain", "Mid Freq", "Low Gain", "Comp", "Gain"};
static const char *const k_unit[6] = {"dB", "dB", "Hz", "dB", "dB", "dB"};

static float cs_law(int idx, float p)
{
    switch (idx) {
    case 0:
    case 1:
    case 3:
    case 5: return (float)((p - 0.5) * 2.0 * 15.0);
    case 2: return (float)(pow(2.0, 6.0 * p) * 220.0);
    case 4: return p * 20.0f;
    default: return p;
    }
}

static void cs_comp_gain(cs_t *c, float x)
{
    c->g1 = (float)pow(10.0, x * (double)0.05f);
    c->mk = (x == 0.0f) ? 1.0f : (float)pow(10.0, x * (double)0.0384615399f);
}

static void cs_comp_setup(cs_t *c)
{
    double k = 2.0 * c->fs, inv = 1.0 / (k * 1.0 + 200.0);
    c->att = (float)(1.0 - pow(10.0, -2.0 / (c->fs * (double)0.00499999989f)));
    c->rel = (float)(1.0 - pow(10.0, -2.0 / (c->fs * (double)0.200000003f)));
    c->sb0 = (float)((0.0 * k + 200.0) * inv);
    c->sb1 = (float)((200.0 - 0.0 * k) * inv);
    c->sa1 = (float)((200.0 - k * 1.0) * inv);
}

static void *cs_create(void)
{
    cs_t *c = (cs_t *)calloc(1, sizeof *c);
    if (!c) return NULL;
    c->fs = 44100.0f;
    c->gain = 1.0f;
    c->st = 1.0f;
    c->F = cs_law(2, 0.5f);
    cs_comp_gain(c, 0.0f);
    cs_comp_setup(c);
    sp_biquad_init(&c->shelf, c->fs);
    sp_biquad_init(&c->bell, c->fs);
    sp_eq_shelves(&c->shelf, 0.0f, 0.0f);
    sp_eq_bell(&c->bell, 0.0f, c->F);
    return c;
}

static void cs_destroy(void *st) { free(st); }

static void cs_setup(void *st, float fs, uint32_t mode)
{
    cs_t *c = (cs_t *)st;
    (void)mode;
    c->fs = fs;
    cs_comp_setup(c);
    sp_biquad_set_fs(&c->shelf, fs);
    sp_biquad_set_fs(&c->bell, fs);
    sp_eq_shelves(&c->shelf, c->H, c->L);
    sp_eq_bell(&c->bell, c->M, c->F);
}

static void cs_reset(void *st)
{
    cs_t *c = (cs_t *)st;
    sp_biquad_reset(&c->shelf);
    sp_biquad_reset(&c->bell);
    c->st = 1.0f;
    c->sx1 = c->sy1 = 0.0f;
}

static void cs_set_params(void *st, const float *p, uint32_t changed)
{
    cs_t *c = (cs_t *)st;
    if (changed & 1u) c->H = cs_law(0, p[0]);
    if (changed & 2u) c->M = cs_law(1, p[1]);
    if (changed & 4u) c->F = cs_law(2, p[2]);
    if (changed & 8u) c->L = cs_law(3, p[3]);
    if (changed & 16u) {
        if (p[4] == 0.0f) {
            c->comp = 0;
            cs_comp_gain(c, 0.0f);
        } else {
            if (!c->comp) {
                c->st = 1.0f;
                c->sx1 = c->sy1 = 0.0f;
            }
            c->comp = 1;
            cs_comp_gain(c, p[4] * 20.0f);
        }
    }
    if (changed & 32u) c->gain = (float)pow(10.0, (p[5] - 0.5) * 2.0 * 15.0 * (double)0.05f);
    if (changed & 9u) sp_eq_shelves(&c->shelf, c->H, c->L);
    if (changed & 6u) sp_eq_bell(&c->bell, c->M, c->F);
}

static void cs_set_tempo(void *st, float spb) { (void)st; (void)spb; }

static void cs_compress(cs_t *c, float *lr, int frames)
{
    int i;
    for (i = 0; i < frames; i++) {
        float d = (float)((fabsf(lr[2 * i + 1]) + fabsf(lr[2 * i])) * c->g1 * 0.5);
        float k;
        d = 1.0f / (d + 1.0f);
        k = (c->st <= d) ? c->rel : c->att;
        c->st = (float)((d - c->st) * k + c->st);
        c->env[i] = c->st;
    }
    for (i = 0; i < frames; i++) {
        float x = c->env[i];
        float y = sp_flush((float)(((double)c->sb0 * x + (double)c->sb1 * c->sx1) - (double)c->sa1 * c->sy1));
        c->sx1 = x;
        c->sy1 = y;
        lr[2 * i] = (lr[2 * i] * y) * c->mk;
        lr[2 * i + 1] = (lr[2 * i + 1] * y) * c->mk;
    }
}

static void cs_process(void *st, float *lr, int frames)
{
    cs_t *c = (cs_t *)st;
    int i;
    if (c->comp) cs_compress(c, lr, frames);
    if (c->H != 0.0f || c->L != 0.0f) sp_biquad_process_stereo(&c->shelf, lr, lr, frames);
    if (c->M != 0.0f) sp_biquad_process_stereo(&c->bell, lr, lr, frames);
    if (c->gain != 1.0f)
        for (i = 0; i < 2 * frames; i++) lr[i] *= c->gain;
}

const sp_fx_vt sp_fx_chstrip = {
    0x4c7, "Channel Strip", 6, k_def, k_slew, k_name, k_unit,
    cs_create, cs_destroy, cs_setup, cs_reset, cs_set_params,
    cs_set_tempo, cs_process, cs_law,
};

/* EQ/Comp, the fixed slot 0 (id 0x4b1 in this edition): the original shows
 * and behaves there as the Channel Strip, and a .stip stores a 6th value
 * for it, the Gain (ui_display.md 0.4). A .sth stores 5 knobs: the Gain
 * then keeps its default 64 = 0 dB. */
const sp_fx_vt sp_fx_eqcs = {
    0x4b1, "EQ/Comp", 6, k_def, k_slew, k_name, k_unit,
    cs_create, cs_destroy, cs_setup, cs_reset, cs_set_params,
    cs_set_tempo, cs_process, cs_law,
};
