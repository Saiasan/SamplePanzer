/* sp_fx_compressor.c - Compressor for Master (effect id 0x4eb), public
 * edition.
 *
 * Clean-room: handoff/specs_pub/0x4eb_compressor.md (recipe section 12,
 * per-sample loop section 8).
 * Feedback mid/side compressor: mid = L+R, side = L-R (no 0.5), one chain
 * per path (A = mid, B = side, B has a fixed +6 dB), L' = mid' + w side',
 * R' = mid' - w side'. Gain law g (1 - r E) floored at 0.01, detector =
 * high-pass on the compressed output, two envelope biquads on |X|.
 * Kept anomalies: +6 dB in stereo at spread 0, Ratio displayed DSP + 0.5,
 * Release displayed 10x too short, no external sidechain.
 */
#include <math.h>
#include <stdlib.h>

#include "sp_dsp.h"
#include "sp_fx.h"

typedef struct {
    double E, H, r, rg, invr, g;
    double b10, b11, b12, b20, b21, b22, a1, a2, a0, a8;
    double z, v, c0, c8, d0, d8, e0, e8, f0, f8;
    double s100, s108;
    double A110, A118, A120;
} cmp_ch_t;

typedef struct {
    double fs;
    double dB, s, w;
    cmp_ch_t A, B;
    float mid[SP_FX_BLOCK], side[SP_FX_BLOCK];
} cmp_t;

#define CMP_B 1.6e-6
#define CMP_C 4.7e-6
#define CMP_G 20000.0

static const float k_def[6] = {28, 35, 105, 114, 64, 64};
static const float k_slew[6] = {0.0002f, 0.0002f, 0.0002f, 0.00004f, 0.0002f, 0.0002f};
static const char *const k_name[6] = {"Attack", "Release", "Drive", "Ratio", "Spread", "Sidechain"};
static const char *const k_unit[6] = {"ms", "s", "dB", "", "dB", ""};

static void cmp_coef(cmp_ch_t *c, double fs)
{
    double B = CMP_B, C = CMP_C, G = CMP_G, E = c->E, H = c->H;
    double M = G * H * E * C * B, S0 = E + G + H, P8 = fs * fs * M, P10 = 4.0 * P8 + S0;
    double BG = B * G, CH = C * H, U = (C + B) * G * H + (BG + CH) * E, W = 2.0 * U * fs;
    double R = 1.0 / (P10 + W);
    c->a1 = (2.0 * S0 - 8.0 * P8) * R;
    c->a2 = (P10 - W) * R;
    c->b10 = (G + 2.0 * G * H * C * fs) * R;
    c->b11 = 2.0 * G * R;
    c->b12 = (G - 2.0 * G * H * C * fs) * R;
    c->b20 = (H + 2.0 * G * H * B * fs) * R;
    c->b21 = 2.0 * H * R;
    c->b22 = (H - 2.0 * G * H * B * fs) * R;
    c->a0 = pow(10.0, -2.0 / (fs * BG));
    c->a8 = pow(10.0, -2.0 / (fs * CH));
}

static void cmp_det(cmp_ch_t *c, double fs, double arg)
{
    double D = 1.0 / ((double)1.92307699f * pow(10.0, 0.05 * arg));
    double K = pow(2.0, -arg / 6.0);
    double R = 1.0 / (200.0 * K * D + 2.0 * D * fs);
    c->A110 = (200.0 + 2.0 * fs) * R;
    c->A118 = (200.0 - 2.0 * fs) * R;
    c->A120 = (200.0 * K * D - 2.0 * D * fs) * R;
}

static float cmp_law(int idx, float p)
{
    double raw = 128.0 * p;
    switch (idx) {
    case 0: return (float)(12.0 + raw * (double)0.555555582f);   /* ms, display */
    case 1: return (float)(0.03 + raw * (double)0.0111111114f);  /* s, display (10x short, kept) */
    case 2: return (float)(p * 30.0 - 15.0);
    case 3: return (float)(1.5 + raw * 0.025);                    /* display = DSP + 0.5 (kept) */
    case 4: return (float)(raw * 0.078125 - 5.0);
    case 5: return (float)(p * -16.0);
    default: return p;
    }
}

static void cmp_gain_b(cmp_t *m)
{
    m->B.g = pow(10.0, (0.2 * m->s + m->dB + 6.0) * 0.05);
    m->B.rg = m->B.g * m->B.r;
}

static void cmp_init_ch(cmp_ch_t *c)
{
    c->r = 1.0;
    c->invr = 1.0;
    c->g = 1.0;
    c->rg = 1.0;
    c->E = (0.012 + 28.0 * (double)0.000555555569f) / CMP_B;
    c->H = (0.300000012 + 35.0 * (double)0.111111112f) / CMP_C;
}

static void *cmp_create(void)
{
    cmp_t *m = (cmp_t *)calloc(1, sizeof *m);
    if (!m) return NULL;
    m->fs = 44100.0;
    cmp_init_ch(&m->A);
    cmp_init_ch(&m->B);
    m->w = pow(10.0, -6.0 * 0.05);
    cmp_gain_b(m);
    cmp_coef(&m->A, m->fs);
    cmp_coef(&m->B, m->fs);
    cmp_det(&m->A, m->fs, -16.0);
    cmp_det(&m->B, m->fs, -16.0);
    return m;
}

