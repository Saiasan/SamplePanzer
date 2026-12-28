/* test_fx_rev.c - unit tests of the reverb / cabinet / slicer effects
 * (lot L8). Reference values come from the fiches of handoff/specs_pub.
 * Plate, Hall and Room are checked against literal per-sample models
 * written here from the fiches (hard-coded 44100 delay tables), the
 * Cabinet against an analytic evaluation of its zpk and band FIR.
 * Build and run: sh tests_pub/run_test_fx_rev.sh (from stmpc/). */
#include <complex.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "sp_dsp.h"
#include "sp_fx.h"
#include "sp_fx_cabinet_tab.h"

extern const sp_fx_vt *const sp_fx_grp_rev[];

static int g_fail = 0;
#define CHECK(cond, ...)                                  \
    do {                                                  \
        if (!(cond)) {                                    \
            printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
            printf(__VA_ARGS__);                          \
            printf("\n");                                 \
            g_fail++;                                     \
        }                                                 \
    } while (0)

#define FS 44100.0f
#define PI 3.14159265358979
#define TOL_120DB 1e-6

static const sp_fx_vt *find(uint32_t id)
{
    int i;
    for (i = 0; sp_fx_grp_rev[i]; i++)
        if (sp_fx_grp_rev[i]->id == id) return sp_fx_grp_rev[i];
    return NULL;
}

static void *open_fx(const sp_fx_vt *vt, const float *raw, float fs)
{
    float p[SP_FX_MAX_PARAMS];
    int i;
    void *st = vt->create();
    if (!st) return NULL;
    vt->setup(st, fs, 0);
    if (vt->set_tempo) vt->set_tempo(st, fs * 0.5f);
    vt->reset(st);
    for (i = 0; i < vt->nparams; i++) p[i] = (raw ? raw[i] : vt->def_raw[i]) / 128.0f;
    vt->set_params(st, p, 0xffffffffu);
    return st;
}

static void run(const sp_fx_vt *vt, void *st, float *buf, int n)
{
    int i;
    for (i = 0; i < n; i += SP_FX_BLOCK) {
        int m = n - i < SP_FX_BLOCK ? n - i : SP_FX_BLOCK;
        vt->process(st, buf + 2 * i, m);
    }
}

static int finite_all(const float *b, int n)
{
    int i;
    for (i = 0; i < 2 * n; i++)
        if (!isfinite(b[i])) return 0;
    return 1;
}

static float peak(const float *b, int n)
{
    float m = 0.0f;
    int i;
    for (i = 0; i < 2 * n; i++)
        if (fabsf(b[i]) > m) m = fabsf(b[i]);
    return m;
}

static uint32_t g_rng = 12345u;
static float frand(void)
{
    g_rng = g_rng * 1664525u + 1013904223u;
    return (float)((g_rng >> 8) & 0xffff) / 32768.0f - 1.0f;
}

/* Impulse on L (and R when both), n frames, result in buf. */
static float *impulse_run(const sp_fx_vt *vt, const float *raw, float fs, int n, int both)
{
    float *b = (float *)calloc((size_t)2 * n, sizeof(float));
    void *st = open_fx(vt, raw, fs);
    b[0] = 1.0f;
    if (both) b[1] = 1.0f;
    run(vt, st, b, n);
    vt->destroy(st);
    return b;
}

static double max_err(const float *a, const float *b, int n)
{
    double e = 0.0;
    int i;
    for (i = 0; i < 2 * n; i++) {
        double d = fabs((double)a[i] - b[i]);
        if (d > e || d != d) e = d != d ? 1e9 : d;
    }
    return e;
}

/* ---------------------------------------------------------------------
 * Common: registry, defaults, robustness
 * ------------------------------------------------------------------- */
static void test_registry(void)
{
    static const struct { uint32_t id; const char *name; int np; } k[12] = {
        {0x4b8, "Slicer", 5}, {0x4c4, "Plate Reverb", 5}, {0x4c5, "Hall Reverb", 5},
        {0x4c9, "Room Reverb", 5}, {0x4e5, "Cabinet", 4}, {0x4e6, "Spring Reverb", 2},
        {0x507, "Hall Reverb", 7}, {0x508, "Plate Reverb", 7}, {0x509, "ConvoRoom", 6},
        {0x50a, "Acoustic Resonance", 6},
        {0x50b, "Stereo Imager", 2}, {0x4f5, "Piano Lid", 2}};
    int i, n = 0;
    printf("registry\n");
    while (sp_fx_grp_rev[n]) n++;
    CHECK(n == 12, "group size %d", n);
    CHECK(find(0x4ef) == NULL, "0x4ef must stay out of the lot");
    for (i = 0; i < 12; i++) {
        const sp_fx_vt *vt = find(k[i].id);
        CHECK(vt != NULL, "missing 0x%x", k[i].id);
        if (!vt) continue;
        CHECK(strcmp(vt->name, k[i].name) == 0, "0x%x name %s", k[i].id, vt->name);
        CHECK(vt->nparams == k[i].np, "0x%x nparams %d", k[i].id, vt->nparams);
        CHECK(vt->create && vt->destroy && vt->setup && vt->reset && vt->set_params && vt->process,
              "0x%x vtable", k[i].id);
    }
}

static void test_robust(void)
{
    static const float k_fs[4] = {44100.0f, 48000.0f, 96000.0f, 22050.0f};
    int e, f, t;
    printf("robustness (noise, random knobs, 4 rates)\n");
    for (e = 0; sp_fx_grp_rev[e]; e++) {
        const sp_fx_vt *vt = sp_fx_grp_rev[e];
        for (f = 0; f < 4; f++) {
            for (t = 0; t < 6; t++) {
                float raw[SP_FX_MAX_PARAMS], p[SP_FX_MAX_PARAMS];
                int n = (int)k_fs[f], i, j;
                float *b = (float *)malloc(sizeof(float) * 2 * n);
                void *st;
                for (i = 0; i < vt->nparams; i++)
                    raw[i] = t == 0 ? vt->def_raw[i] : (t == 1 ? 0.0f : (t == 2 ? 127.0f : (float)(int)((frand() + 1.0f) * 64.0f)));
                st = open_fx(vt, raw, k_fs[f]);
                CHECK(st != NULL, "%s create", vt->name);
                if (!st) { free(b); continue; }
                for (i = 0; i < 2 * n; i++) b[i] = 0.5f * frand();
                for (j = 0; j < n; j += SP_FX_BLOCK) {
                    int m = n - j < SP_FX_BLOCK ? n - j : SP_FX_BLOCK;
                    if (j == n / 2) {   /* change every knob mid-run */
                        for (i = 0; i < vt->nparams; i++) p[i] = (float)(int)((frand() + 1.0f) * 64.0f) / 128.0f;
                        vt->set_params(st, p, 0xffffffffu);
                    }
                    vt->process(st, b + 2 * j, m);
                }
                CHECK(finite_all(b, n), "%s fs %g set %d: non finite", vt->name, k_fs[f], t);
                CHECK(peak(b, n) < 1e3f, "%s fs %g set %d: peak %g", vt->name, k_fs[f], t, peak(b, n));
                vt->destroy(st);
                free(b);
            }
        }
    }
}

/* reset() gives the same output again */
static void test_reset(void)
{
    int e;
    printf("reset determinism\n");
    for (e = 0; sp_fx_grp_rev[e]; e++) {
        const sp_fx_vt *vt = sp_fx_grp_rev[e];
        int n = 22050, i;
        float *a = (float *)malloc(sizeof(float) * 2 * n), *b = (float *)malloc(sizeof(float) * 2 * n);
        void *st = open_fx(vt, NULL, FS);
        g_rng = 77u;
        for (i = 0; i < 2 * n; i++) a[i] = 0.3f * frand();
        memcpy(b, a, sizeof(float) * 2 * n);
        run(vt, st, a, n);
        vt->reset(st);
        run(vt, st, b, n);
        CHECK(max_err(a, b, n) == 0.0, "%s: reset not clean (%g)", vt->name, max_err(a, b, n));
        vt->destroy(st);
        free(a);
        free(b);
    }
}

