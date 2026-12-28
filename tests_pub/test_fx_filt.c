/* test_fx_filt.c - unit tests of the filter / dynamics / drive effects
 * (lot L7). Reference values come from the fiches of handoff/specs_pub.
 * Build and run: sh tests_pub/run_test_fx_filt.sh (from stmpc/). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sp_dsp.h"
#include "sp_fx.h"

extern const sp_fx_vt *const sp_fx_grp_filt[];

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

#define NFX 27
static const uint32_t k_ids[NFX] = {0x4b1, 0x4b2, 0x4b3, 0x4b7, 0x4b9, 0x4c7, 0x4cb, 0x4e3,
                                    0x4e4, 0x4e7, 0x4e8, 0x4e9, 0x4eb, 0x4ec, 0x4ee, 0x4f3,
                                    0x4f7, 0x4f8, 0x4f9, 0x4fa, 0x4fb, 0x501,
                                    0x502, 0x503, 0x504, 0x505, 0x506};

static const sp_fx_vt *find(uint32_t id)
{
    int i;
    for (i = 0; sp_fx_grp_filt[i]; i++)
        if (sp_fx_grp_filt[i]->id == id) return sp_fx_grp_filt[i];
    return NULL;
}

/* create + setup + reset + set_params(raw), host order. */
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

/* Steady-state gain (dB, left channel) of a sine of amplitude amp at freq,
 * same signal on both channels; RMS over the last third of len frames. */
static double sine_gain_db(const sp_fx_vt *vt, const float *raw, double freq, float amp, int len)
{
    float *b = (float *)malloc(sizeof(float) * 2 * (size_t)len);
    void *st = open_fx(vt, raw, FS);
    double so = 0.0, si = 0.0;
    int i;
    for (i = 0; i < len; i++) b[2 * i] = b[2 * i + 1] = amp * (float)sin(2.0 * PI * freq * i / FS);
    for (i = 2 * len / 3; i < len; i++) si += (double)b[2 * i] * b[2 * i];
    run(vt, st, b, len);
    for (i = 2 * len / 3; i < len; i++) so += (double)b[2 * i] * b[2 * i];
    vt->destroy(st);
    free(b);
    return 10.0 * log10(so / si);
}

static void test_table(void)
{
    int i, n = 0;
    printf("table\n");
    for (i = 0; sp_fx_grp_filt[i]; i++) n++;
    CHECK(n == NFX, "%d effects expected, got %d", NFX, n);
    for (i = 0; i < NFX; i++) {
        const sp_fx_vt *vt = find(k_ids[i]);
        CHECK(vt != NULL, "id 0x%x missing", (unsigned)k_ids[i]);
        if (!vt) continue;
        CHECK(vt->create && vt->destroy && vt->setup && vt->reset && vt->set_params && vt->process,
              "0x%x: missing callback", (unsigned)vt->id);
        CHECK(vt->nparams > 0 && vt->nparams <= SP_FX_MAX_PARAMS, "0x%x: nparams %d", (unsigned)vt->id,
              vt->nparams);
        CHECK(vt->def_raw && vt->pname && vt->name, "0x%x: descriptor", (unsigned)vt->id);
    }
}

/* Every effect at its defaults, at three host rates: noise, then silence. */
static void test_all_defaults(void)
{
    static const float rates[3] = {44100.0f, 48000.0f, 96000.0f};
    const int n = 32768;
    float *b = (float *)malloc(sizeof(float) * 2 * n);
    int i, k, r;
    printf("defaults (finite, bounded, silent tail)\n");
    for (r = 0; r < 3; r++) {
        for (k = 0; k < NFX; k++) {
            const sp_fx_vt *vt = find(k_ids[k]);
            void *st;
            float pk;
            if (!vt) continue;
            st = open_fx(vt, NULL, rates[r]);
            srand(1234);
            for (i = 0; i < 2 * n; i++) b[i] = 0.5f * ((float)rand() / RAND_MAX * 2.0f - 1.0f);
            run(vt, st, b, n);
            pk = peak(b, n);
            CHECK(finite_all(b, n), "0x%x fs %.0f: non-finite output", (unsigned)vt->id, rates[r]);
            CHECK(pk < 64.0f, "0x%x fs %.0f: peak %g", (unsigned)vt->id, rates[r], pk);
            memset(b, 0, sizeof(float) * 2 * n);
            run(vt, st, b, n);
            pk = peak(b + n, n / 2); /* second half of the silence */
            if (vt->id == 0x4fa || vt->id == 0x4f7 || vt->id == 0x4f8 || vt->id == 0x4f9) /* spring reverbs ring for seconds */
                CHECK(pk < 0.1f, "0x%x fs %.0f: silent tail %g", (unsigned)vt->id, rates[r], pk);
            else if (vt->id == 0x506) /* tape echo repeats for seconds (decay checked below) */
                CHECK(pk < 1.0f, "0x%x fs %.0f: silent tail %g", (unsigned)vt->id, rates[r], pk);
            else if (vt->id != 0x4b7) /* phonograph adds crackle */
                CHECK(pk < 1e-3f, "0x%x fs %.0f: silent tail %g", (unsigned)vt->id, rates[r], pk);
            CHECK(finite_all(b, n), "0x%x fs %.0f: non-finite tail", (unsigned)vt->id, rates[r]);
            /* reset clears the state */
            vt->reset(st);
            vt->destroy(st);
        }
    }
    free(b);
}

/* 0x4e4: T3 Presence bell +5.00 dB at 2764 Hz for knob 64; T1 m0 shape;
 * DC gain 0. */
