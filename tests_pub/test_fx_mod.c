/* test_fx_mod.c - unit tests of the modulation / delay effects (lot L6).
 * Build and run: sh tests_pub/run_test_fx_mod.sh (from stmpc/). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sp_dsp.h"
#include "sp_fx.h"

extern const sp_fx_vt *const sp_fx_grp_mod[];

static int g_fail = 0;
#define CHECK(cond, ...)                         \
    do {                                         \
        if (!(cond)) {                           \
            printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
            printf(__VA_ARGS__);                 \
            printf("\n");                        \
            g_fail++;                            \
        }                                        \
    } while (0)

#define FS 44100.0f

static const sp_fx_vt *find(uint32_t id)
{
    int i;
    for (i = 0; sp_fx_grp_mod[i]; i++)
        if (sp_fx_grp_mod[i]->id == id) return sp_fx_grp_mod[i];
    return NULL;
}

/* create + setup + reset + set_params(raw), host order. */
static void *open_fx(const sp_fx_vt *vt, const float *raw)
{
    float p[16];
    int i;
    void *st = vt->create();
    if (!st) return NULL;
    vt->setup(st, FS, 0);
    vt->reset(st);
    for (i = 0; i < vt->nparams; i++) p[i] = (raw ? raw[i] : vt->def_raw[i]) / 128.0f;
    vt->set_params(st, p, 0xffffffffu);
    if (vt->set_tempo) vt->set_tempo(st, 22050.0f);
    return st;
}

/* Runs n frames of buf (interleaved) through the effect in 64-frame blocks. */
static void run(const sp_fx_vt *vt, void *st, float *buf, int n)
{
    int i;
    for (i = 0; i < n; i += SP_FX_BLOCK) {
        int m = n - i < SP_FX_BLOCK ? n - i : SP_FX_BLOCK;
        vt->process(st, buf + 2 * i, m);
    }
}

static float *noise_buf(int n, float amp)
{
    uint32_t seed = 1234;
    float *b = (float *)malloc(sizeof(float) * 2 * n);
    int i;
    for (i = 0; i < 2 * n; i++) b[i] = amp * sp_noise(&seed);
    return b;
}

static float *const_buf(int n, float v)
{
    float *b = (float *)malloc(sizeof(float) * 2 * n);
    int i;
    for (i = 0; i < 2 * n; i++) b[i] = v;
    return b;
}

static float peak(const float *b, int n)
{
    float m = 0;
    int i;
    for (i = 0; i < 2 * n; i++) if (fabsf(b[i]) > m) m = fabsf(b[i]);
    return m;
}

static int finite_all(const float *b, int n)
{
    int i;
    for (i = 0; i < 2 * n; i++) if (!isfinite(b[i])) return 0;
    return 1;
}

/* Every effect: table complete, defaults run 2 s of noise, finite, bounded. */
static void test_all_defaults(void)
{
    static const uint32_t ids[11] = {0x4b4, 0x4b5, 0x4b6, 0x4ba, 0x4bb, 0x4bc,
                                     0x4bd, 0x4c8, 0x4ca, 0x4e2, 0x4ed};
    int i, n = 88200;
    printf("defaults / stability\n");
    for (i = 0; sp_fx_grp_mod[i]; i++) {}
    CHECK(i == 11, "table has %d entries", i);
    for (i = 0; i < 11; i++) {
        const sp_fx_vt *vt = find(ids[i]);
        float *b;
        void *st;
        float pk;
        CHECK(vt != NULL, "id 0x%x missing", ids[i]);
        if (!vt) continue;
        st = open_fx(vt, NULL);
        b = noise_buf(n, 0.5f);
        run(vt, st, b, n);
        pk = peak(b, n);
        CHECK(finite_all(b, n), "%s: non finite output", vt->name);
        CHECK(pk < 8.0f, "%s: peak %g", vt->name, pk);
        printf("  %-18s peak %.3f\n", vt->name, pk);
        vt->destroy(st);
        free(b);
    }
}

/* Stereo Echo: mode 2, T 30, fb 0, Level 127, BandWidth bypass ->
 * single echo after spb*T/30 = 22050 frames, gain (127/128)^1.7. */
static void test_echo(void)
{
    const sp_fx_vt *vt = find(0x4b4);
    float raw[5] = {2, 0, 30, 127, 127};
    int n = 23000, i, imax = 0;
    float *b = const_buf(n, 0.0f), m = 0;
    void *st = open_fx(vt, raw);
    printf("stereo echo\n");
    b[0] = 1.0f;
    run(vt, st, b, n);
    for (i = 1; i < n; i++)
        if (fabsf(b[2 * i]) > m) { m = fabsf(b[2 * i]); imax = i; }
    CHECK(imax == 22050, "echo at %d", imax);
    CHECK(fabsf(m - powf(127.0f / 128.0f, 1.7f)) < 1e-4f, "echo gain %g", m);
    vt->destroy(st);
    free(b);
}