/* ---------------------------------------------------------------------
 * Plate 0x4c4: literal model of sections 5 / 6 (44100, normal set)
 * ------------------------------------------------------------------- */
typedef struct {
    float b[1024];
    int d, w;
    float g;
} ref_dif_t;

static float ref_dif(ref_dif_t *f, float x)
{
    int r = (f->w - f->d) & 1023;
    float v = f->b[r];
    f->b[f->w] = v * f->g + x;
    f->w = (f->w + 1) & 1023;
    return v - x * f->g;
}

static void ref_plate(const float *raw, float *lr, int n, int small)
{
    /* section 5, 44100 */
    const int D1[2] = {small ? 498 : 998, small ? 671 : 1343};
    const int D2[2] = {small ? 1331 : 2663, small ? 1967 : 3931};
    const int RJ[2] = {small ? 6046 : 12094, small ? 5457 : 10921};   /* O_h0 -> h1, O_h1 -> h0 */
    const int LS = small ? 8 : 17;
    const int TAL[3] = {small ? 917 : 1840, small ? 1823 : 3646, small ? 2951 : 5848};
    const int TAR[3] = {small ? 611 : 1222, small ? 1556 : 3116, small ? 3035 : 6069};
    const int TBL[4] = {small ? 3981 : 7968, small ? 4041 : 8090, small ? 3927 : 7853, small ? 5908 : 11818};
    const int TBR[4] = {small ? 3402 : 6812, small ? 4068 : 8138, small ? 5139 : 10277, small ? 5210 : 10426};
    static const int DIF[4] = {158, 210, 409, 560};
    static float A[2][32768], B[2][32768];
    ref_dif_t dif[4];
    double v0 = raw[0] / 128.0, v1 = raw[1] / 128.0, v2 = raw[2] / 128.0, v3 = raw[3] / 128.0;
    float T = (float)(0.8 * pow(3.0, 2.6 * v0));
    float G = (float)pow(0.001, 0.3 / T);
    double c = cos(pow(2.0, 3.0 * v1) * 2000.0 / 44100.0 * 3.1415), y = (c - 1.4142) * 2.41429281;
    float r = (float)(-y - sqrt(y * y - 1.0)), r1 = (float)(1.0 - (-y - sqrt(y * y - 1.0)));
    double a = 0.6 * v2 + 0.3;
    float L = (float)v3, lp[2] = {0, 0}, dx[2] = {0, 0}, dy[2] = {0, 0};
    float dcr = (float)exp(-2.0 * PI * 60.0 / 44100.0), dcg = (1.0f + dcr) * 0.5f;
    int rh = 0, cnt = 0, pas = 16, up = 1, i, k, h;
    memset(A, 0, sizeof A);
    memset(B, 0, sizeof B);
    memset(dif, 0, sizeof dif);
    for (k = 0; k < 4; k++) {
        dif[k].d = DIF[k];
        dif[k].g = (float)(a * (k < 2 ? 0.75 : 0.625));
    }
    for (i = 0; i < n; i++) {
        int w = i & 32767;
        float x = lr[2 * i] + lr[2 * i + 1], o[2];
        double e[2];
        for (k = 0; k < 4; k++) x = ref_dif(&dif[k], x);
        e[0] = (double)x + (double)G * B[1][(w - RJ[1]) & 32767];
        e[1] = (double)x + (double)G * B[0][(w - RJ[0]) & 32767];
        /* modulation: first step at sample 1600, then every 1601 */
        {
            int step = 0;
            if (cnt == 1600) { cnt = 0; step = 1; } else cnt++;
            if (step && ++pas > 32) { pas = 0; up = !up; }
            for (h = 0; h < 2; h++) {
                int rd = (w - D1[h] + rh + (step ? (up ? 1 : -1) : 0)) & 32767;
                float *a1 = A[h];
                if (!step) {
                    a1[rd] = (float)(a1[rd] - 0.7f * e[h]);
                } else if (up) {
                    a1[(rd - 1) & 32767] = (float)(a1[(rd - 1) & 32767] - 0.7f * e[h]);
                    a1[rd] = (float)(a1[rd] - 0.7f * e[h]);
                }
                a1[w] = (float)(a1[rd] * 0.7f + e[h]);
            }
            if (step) rh += up ? 1 : -1;
        }
        for (h = 0; h < 2; h++) {
            float s = (float)((double)lp[h] * r + (double)A[h][(w - D1[h] - LS) & 32767] * r1);
            int r2 = (w - D2[h]) & 32767;
            lp[h] = s;
            B[h][r2] = (float)(B[h][r2] + 0.5f * s);
            B[h][w] = (float)(s - 0.5f * B[h][r2]);
        }
        {
            double aL = A[1][(w - TAL[0]) & 32767] - (double)A[0][(w - TAL[1]) & 32767] + A[1][(w - TAL[2]) & 32767]
                      + B[1][(w - TBL[0] + LS) & 32767] - (double)B[1][(w - TBL[1] + LS) & 32767]
                      - (double)B[0][(w - TBL[2] + LS) & 32767] - (double)B[0][(w - TBL[3] + LS) & 32767];
            double aR = A[0][(w - TAR[0]) & 32767] - (double)A[1][(w - TAR[1]) & 32767] + A[0][(w - TAR[2]) & 32767]
                      - (double)B[1][(w - TBR[0] + LS) & 32767] + B[0][(w - TBR[1] + LS) & 32767]
                      - (double)B[0][(w - TBR[2] + LS) & 32767] - (double)B[1][(w - TBR[3] + LS) & 32767];
            double acc[2] = {aL, aR};
            for (h = 0; h < 2; h++) {
                double yy = (double)dcg * (acc[h] - dx[h]) + (double)dcr * dy[h];
                dx[h] = (float)acc[h];
                dy[h] = (float)yy;
                o[h] = (float)yy;
            }
        }
        lr[2 * i] = (1.0f - L) * lr[2 * i] + 0.1f * L * o[0];
        lr[2 * i + 1] = (1.0f - L) * lr[2 * i + 1] + 0.1f * L * o[1];
    }
}

static void test_plate(void)
{
    const sp_fx_vt *vt = find(0x4c4);
    static const float k_set[4][5] = {
        {64, 64, 64, 34, 64}, {127, 127, 0, 127, 64}, {0, 0, 127, 100, 0}, {100, 30, 90, 127, 1}};
    int s, n = 3 * 44100;
    printf("plate 0x4c4 (literal model, <= -120 dB)\n");
    if (!vt) return;
    CHECK(vt->def_raw[0] == 64 && vt->def_raw[3] == 34, "defaults");
    for (s = 0; s < 4; s++) {
        float *b = impulse_run(vt, k_set[s], FS, n, s & 1);
        float *r = (float *)calloc((size_t)2 * n, sizeof(float));
        double e;
        r[0] = 1.0f;
        if (s & 1) r[1] = 1.0f;
        ref_plate(k_set[s], r, n, (int)(k_set[s][4] / 128.0f * 128.0f) == 0);
        e = max_err(b, r, n);
        printf("  set %d: max err %.3g (%.1f dB), wet peak %.3g\n", s, e, 20.0 * log10(e + 1e-30), peak(r + 2, n - 1));
        CHECK(e <= TOL_120DB, "plate set %d err %g", s, e);
        CHECK(peak(r + 200, n - 100) > 1e-4f, "plate set %d: no tail", s);
        free(b);
        free(r);
    }
    /* law */
    CHECK(fabsf(vt->law(0, 0.5f) - (float)(0.8 * pow(3.0, 1.3))) < 1e-4f, "law Time");
}

/* ---------------------------------------------------------------------
 * Hall 0x4c5: literal model (44100), section 4 / 11 numbers
 * ------------------------------------------------------------------- */
typedef struct {
    float b[4096];
    int d, w;
    float g;
} ref_ap_t;

static float ref_ap(ref_ap_t *f, float x)
{
    int r = (f->w - f->d) & 4095;
    float v = f->b[r];
    f->b[f->w] = v * f->g + x;
    f->w = (f->w + 1) & 4095;
    return v - x * f->g;
}