static void cmp_destroy(void *st) { free(st); }

static void cmp_setup(void *st, float fs, uint32_t mode)
{
    cmp_t *m = (cmp_t *)st;
    (void)mode;
    m->fs = fs;
    cmp_coef(&m->A, m->fs);
    cmp_coef(&m->B, m->fs);
    /* the detector is redesigned by set_params (all bits pushed by the chain) */
}

static void cmp_reset_ch(cmp_ch_t *c)
{
    c->z = c->v = c->c0 = c->c8 = c->d0 = c->d8 = 0.0;
    c->e0 = c->e8 = c->f0 = c->f8 = c->s100 = c->s108 = 0.0;
}

static void cmp_reset(void *st)
{
    cmp_t *m = (cmp_t *)st;
    cmp_reset_ch(&m->A);
    cmp_reset_ch(&m->B);
}

static void cmp_set_params(void *st, const float *p, uint32_t changed)
{
    cmp_t *m = (cmp_t *)st;
    double raw;
    if (changed & 1u) {
        raw = 128.0 * p[0];
        m->A.E = m->B.E = (raw * (double)0.000555555569f + 0.012) / CMP_B;
        cmp_coef(&m->A, m->fs);
        cmp_coef(&m->B, m->fs);
    }
    if (changed & 2u) {
        raw = 128.0 * p[1];
        m->A.H = m->B.H = (raw * (double)0.111111112f + (double)0.300000012f) / CMP_C;
        cmp_coef(&m->A, m->fs);
        cmp_coef(&m->B, m->fs);
    }
    if (changed & 4u) {
        m->dB = p[2] * 30.0 - 15.0;
        m->A.g = pow(10.0, m->dB * 0.05);
        m->A.rg = m->A.g * m->A.r;
        cmp_gain_b(m);
    }
    if (changed & 8u) {
        double r = 128.0 * p[3] * 0.025 + 1.0;
        m->A.r = m->B.r = r;
        m->A.invr = m->B.invr = 1.0 / r;
        m->A.rg = r * m->A.g;
        m->B.rg = r * m->B.g;
    }
    if (changed & 16u) {
        m->s = 128.0 * p[4] * 0.078125 - 5.0;
        m->w = pow(10.0, (0.8 * m->s - 6.0) * 0.05);
        cmp_gain_b(m);
    }
    if (changed & 32u) {
        double arg = p[5] * -16.0;
        cmp_det(&m->A, m->fs, arg);
        cmp_det(&m->B, m->fs, arg);
    }
}

static void cmp_set_tempo(void *st, float spb) { (void)st; (void)spb; }

static double f37(double x) { return fabs(x) < 1e-38 ? 0.0 : x; }
static double f22(double x) { return fabs(x) < 1e-22 ? 0.0 : x; }

/* Fiche section 8, in place on buf[0..n-1]. */
static void cmp_run(cmp_ch_t *c, float *buf, int n)
{
    double z = c->z, v = c->v;
    int i;
    for (i = 0; i < n; i++) {
        double E = z + v, gain, y, X, u;
        gain = (c->invr - E) * c->rg;
        if (gain < 0.01) gain = 0.01;
        y = gain * buf[i];
        X = c->A110 * y + c->A118 * c->s100 - c->A120 * c->s108;
        if (fabs(X) < 1e-38) X = 0.0;
        c->s100 = y;
        c->s108 = X;
        u = fabs(X);
        if (u > E) {
            z = c->b10 * u + c->b11 * c->c0 + c->b12 * c->c8 - f37(c->a1 * c->d0) - f37(c->a2 * c->d8);
            c->d8 = c->d0; c->d0 = z; c->c8 = c->c0; c->c0 = u;
            v = c->b20 * u + c->b21 * c->e0 + c->b22 * c->e8 - c->a1 * c->f0 - c->a2 * c->f8;
            c->f8 = c->f0; c->f0 = v; c->e8 = c->e0; c->e0 = u;
        } else {
            double f1 = f22(c->a0 * c->d0), f2 = f22(c->a8 * c->f0);
            c->c8 = c->c0; c->c0 = f1; c->d8 = c->d0; c->d0 = f1;
            c->e8 = c->e0; c->e0 = f2; c->f8 = c->f0; c->f0 = f2;
            z = f1;
            v = f2;
        }
        buf[i] = (float)y;
    }
    c->z = z;
    c->v = v;
}

static void cmp_process(void *st, float *lr, int frames)
{
    cmp_t *m = (cmp_t *)st;
    float w = (float)m->w;
    int i;
    for (i = 0; i < frames; i++) {
        m->mid[i] = lr[2 * i] + lr[2 * i + 1];
        m->side[i] = lr[2 * i] - lr[2 * i + 1];
    }
    cmp_run(&m->A, m->mid, frames);
    cmp_run(&m->B, m->side, frames);
    for (i = 0; i < frames; i++) {
        lr[2 * i] = m->mid[i] + w * m->side[i];
        lr[2 * i + 1] = m->mid[i] - w * m->side[i];
    }
}

const sp_fx_vt sp_fx_compressor = {
    0x4eb, "Compressor", 6, k_def, k_slew, k_name, k_unit,
    cmp_create, cmp_destroy, cmp_setup, cmp_reset, cmp_set_params,
    cmp_set_tempo, cmp_process, cmp_law,
};
