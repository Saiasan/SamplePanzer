/* sp_fx_stereo_imager.c - 0x50b Stereo Imager.
 * Memoryless mid/side style width control:
 *   L' = a + W b,  R' = b + W a,  W = 1 - 2 v,  (a, b) = (L, R) or (R, L). */
/* Clean-room: written from a behaviour sheet and test measurements only, by an
 * author who had access neither to the original program nor to any earlier
 * version of this effect. */
#include <math.h>
#include <stdlib.h>
#include "sp_fx.h"

typedef struct { float w; int invert; } imager;

/* Continuous knob: p clamped at 0, full scale from raw 127.5 up. */
static float knob(float p)
{
    if (p >= 0.99609375f) return 1.0f;
    return p > 0.0f ? p : 0.0f;
}

static int choice(float p, int n)
{
    int i = (int)floorf(128.0f * p + 0.5f);
    return i < 0 ? 0 : i >= n ? n - 1 : i;
}

static void *im_create(void) { return calloc(1, sizeof(imager)); }
static void im_destroy(void *st) { free(st); }
static void im_setup(void *st, float fs, uint32_t mode) { (void)st; (void)fs; (void)mode; }
static void im_reset(void *st) { (void)st; }

static void im_set_params(void *st, const float *p, uint32_t changed)
{
    imager *s = st;
    if (changed & 1u) s->w = 1.0f - 2.0f * knob(p[0]);
    if (changed & 2u) s->invert = choice(p[1], 2);
}

static void im_process(void *st, float *lr, int frames)
{
    const imager *s = st;
    const float w = s->w;
    /* out = ca * same side + cb * other side */
    const float ca = s->invert ? w : 1.0f, cb = s->invert ? 1.0f : w;
    int i;
    for (i = 0; i < frames; i++) {
        const float l = lr[2 * i], r = lr[2 * i + 1];
        lr[2 * i] = ca * l + cb * r;
        lr[2 * i + 1] = ca * r + cb * l;
    }
}

static float im_law(int idx, float p)
{
    return idx == 0 ? 200.0f * knob(p) : (float)choice(p, 2);
}

static const float im_def[2] = { 64.0f, 0.0f };
static const float im_slew[2] = { 0.0002f, -1.0f };
static const char *const im_names[2] = { "Width", "Invert L/R" };
static const char *const im_units[2] = { "%", "" };

extern const sp_fx_vt sp_fx_stereo_imager;
const sp_fx_vt sp_fx_stereo_imager = {
    0x50b, "Stereo Imager", 2, im_def, im_slew, im_names, im_units,
    im_create, im_destroy, im_setup, im_reset, im_set_params, NULL, im_process, im_law
};