static void test_tonecontrol(void)
{
    const sp_fx_vt *vt = find(0x4e4);
    float p0[6] = {0, 64, 64, 64, 0, 48}, p64[6] = {0, 64, 64, 64, 64, 48};
    double g0, g64, d, a400, a16k;
    float *b;
    void *st;
    int i, n = 44100;
    printf("tone control\n");
    if (!vt) return;
    g0 = sine_gain_db(vt, p0, 2764.0, 0.1f, 22050);
    g64 = sine_gain_db(vt, p64, 2764.0, 0.1f, 22050);
    d = g64 - g0;
    printf("  presence 64 at 2764 Hz: %+.2f dB (fiche +5.00)\n", d);
    CHECK(fabs(d - 5.00) < 0.1, "presence %+.3f dB", d);
    a400 = sine_gain_db(vt, p0, 400.0, 0.1f, 22050);
    a16k = sine_gain_db(vt, p0, 16000.0, 0.1f, 22050);
    printf("  m0 400 Hz - 16 kHz: %+.2f dB (fiche -15.4)\n", a400 - a16k);
    CHECK(fabs((a400 - a16k) + 15.4) < 0.3, "m0 shape %+.3f dB", a400 - a16k);
    b = (float *)malloc(sizeof(float) * 2 * n);
    st = open_fx(vt, p0, FS);
    for (i = 0; i < 2 * n; i++) b[i] = 0.5f;
    run(vt, st, b, n);
    printf("  DC out: %g\n", b[2 * (n - 1)]);
    CHECK(fabsf(b[2 * (n - 1)]) < 1e-3f, "DC gain %g", b[2 * (n - 1)]);
    vt->destroy(st);
    free(b);
}

/* 0x4b7: Age v = 0.390625 -> +12.18 dB at 1900 Hz, v = 0.9921875 -> +0.16
 * (saturation cancels in the difference). Crackle 0. */
static void test_phonograph(void)
{
    const sp_fx_vt *vt = find(0x4b7);
    float pa[3] = {0, 50, 0}, pf[3] = {0, 127, 0};
    double ga, gf, d, l20;
    printf("phonograph\n");
    if (!vt) return;
    ga = sine_gain_db(vt, pa, 1900.0, 0.05f, 44100);
    gf = sine_gain_db(vt, pf, 1900.0, 0.05f, 44100);
    d = ga - gf;
    printf("  Age 50 - Age 127 at 1900 Hz: %+.2f dB (fiche 12.18 - 0.16 = 12.02)\n", d);
    CHECK(fabs(d - 12.02) < 0.25, "age %+.3f dB", d);
    l20 = sine_gain_db(vt, pf, 100.0, 0.05f, 44100);
    printf("  Age 127 at 100 Hz (saturation): %+.2f dB (fiche +0.42 - 0.01)\n", l20);
    CHECK(fabs(l20 - 0.41) < 0.15, "saturation %+.3f dB", l20);
}

/* 0x4b3: impulse peak 0.1037 at the defaults. */
static void test_resfilter(void)
{
    const sp_fx_vt *vt = find(0x4b3);
    const int n = 4096;
    float *b = (float *)calloc(2 * n, sizeof(float));
    void *st;
    float pk;
    printf("resonant filter\n");
    if (!vt) return;
    st = open_fx(vt, NULL, FS);
    b[0] = b[1] = 1.0f;
    run(vt, st, b, n);
    pk = peak(b, n);
    printf("  impulse peak: %.4f (fiche 0.1037)\n", pk);
    CHECK(fabsf(pk - 0.1037f) < 0.002f, "peak %g", pk);
    vt->destroy(st);
    free(b);
}

/* Former slot-0 class (kept, not registered): Comp knob 5 -> -4.8 dB
 * (small signal, EQ neutral). */
extern const sp_fx_vt sp_fx_eqcomp;
static void test_eqcomp(void)
{
    const sp_fx_vt *vt = &sp_fx_eqcomp;
    float p5[6] = {64, 64, 75, 64, 5, 64}, p0[6] = {64, 64, 75, 64, 0, 64};
    double g5, g0;
    printf("eq/comp (former class)\n");
    g0 = sine_gain_db(vt, p0, 1000.0, 0.05f, 22050);
    g5 = sine_gain_db(vt, p5, 1000.0, 0.05f, 22050);
    printf("  comp off: %+.2f dB, knob 5: %+.2f dB (fiche -4.8)\n", g0, g5);
    CHECK(fabs(g0) < 0.01, "bypass %+.3f dB", g0);
    CHECK(fabs(g5 + 4.8) < 0.15, "knob 5 %+.3f dB", g5);
}

/* Slot 0 (0x4b1) = Channel Strip: 6 knobs, same output as 0x4c7. */
static void test_eqcs(void)
{
    const sp_fx_vt *a = find(0x4b1), *b = find(0x4c7);
    float p[6] = {40, 90, 30, 70, 50, 100};
    float *x, *y;
    double d = 0.0;
    int i, n = 8192;
    void *sa, *sb;
    printf("eq/comp slot 0 = channel strip\n");
    CHECK(a && b, "missing class");
    if (!a || !b) return;
    CHECK(a->nparams == 6 && a->def_raw[5] == 64.0f && a->def_raw[2] == 64.0f, "knobs");
    x = malloc(sizeof *x * 2 * n);
    y = malloc(sizeof *y * 2 * n);
    for (i = 0; i < 2 * n; i++) x[i] = y[i] = (float)(0.4 * sin(2.0 * PI * 330.0 * (i / 2) / FS));
    sa = open_fx(a, p, FS);
    sb = open_fx(b, p, FS);
    run(a, sa, x, n);
    run(b, sb, y, n);
    for (i = 0; i < 2 * n; i++) if (fabs(x[i] - y[i]) > d) d = fabs(x[i] - y[i]);
    printf("  max diff %g\n", d);
    CHECK(d == 0.0, "diff %g", d);
    a->destroy(sa);
    b->destroy(sb);
    free(x);
    free(y);
}