static void ref_hall(const float *raw, float *lr, int n)
{
    static const int SZ[8] = {1126, 1449, 2156, 2392, 1126, 1611, 1920, 2670};
    static const float WG[4] = {-0.15f, -0.353f, 0.618f, -0.671f};
    static float line[2][32768];
    static ref_ap_t ap[8];
    double p0 = raw[0] / 128.0, p1 = raw[1] / 128.0;
    float T = (float)(0.6 * pow(3.0, 2.0 * p0)), w = (float)(pow(2.0, 3.0 * p1) * 2000.0 * 2.0 * PI);
    float D = raw[2] / 128.0f, L = raw[3] / 128.0f;
    int small = raw[4] / 128.0f <= 0.0f;
    int hw[2] = {small ? 3612 : 14448, small ? 3510 : 14040};
    double alpha = pow(0.001, 0.3 / T) * (1.0 - 0.3 * D) * 0.2, K = 2.0 * 44100.0;
    float wa = (float)(alpha * w);
    double dd = 1.0 / (K + (double)w);
    float b0 = (float)((double)wa * dd), a1 = (float)(((double)w - K) * dd);
    double f[4];
    float x1[2] = {0, 0}, y1[2] = {0, 0};
    int i, k, c;
    f[0] = 0.35 * D + 0.16;
    f[1] = 0.37 * D + 0.16;
    f[2] = 0.36 + 0.2 * D;
    f[3] = 0.46 + 0.1 * D;
    memset(line, 0, sizeof line);
    memset(ap, 0, sizeof ap);
    for (k = 0; k < 8; k++) {
        ap[k].d = SZ[k];
        ap[k].g = (float)(pow(0.001, (double)SZ[k] / 44100.0 / (0.8 * T)) * f[k & 3]);
    }
    if (raw == NULL) return;
    for (i = 0; i < n; i++) {
        int rd = i & 32767, tp = (i + 1200) & 32767;
        float in[2] = {lr[2 * i], lr[2 * i + 1]};
        float s[2];
        s[0] = line[1][rd] - line[0][rd] + in[0];
        s[1] = line[0][rd] - line[1][rd] + in[1];
        for (c = 0; c < 2; c++) {
            float y = s[c], acc = 0.0f, d;
            for (k = 0; k < 4; k++) {
                y = ref_ap(&ap[4 * c + k], y);
                acc = k ? acc + WG[k] * y : WG[0] * y;
            }
            d = (float)((double)y * b0 + (double)x1[c] * b0 - (double)y1[c] * a1);
            x1[c] = y;
            y1[c] = d;
            line[c][(hw[c] + i) & 32767] = d;
            acc += (c ? -0.1f : 0.1f) * line[c][tp];
            lr[2 * i + c] = (1.0f - L) * in[c] + 0.6f * L * acc;
        }
    }
}

static void test_hall(void)
{
    const sp_fx_vt *vt = find(0x4c5);
    static const float k_set[4][5] = {
        {88, 100, 21, 28, 64}, {127, 127, 0, 127, 1}, {0, 0, 127, 100, 0}, {50, 64, 64, 127, 127}};
    int s, n = 3 * 44100;
    printf("hall 0x4c5 (literal model, <= -120 dB)\n");
    if (!vt) return;
    for (s = 0; s < 4; s++) {
        float *b = impulse_run(vt, k_set[s], FS, n, s & 1);
        float *r = (float *)calloc((size_t)2 * n, sizeof(float));
        double e;
        r[0] = 1.0f;
        if (s & 1) r[1] = 1.0f;
        ref_hall(k_set[s], r, n);
        e = max_err(b, r, n);
        printf("  set %d: max err %.3g (%.1f dB)\n", s, e, 20.0 * log10(e + 1e-30));
        CHECK(e <= TOL_120DB, "hall set %d err %g", s, e);
        free(b);
        free(r);
    }
    /* section 11 bench at the defaults: alpha 0.0888 */
    {
        double T = 0.6 * pow(3.0, 2.0 * 88 / 128.0), D = 21 / 128.0;
        double alpha = pow(0.001, 0.3 / T) * (1.0 - 0.3 * D) * 0.2;
        printf("  defaults: T %.3f s alpha %.4f\n", T, alpha);
        CHECK(fabs(T - 2.717) < 0.01, "T default %g", T);
    }
}

/* ---------------------------------------------------------------------
 * Room 0x4c9: model with the section 3 offset table (44100, Size 16)
 * ------------------------------------------------------------------- */
static void ref_room(const float *raw, float *lr, int n)
{
    /* section 3 table, fs 44100 Size 16 */
    enum { R40 = 2910, R54 = 2822, R44 = 1984, R6C = 661, R80 = 617, R70 = 2910, R84 = 2822,
           R48 = 4497, R4C = 3320, R74 = 2954, R50 = 4321, R78 = 3351, R5C = 4497, R60 = 3276,
           R88 = 2866, R64 = 4233, R8C = 3704, R98 = 5103, R9C = 5103 };
    static const int aw[2][5] = {{0, R6C, R70, R74, R78}, {0, R80, R84, R88, R8C}};
    static const int ar[2][5] = {{R40, R44, R48, R4C, R50}, {R54, R44, R5C, R60, R64}};
    static const int ow[2] = {R98, R9C}, orr[2] = {R40, R54};
    static const float g[5] = {0.1f, 0.4f, 0.3f, 0.6f, 0.4f};
    static float b[2][16384];
    float T = (float)(0.1 * pow(3.0, 2.0 * raw[0] / 128.0)), S = 0.03f * (raw[4] / 128.0f) + 0.01f;
    float D = (float)pow(0.001, (S + 0.104) / T), L = raw[3] / 128.0f;
    float sa[2] = {0, 0}, sb[2] = {0, 0};
    int i, c, k;
    memset(b, 0, sizeof b);
    for (i = 0; i < n; i++) {
        float in = lr[2 * i] + lr[2 * i + 1];
        for (c = 0; c < 2; c++) {
            float x = b[c][(orr[c] + i) & 16383], a = b[c][i & 16383], v;
            int wi = (ow[c] + i) & 16383;
            v = sa[c] * D + a * D - sb[c];
            sb[c] = v;
            sa[c] = a;
            b[c][wi] = v + in;
            for (k = 0; k < 5; k++) {
                int w = (aw[c][k] + i) & 16383, rr = (ar[c][k] + i) & 16383;
                b[c][w] -= b[c][rr] * g[k];
                b[c][rr] += b[c][w] * g[k];
            }
            lr[2 * i + c] = (x + b[c][i & 16383]) * (L * 0.15f) + (1.0f - L) * lr[2 * i + c];
        }
    }
}

static void test_room(void)
{
    const sp_fx_vt *vt = find(0x4c9);
    static const float k_set[3][5] = {{40, 64, 64, 64, 16}, {127, 0, 0, 127, 16}, {0, 127, 127, 100, 16}};
    int s, n = 2 * 44100;
    printf("room 0x4c9 (section 3 offsets, Size 16)\n");
    if (!vt) return;
    for (s = 0; s < 3; s++) {
        float *b = impulse_run(vt, k_set[s], FS, n, s & 1);
        float *r = (float *)calloc((size_t)2 * n, sizeof(float));
        double e;
        r[0] = 1.0f;
        if (s & 1) r[1] = 1.0f;
        ref_room(k_set[s], r, n);
        e = max_err(b, r, n);
        printf("  set %d: max err %.3g\n", s, e);
        CHECK(e <= TOL_120DB, "room set %d err %g", s, e);
        free(b);
        free(r);
    }
}

/* ---------------------------------------------------------------------
 * Slicer 0x4b8: step length (section 11 bench), Depth gains
 * ------------------------------------------------------------------- */
static int first_cross(const float *b, int n, float thr, int from, int down)
{
    int i;
    for (i = from; i < n; i++)
        if (down ? b[2 * i] < thr : b[2 * i] > thr) return i;
    return -1;
}

