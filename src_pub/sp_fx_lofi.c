/* sp_fx_lofi.c - Lo-Fi (effect id 0x4b9), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4b9_lofi.md (recipe section 9).
 * Sine wavefolder sin(g x)/g -> resonant high-pass -> resonant low-pass
 * (bilinear, no pre-warp) -> M/S width. Dirty has no effect (never read
 * by the original). The "decimator" block of the original has its output
 * overwritten and is not reproduced (fiche section 7).
 * [INFERE] parameter smoothing: the fiche names the generic smoother
 * without its slope; 0.0002 is used as for the other channel effects.
 */
#include <math.h>
#include <stdlib.h>

#include "sp_dsp.h"
#include "sp_fx.h"

typedef struct {
    float fs;
    float bw, lofi, c;
    sp_biquad_t lp, hp;
} lofi_t;

static const float k_def[4] = {0, 20, 0, 0};
static const float k_slew[4] = {0.0002f, 0.0002f, 0.0002f, 0.0002f};
static const char *const k_name[4] = {"Dirty", "Bandwith", "LoFi", "Stereo"};
static const char *const k_unit[4] = {"", "Hz", "", ""};

/* H(s) = a^2 / (s^2 + a b s + a^2) or s^2 / (...), K = 2 fs, no pre-warp. */
static void lofi_res(sp_biquad_t *f, double fs, double a, double b, int hp)
{
    double K = 2.0 * fs, K2 = K * K, a2 = a * a;
    double d = 1.0 / (K2 + a2 + K * a * b);
    double a1 = 2.0 * (a2 - K2) * d, aa2 = (K2 + a2 - K * a * b) * d;
    if (hp) sp_biquad_set(f, (float)(K2 * d), (float)(-2.0 * K2 * d), (float)(K2 * d), (float)a1, (float)aa2);
    else sp_biquad_set(f, (float)(a2 * d), (float)(2.0 * a2 * d), (float)(a2 * d), (float)a1, (float)aa2);
}

static void lofi_design(lofi_t *l)
{
    double bw = l->bw;
    lofi_res(&l->lp, l->fs, 125660.0 * pow(2.0, -4.0 * bw), 1.2 - bw, 0);
    lofi_res(&l->hp, l->fs, 188.49 * pow(2.0, 4.0 * bw), 1.0 - 0.7 * bw, 1);
}

static float lofi_law(int idx, float p)
{
    double bw;
    switch (idx) {
    case 0: return 0.25f * p;
    case 1:
        bw = 1.0 - p;
        return (float)(20000.0 * pow(2.0, -4.0 * bw) - 30.0 * pow(2.0, 4.0 * bw));
    case 2: return (float)(0.157 * (99.0 * p + 1.0));
    case 3: return 0.5f * p;
    default: return p;
    }
}

static void *lofi_create(void)
{
    lofi_t *l = (lofi_t *)calloc(1, sizeof *l);
    if (!l) return NULL;
    l->fs = 44100.0f;
    l->bw = 1.0f - 20.0f / 128.0f;
    sp_biquad_init(&l->lp, l->fs);
    sp_biquad_init(&l->hp, l->fs);
    lofi_design(l);
    return l;
}

static void lofi_destroy(void *st) { free(st); }

static void lofi_setup(void *st, float fs, uint32_t mode)
{
    lofi_t *l = (lofi_t *)st;
    (void)mode;
    l->fs = fs;
    sp_biquad_set_fs(&l->lp, fs);
    sp_biquad_set_fs(&l->hp, fs);
    lofi_design(l);
}

static void lofi_reset(void *st)
{
    lofi_t *l = (lofi_t *)st;
    sp_biquad_reset(&l->lp);
    sp_biquad_reset(&l->hp);
}

static void lofi_set_params(void *st, const float *p, uint32_t changed)
{
    lofi_t *l = (lofi_t *)st;
    if (changed & 2u) {
        l->bw = 1.0f - p[1];
        lofi_design(l);
    }
    if (changed & 4u) l->lofi = p[2];
    if (changed & 8u) l->c = 0.5f * p[3];
}

static void lofi_set_tempo(void *st, float spb) { (void)st; (void)spb; }

static void lofi_process(void *st, float *lr, int frames)
{
    lofi_t *l = (lofi_t *)st;
    double f = 10.0 / (99.0 * l->lofi + 1.0);
    double g = 1.57 / f;
    float c = l->c;
    int i;
    for (i = 0; i < 2 * frames; i++) lr[i] = (float)(sin(g * lr[i]) / g);
    sp_biquad_process_stereo(&l->hp, lr, lr, frames);
    sp_biquad_process_stereo(&l->lp, lr, lr, frames);
    for (i = 0; i < frames; i++) {
        float L = lr[2 * i], R = lr[2 * i + 1];
        lr[2 * i] = (0.5f + c) * L + (0.5f - c) * R;
        lr[2 * i + 1] = (0.5f + c) * R + (0.5f - c) * L;
    }
}

const sp_fx_vt sp_fx_lofi = {
    0x4b9, "Lo-Fi", 4, k_def, k_slew, k_name, k_unit,
    lofi_create, lofi_destroy, lofi_setup, lofi_reset, lofi_set_params,
    lofi_set_tempo, lofi_process, lofi_law,
};
