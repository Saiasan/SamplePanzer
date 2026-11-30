/* sp_fx_tonecontrol.c - Tone Control (effect id 0x4e4), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4e4_tone_control.md (sections 4-9).
 * Passive 3-knob tone stack solved as a 9-state linear system per channel
 * (trapezoidal capacitors), then a "Presence" high shelf and the output
 * level. The design sample rate is frozen at 44100 Hz as in the original
 * (fiche anomaly 12): the curves shift at other host rates.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sp_dsp.h"
#include "sp_fx.h"

#define TC_N 9
#define TC_FS 44100.0

typedef struct {
    int model;
    float low, mid, high, pres, level;
    double F1, R40, G;
    double cA, cB, cC, f;
    double K[TC_N][TC_N];
    double x[2][TC_N];
    sp_biquad_t pf;
} tc_t;

static const float k_def[6] = {0, 90, 127, 56, 0, 48};
static const float k_slew[6] = {-1.0f, 0.0002f, 0.0002f, 0.0002f, 0.0002f, 0.0002f};
static const char *const k_name[6] = {"Model", "Low", "Mid", "High", "Presence", "Level"};
static const char *const k_unit[6] = {"", "", "", "", "", ""};

/* Capacitor values (exact doubles of the fiche, section 9). */
#define C250P 0x1.12e0be826d695p-32   /* 2.5e-10 */
#define C1N   0x1.12e0be826d695p-30   /* 1e-9 */
#define C50P  0x1.b7cdfd9d7bdbbp-35   /* 5e-11 */
#define C470P 0x1.02629e99525dep-31   /* 4.7e-10 */
/* The byte table of the fiche gives 1e-7 for B (0, 5); its model table and
 * the measured responses T1 use 3.3e-8, which is what is implemented. */
#define C470N 0x1.f8a89dc374df5p-22   /* 4.7e-7 */
#define C22N  0x1.79f505f35670cp-26   /* 2.2e-8 */
#define C100N 0x1.ad7f29abcaf48p-24   /* 1e-7 */
#define C33N  0x1.1b77c47680d49p-25   /* 3.3e-8 */
#define C47N  0x1.93ba17cf90b2ap-25   /* 4.7e-8 */
#define C220N 0x1.d87247702c0d0p-23   /* 2.2e-7 */

static int tc_invert(double a[TC_N][TC_N], double inv[TC_N][TC_N])
{
    int i, j, k;
    for (i = 0; i < TC_N; i++)
        for (j = 0; j < TC_N; j++) inv[i][j] = (i == j) ? 1.0 : 0.0;
    for (k = 0; k < TC_N; k++) {
        int piv = k;
        double pv;
        for (i = k + 1; i < TC_N; i++)
            if (fabs(a[i][k]) > fabs(a[piv][k])) piv = i;
        if (fabs(a[piv][k]) < 1e-300) return -1;
        if (piv != k) {
            for (j = 0; j < TC_N; j++) {
                double t = a[k][j]; a[k][j] = a[piv][j]; a[piv][j] = t;
                t = inv[k][j]; inv[k][j] = inv[piv][j]; inv[piv][j] = t;
            }
        }
        pv = a[k][k];
        for (j = 0; j < TC_N; j++) { a[k][j] /= pv; inv[k][j] /= pv; }
        for (i = 0; i < TC_N; i++) {
            double m;
            if (i == k) continue;
            m = a[i][k];
            if (m == 0.0) continue;
            for (j = 0; j < TC_N; j++) { a[i][j] -= m * a[k][j]; inv[i][j] -= m * inv[k][j]; }
        }
    }
    return 0;
}

static void tc_design(tc_t *t)
{
    double L = t->low, Mi = t->mid, H = t->high;
    double F1, F2, A, B, C, R30, R38, R40, G, f, k2;
    double M[TC_N][TC_N];
    switch (t->model) {
    case 0:
        F1 = 100000; F2 = 250000; A = C250P; B = C100N; C = C33N;
        R30 = L * 250000; R38 = Mi * 10000; R40 = (1 - H) * 250000; G = 2.2f; break;
    case 1:
        F1 = 22000; F2 = 50000; A = C1N; B = C470N; C = C220N;
        R30 = L * 50000; R38 = 470; R40 = (1 - H) * 50000; G = 2.4f; break;
    case 2:
        F1 = 100000; F2 = 1e6; A = C50P; B = C22N; C = C22N;
        R30 = L * 1e6; R38 = 1e10 * (1 - L) / (1e6 * (1 - L) + 1e4);
        R40 = (1 - H) * 1e6; G = 1.8f; break;
    case 3:
        F1 = 33000; F2 = 250000; A = C470P; B = C22N; C = C22N;
        R30 = L * 1e6 + (1 - Mi) * 25000; R38 = Mi * 25000; R40 = (1 - H) * 250000; G = 1.0; break;
    case 5:
        F1 = 100000; F2 = 250000; A = C250P; B = C100N; C = C47N;
        R30 = L * 250000; R38 = Mi * 10000; R40 = (1 - H) * 250000; G = 2.2f; break;
    case 6:
        F1 = 100000; F2 = 250000; A = C250P; B = C100N; C = C22N;
        R30 = L * 1e6; R38 = Mi * 25000; R40 = (1 - H) * 250000; G = 2.2f; break;
    default: /* 4 and >= 7 */
        F1 = 33000; F2 = 220000; A = C250P; B = C22N; C = C22N;
        R30 = L * 1e6 + (1 - Mi) * 25000; R38 = Mi * 25000; R40 = (1 - H) * 220000; G = 1.0; break;
    }
    f = 1.0 / F1;
    k2 = 2.0 * TC_FS * F1;
    memset(M, 0, sizeof M);
    M[0][0] = 1; M[0][2] = -1; M[0][3] = -1;
    M[1][1] = -1; M[1][2] = -1; M[1][4] = 1;
    M[2][3] = -1; M[2][4] = -1; M[2][5] = 1;
    M[3][0] = 1; M[3][5] = f * R38; M[3][8] = 1;
    M[4][0] = 1; M[4][1] = -f * F2; M[4][6] = -1; M[4][7] = 1;
    M[5][4] = f * R30; M[5][7] = 1; M[5][8] = -1;
    M[6][1] = -1.0 / (k2 * A); M[6][6] = 1;
    M[7][2] = -1.0 / (k2 * B); M[7][7] = 1;
    M[8][3] = -1.0 / (k2 * C); M[8][8] = 1;
    tc_invert(M, t->K);
    t->F1 = F1; t->R40 = R40; t->G = G; t->f = f;
    t->cA = 1.0 / (k2 * A); t->cB = 1.0 / (k2 * B); t->cC = 1.0 / (k2 * C);
}