static void test_slicer(void)
{
    const sp_fx_vt *vt = find(0x4b8);
    printf("slicer 0x4b8\n");
    if (!vt) return;
    {   /* Pattern 0 (first row), Depth 127 (0 steps silent), Freq 75 / 0 */
        static const float fq[2] = {75, 0};
        static const int stp[2] = {14739, 29400};
        int t;
        for (t = 0; t < 2; t++) {
            float raw[5] = {0, 127, 0, 0, 0};
            int n = 6 * stp[t], i, c1, c2;
            float *b = (float *)malloc(sizeof(float) * 2 * n);
            void *st;
            raw[4] = fq[t];
            st = open_fx(vt, raw, FS);
            {   /* the tempo entry wins at open (section 11): move Freq alone */
                float p[5];
                for (i = 0; i < 5; i++) p[i] = raw[i] / 128.0f;
                vt->set_params(st, p, 16u);
                vt->reset(st);
            }
            for (i = 0; i < 2 * n; i++) b[i] = 1.0f;
            run(vt, st, b, n);
            /* edges sit on multiples of the step (skip the gate rise from 0) */
            c1 = first_cross(b, n, 0.5f, 300, b[600] > 0.5f);
            c2 = c1 < 0 ? -1 : first_cross(b, n, 0.5f, c1 + 1, b[2 * c1] > 0.5f);
            printf("  Freq %g: edges at %d, %d (step %d)\n", fq[t], c1, c2, stp[t]);
            CHECK(c1 > 0 && abs(c1 - stp[t] * ((c1 + stp[t] / 2) / stp[t])) < 64, "Freq %g edge %d", fq[t], c1);
            CHECK(c2 > 0 && abs(c2 - stp[t] * ((c2 + stp[t] / 2) / stp[t])) < 64, "Freq %g edge2 %d", fq[t], c2);
            CHECK(peak(b, n) <= 1.0001f, "Freq %g peak", fq[t]);
            vt->destroy(st);
            free(b);
        }
    }
    {   /* Depth 64 -> 0 steps at -20 dB, Depth 127 -> 0 */
        static const float dp[2] = {64, 127};
        static const float gx[2] = {0.1f, 0.0f};
        int t;
        for (t = 0; t < 2; t++) {
            float raw[5] = {0, 0, 0, 0, 75}, mn = 2.0f;
            int n = 4 * 14739, i;
            float *b = (float *)malloc(sizeof(float) * 2 * n);
            void *st;
            raw[1] = dp[t];
            st = open_fx(vt, raw, FS);
            for (i = 0; i < 2 * n; i++) b[i] = 1.0f;
            run(vt, st, b, n);
            for (i = 1000; i < n; i++) if (b[2 * i] < mn) mn = b[2 * i];   /* after the rise */
            printf("  Depth %g: min gain %.5f\n", dp[t], mn);
            CHECK(fabsf(mn - gx[t]) < 2e-3f, "Depth %g min %g", dp[t], mn);
            vt->destroy(st);
            free(b);
        }
    }
}

/* ---------------------------------------------------------------------
 * Spring 0x4e6: literal model of section 2, section 3 measurements
 * ------------------------------------------------------------------- */
/* Literal per-sample model written from the fiche (any fs). */
static void ref_spring(const float *raw, float fs, float *lr, int n)
{
    static const double ts[4] = {0.0297, 0.033, 0.0411, 0.0437};
    double cur0 = raw[0] / 128.0, wet = raw[1] / 128.0f;
    double T = (double)(float)(cur0 * 127.0 * (double)0.0375f + (double)0.2f);
    double k = 2.0 * fs, k2 = k * k, d, bx1 = 0, bx2 = 0, by1 = 0, by2 = 0;
    float bb0, bb1, bb2, ba1, ba2;
    double A = pow(10.0, 0.2), w = 2.0 * PI * 700.0 / (double)(int)fs, al = sin(w) / 0.6, nn = 1.0 + al / A;
    double e0 = (1.0 + al * A) / nn, e1 = -2.0 * cos(w) / nn, e2 = (1.0 - al * A) / nn, f2 = (1.0 - al / A) / nn;
    double ex1 = 0, ex2 = 0, ey1 = 0, ey2 = 0, g[4];
    float *buf[4];
    int len[4], sz[4], rd[4], wr[4], i, c;
    d = 1.0 / (k * 34556.5f + k2 + 1.776424e8f);
    bb0 = (float)(k * 34556.5f * d);
    bb1 = 0.0f;
    bb2 = (float)(-k * 34556.5f * d);
    ba1 = (float)((1.776424e8f - k2) * d * 2.0);
    ba2 = (float)((k2 - k * 34556.5f + 1.776424e8f) * d);
    for (c = 0; c < 4; c++) {
        len[c] = (int)(fs * ts[c]);
        if (len[c] < 1) len[c] = 1;
        for (sz[c] = 1; sz[c] <= len[c]; sz[c] <<= 1) {}
        buf[c] = (float *)calloc((size_t)sz[c], sizeof(float));
        rd[c] = 0;
        wr[c] = len[c] % sz[c];
        g[c] = pow(0.001, len[c] / (fs * T));
    }
    for (i = 0; i < n; i++) {
        float l = lr[2 * i], r = lr[2 * i + 1], a, b = 0.0f, y;
        double v;
        a = (float)((double)((l + r) * 0.4f) * 0.5);
        v = bx2 * bb2 + bx1 * bb1 + (double)a * bb0 - by2 * ba2 - by1 * ba1;
        y = (float)v;
        if (fabsf(y) < 1.17549435e-38f) y = 0.0f;
        bx2 = bx1; bx1 = a; by2 = by1; by1 = y;
        v = e0 * y + e1 * ex1 + e2 * ex2 - e1 * ey1 - f2 * ey2;
        ex2 = ex1; ex1 = y; ey2 = ey1; ey1 = v;
        a = (float)v;
        for (c = 0; c < 4; c++) {
            float o = buf[c][rd[c]], s = (float)(o * g[c] + a);
            if (fabsf(s) < 1.17549435e-38f) s = 0.0f;
            buf[c][wr[c]] = s;
            rd[c] = (rd[c] + 1) % sz[c];
            wr[c] = (wr[c] + 1) % sz[c];
            b += o;
        }
        b = b * (float)wet * 0.5f;
        lr[2 * i] = b + l;
        lr[2 * i + 1] = b + r;
    }
    for (c = 0; c < 4; c++) free(buf[c]);
}

/* RMS of out - in over [from, n) on channel ch, in dB re the input RMS. */
static double wet_db(const float *out, const float *in, int from, int n, int ch)
{
    double se = 0.0, si = 0.0;
    int i;
    for (i = from; i < n; i++) {
        double w = (double)out[2 * i + ch] - in[2 * i + ch];
        se += w * w;
        si += (double)in[2 * i + ch] * in[2 * i + ch];
    }
    return 10.0 * log10(se / si);
}