/* Tremolo, table PGM 1 (D 0.9375, F 3.133): cycle (110 + 1) * 64 = 7104 frames. */
static void test_tremolo(void)
{
    const sp_fx_vt *vt = find(0x4b5);
    float raw[2] = {120, 80};
    int n = 44100 * 2, i, last = -1, ncyc = 0, sum = 0, below = 0;
    float *b = const_buf(n, 1.0f), mn = 1;
    void *st = open_fx(vt, raw);
    printf("tremolo\n");
    run(vt, st, b, n);
    for (i = 8000; i < n; i++) {
        float g = b[2 * i];
        if (g < mn) mn = g;
        if (!below && g < 0.5f) {
            below = 1;
            if (last >= 0) { sum += i - last; ncyc++; }
            last = i;
        } else if (below && g > 0.6f) {
            below = 0;
        }
    }
    CHECK(ncyc > 5 && abs(sum / ncyc - 7104) <= 64, "cycle %d frames over %d", ncyc ? sum / ncyc : 0, ncyc);
    CHECK(mn >= 0.04f - 1e-3f && mn < 0.3f, "dip %g", mn);
    printf("  cycle %d frames, min gain %.4f\n", ncyc ? sum / ncyc : 0, mn);
    vt->destroy(st);
    free(b);
}

/* Auto Pan: gains at the start of each block on the equal-power law. */
static void test_auto_pan(void)
{
    const sp_fx_vt *vt = find(0x4b6);
    int n = 44100, i;
    float *b = const_buf(n, 1.0f), worst = 0, mnL = 2, mxL = 0;
    void *st = open_fx(vt, NULL);
    printf("auto pan\n");
    run(vt, st, b, n);
    for (i = 0; i < n; i += SP_FX_BLOCK) {
        float l = b[2 * i], r = b[2 * i + 1], e = fabsf(l * l + r * r - 2.0f);
        if (e > worst) worst = e;
        if (l < mnL) mnL = l;
        if (l > mxL) mxL = l;
    }
    CHECK(worst < 0.03f, "L^2+R^2 off by %g", worst);
    CHECK(mnL < 0.2f && mxL > 1.3f, "sweep L %g..%g", mnL, mxL);
    vt->destroy(st);
    free(b);
}

/* Stereo Chorus, Level 0 -> output = input. AM, Depth 0 -> identity. */
static void test_identity(uint32_t id, const float *raw, const char *what)
{
    const sp_fx_vt *vt = find(id);
    int n = 8192, i;
    float *b = noise_buf(n, 0.5f), *ref = noise_buf(n, 0.5f), d = 0;
    void *st = open_fx(vt, raw);
    run(vt, st, b, n);
    for (i = 0; i < 2 * n; i++) if (fabsf(b[i] - ref[i]) > d) d = fabsf(b[i] - ref[i]);
    printf("%s\n", what);
    CHECK(d < 1e-6f, "%s: max diff %g", what, d);
    vt->destroy(st);
    free(b);
    free(ref);
}

/* AM: modulation m = y g + 1 - g stays within [1 - 2g, 1] (identical on L/R). */
static void test_am(void)
{
    const sp_fx_vt *vt = find(0x4bc);
    int n = 44100, i;
    float *b = const_buf(n, 1.0f), mn = 2, mx = -2, g = 77.0f / 128.0f, dlr = 0;
    void *st = open_fx(vt, NULL);
    printf("am modulation\n");
    run(vt, st, b, n);
    for (i = 0; i < n; i++) {
        if (b[2 * i] < mn) mn = b[2 * i];
        if (b[2 * i] > mx) mx = b[2 * i];
        if (fabsf(b[2 * i] - b[2 * i + 1]) > dlr) dlr = fabsf(b[2 * i] - b[2 * i + 1]);
    }
    CHECK(mx <= 1.0f + 1e-3f && mx > 0.99f, "max %g", mx);
    CHECK(fabsf(mn - (1.0f - 2.0f * g)) < 2e-3f, "min %g", mn);
    CHECK(dlr == 0.0f, "L/R differ");
    vt->destroy(st);
    free(b);
}

/* FM: |out| <= follower <= input peak. */
static void test_fm(void)
{
    const sp_fx_vt *vt = find(0x4bd);
    int n = 44100;
    float *b = noise_buf(n, 0.5f), pk;
    void *st = open_fx(vt, NULL);
    printf("fm modulation\n");
    run(vt, st, b, n);
    pk = peak(b, n);
    CHECK(pk <= 0.5f + 1e-4f && pk > 0.2f, "peak %g", pk);
    vt->destroy(st);
    free(b);
}

