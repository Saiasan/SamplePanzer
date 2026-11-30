/* sp_fx_fm_modulation.c - FM Modulation (effect id 0x4bd), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4bd_fm_modulation.md only (recipe section 15).
 * Phase modulation of an internal sine carrier by the input:
 *   out = env * sin(phase + k*in), k = 5*Depth, phase += w once per frame,
 * env = max(mean |L|,|R|, 0.998*env). 100 % wet, in place, no tempo.
 * The phase is wrapped once per call with rint (range [-pi, pi]).
 * Phase and envelope start at 0 (the chain always resets after setup); the
 * original left them uninitialised, which only affects its first block.
 */
#include <math.h>
#include <stdlib.h>

#include "sp_dsp.h"
#include "sp_fx.h"

#define FM_TWO_PI 6.283180236816406
#define FM_INV_TWO_PI 0.15915507078170776

typedef struct {
    float fs;
    float phase;
    float k;
    float w;
    float env;
} fm_t;

static const float k_def[2] = {70, 70};
static const char *const k_name[2] = {"Carrier Freq", "Depth"};
static const char *const k_unit[2] = {"Hz", ""};

static void *fm_create(void)
{
    fm_t *f = (fm_t *)calloc(1, sizeof *f);
    if (!f) return NULL;
    f->fs = 44100.0f;
    return f;
}

static void fm_destroy(void *st)
{
    free(st);
}

static void fm_setup(void *st, float fs, uint32_t mode)
{
    fm_t *f = (fm_t *)st;
    (void)mode;
    f->fs = fs;
}

static void fm_reset(void *st)
{
    fm_t *f = (fm_t *)st;
    f->phase = 0.0f;
    f->env = 0.0f;
}

static void fm_set_params(void *st, const float *p, uint32_t changed)
{
    fm_t *f = (fm_t *)st;
    if (changed & 1u)
        f->w = (float)(pow(2.0, 8.5 * p[0]) * 40.0 / f->fs * FM_TWO_PI);
    if (changed & 2u) f->k = 5.0f * p[1];
}

static void fm_process(void *st, float *lr, int frames)
{
    fm_t *f = (fm_t *)st;
    float ph = f->phase, env = f->env, k = f->k, w = f->w;
    int i;
    for (i = 0; i < frames; i++) {
        float l = lr[2 * i], r = lr[2 * i + 1];
        float a = 0.5f * (fabsf(l) + fabsf(r)), d = 0.998f * env;
        env = a > d ? a : d;
        lr[2 * i] = env * sinf(ph + k * l);
        lr[2 * i + 1] = env * sinf(ph + k * r);
        ph += w;
    }
    ph -= (float)(rint((double)ph * FM_INV_TWO_PI) * FM_TWO_PI);
    f->phase = ph;
    f->env = sp_flush_tiny(env);
}

static float fm_law(int idx, float p)
{
    if (idx == 0) return 40.0f * powf(2.0f, 8.5f * p);
    if (idx == 1) return (float)(int)(100.0f * p);   /* percent display */
    return p;
}

const sp_fx_vt sp_fx_fm_modulation = {
    0x4bd, "FM Modulation", 2, k_def, NULL, k_name, k_unit,
    fm_create, fm_destroy, fm_setup, fm_reset, fm_set_params,
    NULL, fm_process, fm_law,
};
