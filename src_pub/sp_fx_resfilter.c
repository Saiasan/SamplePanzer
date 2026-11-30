/* sp_fx_resfilter.c - Resonant Filter / Envelope Filter (effect id 0x4b3),
 * public edition.
 *
 * Clean-room: handoff/specs_pub/0x4b3_resonant_filter.md (recipe section 10).
 * One resonant filter (LP/BP/HP, topology 1, 2 or 4 from the Mode bit
 * field) whose cutoff is modulated once per block by a unipolar triangle
 * LFO (or an envelope follower), through the bit-trick exponential pack().
 * 100 % wet.
 *
 * Port choices:
 *  - The host delivers 64-frame blocks while the LFO increment is sized
 *    for 128 frames (spec section 6): the LFO runs at twice the nominal
 *    rate, as in the original; the cutoff is updated once per 64 frames.
 *  - Reset advances the LFO by one increment before the first block.
 *  - The LFO / envelope choice is bit 2 of the slot mode word (the host
 *    context of the spec, section 4).
 *  - Mode with (raw & 7) == 3 reaches no filter branch in the original
 *    (the output is not written); in place this is a pass-through.
 *  - A tempo change alone does not update the LFO increment until another
 *    parameter changes (fiche anomaly 3, kept).
 */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "sp_dsp.h"
#include "sp_fx.h"

typedef struct {
    float fs, bpm;
    float freq, q, depth, rate;
    int topo, type; /* topo 1, 2, 4 or 3 (none); type 0 LP, 1 BP, 2 HP */
    int env_mode;
    float phase, inc;
    float env, c_att, c_mem;
    float bank_f, bank_q;
    sp_biquad_t bq1, bq2;
    float c1c, c20, c24, ox1[2], oy1[2]; /* topology 1 */
} rf_t;

static const float k_def[5] = {67, 52, 4, 91, 2};
static const float k_slew[5] = {0.0002f, 0.0002f, 0.0002f, 0.0002f, -1.0f};
static const char *const k_name[5] = {"Frequency", "Resonance", "Depth", "Rate", "Mode"};
static const char *const k_unit[5] = {"Hz", "", "", "", ""};

static float rf_pack(float x)
{
    union { float f; int32_t i; } u;
    u.i = (int32_t)0x3F7A1440 + (int32_t)lrint((double)x * 8388608.0);
    return u.f;
}

static float rf_rate(float p)
{
    float r = 120.0f * p * p;
    if (fabsf(r - 60.0f) < 1.0f) r = 60.0f;
    return r;
}

static float rf_law(int idx, float p)
{
    switch (idx) {
    case 0: return (float)(40.0 * pow(2.0, 9.0 * p));
    case 1: return (float)(0.3 * pow(8.0, 2.4 * p));
    case 2: return 4.0f * p;
    case 3: return rf_rate(p);
    case 4: return (float)(int)(p * 128.0f);
    default: return p;
    }
}

static void rf_inc(rf_t *r)
{
    r->inc = (float)(128.0 * r->bpm * r->rate / (3600.0 * r->fs));
}

static void rf_rbj(sp_biquad_t *b, double fs, double f, double Q, int type)
{
    double K = 2.0 * fs, w = 6.283 * f, kw = K * w / Q;
    double D = K * K + w * w + kw, b0;
    double a1 = 2.0 * (w * w - K * K) / D, a2 = (K * K - kw + w * w) / D;
    if (type == 2) {
        b0 = K * K / D;
        sp_biquad_set(b, (float)b0, (float)(-2.0 * b0), (float)b0, (float)a1, (float)a2);
    } else if (type == 1) {
        b0 = kw / D;
        sp_biquad_set(b, (float)b0, 0.0f, (float)-b0, (float)a1, (float)a2);
    } else {
        b0 = w * w / D;
        sp_biquad_set(b, (float)b0, (float)(2.0 * b0), (float)b0, (float)a1, (float)a2);
    }
}

static void rf_design(rf_t *r, float f, float Q)
{
    double K = 2.0 * r->fs, w, D;
    if (f < 40.0f) f = 40.0f;
    if (f > 40000.0f) f = 40000.0f;
    if (Q < 0.3f) Q = 0.3f;
    if (Q > 30.0f) Q = 30.0f;
    r->bank_f = f;
    r->bank_q = Q;
    if (r->topo == 1) {
        w = 6.283 * f;
        D = K + w;
        if (r->type == 2) {
            r->c1c = (float)(K / D);
            r->c20 = (float)(-K / D);
        } else {
            r->c1c = r->c20 = (float)(w / D);
        }
        r->c24 = (float)((w - K) / D);
    } else if (r->topo == 2) {
        rf_rbj(&r->bq1, r->fs, f, Q, r->type);
    } else if (r->topo == 4) {
        rf_rbj(&r->bq1, r->fs, f, Q, r->type);
        rf_rbj(&r->bq2, r->fs, r->type == 0 ? 0.9 * f : f, Q / 1.35, r->type);
    }
}