/* Envelope Flanger, Rate 0 and Feedback 0: out[0] = -0.2, out[229] = 0.6,
 * out[230] = 0.2 (230-sample line, tap at the read head). */
static void test_env_flanger(void)
{
    const sp_fx_vt *vt = find(0x4e2);
    float raw[3] = {0, 82, 0};
    int n = 512, i;
    float *b = const_buf(n, 0.0f), rest = 0;
    void *st = open_fx(vt, raw);
    printf("envelope flanger\n");
    b[0] = b[1] = 1.0f;
    run(vt, st, b, n);
    CHECK(fabsf(b[0] + 0.2f) < 1e-6f, "out[0] %g", b[0]);
    CHECK(fabsf(b[2 * 229] - 0.6f) < 1e-6f, "out[229] %g", b[2 * 229]);
    CHECK(fabsf(b[2 * 230] - 0.2f) < 1e-6f, "out[230] %g", b[2 * 230]);
    CHECK(fabsf(b[2 * 229 + 1] - 0.6f) < 1e-6f, "R out[229] %g", b[2 * 229 + 1]);
    for (i = 1; i < n; i++)
        if (i != 229 && i != 230 && fabsf(b[2 * i]) > rest) rest = fabsf(b[2 * i]);
    CHECK(rest < 1e-6f, "other taps %g", rest);
    vt->destroy(st);
    free(b);
}

/* Phaser: Feedback raw 64 (0) -> 0.5 dry + 0.5 allpass, energy <= input. */
static void test_phaser(void)
{
    const sp_fx_vt *vt = find(0x4ed);
    float raw[6] = {80, 44, 28, 42, 64, 83};
    int n = 44100, i;
    float *b = noise_buf(n, 0.5f), *ref = noise_buf(n, 0.5f);
    double ei = 0, eo = 0;
    void *st = open_fx(vt, raw);
    printf("phaser\n");
    run(vt, st, b, n);
    for (i = 0; i < 2 * n; i++) {
        ei += (double)ref[i] * ref[i];
        eo += (double)b[i] * b[i];
    }
    CHECK(eo <= ei * 1.01 && eo > ei * 0.2, "energy ratio %g", eo / ei);
    printf("  energy ratio %.3f\n", eo / ei);
    vt->destroy(st);
    free(b);
    free(ref);
}

/* Multi Chorus: impulse -> first comb echo near the 6 ms base delay. */
static void test_multi_chorus(void)
{
    const sp_fx_vt *vt = find(0x4c8);
    float raw[3] = {0, 36, 127};
    int n = 2048, i, imax = 0;
    float *b = const_buf(n, 0.0f), m = 0;
    void *st = open_fx(vt, raw);
    printf("multi chorus\n");
    b[0] = b[1] = 1.0f;
    run(vt, st, b, n);
    for (i = 64; i < 600; i++)
        if (fabsf(b[2 * i]) > m) { m = fabsf(b[2 * i]); imax = i; }
    CHECK(abs(imax - 264) <= 40, "echo at %d", imax);
    printf("  first echo at %d frames (%.2f ms)\n", imax, imax / 44.1);
    vt->destroy(st);
    free(b);
}

/* Leslie: Speed max vs min changes the output (rotors move). */
static void test_leslie(void)
{
    const sp_fx_vt *vt = find(0x4ca);
    float r0[3] = {0, 16, 64}, r1[3] = {127, 16, 64};
    int n = 44100, i;
    float *a = noise_buf(n, 0.3f), *b = noise_buf(n, 0.3f), d = 0;
    void *s0 = open_fx(vt, r0), *s1 = open_fx(vt, r1);
    printf("rotary speaker\n");
    run(vt, s0, a, n);
    run(vt, s1, b, n);
    for (i = 0; i < 2 * n; i++) if (fabsf(a[i] - b[i]) > d) d = fabsf(a[i] - b[i]);
    CHECK(d > 1e-3f, "speed has no effect");
    CHECK(finite_all(a, n) && finite_all(b, n), "non finite");
    vt->destroy(s0);
    vt->destroy(s1);
    free(a);
    free(b);
}

int main(void)
{
    static const float cho0[3] = {127, 36, 0};
    static const float am0[2] = {70, 0};
    test_all_defaults();
    test_echo();
    test_tremolo();
    test_auto_pan();
    test_identity(0x4bb, cho0, "stereo chorus level 0");
    test_identity(0x4bc, am0, "am depth 0");
    test_am();
    test_fm();
    test_env_flanger();
    test_phaser();
    test_multi_chorus();
    test_leslie();
    printf(g_fail ? "FAILED (%d)\n" : "PASSED\n", g_fail);
    return g_fail != 0;
}