/* 0x4eb: preset Bass/Chap Stick, mono path -4.25 dB at 1 kHz (sine 0.5 on
 * the path, after 1.2 s). Port: mid = L+R, so L = R = 0.25 feeds the path
 * with 0.5 and the output L carries the +6.02 dB of the stereo matrix. */
static void test_compressor(void)
{
    const sp_fx_vt *vt = find(0x4eb);
    float p[6] = {30, 32, 70, 60, 64, 64};
    double g;
    printf("compressor\n");
    if (!vt) return;
    g = sine_gain_db(vt, p, 1000.0, 0.25f, 79380) - 20.0 * log10(2.0);
    printf("  Chap Stick at 1 kHz, mono path: %+.2f dB (fiche -4.25)\n", g);
    CHECK(fabs(g + 4.25) < 0.3, "chap stick %+.3f dB", g);
}

/* 0x4c7: all neutral (Comp 0, gains 64) -> unity. */
static void test_chstrip(void)
{
    const sp_fx_vt *vt = find(0x4c7);
    double g;
    printf("channel strip\n");
    if (!vt) return;
    g = sine_gain_db(vt, NULL, 1000.0, 0.1f, 22050);
    printf("  defaults at 1 kHz: %+.3f dB\n", g);
    CHECK(fabs(g) < 0.01, "neutral %+.3f dB", g);
}

/* 0x4cb: band-pass, peak gain within 8.5 .. 14.5 (fiche) somewhere. */
static void test_wah(void)
{
    const sp_fx_vt *vt = find(0x4cb);
    float p[2] = {70, 0};
    double best = -100.0, f;
    printf("wah\n");
    if (!vt) return;
    for (f = 200.0; f < 5000.0; f *= 1.06) {
        double g = sine_gain_db(vt, p, f, 0.01f, 8820);
        if (g > best) best = g;
    }
    printf("  peak gain (Auto 0): %.2f (x%.2f)\n", best, pow(10.0, best / 20.0));
    CHECK(pow(10.0, best / 20.0) > 8.0 && pow(10.0, best / 20.0) < 15.0, "peak x%.2f",
          pow(10.0, best / 20.0));
}

/* 0x501 Screamer: a loud sine saturates (peak far below the linear gain),
 * a constant input is removed by the high-pass, Level 0 is silent. */
static void test_screamer(void)
{
    const sp_fx_vt *vt = find(0x501);
    static const float lvl0[3] = {120, 0, 0};
    const int n = 44100;
    float *b = (float *)malloc(sizeof(float) * 2 * n);
    double g_small, g_big;
    void *st;
    int i;
    printf("screamer\n");
    g_small = sine_gain_db(vt, NULL, 440.0, 0.0001f, 22050);
    g_big = sine_gain_db(vt, NULL, 440.0, 0.5f, 22050);
    printf("  gain 440 Hz: %.2f dB at 1e-4, %.2f dB at 0.5\n", g_small, g_big);
    CHECK(g_small - g_big > 20.0, "no saturation (%.2f / %.2f dB)", g_small, g_big);
    st = open_fx(vt, NULL, FS);
    for (i = 0; i < 2 * n; i++) b[i] = 0.3f;
    run(vt, st, b, n);
    CHECK(fabsf(b[2 * n - 2]) < 1e-3f, "DC passes: %g", b[2 * n - 2]);
    vt->destroy(st);
    st = open_fx(vt, lvl0, FS);
    for (i = 0; i < n; i++) b[2 * i] = b[2 * i + 1] = 0.5f * (float)sin(2.0 * PI * 440.0 * i / FS);
    run(vt, st, b, n);
    CHECK(peak(b, n) == 0.0f, "level 0 peak %g", peak(b, n));
    vt->destroy(st);
    free(b);
}

/* 0x4fb Bass Amp: without its tables (no SP_TEST_VPA) the effect leaves
 * the buffer untouched; with them, mono out on both channels, Mix 0 gives
 * the dry mono signal delayed, and the default sound is finite and bounded. */
static void test_amp_svt(void)
{
    const sp_fx_vt *vt = find(0x4fb);
    float raw[8];
    const int n = 22050;
    float *b = (float *)malloc(sizeof(float) * 2 * n), *x = (float *)malloc(sizeof(float) * 2 * n);
    void *st;
    int i, same = 1, mono = 1, d;
    printf("bass amp\n");
    for (i = 0; i < n; i++) {
        x[2 * i] = 0.3f * (float)sin(2.0 * PI * 110.0 * i / FS);
        x[2 * i + 1] = 0.2f * (float)sin(2.0 * PI * 220.0 * i / FS);
    }
    memcpy(b, x, sizeof(float) * 2 * n);
    st = open_fx(vt, NULL, FS);
    run(vt, st, b, n);
    vt->destroy(st);
    for (i = 0; i < 2 * n; i++) same &= b[i] == x[i];
    if (same) {
        printf("  tables not available (SP_TEST_VPA unset): transparent\n");
        free(b); free(x);
        return;
    }
    for (i = 0; i < n; i++) mono &= b[2 * i] == b[2 * i + 1];
    CHECK(mono, "outputs differ");
    CHECK(peak(b, n) > 1e-3f && peak(b, n) < 4.0f, "peak %g", peak(b, n));
    for (i = 0; i < 8; i++) raw[i] = vt->def_raw[i];
    raw[7] = 0;
    memcpy(b, x, sizeof(float) * 2 * n);
    st = open_fx(vt, raw, FS);
    run(vt, st, b, n);
    vt->destroy(st);
    d = (int)(FS * 41.0f * 2.2675737e-05f);
    for (i = 1000; i < n; i++)
        if (fabsf(b[2 * i] - 0.5f * (x[2 * (i - d)] + x[2 * (i - d) + 1])) > 1e-6f) break;
    CHECK(i == n, "mix 0: not the dry signal delayed %d samples (sample %d)", d, i);
    free(b); free(x);
}