static void test_spring(void)
{
    const sp_fx_vt *vt = find(0x4e6);
    printf("spring 0x4e6\n");
    if (!vt) return;
    CHECK(vt->nparams == 2 && vt->def_raw[0] == 80.0f && vt->def_raw[1] == 41.0f, "descriptor");
    CHECK(!strcmp(vt->pname[0], "Time") && !strcmp(vt->pname[1], "Level"), "names");
    CHECK(vt->slew && vt->slew[0] == 0.0002f && vt->slew[1] == 0.0002f, "slew");
    {   /* Time law and RT60 = Time (section 3) */
        /* Fiche section 3 gives 4.96 s for code 127, which is the law at
         * cur = 1; with cur = 127/128 (section 1) the law gives 4.925 s. */
        static const float code[4] = {80, 64, 127, 0}, want[4] = {3.18f, 2.58f, 4.925f, 0.2f};
        int c;
        for (c = 0; c < 4; c++) {
            float t = vt->law(0, code[c] / 128.0f);
            printf("  Time %g -> %.3f s\n", code[c], t);
            CHECK(fabsf(t - want[c]) < 0.006f, "Time %g -> %g s (want %g)", code[c], t, want[c]);
        }
    }
    {   /* impulse / noise vs literal model, 3 rates, several knobs */
        static const float k_fs[3] = {44100.0f, 48000.0f, 22050.0f};
        static const float knob[4][2] = {{80, 41}, {0, 127}, {127, 127}, {64, 0}};
        int f, q;
        double worst = 0.0;
        for (f = 0; f < 3; f++)
            for (q = 0; q < 4; q++) {
                int n = (int)k_fs[f] * 2, i;
                float *a = (float *)calloc((size_t)2 * n, sizeof(float)), *b = (float *)calloc((size_t)2 * n, sizeof(float));
                void *st = open_fx(vt, knob[q], k_fs[f]);
                g_rng = 5u + (unsigned)q;
                a[0] = 1.0f;
                for (i = 2000; i < 2 * n / 4; i++) a[i] = 0.4f * frand();   /* impulse then noise then tail */
                memcpy(b, a, sizeof(float) * 2 * n);
                run(vt, st, a, n);
                ref_spring(knob[q], k_fs[f], b, n);
                if (max_err(a, b, n) > worst) worst = max_err(a, b, n);
                vt->destroy(st);
                free(a);
                free(b);
            }
        printf("  vs literal model (3 rates x 4 settings): max err %.3g (%.1f dB)\n", worst, 20.0 * log10(worst + 1e-30));
        CHECK(worst <= TOL_120DB, "spring vs model %g", worst);
    }
    {   /* measured decay of the impulse response: RT60 at Time 80 */
        float raw[2] = {80, 127};
        int n = 44100 * 5, i, from = 44100 / 10, blk = 4410;
        float *b = impulse_run(vt, raw, FS, n, 1);
        double e0 = 0.0, e1 = 0.0, rt;
        for (i = from; i < from + blk; i++) e0 += (double)b[2 * i] * b[2 * i];
        for (i = from + 44100; i < from + 44100 + blk; i++) e1 += (double)b[2 * i] * b[2 * i];
        rt = 60.0 / (10.0 * log10(e0 / e1));   /* dB per second -> s for 60 dB */
        for (i = 1; i < n; i++)
            if (b[2 * i] != b[2 * i + 1]) break;
        printf("  Time 80: measured RT60 %.2f s (fiche 3.18), L == R: %s\n", rt, i == n ? "yes" : "no");
        CHECK(fabs(rt - 3.18) < 0.1, "RT60 %g", rt);
        CHECK(i == n, "wet differs L/R at %d", i);
        free(b);
    }
    {   /* Level 127, sine L = R of amplitude 0.1, 10 s, RMS of the second
         * half of the wet re the input (fiche section 3 table). The combs
         * ripple +-10 dB around 2 kHz: always compare at the exact frequency.
         * The fiche omits the Time knob: its values are met at Time 64 (to
         * 0.01 dB), not at the default 80 (up to 1 dB off at 2000 Hz). */
        static const double fr[7] = {100.0, 700.0, 2000.0, 2100.0, 2121.0, 2200.0, 8000.0};
        static const double want[7] = {-22.76, -4.06, 7.24, -2.80, 9.79, -1.34, -7.44};
        int q;
        for (q = 0; q < 7; q++) {
            float raw[2] = {64, 127};
            int n = 44100 * 10, i;
            float *a = (float *)malloc(sizeof(float) * 2 * n), *in = (float *)malloc(sizeof(float) * 2 * n);
            void *st = open_fx(vt, raw, FS);
            double db;
            for (i = 0; i < n; i++) a[2 * i] = a[2 * i + 1] = (float)(0.1 * sin(2.0 * PI * fr[q] * i / 44100.0));
            memcpy(in, a, sizeof(float) * 2 * n);
            run(vt, st, a, n);
            db = wet_db(a, in, n / 2, n, 0);
            printf("  Time 64 Level 127 sine %g Hz: wet %+.2f dB (fiche %+.2f)\n", fr[q], db, want[q]);
            CHECK(fabs(db - want[q]) < 0.05, "wet at %g Hz: %g dB", fr[q], db);
            vt->destroy(st);
            free(a);
            free(in);
        }
    }
}

/* ---------------------------------------------------------------------
 * Cabinet 0x4e5: DFT of the impulse response vs analytic F * H_a * bell
 * ------------------------------------------------------------------- */
static double complex cab_ref(int m, int t, int p, int d, double fs, double f)
{
    const cab_model_t *md = &cab_models[m];
    const cab_g_t *g = &cab_g[m * 8 + t * 4 + p * 2 + d];
    double w = 2.0 * PI * f / fs, K = 2.0 * fs;
    double complex z = cexp(I * w), s = K * (z - 1.0) / (z + 1.0), F = 0.0, H, bell;
    int k, n = md->n;
    double gk[20];
    int dk[20], nt = n;
    for (k = 0; k < n; k++) {
        dk[k] = fs == 44100.0 ? md->band[k].i44 : md->band[k].i48;
        gk[k] = md->band[k].g;
    }
    if (p)
        for (k = 0; k < n; k++) gk[k] = (float)(gk[k] * ((double)dk[k] / dk[n - 1] + 1.2));
    if (d) {
        for (k = md->dist_first; k <= md->dist_last && k < n; k++) gk[k] = (float)(gk[k] * md->dist_mul);
        if (md->has_extra) {
            dk[n] = fs == 44100.0 ? md->extra.i44 : md->extra.i48;
            gk[n] = md->extra.g;
            nt = n + 1;
        }
    }
    for (k = 0; k < nt; k++) F += gk[k] * cexp(-I * w * (dk[k] & 2047));
    H = g->k;
    for (k = 0; k < g->nsec; k++) {
        const double *q = g->sec[k];
        double complex z1 = 2.0 * PI * (q[1] + I * q[2]), p1 = 2.0 * PI * (q[5] + I * q[6]);
        H *= (s - z1) / (s - p1);
        if (q[0] > 1.5) {
            double complex z2 = 2.0 * PI * (q[3] + I * q[4]), p2 = 2.0 * PI * (q[7] + I * q[8]);
            H *= (s - z2) / (s - p2);
        }
    }
    bell = 1.0;
    if (t) {
        double w0 = 2.0 * PI * 1100.0, bw = w0 / 0.8, gb = pow(10.0, 0.25);
        bell = (s * s + gb * bw * s + w0 * w0) / (s * s + bw * s + w0 * w0);
    }
    return F * H * bell;
}

static void test_cabinet(void)
{
    const sp_fx_vt *vt = find(0x4e5);
    static const double fq[7] = {80, 200, 500, 1000, 2500, 5000, 10000};
    int m, t, p, d, r, n = 32768, nbad = 0;
    double worst = 0.0;
    printf("cabinet 0x4e5 (impulse DFT vs analytic zpk, 64 settings x 2 rates)\n");
    if (!vt) return;
    {   /* bypass default */
        float *b = impulse_run(vt, NULL, FS, 256, 1);
        CHECK(b[0] == 1.0f && b[1] == 1.0f && peak(b + 2, 127) == 0.0f, "bypass not dry");
        free(b);
    }
    for (r = 0; r < 2; r++) {
        double fs = r ? 48000.0 : 44100.0;
        for (m = 0; m < 8; m++)
            for (t = 0; t < 2; t++)
                for (p = 0; p < 2; p++)
                    for (d = 0; d < 2; d++) {
                        float raw[4];
                        float *b;
                        int k, i;
                        double ref_pk = 0.0;
                        double complex Hm[7], Hr[7];
                        raw[0] = (float)m;
                        raw[1] = t ? 127.0f : 0.0f;
                        raw[2] = d ? 64.0f : 0.0f;
                        raw[3] = p ? 64.0f : 0.0f;
                        b = impulse_run(vt, raw, (float)fs, n, 0);
                        CHECK(finite_all(b, n), "cab M%d T%d P%d D%d fs %g non finite", m, t, p, d, fs);
                        for (k = 0; k < 7; k++) {
                            double w = 2.0 * PI * fq[k] / fs;
                            Hm[k] = 0.0;
                            for (i = 0; i < n; i++) Hm[k] += b[2 * i] * cexp(-I * w * i);
                            Hr[k] = cab_ref(m, t, p, d, fs, fq[k]);
                            if (cabs(Hr[k]) > ref_pk) ref_pk = cabs(Hr[k]);
                        }
                        for (k = 0; k < 7; k++) {
                            double e = cabs(Hm[k] - Hr[k]) / ref_pk;
                            if (e > worst) worst = e;
                            if (e > 1e-3) {
                                nbad++;
                                if (nbad < 8)
                                    printf("  M%d T%d P%d D%d fs %g f %g: |H| %.4g ref %.4g\n", m, t, p, d, fs,
                                           fq[k], cabs(Hm[k]), cabs(Hr[k]));
                            }
                        }
                        CHECK(peak(b + 2 * (n - 64), 64) < 1e-4f * (float)ref_pk + 1e-9f,
                              "cab M%d T%d P%d D%d fs %g: tail not decayed", m, t, p, d, fs);
                        free(b);
                    }
    }
    printf("  worst relative error %.3g (%.1f dB)\n", worst, 20.0 * log10(worst + 1e-30));
    CHECK(nbad == 0, "cabinet: %d frequency points off", nbad);
    CHECK(vt->law(0, 90.0f / 128.0f) == 9.0f, "law Model bypass");
}

