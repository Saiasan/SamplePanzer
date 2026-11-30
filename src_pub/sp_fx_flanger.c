/* sp_fx_flanger.c - Flanger (effect id 0x4ba), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4ba_flanger.md only.
 * Two modulated delay voices (L, R), triangle LFO in anti-phase, 2-sample
 * base delay, tempo-scaled rate, feedback 0.98*sqrt(r2).
 * out = 0.8*Level*wet + (1-Level)*in.
 */
#include <math.h>
#include <stdlib.h>

#include "sp_dsp.h"
#include "sp_fx.h"

typedef struct {
    float fs;
    float spb;
    float rate;          /* Rate = 0.05*100^r0, snapped to 1.0 near 1 */
    float depth;         /* samples */
    float level;
    sp_modvoice_t v[2];
} flg_t;

static const float k_def[4] = {83, 28, 75, 64};
static const char *const k_name[4] = {"Rate", "Depth", "FeedBack", "Level"};
static const char *const k_unit[4] = {"Hz", "ms", "%", ""};

static void flg_mod(flg_t *f)
{
    /* f = Rate * BPM/120 = Rate * fs/(2*spb); the per-block LFO step of the
     * voice (128*f/fs per 64 frames) doubles it, kept as in the original. */
    float hz = f->rate * f->fs / (2.0f * f->spb);
    int i;
    for (i = 0; i < 2; i++) sp_modvoice_set_mod(&f->v[i], SP_LFO_TRI, hz, f->depth);
}

static void *flg_create(void)
{
    flg_t *f = (flg_t *)calloc(1, sizeof *f);
    int i;
    if (!f) return NULL;
    f->fs = 44100.0f;
    f->spb = 22050.0f;
    f->rate = 1.0f;
    for (i = 0; i < 2; i++) {
        sp_modvoice_setup(&f->v[i], f->fs);
        sp_modvoice_set_base(&f->v[i], 0.00005f);
    }
    return f;
}

static void flg_destroy(void *st)
{
    free(st);
}

static void flg_setup(void *st, float fs, uint32_t mode)
{
    flg_t *f = (flg_t *)st;
    float fb0 = f->v[0].feedback;
    int i;
    (void)mode;
    f->fs = fs;
    for (i = 0; i < 2; i++) {
        sp_modvoice_setup(&f->v[i], fs);
        sp_modvoice_set_base(&f->v[i], 0.00005f);
        f->v[i].feedback = fb0;
    }
    flg_mod(f);
}

static void flg_reset(void *st)
{
    flg_t *f = (flg_t *)st;
    sp_modvoice_reset(&f->v[0], 0.0f);
    sp_modvoice_reset(&f->v[1], 0.5f);
}

static void flg_set_params(void *st, const float *p, uint32_t changed)
{
    flg_t *f = (flg_t *)st;
    if (changed & 1u) {
        f->rate = 0.05f * (float)pow(100.0, p[0]);
        if (fabsf(f->rate - 1.0f) < 0.01f) f->rate = 1.0f;
    }
    if (changed & 2u) f->depth = (0.005f * p[1] + 0.001f) * f->fs;
    if (changed & 4u) f->v[0].feedback = f->v[1].feedback = 0.98f * sqrtf(p[2]);
    if (changed & 8u) f->level = p[3];
    if (changed & 3u) flg_mod(f);
}

static void flg_set_tempo(void *st, float spb)
{
    flg_t *f = (flg_t *)st;
    f->spb = spb;
    flg_mod(f);
}

static void flg_process(void *st, float *lr, int frames)
{
    flg_t *f = (flg_t *)st;
    float in[2][SP_FX_BLOCK], wet[2][SP_FX_BLOCK];
    float kw = 0.8f * f->level, kd = 1.0f - f->level;
    int i, c;
    for (i = 0; i < frames; i++) {
        in[0][i] = lr[2 * i];
        in[1][i] = lr[2 * i + 1];
    }
    for (c = 0; c < 2; c++) sp_modvoice_process(&f->v[c], wet[c], in[c], frames);
    for (i = 0; i < frames; i++) {
        lr[2 * i] = kw * wet[0][i] + kd * in[0][i];
        lr[2 * i + 1] = kw * wet[1][i] + kd * in[1][i];
    }
}

static float flg_law(int idx, float p)
{
    switch (idx) {
    case 0: {
        float r = 0.05f * powf(100.0f, p);
        if (fabsf(r - 1.0f) < 0.01f) r = 1.0f;
        return r;                                  /* Hz at 120 BPM [INFERE] */
    }
    case 1: return (0.005f * p + 0.001f) * 1000.0f; /* ms */
    case 2: return 98.0f * sqrtf(p);
    default: return p;
    }
}

const sp_fx_vt sp_fx_flanger = {
    0x4ba, "Flanger", 4, k_def, NULL, k_name, k_unit,
    flg_create, flg_destroy, flg_setup, flg_reset, flg_set_params,
    flg_set_tempo, flg_process, flg_law,
};