/* 0x4fa Jazz Amp 120: without its tables (no SP_TEST_VPA) the effect leaves
 * the buffer untouched; with them, Switch Off gives the same signal on both
 * channels, Vibrato modulates the right channel only, and the sound is
 * finite and bounded. */
static void test_jazz_amp(void)
{
    const sp_fx_vt *vt = find(0x4fa);
    float raw[8];
    const int n = 22050;
    float *b = (float *)malloc(sizeof(float) * 2 * n), *x = (float *)malloc(sizeof(float) * 2 * n);
    void *st;
    int i, same = 1, mono = 1, fin = 1;
    printf("jazz amp\n");
    for (i = 0; i < n; i++) {
        x[2 * i] = 0.3f * (float)sin(2.0 * PI * 110.0 * i / FS);
        x[2 * i + 1] = 0.2f * (float)sin(2.0 * PI * 220.0 * i / FS);
    }
    memcpy(b, x, sizeof(float) * 2 * n);
    st = open_fx(vt, NULL, FS);
    run(vt, st, b, n);
    vt->destroy(st);
    for (i = 0; i < 2 * n; i++) same &= b[i] == x[i];
    if (same) {
        printf("  tables not available (SP_TEST_VPA unset): transparent\n");
        free(b); free(x);
        return;
    }
    for (i = 0; i < n; i++) mono &= b[2 * i] == b[2 * i + 1];
    CHECK(mono, "switch off: outputs differ");
    CHECK(peak(b, n) > 1e-3f && peak(b, n) < 4.0f, "peak %g", peak(b, n));
    for (i = 0; i < 8; i++) raw[i] = vt->def_raw[i];
    raw[0] = 100.0f; raw[7] = 1.0f;
    memcpy(b, x, sizeof(float) * 2 * n);
    st = open_fx(vt, raw, FS);
    run(vt, st, b, n);
    vt->destroy(st);
    mono = 1;
    for (i = 0; i < 2 * n; i++) fin &= isfinite(b[i]) && fabsf(b[i]) < 4.0f;
    for (i = n / 2; i < n; i++) mono &= b[2 * i] == b[2 * i + 1];
    CHECK(fin, "vibrato: output not finite or above 4");
    CHECK(!mono, "vibrato: right channel not modulated");
    free(b); free(x);
}

/* 0x4f7 Vintage T Amp: without its tables the effect leaves the buffer
 * untouched; with them both outputs are equal, the sound is finite and
 * bounded, Gain raises the level and Spring 0 removes the tail. */
static void test_vintage_t(void)
{
    const sp_fx_vt *vt = find(0x4f7);
    float raw[7];
    const int n = 22050;
    float *b = (float *)malloc(sizeof(float) * 2 * n), *x = (float *)malloc(sizeof(float) * 2 * n);
    void *st;
    int i, same = 1, mono = 1, fin = 1;
    double r0, r1;
    printf("vintage t amp\n");
    for (i = 0; i < n; i++) {
        x[2 * i] = 0.3f * (float)sin(2.0 * PI * 220.0 * i / FS);
        x[2 * i + 1] = x[2 * i];
    }
    memcpy(b, x, sizeof(float) * 2 * n);
    st = open_fx(vt, NULL, FS);
    run(vt, st, b, n);
    vt->destroy(st);
    for (i = 0; i < 2 * n; i++) same &= b[i] == x[i];
    if (same) {
        printf("  tables not available (SP_TEST_VPA unset): transparent\n");
        free(b); free(x);
        return;
    }
    for (i = 0; i < n; i++) { mono &= b[2 * i] == b[2 * i + 1]; fin &= isfinite(b[2 * i]) && fabsf(b[2 * i]) < 4.0f; }
    CHECK(mono, "outputs differ");
    CHECK(fin, "defaults: output not finite or above 4");
    r0 = 0.0;
    for (i = n / 2; i < n; i++) r0 += (double)b[2 * i] * b[2 * i];
    r0 = sqrt(r0 / (n / 2));
    printf("  defaults, sine 0.3 at 220 Hz: rms %.6f\n", r0);
    CHECK(r0 > 0.01 && r0 < 1.0, "defaults rms %g", r0);
    for (i = 0; i < 7; i++) raw[i] = vt->def_raw[i];
    raw[0] = 120.0f;
    memcpy(b, x, sizeof(float) * 2 * n);
    st = open_fx(vt, raw, FS);
    run(vt, st, b, n);
    vt->destroy(st);
    r1 = 0.0;
    for (i = n / 2; i < n; i++) r1 += (double)b[2 * i] * b[2 * i];
    r1 = sqrt(r1 / (n / 2));
    printf("  gain 120: rms %.6f\n", r1);
    CHECK(r1 > r0, "gain 120 not louder (%g <= %g)", r1, r0);
    raw[0] = 64.0f; raw[5] = 0.0f;
    memcpy(b, x, sizeof(float) * 2 * n);
    st = open_fx(vt, raw, FS);
    run(vt, st, b, n);
    memset(b, 0, sizeof(float) * 2 * n);
    run(vt, st, b, n);
    vt->destroy(st);
    CHECK(peak(b + n, n / 2) < 1e-3f, "spring 0: tail %g", peak(b + n, n / 2));
    free(b); free(x);
}