/* ---------------------------------------------------------------------
 * CSR Hall (0x507): a decaying stereo tail from an impulse on L (sent
 * after the 0.17 s input gain glide), a longer
 * tail with a larger Rev Time, Mix 0 exactly dry once the mix glide is
 * over, and the High Freq law.
 * ------------------------------------------------------------------- */
static double energy(const float *b, int i0, int i1)
{
    double e = 0.0;
    int i;
    for (i = 2 * i0; i < 2 * i1; i++) e += (double)b[i] * b[i];
    return e;
}

/* impulse on L at frame 10000, output from there */
static float *csr_impulse(const sp_fx_vt *vt, const float *raw, int n)
{
    const int d = 10000;
    float *b = (float *)calloc((size_t)2 * (n + d), sizeof(float));
    void *st = open_fx(vt, raw, FS);
    b[2 * d] = 1.0f;
    run(vt, st, b, n + d);
    vt->destroy(st);
    memmove(b, b + 2 * d, sizeof(float) * 2 * n);
    return b;
}

static void test_csr_hall(void)
{
    const sp_fx_vt *vt = find(0x507);
    float raw[7], *h, *x, *b;
    const int n = (int)(3.0f * FS), h1 = (int)(0.5f * FS), s1 = (int)FS;
    double e1, e2, eR, eLong;
    void *st;
    int i, same = 1;
    printf("csr hall\n");
    CHECK(vt != NULL, "0x507 missing");
    if (!vt) return;
    for (i = 0; i < 7; i++) raw[i] = vt->def_raw[i];
    h = csr_impulse(vt, raw, n);
    CHECK(finite_all(h, n), "not finite");
    e1 = energy(h, h1, s1);
    e2 = energy(h, 2 * s1 + h1, n);
    for (eR = 0.0, i = h1; i < s1; i++) eR += (double)h[2 * i + 1] * h[2 * i + 1];
    CHECK(e1 > 1e-6, "no tail (%g)", e1);
    CHECK(e2 < e1 * 0.1, "tail does not decay (%g %g)", e1, e2);
    CHECK(eR > e1 * 0.1, "no right channel (%g of %g)", eR, e1);
    printf("  tail 0.5-1 s %.3g, 2.5-3 s %.3g\n", e1, e2);
    free(h);
    raw[2] = 124;
    h = csr_impulse(vt, raw, n);
    eLong = energy(h, 2 * s1 + h1, n);
    CHECK(eLong > e2 * 4.0, "Rev Time max not longer (%g vs %g)", eLong, e2);
    free(h);
    for (i = 0; i < 7; i++) raw[i] = vt->def_raw[i];
    raw[0] = 0;
    x = (float *)malloc(sizeof(float) * 2 * s1);
    b = (float *)malloc(sizeof(float) * 2 * s1);
    for (i = 0; i < 2 * s1; i++) x[i] = b[i] = 0.5f * frand();
    st = open_fx(vt, raw, FS);
    run(vt, st, b, s1);
    vt->destroy(st);
    for (i = 2 * h1; i < 2 * s1; i++) same &= b[i] == x[i];
    CHECK(same, "Mix 0 is not dry after the glide");
    free(x); free(b);
    CHECK(fabsf(vt->law(4, 97.0f / 128.0f) - 3767.0f) < 20.0f, "law High Freq %g", vt->law(4, 97.0f / 128.0f));
    CHECK(vt->law(6, 1.0f) == 40.0f, "law Size");
}

/* ---------------------------------------------------------------------
 * CSR Plate (0x508): a decaying stereo tail from an impulse on L, a
 * longer tail with Rev Time max, Mix 0 exactly dry once the mix glide is
 * over, and the Low Time / High Freq / Size laws.
 * ------------------------------------------------------------------- */
static void test_csr_plate(void)
{
    const sp_fx_vt *vt = find(0x508);
    float raw[7], *h, *x, *b;
    const int n = (int)(3.0f * FS), h1 = (int)(0.5f * FS), s1 = (int)FS;
    double e1, e2, eR, eLong;
    void *st;
    int i, same = 1;
    printf("csr plate\n");
    CHECK(vt != NULL, "0x508 missing");
    if (!vt) return;
    for (i = 0; i < 7; i++) raw[i] = vt->def_raw[i];
    h = csr_impulse(vt, raw, n);
    CHECK(finite_all(h, n), "not finite");
    e1 = energy(h, h1, s1);
    e2 = energy(h, 2 * s1 + h1, n);
    for (eR = 0.0, i = h1; i < s1; i++) eR += (double)h[2 * i + 1] * h[2 * i + 1];
    CHECK(e1 > 1e-6, "no tail (%g)", e1);
    CHECK(e2 < e1 * 0.1, "tail does not decay (%g %g)", e1, e2);
    CHECK(eR > e1 * 0.1, "no right channel (%g of %g)", eR, e1);
    printf("  tail 0.5-1 s %.3g, 2.5-3 s %.3g\n", e1, e2);
    free(h);
    raw[2] = 128;
    h = csr_impulse(vt, raw, n);
    CHECK(finite_all(h, n), "Rev Time max not finite");
    eLong = energy(h, 2 * s1 + h1, n);
    CHECK(eLong > e2 * 4.0, "Rev Time max not longer (%g vs %g)", eLong, e2);
    free(h);
    for (i = 0; i < 7; i++) raw[i] = vt->def_raw[i];
    raw[0] = 0;
    x = (float *)malloc(sizeof(float) * 2 * s1);
    b = (float *)malloc(sizeof(float) * 2 * s1);
    for (i = 0; i < 2 * s1; i++) x[i] = b[i] = 0.5f * frand();
    st = open_fx(vt, raw, FS);
    run(vt, st, b, s1);
    vt->destroy(st);
    for (i = 2 * h1; i < 2 * s1; i++) same &= b[i] == x[i];
    CHECK(same, "Mix 0 is not dry after the glide");
    free(x); free(b);
    CHECK(fabsf(vt->law(3, 1.0f) - 4.0f) < 1e-5f, "law Low Time %g", vt->law(3, 1.0f));
    CHECK(fabsf(vt->law(4, 97.0f / 128.0f) - 3767.0f) < 20.0f, "law High Freq %g", vt->law(4, 97.0f / 128.0f));
    CHECK(vt->law(6, 1.0f) == 40.0f, "law Size");
}

/* ---------------------------------------------------------------------
 * Convolution Reverb (0x509). Without its wav files (SP_TEST_IR_DIR) it
 * must leave the buffer untouched. With them: Mix 0 is the dry signal,
 * the output of a noise burst equals the direct convolution with the
 * measured impulse response (zero latency, every partition level), and
 * Time max plays the room 1.25 times slower than Time 0.
 * ------------------------------------------------------------------- */
static double centroid(const float *b, int n)
{
    double s = 0.0, w = 0.0;
    int i;
    for (i = 0; i < n; i++) {
        double e = (double)b[2 * i] * b[2 * i];
        s += e * i;
        w += e;
    }
    return w > 0.0 ? s / w : 0.0;
}