static void tc_presence(tc_t *t)
{
    float e = sp_pow10(t->pres * 0.5f);
    sp_biquad_bilinear(&t->pf, 1.0f, 58643.05859375f * e, 309510752.0f,
                       1.0f, 58643.05859375f, 309510752.0f);
}

static void *tc_create(void)
{
    tc_t *t = (tc_t *)calloc(1, sizeof *t);
    if (!t) return NULL;
    t->model = 0;
    t->low = 90.0f / 128.0f; t->mid = 127.0f / 128.0f; t->high = 56.0f / 128.0f;
    t->pres = 0.0f; t->level = 1.0f + 10.0f * 48.0f / 128.0f;
    sp_biquad_init(&t->pf, (float)TC_FS);   /* frozen design rate */
    tc_design(t);
    tc_presence(t);
    return t;
}

static void tc_destroy(void *st) { free(st); }

static void tc_setup(void *st, float fs, uint32_t mode)
{
    (void)st; (void)fs; (void)mode;   /* design rate frozen at 44100 */
}

static void tc_reset(void *st)
{
    tc_t *t = (tc_t *)st;
    memset(t->x, 0, sizeof t->x);
    sp_biquad_reset(&t->pf);
}

static float tc_law(int idx, float p)
{
    if (idx == 0) return (float)(int)(p * 128.0f);
    if (idx == 5) return 1.0f + 10.0f * p;
    return p;
}

static void tc_set_params(void *st, const float *p, uint32_t changed)
{
    tc_t *t = (tc_t *)st;
    if (changed & 1u) {
        int m = (int)tc_law(0, p[0]);
        if (m != t->model) memset(t->x, 0, sizeof t->x);
        t->model = m;
    }
    if (changed & 2u) t->low = p[1];
    if (changed & 4u) t->mid = p[2];
    if (changed & 8u) t->high = p[3];
    if (changed & 15u) tc_design(t);
    if (changed & 16u) { t->pres = p[4]; tc_presence(t); }
    if (changed & 32u) t->level = tc_law(5, p[5]);
}

static void tc_set_tempo(void *st, float spb) { (void)st; (void)spb; }

static float tc_tick(tc_t *t, double *x, float u)
{
    double b[TC_N], nx[TC_N];
    int i, j;
    b[0] = b[1] = b[2] = 0.0;
    b[3] = u * t->f;
    b[4] = b[5] = 0.0;
    b[6] = t->cA * x[1] + x[6];
    b[7] = t->cB * x[2] + x[7];
    b[8] = t->cC * x[3] + x[8];
    for (i = 0; i < TC_N; i++) {
        double s = 0.0;
        for (j = 3; j < TC_N; j++) s += t->K[i][j] * b[j];
        nx[i] = s;
    }
    for (i = 0; i < TC_N; i++) x[i] = nx[i];
    return (float)(t->G * (u - t->F1 * x[6] - t->R40 * x[1]));
}

static void tc_process(void *st, float *lr, int frames)
{
    tc_t *t = (tc_t *)st;
    int i;
    for (i = 0; i < frames; i++) {
        lr[2 * i] = sp_flush(tc_tick(t, t->x[0], lr[2 * i]));
        lr[2 * i + 1] = sp_flush(tc_tick(t, t->x[1], lr[2 * i + 1]));
    }
    sp_biquad_process_stereo(&t->pf, lr, lr, frames);
    for (i = 0; i < 2 * frames; i++) lr[i] *= t->level;
}

const sp_fx_vt sp_fx_tonecontrol = {
    0x4e4, "Tone Control", 6, k_def, k_slew, k_name, k_unit,
    tc_create, tc_destroy, tc_setup, tc_reset, tc_set_params,
    tc_set_tempo, tc_process, tc_law,
};