/* 0x4f8 British Lead 2 Amp: without its tables the effect leaves the buffer
 * untouched; with them both outputs are equal, the sound is finite and
 * bounded, Gain raises the level and Spring 0 removes the tail. */
static void test_brit_lead2(void)
{
    const sp_fx_vt *vt = find(0x4f8);
    float raw[8];
    const int n = 22050;
    float *b = (float *)malloc(sizeof(float) * 2 * n), *x = (float *)malloc(sizeof(float) * 2 * n);
    void *st;
    int i, same = 1, mono = 1, fin = 1;
    double r0, r1;
    printf("british lead 2 amp\n");
    for (i = 0; i < n; i++) {
        x[2 * i] = 0.3f * (float)sin(2.0 * PI * 220.0 * i / FS);
        x[2 * i + 1] = x[2 * i];
    }
    memcpy(b, x, sizeof(float) * 2 * n);
    st = open_fx(vt, NULL, FS);
    run(vt, st, b, n);
    vt->destroy(st);
    for (i = 0; i < 2 * n; i++) same &= b[i] == x[i];
    if (same) {
        printf("  tables not available (SP_TEST_VPA unset): transparent\n");
        free(b); free(x);
        return;
    }
    for (i = 0; i < n; i++) { mono &= b[2 * i] == b[2 * i + 1]; fin &= isfinite(b[2 * i]) && fabsf(b[2 * i]) < 4.0f; }
    CHECK(mono, "outputs differ");
    CHECK(fin, "defaults: output not finite or above 4");
    r0 = 0.0;
    for (i = n / 2; i < n; i++) r0 += (double)b[2 * i] * b[2 * i];
    r0 = sqrt(r0 / (n / 2));
    printf("  defaults, sine 0.3 at 220 Hz: rms %.6f\n", r0);
    CHECK(r0 > 0.01 && r0 < 1.0, "defaults rms %g", r0);
    for (i = 0; i < 8; i++) raw[i] = vt->def_raw[i];
    raw[0] = 120.0f;
    memcpy(b, x, sizeof(float) * 2 * n);
    st = open_fx(vt, raw, FS);
    run(vt, st, b, n);
    vt->destroy(st);
    r1 = 0.0;
    for (i = n / 2; i < n; i++) r1 += (double)b[2 * i] * b[2 * i];
    r1 = sqrt(r1 / (n / 2));
    printf("  gain 120: rms %.6f\n", r1);
    CHECK(r1 > r0, "gain 120 not louder (%g <= %g)", r1, r0);
    raw[0] = 64.0f; raw[5] = 0.0f;
    memcpy(b, x, sizeof(float) * 2 * n);
    st = open_fx(vt, raw, FS);
    run(vt, st, b, n);
    memset(b, 0, sizeof(float) * 2 * n);
    run(vt, st, b, n);
    vt->destroy(st);
    CHECK(peak(b + n, n / 2) < 1e-3f, "spring 0: tail %g", peak(b + n, n / 2));
    free(b); free(x);
}

/* 0x4f9 Modern Lead Amp: without its tables the effect leaves the buffer
 * untouched; with them both outputs are equal, the sound is finite and
 * bounded, Gain raises the level and Spring 0 removes the tail. */
static void test_modern_lead(void)
{
    const sp_fx_vt *vt = find(0x4f9);
    float raw[8];
    const int n = 22050;
    float *b = (float *)malloc(sizeof(float) * 2 * n), *x = (float *)malloc(sizeof(float) * 2 * n);
    void *st;
    int i, same = 1, mono = 1, fin = 1;
    double r0, r1;
    printf("modern lead amp\n");
    for (i = 0; i < n; i++) {
        x[2 * i] = 0.3f * (float)sin(2.0 * PI * 220.0 * i / FS);
        x[2 * i + 1] = x[2 * i];
    }
    memcpy(b, x, sizeof(float) * 2 * n);
    st = open_fx(vt, NULL, FS);
    run(vt, st, b, n);
    vt->destroy(st);
    for (i = 0; i < 2 * n; i++) same &= b[i] == x[i];
    if (same) {
        printf("  tables not available (SP_TEST_VPA unset): transparent\n");
        free(b); free(x);
        return;
    }
    for (i = 0; i < n; i++) { mono &= b[2 * i] == b[2 * i + 1]; fin &= isfinite(b[2 * i]) && fabsf(b[2 * i]) < 4.0f; }
    CHECK(mono, "outputs differ");
    CHECK(fin, "defaults: output not finite or above 4");
    r0 = 0.0;
    for (i = n / 2; i < n; i++) r0 += (double)b[2 * i] * b[2 * i];
    r0 = sqrt(r0 / (n / 2));
    printf("  defaults, sine 0.3 at 220 Hz: rms %.6f\n", r0);
    CHECK(r0 > 0.01 && r0 < 1.0, "defaults rms %g", r0);
    for (i = 0; i < 8; i++) raw[i] = vt->def_raw[i];
    raw[0] = 120.0f;
    memcpy(b, x, sizeof(float) * 2 * n);
    st = open_fx(vt, raw, FS);
    run(vt, st, b, n);
    vt->destroy(st);
    r1 = 0.0;
    for (i = n / 2; i < n; i++) r1 += (double)b[2 * i] * b[2 * i];
    r1 = sqrt(r1 / (n / 2));
    printf("  gain 120: rms %.6f\n", r1);
    CHECK(r1 > r0, "gain 120 not louder (%g <= %g)", r1, r0);
    raw[0] = 64.0f; raw[5] = 0.0f;
    memcpy(b, x, sizeof(float) * 2 * n);
    st = open_fx(vt, raw, FS);
    run(vt, st, b, n);
    memset(b, 0, sizeof(float) * 2 * n);
    run(vt, st, b, n);
    vt->destroy(st);
    CHECK(peak(b + n, n / 2) < 1e-3f, "spring 0: tail %g", peak(b + n, n / 2));
    free(b); free(x);
}

