/* sp_fx_wah.c - Wah-Wah (effect id 0x4cb), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4cb_wah.md only (recipe section 13).
 * One resonant band-pass whose centre follows the Wah knob plus an
 * envelope follower (400 Hz high-pass, mean of |x| over both channels).
 * Control and coefficients are computed once per process call (64 frames).
 * Output is 100 % wet, no output normalisation (peak gain 8.5 .. 14.5).
 */
#include <math.h>
#include <stdlib.h>

#include "sp_dsp.h"
#include "sp_fx.h"

typedef struct {
    float fs;
    float wah, autod;
    float env;
    float hx1[2], hy1[2];   /* 400 Hz high-pass state per channel */
    float hb0, hb1, ha1;
    sp_biquad_t bp;
} wah_t;

static const float k_def[2] = {70, 43};
static const char *const k_name[2] = {"Wah", "Auto"};
static const char *const k_unit[2] = {"", ""};

static void wah_hp_design(wah_t *w)
{
    float K = 2.0f * w->fs, W = 2513.2f, D = K + W;
    w->hb0 = K / D;
    w->hb1 = -K / D;
    w->ha1 = (W - K) / D;
}

/* Band-pass, bilinear without pre-warp (spec section 5). */
static void wah_bp_design(wah_t *w, float c)
{
    double f = 1884.9 * pow(2.0, 2.3 * c);
    double B = 1.0 / (4.0 + 2.5 * c);
    double g = 8.5 + 6.0 * c;
    double K = 2.0 * w->fs;
    double den = K * K + K * B * f + f * f;
    double b0 = K * g * B * f / den;
    sp_biquad_set(&w->bp, (float)b0, 0.0f, (float)-b0,
                  (float)(2.0 * (f * f - K * K) / den),
                  (float)((K * K - K * B * f + f * f) / den));
}

static void *wah_create(void)
{
    wah_t *w = (wah_t *)calloc(1, sizeof *w);
    if (!w) return NULL;
    w->fs = 44100.0f;
    w->wah = 70.0f / 128.0f;
    w->autod = 43.0f / 128.0f;
    sp_biquad_init(&w->bp, 44100.0f);
    wah_hp_design(w);
    return w;
}

static void wah_destroy(void *st) { free(st); }

static void wah_setup(void *st, float fs, uint32_t mode)
{
    wah_t *w = (wah_t *)st;
    (void)mode;
    w->fs = fs;
    sp_biquad_set_fs(&w->bp, fs);
    wah_hp_design(w);
}

static void wah_reset(void *st)
{
    wah_t *w = (wah_t *)st;
    w->env = 0.0f;
    w->hx1[0] = w->hx1[1] = w->hy1[0] = w->hy1[1] = 0.0f;
    sp_biquad_reset(&w->bp);
}

static void wah_set_params(void *st, const float *p, uint32_t changed)
{
    wah_t *w = (wah_t *)st;
    if (changed & 1u) w->wah = p[0];     /* no law: raw/128 used directly */
    if (changed & 2u) w->autod = p[1];
}

static void wah_set_tempo(void *st, float spb) { (void)st; (void)spb; }

static void wah_process(void *st, float *lr, int frames)
{
    wah_t *w = (wah_t *)st;
    float sum = 0.0f, c;
    int k, ch;
    for (k = 0; k < frames; k++) {
        for (ch = 0; ch < 2; ch++) {
            float x = lr[2 * k + ch];
            float y = w->hb0 * x + w->hb1 * w->hx1[ch] - w->ha1 * w->hy1[ch];
            y = sp_flush(y);
            w->hx1[ch] = x;
            w->hy1[ch] = y;
            sum += fabsf(y);
        }
    }
    if (frames > 0) w->env = w->env * 0.99f + sum / (float)(2 * frames) * 0.03f;
    c = w->env * w->autod * 6.0f + w->wah;
    if (c > 1.0f) c = 1.0f;              /* upper bound only (spec) */
    wah_bp_design(w, c);
    sp_biquad_process_stereo(&w->bp, lr, lr, frames);
}

static float wah_law(int idx, float p) { (void)idx; return p; }

const sp_fx_vt sp_fx_wah = {
    0x4cb, "Wah-Wah", 2, k_def, NULL, k_name, k_unit,
    wah_create, wah_destroy, wah_setup, wah_reset, wah_set_params,
    wah_set_tempo, wah_process, wah_law,
};