static void test_conv_reverb(void)
{
    const sp_fx_vt *vt = find(0x509);
    /* IR, Time, HP, LP, Stereo, Mix: time 0 = kernel at the engine rate,
     * filters off, full width, wet only */
    float raw[6] = {2, 0, 0, 128, 128, 128}, *b, *h, *x, *hh;
    const int n = 20000, nh = 48000;
    double e = 0.0, pk = 0.0, c0, c1;
    void *st;
    int i, j, same = 1;
    printf("convolution reverb\n");
    if (!vt) return;
    b = (float *)malloc(sizeof(float) * 2 * n);
    x = (float *)malloc(sizeof(float) * 2 * n);
    for (i = 0; i < 2 * n; i++) x[i] = i < 2 * 9000 ? 0.5f * frand() : 0.0f;
    memcpy(b, x, sizeof(float) * 2 * n);
    st = open_fx(vt, NULL, FS);
    run(vt, st, b, n);
    vt->destroy(st);
    for (i = 0; i < 2 * n; i++) same &= b[i] == x[i];
    if (same) {
        printf("  wav files not available (SP_TEST_IR_DIR unset): transparent\n");
        free(b); free(x);
        return;
    }
    raw[5] = 0;
    memcpy(b, x, sizeof(float) * 2 * n);
    st = open_fx(vt, raw, FS);
    run(vt, st, b, n);
    vt->destroy(st);
    CHECK(max_err(b, x, n) == 0.0, "Mix 0 is not the dry signal (%g)", max_err(b, x, n));
    raw[5] = 128;
    h = impulse_run(vt, raw, FS, nh, 0);   /* L = 0.55 irL, R = 0.45 irR */
    hh = (float *)malloc(sizeof(float) * 2 * n);
    for (i = 0; i < n; i++) { hh[2 * i] = h[2 * i] / 0.55f; hh[2 * i + 1] = h[2 * i + 1] / 0.45f; }
    memcpy(b, x, sizeof(float) * 2 * n);
    st = open_fx(vt, raw, FS);
    run(vt, st, b, n);
    vt->destroy(st);
    for (i = 0; i < n; i++) {
        double ya = 0.0, yb = 0.0;
        for (j = 0; j <= i; j++) {
            double a = 0.55 * x[2 * j] + 0.45 * x[2 * j + 1], c = 0.55 * x[2 * j + 1] + 0.45 * x[2 * j];
            ya += a * hh[2 * (i - j)];
            yb += c * hh[2 * (i - j) + 1];
        }
        if (fabs(ya - b[2 * i]) > e) e = fabs(ya - b[2 * i]);
        if (fabs(yb - b[2 * i + 1]) > e) e = fabs(yb - b[2 * i + 1]);
        if (fabs(ya) > pk) pk = fabs(ya);
    }
    printf("  noise burst vs direct convolution: max err %.3g (peak %.3g)\n", e, pk);
    CHECK(e < 1e-4 * pk, "partitioned convolution off by %g", e);
    c0 = centroid(h, nh);
    free(h);
    raw[1] = 128;
    h = impulse_run(vt, raw, FS, nh, 0);
    c1 = centroid(h, nh);
    printf("  energy centroid Time 0 %.0f, Time max %.0f samples (ratio %.3f)\n", c0, c1, c1 / c0);
    CHECK(fabs(c1 / c0 - 1.25) < 0.05, "Time ratio %.3f", c1 / c0);
    free(h); free(hh); free(b); free(x);
}

/* ---------------------------------------------------------------------
 * Acoustic Resonance (0x50a). Without its wav files it stays transparent.
 * ------------------------------------------------------------------- */
static void test_acoustic_res(void)
{
    const sp_fx_vt *vt = find(0x50a);
    /* Instrument 0 (Sustain On), Timbre 0.5 = kernel at the engine rate,
     * Width 1, Level 1, Control 1 */
    float raw[6] = {0, 64, 128, 128, 128, 1}, *b, *x, *h;
    const int n = 8000;
    const double k = 0.1 * 0x1.d2f316p-1;   /* Level^2 * 0.1, -0.8 dB */
    double e = 0.0, pk = 0.0, d;
    void *st;
    int i, j, same = 1, rz = 1;
    printf("acoustic resonance\n");
    if (!vt) return;
    b = (float *)malloc(sizeof(float) * 2 * n);
    x = (float *)malloc(sizeof(float) * 2 * n);
    for (i = 0; i < 2 * n; i++) x[i] = i < 2 * 4000 ? 0.5f * frand() : 0.0f;
    memcpy(b, x, sizeof(float) * 2 * n);
    st = open_fx(vt, raw, FS);
    run(vt, st, b, n);
    vt->destroy(st);
    for (i = 0; i < 2 * n; i++) same &= b[i] == x[i];
    if (same) {
        printf("  wav files not available: transparent\n");
        free(b); free(x);
        return;
    }
    raw[3] = 0;                                         /* Level 0 */
    memcpy(b, x, sizeof(float) * 2 * n);
    st = open_fx(vt, raw, FS); run(vt, st, b, n); vt->destroy(st);
    CHECK(max_err(b, x, n) == 0.0, "Level 0 is not the dry signal (%g)", max_err(b, x, n));
    raw[3] = 128; raw[4] = 0;                           /* Sustain On, Control 0 */
    memcpy(b, x, sizeof(float) * 2 * n);
    st = open_fx(vt, raw, FS); run(vt, st, b, n); vt->destroy(st);
    CHECK(max_err(b, x, n) == 0.0, "Control 0 with Sustain On is not dry (%g)", max_err(b, x, n));
    raw[5] = 0;                                         /* Sustain Off: Control unused */
    memcpy(b, x, sizeof(float) * 2 * n);
    st = open_fx(vt, raw, FS); run(vt, st, b, n); vt->destroy(st);
    CHECK(max_err(b, x, n) > 1e-4, "Sustain Off with Control 0 stays dry");
    {                                                   /* another instrument: still heard, and back */
        float v[6], c[2 * 512];
        for (i = 0; i < 6; i++) v[i] = raw[i] / 128.0f;
        st = open_fx(vt, raw, FS);
        for (j = 0; j < 2; j++) {
            v[0] = j ? 0.0f : 1.0f / 128.0f;
            vt->set_params(st, v, 1u);
            memcpy(c, x, sizeof c);
            run(vt, st, c, 512);
            CHECK(max_err(c, x, 512) > 1e-5, "instrument change %d leaves the sound dry", j);
        }
        vt->destroy(st);
    }
    raw[5] = 1; raw[4] = 128;
    h = impulse_run(vt, raw, FS, n, 0);                 /* L only: R stays silent */
    for (i = 0; i < n; i++) rz &= h[2 * i + 1] == 0.0f;
    CHECK(rz, "Width 1 leaks L into R");
    free(h);
    h = impulse_run(vt, raw, FS, n, 1);
    h[0] -= 1.0f; h[1] -= 1.0f;                         /* wet impulse response */
    memcpy(b, x, sizeof(float) * 2 * n);
    st = open_fx(vt, raw, FS); run(vt, st, b, n); vt->destroy(st);
    for (i = 0; i < n; i++) {
        double ya = x[2 * i], yb = x[2 * i + 1];
        for (j = 0; j <= i; j++) {
            ya += x[2 * j] * (double)h[2 * (i - j)];
            yb += x[2 * j + 1] * (double)h[2 * (i - j) + 1];
        }
        if (fabs(ya - b[2 * i]) > e) e = fabs(ya - b[2 * i]);
        if (fabs(yb - b[2 * i + 1]) > e) e = fabs(yb - b[2 * i + 1]);
        if (fabs(ya - x[2 * i]) > pk) pk = fabs(ya - x[2 * i]);
    }
    printf("  noise burst vs direct convolution: max err %.3g (wet peak %.3g, gain %.4f)\n", e, pk, k);
    CHECK(e < 1e-4 * pk, "partitioned convolution off by %g", e);
    raw[2] = 0;                                         /* Width 0: mono resonance */
    memcpy(b, x, sizeof(float) * 2 * n);
    st = open_fx(vt, raw, FS); run(vt, st, b, n); vt->destroy(st);
    for (i = 0, d = 0.0; i < n; i++) {
        double t = fabs((b[2 * i] - x[2 * i]) - (b[2 * i + 1] - x[2 * i + 1]));
        if (t > d) d = t;
    }
    CHECK(d < 1e-6, "Width 0 is not mono (%g)", d);
    free(h); free(b); free(x);
}