/* 0x504 Fairchild: without its gain law (no SP_TEST_VPA) the effect leaves
 * the buffer untouched; with it, every Time gives a finite output, a loud
 * sine is compressed (less gain than a quiet one) and Output moves the
 * level by its law. */
static double fc_gain_db(const sp_fx_vt *vt, const float *raw, float a, int n)
{
    float *b = (float *)malloc(sizeof(float) * 2 * n);
    double si = 0.0, so = 0.0;
    void *st = open_fx(vt, raw, FS);
    int i;
    for (i = 0; i < n; i++) b[2 * i] = b[2 * i + 1] = a * (float)sin(2.0 * PI * 440.0 * i / FS);
    run(vt, st, b, n);
    vt->destroy(st);
    for (i = n / 2; i < n; i++) {
        double x = a * sin(2.0 * PI * 440.0 * i / FS);
        si += x * x;
        so += (double)b[2 * i] * b[2 * i];
    }
    free(b);
    if (!(so > 0.0) || !isfinite(so)) return -999.0;
    return 10.0 * log10(so / si);
}

static void test_fairchild(void)
{
    const sp_fx_vt *vt = find(0x504);
    float raw[5];
    const int n = 22050;
    float *b = (float *)malloc(sizeof(float) * 2 * n);
    void *st;
    int i, t, same = 1;
    double gq, gl, g15;
    printf("fairchild\n");
    for (i = 0; i < n; i++) b[2 * i] = b[2 * i + 1] = 0.3f * (float)sin(2.0 * PI * 220.0 * i / FS);
    st = open_fx(vt, NULL, FS);
    run(vt, st, b, n);
    vt->destroy(st);
    for (i = 0; i < n; i++) same &= b[2 * i] == 0.3f * (float)sin(2.0 * PI * 220.0 * i / FS);
    free(b);
    if (same) {
        printf("  gain law not available (SP_TEST_VPA unset): transparent\n");
        return;
    }
    for (i = 0; i < 5; i++) raw[i] = vt->def_raw[i];
    raw[2] = 127.0f;
    for (t = 0; t < 7; t++) {
        double g;
        raw[0] = (float)t;
        g = fc_gain_db(vt, raw, 0.5f, n);
        printf("  Time %d, sine 0.5: gain %.2f dB\n", t + 1, g);
        CHECK(g > -60.0 && g < 40.0, "Time %d gain %.2f dB", t + 1, g);
    }
    raw[0] = 4.0f;
    raw[2] = vt->def_raw[2];
    gq = fc_gain_db(vt, raw, 0.01f, n);
    raw[3] = 128.0f;
    g15 = fc_gain_db(vt, raw, 0.01f, n);
    printf("  defaults: gain %.2f dB at 0.01, Output max %.2f dB\n", gq, g15);
    CHECK(fabs(g15 - gq - (15.0 - (73.0 / 128.0 * 30.0 - 15.0))) < 1.0, "Output law %.2f / %.2f dB", g15, gq);
    raw[3] = vt->def_raw[3];
    raw[2] = 127.0f;
    gq = fc_gain_db(vt, raw, 0.01f, n);
    gl = fc_gain_db(vt, raw, 0.9f, n);
    printf("  Threshold max: gain %.2f dB at 0.01, %.2f dB at 0.9\n", gq, gl);
    CHECK(gq - gl > 6.0, "no compression (%.2f / %.2f dB)", gq, gl);
}

/* 0x502 Black 76: transparent without the vpa; with it, every Ratio gives
 * a finite output that compresses a loud tone against a quiet one, and
 * reset equals a fresh instance. */
static void test_1176(void)
{
    const sp_fx_vt *vt = find(0x502);
    float raw[6];
    const int n = 22050;
    float *a = (float *)malloc(sizeof(float) * 2 * n), *b = (float *)malloc(sizeof(float) * 2 * n);
    void *st;
    int i, r, same = 1;
    printf("black 76\n");
    for (i = 0; i < n; i++) a[2 * i] = a[2 * i + 1] = 0.3f * (float)sin(2.0 * PI * 220.0 * i / FS);
    st = open_fx(vt, NULL, FS);
    run(vt, st, a, n);
    vt->destroy(st);
    for (i = 0; i < n; i++) same &= a[2 * i] == 0.3f * (float)sin(2.0 * PI * 220.0 * i / FS);
    if (same) {
        printf("  shaping curve not available (SP_TEST_VPA unset): transparent\n");
        free(a);
        free(b);
        return;
    }
    for (i = 0; i < 6; i++) raw[i] = vt->def_raw[i];
    raw[0] = 128.0f;
    for (r = 0; r < 5; r++) {
        double gq, gl;
        raw[1] = (float)r;
        gq = fc_gain_db(vt, raw, 0.01f, n);
        gl = fc_gain_db(vt, raw, 0.9f, n);
        printf("  Ratio %d, Input max: gain %.2f dB at 0.01, %.2f dB at 0.9\n", r, gq, gl);
        CHECK(gq > -60.0 && gq < 60.0 && gl > -60.0 && gl < 60.0, "Ratio %d gain %.2f / %.2f dB", r, gq, gl);
        CHECK(gq - gl > 6.0, "Ratio %d: no compression (%.2f / %.2f dB)", r, gq, gl);
    }
    for (i = 0; i < n; i++) a[2 * i] = a[2 * i + 1] = 0.5f * (float)sin(2.0 * PI * 110.0 * i / FS);
    memcpy(b, a, sizeof(float) * 2 * n);
    st = open_fx(vt, NULL, FS);
    run(vt, st, a, n);
    vt->reset(st);
    run(vt, st, b, n);
    vt->destroy(st);
    same = 1;
    for (i = 0; i < 2 * n; i++) same &= a[i] == b[i];
    CHECK(same, "reset differs from a fresh instance");
    CHECK(finite_all(a, n), "default output not finite");
    free(a);
    free(b);
}

