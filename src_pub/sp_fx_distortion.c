/* sp_fx_distortion.c - Distortion (effect id 0x4b2), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4b2_distortion.md (sections 4, 6, 9).
 * Pre-filter P (band-pass with the drive gain), static non-linearity
 * selected by Shape, post-filter Q (band-pass). 100 % wet.
 */
#include <math.h>
#include <stdlib.h>

#include "sp_dsp.h"
#include "sp_fx.h"

typedef struct {
    float fs;
    float p0;          /* Gain knob, raw/128 */
    int shape;
    float gain;
    sp_clip_t clip;
    sp_biquad_t pre, post;
} dist_t;

static const float k_def[2] = {72, 0};
static const float k_slew[2] = {0.0002f, -1.0f};
static const char *const k_name[2] = {"Gain", "Shape"};
static const char *const k_unit[2] = {"dB", ""};

static void dist_clip(dist_t *d)
{
    switch (d->shape) {
    case 0: sp_clip_set(&d->clip, 0, 0.8f, -0.8f, 0.0f, 0.0f); break;
    case 1: sp_clip_set(&d->clip, 1, 1.2f, 0.0f, 0.0f, 0.0f); break;
    case 3:
    case 4: sp_clip_set(&d->clip, 7, 0.6f, -1.0f, 0.1f, -0.2f); break;
    default: break;   /* shape 2 rectifies, > 4 keeps the previous clipper */
    }
}

static void dist_design(dist_t *d)
{
    float A = powf(2.0f, d->p0) * 376.99112f;
    float M = powf(2.0f, -1.3f * d->p0) * 138230.0768f;
    float m = fminf(M, d->fs * 0.5f);
    float H, L;
    sp_biquad_bilinear(&d->post, 0.0f, m, 0.0f, 1.0f, m + A, m * A);
    if (d->shape >= 0 && d->shape <= 3) { H = 94247.78125f; L = 753.98224f; }
    else if (d->shape == 4) { H = 125663.703f; L = 3141.5928f; }
    else { H = m; L = A; }
    sp_biquad_bilinear(&d->pre, 0.0f, H * d->gain, 0.0f, 1.0f, H + L, H * L);
}

static void *dist_create(void)
{
    dist_t *d = (dist_t *)calloc(1, sizeof *d);
    if (!d) return NULL;
    d->fs = 44100.0f;
    d->p0 = 72.0f / 128.0f;
    d->gain = sp_pow10((44.0f * d->p0 + 6.0f) * 0.05f);
    sp_biquad_init(&d->pre, 44100.0f);
    sp_biquad_init(&d->post, 44100.0f);
    dist_clip(d);
    dist_design(d);
    return d;
}

static void dist_destroy(void *st) { free(st); }

static void dist_setup(void *st, float fs, uint32_t mode)
{
    dist_t *d = (dist_t *)st;
    (void)mode;
    d->fs = fs;
    sp_biquad_set_fs(&d->pre, fs);
    sp_biquad_set_fs(&d->post, fs);
    dist_design(d);
}

static void dist_reset(void *st)
{
    dist_t *d = (dist_t *)st;
    sp_biquad_reset(&d->pre);
    sp_biquad_reset(&d->post);
}

static void dist_set_params(void *st, const float *p, uint32_t changed)
{
    dist_t *d = (dist_t *)st;
    if (changed & 1u) {
        d->p0 = p[0];
        d->gain = sp_pow10((44.0f * p[0] + 6.0f) * 0.05f);
    }
    if (changed & 2u) {
        d->shape = (int)(p[1] * 128.0f);
        if (d->shape <= 4) dist_clip(d);
    }
    if (changed & 3u) dist_design(d);
}

static void dist_set_tempo(void *st, float spb) { (void)st; (void)spb; }

static void dist_process(void *st, float *lr, int frames)
{
    dist_t *d = (dist_t *)st;
    int n = 2 * frames, i;
    sp_biquad_process_stereo(&d->pre, lr, lr, frames);
    if (d->shape == 2) {
        for (i = 0; i < n; i++) lr[i] = fminf(fabsf(lr[i]), 1.0f);
    } else if (d->shape <= 4) {
        sp_clip_process(&d->clip, lr, n);
    }
    sp_biquad_process_stereo(&d->post, lr, lr, frames);
}

static float dist_law(int idx, float p)
{
    if (idx == 0) return 44.0f * p + 6.0f;   /* drive in dB */
    return (float)(int)(p * 128.0f);
}

const sp_fx_vt sp_fx_distortion = {
    0x4b2, "Distortion", 2, k_def, k_slew, k_name, k_unit,
    dist_create, dist_destroy, dist_setup, dist_reset, dist_set_params,
    dist_set_tempo, dist_process, dist_law,
};