static void rf_mode(rf_t *r, float p)
{
    int raw = (int)(p * 128.0f), t = raw & 7, ty = raw & 0x18;
    r->topo = (t == 1) ? 1 : (t == 4) ? 4 : (t == 3) ? 3 : 2;
    r->type = (ty == 0x08) ? 1 : (ty == 0x10) ? 2 : 0;
}

static void rf_reset(void *st)
{
    rf_t *r = (rf_t *)st;
    r->phase = r->inc;               /* one LFO step taken by the reset */
    r->env = 0.0f;
    sp_biquad_reset(&r->bq1);
    sp_biquad_reset(&r->bq2);
    r->ox1[0] = r->ox1[1] = r->oy1[0] = r->oy1[1] = 0.0f;
    rf_design(r, -100000.0f, -20.0f); /* clamped to 40 Hz / Q 0.3 */
}

static void *rf_create(void)
{
    rf_t *r = (rf_t *)calloc(1, sizeof *r);
    if (!r) return NULL;
    r->fs = 44100.0f;
    r->bpm = 120.0f;
    r->c_att = 0.03f;
    r->c_mem = 0.99f;
    sp_biquad_init(&r->bq1, r->fs);
    sp_biquad_init(&r->bq2, r->fs);
    r->freq = rf_law(0, 67.0f / 128.0f);
    r->q = rf_law(1, 52.0f / 128.0f);
    r->depth = rf_law(2, 4.0f / 128.0f);
    r->rate = rf_rate(91.0f / 128.0f);
    rf_mode(r, 2.0f / 128.0f);
    rf_inc(r);
    rf_reset(r);
    return r;
}

static void rf_destroy(void *st) { free(st); }

static void rf_setup(void *st, float fs, uint32_t mode)
{
    rf_t *r = (rf_t *)st;
    r->env_mode = (mode & 4u) != 0;   /* spec 4: bit 2 = envelope follower */
    r->fs = fs;
    sp_biquad_set_fs(&r->bq1, fs);
    sp_biquad_set_fs(&r->bq2, fs);
    rf_inc(r);
}

static void rf_set_params(void *st, const float *p, uint32_t changed)
{
    rf_t *r = (rf_t *)st;
    if (changed & 1u) r->freq = rf_law(0, p[0]);
    if (changed & 2u) r->q = rf_law(1, p[1]);
    if (changed & 4u) r->depth = rf_law(2, p[2]);
    if (changed & 8u) r->rate = rf_rate(p[3]);
    if (changed & 16u) {
        rf_mode(r, p[4]);
        sp_biquad_reset(&r->bq1);
        sp_biquad_reset(&r->bq2);
    }
    if (changed) rf_inc(r);
}

static void rf_set_tempo(void *st, float spb)
{
    rf_t *r = (rf_t *)st;
    if (spb > 0.0f) r->bpm = 60.0f * r->fs / spb; /* increment updated on next parameter change */
}

static void rf_process(void *st, float *lr, int frames)
{
    rf_t *r = (rf_t *)st;
    float mod, cut;
    int i, ch;
    if (r->env_mode) {
        float e = 0.0f;
        for (i = 0; i < frames; i++) {
            float a = fabsf(lr[2 * i]); /* left channel only (kept) */
            if (a > e) e = a;
        }
        r->env = sp_flush(e * r->c_att + r->env * r->c_mem);
        mod = r->env;
    } else {
        float v;
        if (r->phase >= 1.0f) r->phase -= 1.0f;
        v = 2.0f * fabsf(r->phase - 0.5f) - 1.0f;
        r->phase += r->inc;
        mod = v * 0.5f - 0.5f;
    }
    cut = rf_pack(mod * r->depth) * r->freq;
    rf_design(r, cut, r->q);
    if (r->topo == 2) {
        sp_biquad_process_stereo(&r->bq1, lr, lr, frames);
    } else if (r->topo == 4) {
        sp_biquad_process_stereo(&r->bq1, lr, lr, frames);
        sp_biquad_process_stereo(&r->bq2, lr, lr, frames);
    } else if (r->topo == 1) {
        for (i = 0; i < frames; i++) {
            for (ch = 0; ch < 2; ch++) {
                float x = lr[2 * i + ch];
                float y = sp_flush(r->c1c * x + r->c20 * r->ox1[ch] - r->c24 * r->oy1[ch]);
                r->ox1[ch] = x;
                r->oy1[ch] = y;
                lr[2 * i + ch] = y;
            }
        }
    } /* topo 3: no branch, output keeps the input (in place) */
}

const sp_fx_vt sp_fx_resfilter = {
    0x4b3, "Filter", 5, k_def, k_slew, k_name, k_unit,
    rf_create, rf_destroy, rf_setup, rf_reset, rf_set_params,
    rf_set_tempo, rf_process, rf_law,
};
