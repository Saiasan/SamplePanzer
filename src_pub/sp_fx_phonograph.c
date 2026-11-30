/* sp_fx_phonograph.c - Phonograph (effect id 0x4b7), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4b7_phonograph.md.
 * Chain: saturation (one-pole, hard clip +-1, one-pole) -> + crackle noise
 * (band-passed, mid on left / side on right) -> "Age" peaking biquad.
 * 100 % wet. The noise is generated per process call (64 frames here,
 * 128-frame slices in the original: same statistics, bursts are cut at
 * the call boundary).
 */
#include <math.h>
#include <stdlib.h>

#include "sp_dsp.h"
#include "sp_fx.h"

#define PH_PI 3.14159265358979323846

typedef struct {
    float fs;
    float crackle, age, dist;
    uint32_t seed;
    uint32_t mask;
    sp_onepole_t sat1, sat2;
    sp_clip_t clip;
    sp_biquad_t bp, agef;
    float nl[SP_FX_BLOCK], nr[SP_FX_BLOCK];
    float sc[2 * SP_FX_BLOCK];
} ph_t;

static const float k_def[3] = {64, 112, 28};
static const float k_slew[3] = {0.0002f, 0.0002f, 0.0002f};
static const char *const k_name[3] = {"Crackle", "Age", "Distortion"};
static const char *const k_unit[3] = {"", "", ""};

static void ph_crackle(ph_t *h)
{
    sp_biquad_bilinear(&h->bp, 0.0f, h->crackle * 3958.29f, 0.0f, 1.0f, 3958.29f, 31985000.0f);
}

static void ph_age(ph_t *h)
{
    float x = 1.0f - h->age;
    float A = 0.3f - 0.1f * x, B = 1.0f - 0.2f * x;
    sp_biquad_bilinear(&h->agef, B, sp_pow10(x) * A * 11937.7001953125f,
                       B * 142508688.0f, 1.0f, A * 11937.7001953125f, 142508688.0f);
}

static void ph_sat(ph_t *h)
{
    float d = sp_pow10(1.5f * h->dist);
    sp_onepole_bilinear(&h->sat1, d, d * 14136.75f, 1.0f,
                        (float)(2.0 * PH_PI * 0.4761905 * h->fs));
    sp_onepole_bilinear(&h->sat2, 1.0f / d, (float)(PH_PI * h->fs / d), 1.0f, 14136.75f);
}

static void ph_design(ph_t *h)
{
    h->mask = h->fs < 44100.0f ? 0x400u : 0x7ffu;
    ph_crackle(h);
    ph_age(h);
    ph_sat(h);
}

static void *ph_create(void)
{
    ph_t *h = (ph_t *)calloc(1, sizeof *h);
    if (!h) return NULL;
    h->fs = 44100.0f;
    h->crackle = 64.0f / 128.0f;
    h->age = 112.0f / 128.0f;
    h->dist = 28.0f / 128.0f;
    h->seed = 1u;                     /* original: one global seed = 1 */
    sp_onepole_init(&h->sat1, 44100.0f);
    sp_onepole_init(&h->sat2, 44100.0f);
    sp_biquad_init(&h->bp, 44100.0f);
    sp_biquad_init(&h->agef, 44100.0f);
    sp_clip_set(&h->clip, 0, 1.0f, -1.0f, 0.0f, 0.0f);
    ph_design(h);
    return h;
}

static void ph_destroy(void *st) { free(st); }

static void ph_setup(void *st, float fs, uint32_t mode)
{
    ph_t *h = (ph_t *)st;
    (void)mode;
    h->fs = fs;
    sp_onepole_set_fs(&h->sat1, fs);
    sp_onepole_set_fs(&h->sat2, fs);
    sp_biquad_set_fs(&h->bp, fs);
    sp_biquad_set_fs(&h->agef, fs);
    ph_design(h);
}

static void ph_reset(void *st)
{
    ph_t *h = (ph_t *)st;
    sp_onepole_reset(&h->sat1);
    sp_onepole_reset(&h->sat2);
    sp_biquad_reset(&h->bp);
    sp_biquad_reset(&h->agef);
}

static void ph_set_params(void *st, const float *p, uint32_t changed)
{
    ph_t *h = (ph_t *)st;
    if (changed & 1u) { h->crackle = p[0]; ph_crackle(h); }
    if (changed & 2u) { h->age = p[1]; ph_age(h); }
    if (changed & 4u) { h->dist = p[2]; ph_sat(h); }
}

static void ph_set_tempo(void *st, float spb) { (void)st; (void)spb; }

static float ph_u(uint32_t *seed)
{
    return (float)(sp_lcg(seed) & 0x3fffffffu) * (1.0f / 1073741824.0f);
}

/* Crackle generator (spec section on noise): base hiss then clicks/bursts. */
static void ph_noise(ph_t *h, float *dst, int n)
{
    int i, k;
    for (i = 0; i < n; i++) dst[i] = (ph_u(&h->seed) * 2.0f - 1.0f) * 0.05f;
    for (i = 0; i < n - 1; i++) {
        float U = ph_u(&h->seed), U2;
        if (U <= 0.85f) continue;
        sp_lcg(&h->seed);                 /* mask draw */
        if ((h->mask & h->seed) == 0u) {
            U2 = ph_u(&h->seed);          /* fresh draw for the amplitude */
            dst[i] += 1.5f + 6.0f * U2;
            /* always 4 draws; the ones past the slice are lost */
            for (k = 1; k <= 4; k++) {
                float r = ph_u(&h->seed);
                if (i + k < n) dst[i + k] += r * dst[i];
            }
        } else {
            float t = (U - 0.85f) * 6.6666679f;
            t *= t; t *= t; t *= t; t *= t;   /* ^16 */
            dst[i] += t;
        }
    }
}

static void ph_process(void *st, float *lr, int frames)
{
    ph_t *h = (ph_t *)st;
    int i;
    sp_onepole_process_stereo(&h->sat1, lr, lr, frames);
    sp_clip_process(&h->clip, lr, 2 * frames);
    sp_onepole_process_stereo(&h->sat2, lr, lr, frames);
    ph_noise(h, h->nl, frames);
    ph_noise(h, h->nr, frames);
    for (i = 0; i < frames; i++) {
        h->sc[2 * i] = h->nl[i] + h->nr[i];
        h->sc[2 * i + 1] = h->nr[i] - h->nl[i];
    }
    sp_biquad_process_stereo(&h->bp, h->sc, h->sc, frames);
    for (i = 0; i < 2 * frames; i++) lr[i] += h->sc[i];
    sp_biquad_process_stereo(&h->agef, lr, lr, frames);
}

static float ph_law(int idx, float p) { (void)idx; return p; }

const sp_fx_vt sp_fx_phonograph = {
    0x4b7, "Phonograph", 3, k_def, k_slew, k_name, k_unit,
    ph_create, ph_destroy, ph_setup, ph_reset, ph_set_params,
    ph_set_tempo, ph_process, ph_law,
};
