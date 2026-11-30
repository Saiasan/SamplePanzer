/* sp_fx_multi_chorus.c - Multi Chorus (effect id 0x4c8), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4c8_multi_chorus.md only (recipe section 14).
 * Two delay voices (L, R), fixed 6 ms base, delay offset driven by LCG noise
 * low-passed by a 2-pole biquad designed at fs/128 but stepped once per
 * 64-frame block (effective cutoff 2*v1 Hz, kept as the original), feedback
 * on the wet signal 0.25..0.55, dry/wet crossfade.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sp_dsp.h"
#include "sp_fx.h"

#define MC_LEN 8192
#define MC_MASK 0x1fff

typedef struct {
    int32_t cur;          /* delay offset, Q16.16 */
    uint32_t read, write;
    float buf[MC_LEN];
} mc_voice_t;

typedef struct {
    float fs;
    int base;
    float dt;             /* depthTime, seconds */
    float fb;
    float rc;             /* rateCoeff */
    float dry;            /* 1 - v2 */
    uint32_t seed;
    sp_biquad_t lfo;      /* ch 0 = voice L, ch 1 = voice R */
    mc_voice_t v[2];
} mc_t;

static const float k_def[3] = {127, 36, 64};
static const char *const k_name[3] = {"Depth", "Rate", "Level"};
static const char *const k_unit[3] = {"", "Hz", ""};

static void mc_design(mc_t *m)
{
    float t = 628.0f * m->rc;
    sp_biquad_bilinear(&m->lfo, 0.0f, 0.0f, m->dt * m->fs * t * t, 1.0f, 1.41f * t, t * t);
}

static void mc_voice_clear(mc_t *m, mc_voice_t *v)
{
    memset(v->buf, 0, sizeof v->buf);
    v->cur = 0;
    v->write = 0;
    v->read = (uint32_t)(-m->base) & MC_MASK;
}

static void *mc_create(void)
{
    mc_t *m = (mc_t *)calloc(1, sizeof *m);
    if (!m) return NULL;
    m->fs = 44100.0f;
    m->seed = 1u;
    sp_biquad_init(&m->lfo, (float)(int)(m->fs / 128.0f));
    m->base = (int)(0.006f * m->fs);
    mc_voice_clear(m, &m->v[0]);
    mc_voice_clear(m, &m->v[1]);
    return m;
}

static void mc_destroy(void *st)
{
    free(st);
}

static void mc_setup(void *st, float fs, uint32_t mode)
{
    mc_t *m = (mc_t *)st;
    (void)mode;
    m->fs = fs;
    sp_biquad_set_fs(&m->lfo, (float)(int)(fs / 128.0f));
    m->base = (int)(0.006f * fs);
    mc_voice_clear(m, &m->v[0]);
    mc_voice_clear(m, &m->v[1]);
    mc_design(m);
}

static void mc_reset(void *st)
{
    mc_t *m = (mc_t *)st;
    mc_voice_clear(m, &m->v[0]);
    mc_voice_clear(m, &m->v[1]);
    sp_biquad_reset(&m->lfo);
}

static void mc_set_params(void *st, const float *p, uint32_t changed)
{
    mc_t *m = (mc_t *)st;
    if (changed & 1u) {
        m->dt = 0.025f * p[0] + 0.005f;
        m->fb = 0.30f * p[0] + 0.25f;
    }
    if (changed & 2u) m->rc = 0.01f * p[1];
    if (changed & 4u) m->dry = 1.0f - p[2];
    if (changed & 3u) mc_design(m);       /* no state reset (spec 7) */
}

static void mc_voice_run(mc_t *m, int ch, float *out, const float *in, int n)
{
    mc_voice_t *v = &m->v[ch];
    float u = (float)(sp_lcg(&m->seed) & 0x3fffffffu) * (1.0f / 536870912.0f) - 1.0f;
    float lfo = sp_biquad_tick(&m->lfo, ch, u);
    int32_t target = (int32_t)(lfo * 65536.0f);     /* trunc */
    int32_t step = (target - v->cur) / n;
    int i;
    for (i = 0; i < n; i++) {
        uint32_t r = (v->read - (uint32_t)(v->cur >> 16)) & MC_MASK;
        float frac = (float)(v->cur & 0xffff) * (1.0f / 65536.0f);
        float a = v->buf[r];
        float wet = a + (v->buf[(r - 1) & MC_MASK] - a) * frac;
        out[i] = wet;
        v->buf[v->write] = sp_flush_tiny(wet * m->fb + in[i]);
        v->write = (v->write + 1) & MC_MASK;
        v->cur += step;
        v->read++;
    }
    v->read &= MC_MASK;
}

static void mc_process(void *st, float *lr, int frames)
{
    mc_t *m = (mc_t *)st;
    float in[2][SP_FX_BLOCK], wet[2][SP_FX_BLOCK];
    int i;
    for (i = 0; i < frames; i++) {
        in[0][i] = lr[2 * i];
        in[1][i] = lr[2 * i + 1];
    }
    mc_voice_run(m, 0, wet[0], in[0], frames);
    mc_voice_run(m, 1, wet[1], in[1], frames);
    for (i = 0; i < frames; i++) {
        float wl = wet[0][i], wr = wet[1][i];
        lr[2 * i] = wl + (in[0][i] - wl) * m->dry;
        lr[2 * i + 1] = wr + (in[1][i] - wr) * m->dry;
    }
}

static float mc_law(int idx, float p)
{
    switch (idx) {
    case 0: return (float)(int)(100.0f * p);
    case 1: return (float)(int)(10.0f * p);   /* display, not Hz (spec 5) */
    case 2: return (float)(int)(100.0f * p);
    default: return p;
    }
}

const sp_fx_vt sp_fx_multi_chorus = {
    0x4c8, "Multi Chorus", 3, k_def, NULL, k_name, k_unit,
    mc_create, mc_destroy, mc_setup, mc_reset, mc_set_params,
    NULL, mc_process, mc_law,
};