/* 0x503 White 2A: transparent without the vpa; with it, both modes give a
 * finite output that compresses a loud tone against a quiet one, and reset
 * equals a fresh instance. */
static void test_la2a(void)
{
    const sp_fx_vt *vt = find(0x503);
    float raw[4];
    const int n = 22050;
    float *a = (float *)malloc(sizeof(float) * 2 * n), *b = (float *)malloc(sizeof(float) * 2 * n);
    void *st;
    int i, m, same = 1;
    printf("white 2a\n");
    for (i = 0; i < n; i++) a[2 * i] = a[2 * i + 1] = 0.3f * (float)sin(2.0 * PI * 220.0 * i / FS);
    st = open_fx(vt, NULL, FS);
    run(vt, st, a, n);
    vt->destroy(st);
    for (i = 0; i < n; i++) same &= a[2 * i] == 0.3f * (float)sin(2.0 * PI * 220.0 * i / FS);
    if (same) {
        printf("  curves not available (SP_TEST_VPA unset): transparent\n");
        free(a);
        free(b);
        return;
    }
    for (i = 0; i < 4; i++) raw[i] = vt->def_raw[i];
    raw[1] = 128.0f;
    for (m = 0; m < 2; m++) {
        double gq, gl;
        raw[2] = (float)m;
        gq = fc_gain_db(vt, raw, 0.01f, n);
        gl = fc_gain_db(vt, raw, 0.9f, n);
        printf("  mode %d, Peak Reduction max: gain %.2f dB at 0.01, %.2f dB at 0.9\n", m, gq, gl);
        CHECK(gq > -60.0 && gq < 60.0 && gl > -60.0 && gl < 60.0, "mode %d gain %.2f / %.2f dB", m, gq, gl);
        CHECK(gq - gl > 6.0, "mode %d: no compression (%.2f / %.2f dB)", m, gq, gl);
    }
    for (i = 0; i < n; i++) a[2 * i] = a[2 * i + 1] = 0.5f * (float)sin(2.0 * PI * 110.0 * i / FS);
    memcpy(b, a, sizeof(float) * 2 * n);
    st = open_fx(vt, NULL, FS);
    run(vt, st, a, n);
    vt->reset(st);
    run(vt, st, b, n);
    vt->destroy(st);
    same = 1;
    for (i = 0; i < 2 * n; i++) same &= a[i] == b[i];
    CHECK(same, "reset differs from a fresh instance");
    CHECK(finite_all(a, n), "default output not finite");
    free(a);
    free(b);
}

/* 0x505 Pultec: every option combination gives a finite output, reset
 * equals a fresh instance, LF Boost raises a 30 Hz tone against a 1 kHz one
 * and HF Atten lowers a 10 kHz tone. */
static double pt_gain_db(const sp_fx_vt *vt, const float *raw, double f, int n)
{
    float *b = (float *)malloc(sizeof(float) * 2 * n);
    double si = 0.0, so = 0.0;
    void *st = open_fx(vt, raw, FS);
    int i;
    for (i = 0; i < n; i++) b[2 * i] = b[2 * i + 1] = 0.05f * (float)sin(2.0 * PI * f * i / FS);
    run(vt, st, b, n);
    vt->destroy(st);
    for (i = n / 2; i < n; i++) {
        double x = 0.05 * sin(2.0 * PI * f * i / FS);
        si += x * x;
        so += (double)b[2 * i] * b[2 * i];
    }
    free(b);
    if (!(so > 0.0) || !isfinite(so)) return -999.0;
    return 10.0 * log10(so / si);
}

static void test_pultec(void)
{
    const sp_fx_vt *vt = find(0x505);
    float raw[7];
    const int n = 22050;
    float *a = (float *)malloc(sizeof(float) * 2 * n), *b = (float *)malloc(sizeof(float) * 2 * n);
    void *st;
    int i, lf, hf, sel, same = 1;
    double g0, g1, h0, h1;
    printf("pultec\n");
    for (i = 0; i < 7; i++) raw[i] = 64.0f;
    for (lf = 0; lf < 4; lf++)
        for (hf = 0; hf < 7; hf++)
            for (sel = 0; sel < 3; sel++) {
                raw[1] = (float)lf; raw[4] = (float)hf; raw[6] = (float)sel;
                for (i = 0; i < 4096; i++) a[2 * i] = a[2 * i + 1] = ((i * 7919) % 2001 - 1000) / 2000.0f;
                st = open_fx(vt, raw, FS);
                run(vt, st, a, 4096);
                vt->destroy(st);
                CHECK(finite_all(a, 4096), "options %d/%d/%d not finite", lf, hf, sel);
            }
    for (i = 0; i < n; i++) a[2 * i] = a[2 * i + 1] = 0.2f * (float)sin(2.0 * PI * 110.0 * i / FS);
    memcpy(b, a, sizeof(float) * 2 * n);
    st = open_fx(vt, NULL, FS);
    run(vt, st, a, n);
    vt->reset(st);
    run(vt, st, b, n);
    vt->destroy(st);
    for (i = 0; i < 2 * n; i++) same &= a[i] == b[i];
    CHECK(same, "reset differs from a fresh instance");
    for (i = 0; i < 7; i++) raw[i] = vt->def_raw[i];
    raw[1] = 1.0f;
    g0 = pt_gain_db(vt, raw, 30.0, n) - pt_gain_db(vt, raw, 1000.0, n);
    raw[0] = 128.0f;
    g1 = pt_gain_db(vt, raw, 30.0, n) - pt_gain_db(vt, raw, 1000.0, n);
    printf("  30 Hz vs 1 kHz: %.2f dB, LF Boost max %.2f dB\n", g0, g1);
    CHECK(g1 - g0 > 3.0, "LF Boost %.2f / %.2f dB", g1, g0);
    for (i = 0; i < 7; i++) raw[i] = vt->def_raw[i];
    h0 = pt_gain_db(vt, raw, 10000.0, n) - pt_gain_db(vt, raw, 1000.0, n);
    raw[5] = 128.0f;
    h1 = pt_gain_db(vt, raw, 10000.0, n) - pt_gain_db(vt, raw, 1000.0, n);
    printf("  10 kHz vs 1 kHz: %.2f dB, HF Atten max %.2f dB\n", h0, h1);
    CHECK(h0 - h1 > 3.0, "HF Atten %.2f / %.2f dB", h1, h0);
    free(a);
    free(b);
}

