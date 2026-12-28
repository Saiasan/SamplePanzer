/* sp_fx_lamp_tremolo.c - effect 0x4fd "Lamp Tremolo".
 *
 * Amplitude modulation, same gain on both channels. The shape of one LFO
 * cycle is a 101-point curve read from the user's own program file; when it
 * cannot be read, the effect passes the audio through unchanged.
 */
/* Clean-room: written from a behaviour sheet and test measurements only, by an
 * author who had access neither to the original program nor to any earlier
 * version of this effect. */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>

#include "fmt_region.h"
#include "sp_fx.h"

#define CURVE_OFFSET 0x8d9910L
#define CURVE_HASH   0xd7bfa372u
#define CURVE_POINTS 101
#define CURVE_STEPS  (CURVE_POINTS - 1)

#define RATE_MIN  0.5f          /* Hz */
#define RATE_MAX  10.0f         /* Hz */
#define RATE_SPAN 9.5f          /* RATE_MAX - RATE_MIN */

enum { P_RATE, P_DEPTH, NPARAMS };

typedef struct {
    float curve[CURVE_POINTS];
    int have_curve;
    float fs;
    float div;                  /* beats per LFO cycle, 0 = not synced */
    float spb;                  /* samples per beat, 0 = unknown */
    float rate, depth;          /* knobs, 0..1 */
    uint32_t phase, inc;        /* 2^32 = one LFO cycle; wraps by itself */
} lamp_t;

/* Also maps NaN to 0. */
static float clamp01(float v)
{
    return !(v > 0.0f) ? 0.0f : v > 1.0f ? 1.0f : v;
}

static float rate_hz(float x)
{
    return RATE_SPAN * x * x + RATE_MIN;
}

static void update_inc(lamp_t *s)
{
    float x = s->rate;

    if (!(s->fs > 0.0f)) {
        s->inc = 0;
        return;
    }
    if (s->spb > 0.0f && s->div > 0.0f) {
        float r = s->fs / (s->spb * s->div);
        r = r < RATE_MIN ? RATE_MIN : r > RATE_MAX ? RATE_MAX : r;
        /* Deliberately not the inverse of rate_hz(). */
        x = powf((r - RATE_MIN) / RATE_SPAN, 0.3f);
    }
    s->inc = (uint32_t)((double)rate_hz(x) / s->fs * 4294967296.0 + 0.5);
}

static void *lamp_create(void)
{
    lamp_t *s = calloc(1, sizeof *s);

    if (!s) return NULL;
    s->have_curve = fmt_st3_vpa_f32(CURVE_OFFSET, CURVE_HASH, s->curve,
                                    CURVE_POINTS) == 0;
    return s;
}

static void lamp_destroy(void *st)
{
    free(st);
}

static void lamp_setup(void *st, float fs, uint32_t mode)
{
    lamp_t *s = st;

    s->fs = fs;
    s->div = sp_fx_div_beats(mode);
    update_inc(s);
}

static void lamp_reset(void *st)
{
    ((lamp_t *)st)->phase = 0;
}

static void lamp_set_params(void *st, const float *p, uint32_t changed)
{
    lamp_t *s = st;

    if (changed & (1u << P_RATE)) {
        s->rate = clamp01(p[P_RATE]);
        update_inc(s);
    }
    if (changed & (1u << P_DEPTH))
        s->depth = clamp01(p[P_DEPTH]);
}

static void lamp_set_tempo(void *st, float samples_per_beat)
{
    lamp_t *s = st;

    if (samples_per_beat == s->spb) return;     /* spare the powf */
    s->spb = samples_per_beat;
    update_inc(s);
}

static void lamp_process(void *st, float *lr, int frames)
{
    lamp_t *s = st;
    const float dry = 1.0f - s->depth, wet = s->depth;
    uint32_t phase = s->phase;
    int i;

    if (!s->have_curve) return;
    for (i = 0; i < frames; i++) {
        uint64_t pos;
        uint32_t k;
        float a, frac, g;

        phase += s->inc;                        /* advance, then read */
        pos = (uint64_t)phase * CURVE_STEPS;    /* 32.32 curve position */
        k = (uint32_t)(pos >> 32);              /* 0..CURVE_STEPS - 1 */
        frac = (float)(uint32_t)pos * (1.0f / 4294967296.0f);
        a = s->curve[k];
        g = dry + wet * (a + frac * (s->curve[k + 1] - a));
        lr[2 * i] *= g;
        lr[2 * i + 1] *= g;
    }
    s->phase = phase;
}

static float lamp_law(int idx, float p)
{
    p = clamp01(p);
    return idx == P_RATE ? rate_hz(p) : 100.0f * p;
}

static const float lamp_def[NPARAMS] = { 66.0f, 127.0f };
/* No glide: a step of the full range reaches any target within one block. */
static const float lamp_slew[NPARAMS] = { -1.0f, -1.0f };
static const char *const lamp_pname[NPARAMS] = { "Rate", "Depth" };
static const char *const lamp_units[NPARAMS] = { "Hz", "%" };

const sp_fx_vt sp_fx_lamp_tremolo = {
    .id = 0x4fd,
    .name = "Opto Tremolo",
    .nparams = NPARAMS,
    .def_raw = lamp_def,
    .slew = lamp_slew,
    .pname = lamp_pname,
    .units = lamp_units,
    .create = lamp_create,
    .destroy = lamp_destroy,
    .setup = lamp_setup,
    .reset = lamp_reset,
    .set_params = lamp_set_params,
    .set_tempo = lamp_set_tempo,
    .process = lamp_process,
    .law = lamp_law,
};
