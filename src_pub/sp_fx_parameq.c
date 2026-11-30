/* sp_fx_parameq.c - Parametric EQ (effect id 0x4e7), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4e7_parametric_eq.md.
 * Two cascaded peaking sections. freq = 20*10^(3p) Hz, gain = 30p-15 dB,
 * Q from a 5-point Lagrange curve (spec section 7).
 * [INFERE] section: H = (s^2 + A k/q s + k^2) / (s^2 + k/q s + k^2) with
 * k = tan(pi f/fs) fs/pi 6.283 (assignment of p2/p5 inferred).
 * Open point of the fiche: the original stage 2 may reuse Q1; Q2 is used.
 */
#include <math.h>
#include <stdlib.h>

#include "sp_dsp.h"
#include "sp_fx.h"

typedef struct {
    float fs;
    float f[2], g[2], q[2];
    sp_biquad_t s[2];
} peq_t;

static const float k_def[6] = {52, 82, 64, 64, 58, 58};
static const float k_slew[6] = {0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f};
static const char *const k_name[6] = {"Freq1", "Freq2", "Gain1", "Gain2", "Q1", "Q2"};
static const char *const k_unit[6] = {"Hz", "Hz", "dB", "dB", "", ""};

/* Q curve: 5-point Lagrange polynomial through these points (spec section 7). */
static const double k_qx[5] = {0.0, 0.25, 0.5, 0.75, 1.0};
static const double k_qy[5] = {(double)0.03f, 0.2, 1.0, 4.0, 8.0};

static float peq_q(float p)
{
    double v = p < 0.0f ? 0.0 : p > 1.0f ? 1.0 : (double)p, sum = 0.0;
    int i, j;
    for (j = 0; j < 5; j++) {
        double t = k_qy[j];
        for (i = 0; i < 5; i++)
            if (i != j) t *= (v - k_qx[i]) / (k_qx[j] - k_qx[i]);
        sum += t;
    }
    return (float)sum;
}

static float peq_law(int idx, float p)
{
    if (idx < 2) return 20.0f * sp_pow10(3.0f * p);
    if (idx < 4) return p * 30.0f - 15.0f;
    return peq_q(p);
}

static void peq_design(peq_t *e, int k)
{
    double f = e->f[k];
    double kk, A;
    if (f > 0.49 * e->fs) f = 0.49 * e->fs;   /* port guard, not in the original */
    /* prewarped corner with the float constant 6.283 (spec section 7) */
    kk = tan(3.14159265358979323846 * f / e->fs) * (e->fs / 3.14159265358979323846) * (double)6.283f;
    A = pow(10.0, e->g[k] / 20.0);
    sp_biquad_bilinear(&e->s[k], 1.0f, (float)(A * kk / e->q[k]), (float)(kk * kk),
                       1.0f, (float)(kk / e->q[k]), (float)(kk * kk));
}

static void *peq_create(void)
{
    peq_t *e = (peq_t *)calloc(1, sizeof *e);
    int k;
    if (!e) return NULL;
    e->fs = 44100.0f;
    for (k = 0; k < 2; k++) {
        e->f[k] = peq_law(k, k_def[k] / 128.0f);
        e->g[k] = peq_law(2 + k, k_def[2 + k] / 128.0f);
        e->q[k] = peq_law(4 + k, k_def[4 + k] / 128.0f);
        sp_biquad_init(&e->s[k], 44100.0f);
        peq_design(e, k);
    }
    return e;
}

static void peq_destroy(void *st) { free(st); }

static void peq_setup(void *st, float fs, uint32_t mode)
{
    peq_t *e = (peq_t *)st;
    int k;
    (void)mode;
    e->fs = fs;
    for (k = 0; k < 2; k++) { sp_biquad_set_fs(&e->s[k], fs); peq_design(e, k); }
}

static void peq_reset(void *st)
{
    peq_t *e = (peq_t *)st;
    sp_biquad_reset(&e->s[0]);
    sp_biquad_reset(&e->s[1]);
}

static void peq_set_params(void *st, const float *p, uint32_t changed)
{
    peq_t *e = (peq_t *)st;
    int k;
    for (k = 0; k < 2; k++) {
        uint32_t m = (1u << k) | (4u << k) | (16u << k);
        if (!(changed & m)) continue;
        e->f[k] = peq_law(k, p[k]);
        e->g[k] = peq_law(2 + k, p[2 + k]);
        e->q[k] = peq_law(4 + k, p[4 + k]);
        peq_design(e, k);
    }
}

static void peq_set_tempo(void *st, float spb) { (void)st; (void)spb; }

static void peq_process(void *st, float *lr, int frames)
{
    peq_t *e = (peq_t *)st;
    sp_biquad_process_stereo(&e->s[0], lr, lr, frames);
    sp_biquad_process_stereo(&e->s[1], lr, lr, frames);
}

const sp_fx_vt sp_fx_parameq = {
    0x4e7, "Parametric EQ", 6, k_def, k_slew, k_name, k_unit,
    peq_create, peq_destroy, peq_setup, peq_reset, peq_set_params,
    peq_set_tempo, peq_process, peq_law,
};
