/* sp_fx_eqcomp.c - EQ/Comp, first fixed channel slot (effect id 0x4b1),
 * public edition.
 *
 * Clean-room: handoff/specs_pub/eqcomp.md (designs shared with
 * 0x4c7_channel_strip.md section 4).
 * Per channel: 70 Hz / 10 kHz shelves -> bell -> "comp" (first-order
 * pre-filter with drive, quadratic knee clipper, first-order post-filter).
 * A stage whose gain is neutral is skipped and keeps its states.
 * Kept anomaly: no 1/drive compensation (knob 5 -> -4.8 dB, 127 -> +14 dB).
 */
#include <math.h>
#include <stdlib.h>

#include "sp_dsp.h"
#include "sp_fx.h"

typedef struct {
    float fs;
    float H, M, F, L, drive;
    int comp;
    sp_biquad_t shelf, bell;
    sp_onepole_t iir1, iir2;
    sp_clip_t clip;
} eqc_t;

static const float k_def[5] = {64, 64, 75, 64, 0};
static const float k_slew[5] = {0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f};
static const char *const k_name[5] = {"High Gain", "Mid Gain", "Mid Freq", "Low Gain", "Comp"};
static const char *const k_unit[5] = {"dB", "dB", "Hz", "dB", "dB"};

static float eqc_law(int idx, float p)
{
    switch (idx) {
    case 0: return (float)((p - 0.5) * 2.0 * 15.0);
    case 1:
    case 3: return (float)((p - 0.5) * 30.0);
    case 2: return (float)(pow(2.0, 6.0 * p) * 220.0);
    case 4: return 20.0f * p - 6.0f; /* drive in dB (0 = comp off) */
    default: return p;
    }
}

static void eqc_comp_design(eqc_t *e)
{
    sp_onepole_bilinear(&e->iir1, e->drive, (float)(e->drive * 14136.75), 1.0f,
                        (float)(e->fs * 0.4761905f * 6.283f));
    sp_onepole_bilinear(&e->iir2, 1.0f, (float)(e->fs * 0.5 * 6.283f), 1.0f, 14136.75f);
}

static void *eqc_create(void)
{
    eqc_t *e = (eqc_t *)calloc(1, sizeof *e);
    if (!e) return NULL;
    e->fs = 44100.0f;
    e->drive = 1.0f;
    e->F = eqc_law(2, 75.0f / 128.0f);
    sp_biquad_init(&e->shelf, e->fs);
    sp_biquad_init(&e->bell, e->fs);
    sp_onepole_init(&e->iir1, e->fs);
    sp_onepole_init(&e->iir2, e->fs);
    sp_clip_set(&e->clip, 7, 1.5f, -1.5f, 0.75f, -0.75f);
    sp_eq_shelves(&e->shelf, 0.0f, 0.0f);
    sp_eq_bell(&e->bell, 0.0f, e->F);
    eqc_comp_design(e);
    return e;
}

static void eqc_destroy(void *st) { free(st); }

static void eqc_setup(void *st, float fs, uint32_t mode)
{
    eqc_t *e = (eqc_t *)st;
    (void)mode;
    e->fs = fs;
    sp_biquad_set_fs(&e->shelf, fs);
    sp_biquad_set_fs(&e->bell, fs);
    sp_onepole_set_fs(&e->iir1, fs);
    sp_onepole_set_fs(&e->iir2, fs);
    sp_eq_shelves(&e->shelf, e->H, e->L);
    sp_eq_bell(&e->bell, e->M, e->F);
    eqc_comp_design(e);
}

static void eqc_reset(void *st)
{
    eqc_t *e = (eqc_t *)st;
    sp_biquad_reset(&e->shelf);
    sp_biquad_reset(&e->bell);
    sp_onepole_reset(&e->iir1);
    sp_onepole_reset(&e->iir2);
}

static void eqc_set_params(void *st, const float *p, uint32_t changed)
{
    eqc_t *e = (eqc_t *)st;
    if (changed & 1u) e->H = eqc_law(0, p[0]);
    if (changed & 2u) e->M = eqc_law(1, p[1]);
    if (changed & 4u) e->F = eqc_law(2, p[2]);
    if (changed & 8u) e->L = eqc_law(3, p[3]);
    if (changed & 16u) {
        e->comp = (p[4] != 0.0f);
        if (e->comp) {
            e->drive = (float)pow(10.0, (20.0 * p[4] - 6.0) * (double)0.05f);
            eqc_comp_design(e);
        }
    }
    if (changed & 9u) sp_eq_shelves(&e->shelf, e->H, e->L);
    if (changed & 6u) sp_eq_bell(&e->bell, e->M, e->F);
}

static void eqc_set_tempo(void *st, float spb) { (void)st; (void)spb; }

static void eqc_process(void *st, float *lr, int frames)
{
    eqc_t *e = (eqc_t *)st;
    int i, ch;
    if (e->H != 0.0f || e->L != 0.0f) sp_biquad_process_stereo(&e->shelf, lr, lr, frames);
    if (e->M != 0.0f) sp_biquad_process_stereo(&e->bell, lr, lr, frames);
    if (e->comp) {
        for (i = 0; i < frames; i++) {
            for (ch = 0; ch < 2; ch++) {
                float v = sp_onepole_tick(&e->iir1, ch, lr[2 * i + ch]);
                v = sp_clip_tick(&e->clip, v);
                lr[2 * i + ch] = sp_onepole_tick(&e->iir2, ch, v);
            }
        }
    }
}

const sp_fx_vt sp_fx_eqcomp = {
    0x4b1, "EQ/Comp", 5, k_def, k_slew, k_name, k_unit,
    eqc_create, eqc_destroy, eqc_setup, eqc_reset, eqc_set_params,
    eqc_set_tempo, eqc_process, eqc_law,
};