/* 0x506 Tape Echo: transparent without the vpa; with it, a short burst comes
 * back about A/B Time later (first echo between 300 and 700 ms at the
 * default 497 ms, the tape gliding from its start position), Dry Filter Off
 * with both volumes at 0 gives the input back, and reset equals a fresh
 * instance. */
static double te_energy(const float *b, int i0, int i1, int c)
{
    double e = 0.0;
    int i;
    for (i = i0; i < i1; i++) e += (double)b[2 * i + c] * b[2 * i + c];
    return e;
}

static void test_tape_echo(void)
{
    const sp_fx_vt *vt = find(0x506);
    float raw[8];
    const int n = 44100, nb = 2205;
    float *a = (float *)malloc(sizeof(float) * 2 * n), *b = (float *)malloc(sizeof(float) * 2 * n);
    void *st;
    int i, c, same = 1;
    printf("tape echo\n");
    for (i = 0; i < n; i++) a[2 * i] = a[2 * i + 1] = i < nb ? 0.3f * (float)sin(2.0 * PI * 440.0 * i / FS) : 0.0f;
    memcpy(b, a, sizeof(float) * 2 * n);
    st = open_fx(vt, NULL, FS);
    run(vt, st, a, n);
    for (i = 0; i < 2 * n; i++) same &= a[i] == b[i];
    if (!same) { /* the repeats die out: peak of the 9th second of silence */
        float *z = (float *)calloc(2 * (size_t)n, sizeof(float));
        int k;
        for (k = 0; k < 8 && z; k++) {
            memset(z, 0, sizeof(float) * 2 * n);
            run(vt, st, z, n);
        }
        if (z) {
            printf("  peak after 9 s: %.3g\n", peak(z, n));
            CHECK(peak(z, n) < 1e-2f * peak(a, n), "repeats do not die out (%g)", peak(z, n));
        }
        free(z);
    }
    vt->destroy(st);
    if (same) {
        printf("  curves not available (SP_TEST_VPA unset): transparent\n");
        free(a);
        free(b);
        return;
    }
    CHECK(finite_all(a, n), "default output not finite");
    for (c = 0; c < 2; c++) {
        double eb = te_energy(a, 0, nb, c), e1 = te_energy(a, 13230, 30870, c), eq = te_energy(a, nb + 2205, 13230, c);
        printf("  ch %d: burst %.3g, gap %.3g, first echo %.3g\n", c, eb, eq, e1);
        CHECK(e1 > eb * 1e-3, "ch %d: no echo (%.3g / %.3g)", c, e1, eb);
        CHECK(eq < e1 * 1e-2, "ch %d: gap not quiet (%.3g / %.3g)", c, eq, e1);
    }
    for (i = 0; i < 8; i++) raw[i] = vt->def_raw[i];
    raw[3] = raw[4] = 0.0f;
    raw[7] = 1.0f;
    memcpy(a, b, sizeof(float) * 2 * n);
    st = open_fx(vt, raw, FS);
    run(vt, st, a, n);
    vt->destroy(st);
    same = 1;
    for (i = 0; i < 2 * n; i++) same &= a[i] == b[i];
    CHECK(same, "Dry Filter Off, volumes 0: output differs from the input");
    for (i = 0; i < n; i++) a[2 * i] = a[2 * i + 1] = 0.5f * (float)sin(2.0 * PI * 110.0 * i / FS);
    memcpy(b, a, sizeof(float) * 2 * n);
    st = open_fx(vt, NULL, FS);
    run(vt, st, a, n);
    vt->reset(st);
    run(vt, st, b, n);
    vt->destroy(st);
    same = 1;
    for (i = 0; i < 2 * n; i++) same &= a[i] == b[i];
    CHECK(same, "reset differs from a fresh instance");
    free(a);
    free(b);
}

int main(void)
{
    test_table();
    test_all_defaults();
    test_tonecontrol();
    test_phonograph();
    test_resfilter();
    test_eqcomp();
    test_eqcs();
    test_compressor();
    test_chstrip();
    test_wah();
    test_screamer();
    test_amp_svt();
    test_jazz_amp();
    test_vintage_t();
    test_brit_lead2();
    test_modern_lead();
    test_1176();
    test_la2a();
    test_fairchild();
    test_pultec();
    test_tape_echo();
    if (g_fail) {
        printf("test_fx_filt: %d FAIL\n", g_fail);
        return 1;
    }
    printf("test_fx_filt: PASS\n");
    return 0;
}
