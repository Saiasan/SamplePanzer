/* sp_fx_am_modulation.c - AM Modulation (effect id 0x4bc), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4bc_am_modulation.md only (recipe section 10).
 * Internal sine oscillator (recursive y = c*y1 - y2, one step per frame),
 * m = 1 + g*(y - 1) applied to both channels, 100 % wet, in place.
 * Faithful quirks kept: constant 6.283 instead of 2*pi, oscillator phase
 * restarted each time the frequency is recomputed, no tempo sync.
 */
#include <math.h>
#include <stdlib.h>

#include "sp_dsp.h"
#include "sp_fx.h"

typedef struct {
    float fs;
    float w;
    float y2, y1, c;
    float g;
} am_t;

static const float k_def[2] = {70, 77};
static const char *const k_name[2] = {"Carrier Freq", "Depth"};
static const char *const k_unit[2] = {"Hz", ""};

static void am_osc(am_t *a)
{
    a->y2 = (float)sin(-2.0 * a->w);
    a->y1 = (float)sin(-a->w);
    a->c = (float)(2.0 * cos(a->w));
}

static void *am_create(void)
{
    am_t *a = (am_t *)calloc(1, sizeof *a);
    if (!a) return NULL;
    a->fs = 44100.0f;
    return a;
}

static void am_destroy(void *st)
{
    free(st);
}

static void am_setup(void *st, float fs, uint32_t mode)
{
    am_t *a = (am_t *)st;
    (void)mode;
    a->fs = fs;
}

static void am_reset(void *st)
{
    (void)st;                       /* original reset is a no-op */
}

static void am_set_params(void *st, const float *p, uint32_t changed)
{
    am_t *a = (am_t *)st;
    if (changed & 1u) {
        float f = 40.0f * (float)pow(2.0, 8.5 * p[0]);
        a->w = 6.283f * f / a->fs;
        am_osc(a);                  /* restarts the phase (spec 9.4) */
    }
    if (changed & 2u) a->g = p[1];
}

static void am_process(void *st, float *lr, int frames)
{
    am_t *a = (am_t *)st;
    float y1 = a->y1, y2 = a->y2, c = a->c, g = a->g;
    int i;
    for (i = 0; i < frames; i++) {
        float y = c * y1 - y2, m;
        y2 = y1;
        y1 = y;
        m = y * g + 1.0f - g;
        lr[2 * i] *= m;
        lr[2 * i + 1] *= m;
    }
    a->y1 = y1;
    a->y2 = y2;
}

static float am_law(int idx, float p)
{
    if (idx == 0) return 40.0f * powf(2.0f, 8.5f * p);
    return p;
}

const sp_fx_vt sp_fx_am_modulation = {
    0x4bc, "AM Modulation", 2, k_def, NULL, k_name, k_unit,
    am_create, am_destroy, am_setup, am_reset, am_set_params,
    NULL, am_process, am_law,
};