/* ---------------------------------------------------------------------
 * CPU cost (information): seconds of compute per second of audio
 * ------------------------------------------------------------------- */
static void bench_cpu(void)
{
    int e;
    printf("cpu (host, default knobs, 10 s of noise at 44100)\n");
    for (e = 0; sp_fx_grp_rev[e]; e++) {
        const sp_fx_vt *vt = sp_fx_grp_rev[e];
        float raw[SP_FX_MAX_PARAMS], b[2 * SP_FX_BLOCK];
        int i, j, nb = 10 * 44100 / SP_FX_BLOCK;
        void *st;
        clock_t c0;
        double sec;
        for (i = 0; i < vt->nparams; i++) raw[i] = vt->def_raw[i];
        if (vt->id == 0x4e5) raw[0] = 7;   /* not the bypass */
        st = open_fx(vt, raw, FS);
        c0 = clock();
        for (j = 0; j < nb; j++) {
            for (i = 0; i < 2 * SP_FX_BLOCK; i++) b[i] = 0.25f * frand();
            vt->process(st, b, SP_FX_BLOCK);
        }
        sec = (double)(clock() - c0) / CLOCKS_PER_SEC;
        printf("  %-14s %.2f %% of real time\n", vt->name, 100.0 * sec / 10.0);
        vt->destroy(st);
    }
}

/* ---------------------------------------------------------------------
 * Stereo Imager (0x50b): W = 1 - 2 * Width, left = a + W*b, right = b + W*a
 * (a, b swapped by Invert), exact in f32 with the product taken first.
 * ------------------------------------------------------------------- */
static void test_stereo_imager(void)
{
    const sp_fx_vt *vt = find(0x50b);
    static const float wr[5] = {64, 0, 128, 32, 93};
    const int n = 1000;
    float *b, *x;
    int t, inv, i, bad;
    printf("stereo imager\n");
    if (!vt) return;
    b = (float *)malloc(sizeof(float) * 2 * n);
    x = (float *)malloc(sizeof(float) * 2 * n);
    for (i = 0; i < 2 * n; i++) x[i] = 0.7f * frand();
    for (t = 0; t < 5; t++)
        for (inv = 0; inv < 2; inv++) {
            float raw[2], kv, w;
            void *st;
            raw[0] = wr[t]; raw[1] = (float)inv;
            kv = wr[t] / 128.0f;
            w = 1.0f - 2.0f * (kv >= 0.99609375f ? 1.0f : kv);
            memcpy(b, x, sizeof(float) * 2 * n);
            st = open_fx(vt, raw, FS);
            run(vt, st, b, n);
            bad = 0;
            for (i = 0; i < n; i++) {
                float a = x[2 * i + inv], c = x[2 * i + 1 - inv];
                float tl = w * c, tr = w * a, l = a + tl, r = c + tr;
                if (b[2 * i] != l || b[2 * i + 1] != r) bad++;
            }
            CHECK(bad == 0, "imager raw %g inv %d: %d frames differ", wr[t], inv, bad);
            if (t == 0 && !inv) CHECK(!memcmp(b, x, sizeof(float) * 2 * n), "imager default not identity");
            if (t == 1) {
                for (i = 0; i < n && b[2 * i] == b[2 * i + 1]; i++) {}
                CHECK(i == n, "imager width 0: left != right at %d", i);
            }
            if (t == 2) {
                for (i = 0; i < n && b[2 * i] == -b[2 * i + 1]; i++) {}
                CHECK(i == n, "imager width 1: right != -left at %d", i);
            }
            vt->destroy(st);
        }
    CHECK(vt->law(0, 0.5f) == 100.0f && vt->law(1, 1.0f / 128.0f) == 1.0f, "imager law");
    printf("  identity, mono sum, side, invert: exact\n");
    free(b);
    free(x);
}

/* ---------------------------------------------------------------------
 * Lid (0x4f5): lowpass min(4100 * (20000/4100)^v, 0.45 fs), Q 0.71, then a
 * first order shelf unity at DC, 2^(g/6) at Nyquist, g = 30 v - 15 dB.
 * Checked on the impulse response (DFT magnitude).
 * ------------------------------------------------------------------- */
static double lid_db(const sp_fx_vt *vt, float r0, float r1, double fs, double f)
{
    const int n = 8192;
    float raw[2], *b = (float *)calloc(2 * (size_t)n, sizeof(float));
    double re = 0.0, im = 0.0, w = 2.0 * PI * f / fs;
    void *st;
    int i;
    raw[0] = r0; raw[1] = r1;
    st = open_fx(vt, raw, (float)fs);
    b[0] = 1.0f;
    run(vt, st, b, n);
    for (i = 0; i < n; i++) { re += b[2 * i] * cos(w * i); im -= b[2 * i] * sin(w * i); }
    CHECK(b[1] == 0.0f, "lid: right channel leaks");
    vt->destroy(st);
    free(b);
    return 10.0 * log10(re * re + im * im);
}

static void test_lid(void)
{
    const sp_fx_vt *vt = find(0x4f5);
    double d0, dp, dm, top;
    printf("lid\n");
    if (!vt) return;
    d0 = lid_db(vt, 128, 64, FS, 1000.0);
    CHECK(fabs(d0) < 0.01, "lid default 1 kHz %.3f dB", d0);
    d0 = lid_db(vt, 128, 64, FS, 16000.0);
    CHECK(fabs(d0 + 0.05) < 0.1, "lid default 16 kHz %.3f dB", d0);
    d0 = lid_db(vt, 0, 64, FS, 4100.0);
    CHECK(fabs(d0 + 2.9) < 0.3, "lid closed 4.1 kHz %.3f dB", d0);
    d0 = lid_db(vt, 0, 64, FS, 8000.0);
    CHECK(d0 < -12.0, "lid closed 8 kHz %.3f dB", d0);
    dp = lid_db(vt, 128, 128, FS, 10000.0);
    dm = lid_db(vt, 128, 0, FS, 10000.0);
    d0 = lid_db(vt, 128, 64, FS, 10000.0);
    CHECK(fabs(dp - d0 - 12.89) < 0.1 && fabs(dp + dm - 2.0 * d0) < 0.01,
          "lid brightness 10 kHz %+.3f / %+.3f dB", dp - d0, dm - d0);
    d0 = lid_db(vt, 128, 0, FS, 20.0);
    CHECK(fabs(d0) < 0.01, "lid brightness DC %.3f dB", d0);
    /* shelf top: near Nyquist at 192 kHz the lowpass is capped at 86.4 kHz */
    top = lid_db(vt, 128, 128, 192000.0, 60000.0) - lid_db(vt, 128, 64, 192000.0, 60000.0);
    CHECK(top > 14.5 && top < 15.06, "lid shelf top %.3f dB", top);
    CHECK(fabs(vt->law(0, 1.0f) - 19845.0f) < 1.0f && fabs(vt->law(0, 0.0f) - 4100.0f) < 0.5f &&
          vt->law(1, 0.5f) == 0.0f, "lid law");
    printf("  lowpass, shelf DC / 10 kHz / top, law: ok\n");
}

int main(void)
{
    test_registry();
    test_plate();
    test_hall();
    test_room();
    test_slicer();
    test_spring();
    test_cabinet();
    test_csr_hall();
    test_csr_plate();
    test_conv_reverb();
    test_acoustic_res();
    test_stereo_imager();
    test_lid();
    test_reset();
    test_robust();
    bench_cpu();
    if (g_fail) {
        printf("FAILED: %d check(s)\n", g_fail);
        return 1;
    }
    printf("ALL PASSED\n");
    return 0;
}
