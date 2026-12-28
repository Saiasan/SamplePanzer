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
    static const uint32_t ids[17] = {0x4b4, 0x4b5, 0x4b6, 0x4ba, 0x4bb, 0x4bc, 0x4bd, 0x4c8, 0x4ca,
                                     0x4e2, 0x4ed, 0x4f6, 0x4fc, 0x4fd, 0x4fe, 0x4ff, 0x500};
    int i, n = 88200;
    printf("defaults / stability\n");
    for (i = 0; sp_fx_grp_mod[i]; i++) {}
    CHECK(i == 17, "table has %d entries", i);
    for (i = 0; i < 17; i++) {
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
static void test_same(const sp_fx_vt *vt, const float *raw, const char *what)
{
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

static void test_identity(uint32_t id, const float *raw, const char *what)
{
    test_same(find(id), raw, what);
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

/* 0x4f6 Leslie 147: transparent without the vpa tables; with them, Fast
 * differs from Stop, the output is finite and bounded, a 1..3 frame block
 * tail runs, and reset equals a fresh instance (default Speed). */
static void test_leslie147(void)
{
    const sp_fx_vt *vt = find(0x4f6);
    float r0[4] = {64, 64, 64, 0}, r2[4] = {64, 64, 64, 2};
    int n = 44100, i, same = 1;
    float *a = noise_buf(n, 0.3f), *b = noise_buf(n, 0.3f), *c = noise_buf(n, 0.3f), d = 0;
    void *s0, *s1;
    printf("leslie 147\n");
    s0 = open_fx(vt, r0);
    run(vt, s0, a, n);
    for (i = 0; i < 2 * n; i++) same &= a[i] == c[i];
    if (same) {
        printf("  tables not available (SP_TEST_VPA unset): transparent\n");
        vt->destroy(s0);
        free(a);
        free(b);
        free(c);
        return;
    }
    s1 = open_fx(vt, r2);
    run(vt, s1, b, n);
    for (i = 0; i < 2 * n; i++) if (fabsf(a[i] - b[i]) > d) d = fabsf(a[i] - b[i]);
    CHECK(d > 1e-3f, "speed has no effect");
    CHECK(finite_all(a, n) && finite_all(b, n), "non finite");
    CHECK(peak(b, n) < 8.0f, "peak %g", peak(b, n));
    vt->process(s1, b, 3);
    CHECK(finite_all(b, 3), "tail block not finite");
    /* reset jumps to the current Speed (no glide): compare at the default
     * Speed, which a fresh instance also starts at */
    vt->destroy(s0);
    vt->destroy(s1);
    s0 = open_fx(vt, NULL);
    run(vt, s0, a, n);
    memcpy(b, c, sizeof(float) * 2 * n);
    vt->reset(s0);
    run(vt, s0, b, n);
    memcpy(a, c, sizeof(float) * 2 * n);
    s1 = open_fx(vt, NULL);
    run(vt, s1, a, n);
    same = 1;
    for (i = 0; i < 2 * n; i++) same &= a[i] == b[i];
    CHECK(same, "reset differs from a fresh instance");
    vt->destroy(s0);
    vt->destroy(s1);
    free(a);
    free(b);
    free(c);
}

/* Vibe Chorus, stereo, triangle at Rate 1 = 0 (1 Hz): a ramp on the right
 * channel gives the delay directly (linear interpolation is exact on a
 * ramp). Delay 1.138 .. 2.533 ms, peak a quarter period after the start;
 * the left channel stays dry. Mono: both outputs equal. */
static void test_vibe(void)
{
    const sp_fx_vt *vt = find(0x4fc);
    static const float tri[5] = {1, 0, 64, 64, 1};
    static const float mono[5] = {0, 64, 64, 64, 0};
    const int n = 44100;
    const float eps = 1e-4f;
    float *b = (float *)malloc(sizeof(float) * 2 * n), dmin = 1e9f, dmax = 0.0f, dl = 0.0f;
    void *st = open_fx(vt, tri);
    int i, imax = 0;
    printf("vibe chorus\n");
    for (i = 0; i < n; i++) {
        b[2 * i] = 0.25f;
        b[2 * i + 1] = eps * (float)i;
    }
    run(vt, st, b, n);
    for (i = 400; i < n; i++) {
        float d = ((float)i - b[2 * i + 1] / eps) / FS * 1000.0f;
        if (d < dmin) dmin = d;
        if (d > dmax) { dmax = d; imax = i; }
        if (fabsf(b[2 * i] - 0.25f) > dl) dl = fabsf(b[2 * i] - 0.25f);
    }
    printf("  delay %.4f .. %.4f ms, max at %d, left error %g\n", dmin, dmax, imax, dl);
    CHECK(fabsf(dmin - 1.1378f) < 0.005f, "min delay %g", dmin);
    CHECK(fabsf(dmax - 2.5334f) < 0.005f, "max delay %g", dmax);
    CHECK(abs(imax - 11025) < 60, "max at %d", imax);
    CHECK(dl == 0.0f, "left not dry %g", dl);
    vt->destroy(st);
    st = open_fx(vt, mono);
    srand(7);
    for (i = 0; i < 2 * n; i++) b[i] = (float)rand() / RAND_MAX - 0.5f;
    run(vt, st, b, n);
    dl = 0.0f;
    for (i = 0; i < n; i++) if (b[2 * i] != b[2 * i + 1]) dl = 1.0f;
    CHECK(dl == 0.0f, "mono outputs differ");
    CHECK(finite_all(b, n), "mono non finite");
    vt->destroy(st);
    free(b);
}

/* Pedal Flanger: stable up to full Color, energy kept; LFO on, the two
 * channels sweep half a cycle apart (L != R on identical inputs); Manual
 * on stops the LFO (L == R); rate and sweep laws. */
static void test_pedal_flanger(void)
{
    const sp_fx_vt *vt = find(0x500);
    int n = 44100, c, i;
    printf("pedal flanger\n");
    for (c = 0; c < 3; c++) {
        float raw[5] = {60, 100, c == 2 ? 127.0f : 0.0f, c ? 128.0f : 0.0f, 0};
        float *b = noise_buf(n, 0.5f), *ref = noise_buf(n, 0.5f);
        double ei = 0, eo = 0, dlr = 0;
        void *st = open_fx(vt, raw);
        for (i = 0; i < n; i++) b[2 * i + 1] = b[2 * i];
        run(vt, st, b, n);
        for (i = 0; i < n; i++) {
            ei += (double)ref[2 * i] * ref[2 * i];
            eo += (double)b[2 * i] * b[2 * i];
            dlr += fabs((double)b[2 * i] - b[2 * i + 1]);
        }
        CHECK(finite_all(b, n), "case %d non finite", c);
        CHECK(eo < ei * 4.0 && eo > ei * 0.1, "case %d energy ratio %g", c, eo / ei);
        if (c == 2) CHECK(dlr / n < 1e-6, "manual: L != R (%g)", dlr / n);
        else CHECK(dlr / n > 1e-3, "case %d L == R", c);
        printf("  case %d energy ratio %.3f, mean |L-R| %.5f\n", c, eo / ei, dlr / n);
        vt->destroy(st);
        free(b);
        free(ref);
    }
    CHECK(fabsf(vt->law(0, 0.0f) - 0.04255f) < 1e-4f && fabsf(vt->law(0, 1.0f) - 6.2893f) < 1e-3f,
          "rate law %g..%g", vt->law(0, 0.0f), vt->law(0, 1.0f));
    CHECK(fabsf(vt->law(1, 0.0f) - 0.547f) < 1e-3f && fabsf(vt->law(1, 1.0f) - 5.711f) < 1e-3f,
          "sweep law %g..%g", vt->law(1, 0.0f), vt->law(1, 1.0f));
}

/* Small Phazer: both modes stable, energy kept, the two channels sweep in
 * opposite phase (L != R on identical inputs), the rate moves the sweep. */
static void test_small_phazer(void)
{
    const sp_fx_vt *vt = find(0x4ff);
    int n = 44100, mode, i;
    printf("small phazer\n");
    for (mode = 0; mode < 2; mode++) {
        float raw[2] = {(float)mode, 100};
        float *b = noise_buf(n, 0.5f), *ref = noise_buf(n, 0.5f);
        double ei = 0, eo = 0, dlr = 0;
        void *st = open_fx(vt, raw);
        for (i = 0; i < n; i++) b[2 * i + 1] = b[2 * i];
        run(vt, st, b, n);
        for (i = 0; i < n; i++) {
            ei += (double)ref[2 * i] * ref[2 * i];
            eo += (double)b[2 * i] * b[2 * i];
            dlr += fabs((double)b[2 * i] - b[2 * i + 1]);
        }
        CHECK(finite_all(b, n), "mode %d non finite", mode);
        /* mode 1 stages are not all-pass: up to x3 toward Nyquist, white
         * noise comes out about +7 dB (music near 0 dB) */
        CHECK(eo < ei * (mode ? 8.0 : 1.5) && eo > ei * 0.2, "mode %d energy ratio %g", mode, eo / ei);
        CHECK(dlr / n > 1e-3, "mode %d L == R", mode);
        printf("  mode %d energy ratio %.3f, mean |L-R| %.4f\n", mode, eo / ei, dlr / n);
        CHECK(fabsf(vt->law(1, 0.0f) - 0.0711f) < 1e-3f && vt->law(1, 1.0f) > 13.4f, "rate law %g..%g",
              vt->law(1, 0.0f), vt->law(1, 1.0f));
        vt->destroy(st);
        free(b);
        free(ref);
    }
}

/* Vibe Pedal: both options stable, energy near unity, the two channels
 * sweep in opposite phase, vibrato (wet only) differs from chorus. */
static void test_vibe_pedal(void)
{
    const sp_fx_vt *vt = find(0x4fe);
    int n = 44100, opt, i;
    float *out[2];
    double d = 0;
    printf("vibe pedal\n");
    for (opt = 0; opt < 2; opt++) {
        float raw[3] = {64, 32, (float)opt};
        float *b = noise_buf(n, 0.5f), *ref = noise_buf(n, 0.5f);
        double ei = 0, eo = 0, dlr = 0;
        void *st = open_fx(vt, raw);
        for (i = 0; i < n; i++) b[2 * i + 1] = b[2 * i];
        run(vt, st, b, n);
        for (i = 0; i < n; i++) {
            ei += (double)ref[2 * i] * ref[2 * i];
            eo += (double)b[2 * i] * b[2 * i];
            dlr += fabs((double)b[2 * i] - b[2 * i + 1]);
        }
        CHECK(finite_all(b, n), "option %d non finite", opt);
        CHECK(eo < ei * 3.0 && eo > ei * 0.3, "option %d energy ratio %g", opt, eo / ei);
        CHECK(dlr / n > 1e-3, "option %d L == R", opt);
        printf("  option %d energy ratio %.3f, mean |L-R| %.4f\n", opt, eo / ei, dlr / n);
        vt->destroy(st);
        free(ref);
        out[opt] = b;
    }
    for (i = 0; i < n; i++) d += fabs((double)out[0][2 * i] - out[1][2 * i]);
    CHECK(d / n > 1e-3, "chorus == vibrato");
    CHECK(fabsf(vt->law(1, 0.0f) - 1.0f) < 1e-6f && fabsf(vt->law(1, 1.0f) - 8.0f) < 1e-6f, "rate law %g..%g",
          vt->law(1, 0.0f), vt->law(1, 1.0f));
    free(out[0]);
    free(out[1]);
}

/* Lamp Tremolo: on a constant input the gain stays in [0.1718, 1] at full
 * depth, both channels equal, depth 0 is the identity, rate law 0.5..10 Hz. */
static void test_lamp_tremolo(void)
{
    const sp_fx_vt *vt = find(0x4fd);
    int n = 44100, i, rise = 0;
    float raw[2] = {66, 127}, raw0[2] = {66, 0};
    float *b = (float *)malloc(sizeof(float) * 2 * n);
    float lo = 2.0f, hi = -1.0f, dlr = 0.0f, d0 = 0.0f;
    void *st;
    printf("lamp tremolo\n");
    for (i = 0; i < 2 * n; i++) b[i] = 1.0f;
    st = open_fx(vt, raw);
    run(vt, st, b, n);
    for (i = 0; i < n; i++) {
        if (b[2 * i] < lo) lo = b[2 * i];
        if (b[2 * i] > hi) hi = b[2 * i];
        dlr += fabsf(b[2 * i] - b[2 * i + 1]);
        if (i > 0 && b[2 * i - 2] < 0.6f && b[2 * i] >= 0.6f) rise++;
    }
    CHECK(finite_all(b, n), "non finite");
    CHECK(lo > 0.170f && lo < 0.18f && hi > 0.99f && hi <= 1.0f, "gain range %g..%g", lo, hi);
    CHECK(dlr == 0.0f, "L != R (%g)", dlr);
    CHECK(rise == 3, "%d cycles in 1 s at 3 Hz", rise);
    printf("  gain %.4f..%.4f, %d cycles / s\n", lo, hi, rise);
    vt->destroy(st);
    for (i = 0; i < 2 * n; i++) b[i] = 1.0f;
    st = open_fx(vt, raw0);
    run(vt, st, b, n);
    for (i = 0; i < 2 * n; i++) d0 += fabsf(b[i] - 1.0f);
    CHECK(d0 == 0.0f, "depth 0 not identity (%g)", d0);
    vt->destroy(st);
    CHECK(fabsf(vt->law(0, 0.0f) - 0.5f) < 1e-6f && fabsf(vt->law(0, 1.0f) - 10.0f) < 1e-6f, "rate law %g..%g",
          vt->law(0, 0.0f), vt->law(0, 1.0f));
    free(b);
}

/* Amp Sim (0x4f3, grp_filt): mono out on both channels, bypass = (L + R) / 2,
 * RMS of a 440 Hz sine (amplitude 0.3 on L only) per amp model with the 4x12
 * cabinet. Reference RMS from the original effect (same input, bit-exact port). */
extern const sp_fx_vt sp_fx_amp_sim;
static void test_amp_sim(void)
{
    static const double ref[5] = {0.106066, 0.084845, 0.436620, 0.489654, 0.307925};
    const sp_fx_vt *vt = &sp_fx_amp_sim;
    int n = 22050, i, m;
    float raw[8] = {0, 64, 64, 64, 64, 128, 128, 0};
    float *b = (float *)malloc(sizeof(float) * 2 * n);
    void *st;
    printf("amp sim\n");
    for (m = 0; m < 5; m++) {
        double e = 0.0, dlr = 0.0, dby = 0.0;
        raw[0] = (float)m;
        raw[7] = m ? 3.0f : 0.0f;
        for (i = 0; i < n; i++) {
            b[2 * i] = 0.3f * (float)sin(2.0 * M_PI * 440.0 * i / FS);
            b[2 * i + 1] = 0.0f;
        }
        st = open_fx(vt, raw);
        run(vt, st, b, n);
        for (i = 0; i < n; i++) {
            e += (double)b[2 * i] * b[2 * i];
            dlr += fabs((double)b[2 * i] - b[2 * i + 1]);
            if (m == 0) dby += fabs(b[2 * i] - 0.15 * sin(2.0 * M_PI * 440.0 * i / FS));
        }
        e = sqrt(e / n);
        CHECK(finite_all(b, n), "model %d non finite", m);
        CHECK(dlr == 0.0, "model %d L != R (%g)", m, dlr);
        CHECK(fabs(e - ref[m]) <= 2e-3 * ref[m], "model %d rms %.6f, expected %.6f", m, e, ref[m]);
        if (m == 0) CHECK(dby < 1e-3, "bypass not (L + R) / 2 (%g)", dby);
        printf("  model %d rms %.6f\n", m, e);
        vt->destroy(st);
    }
    free(b);
}

extern const sp_fx_vt sp_fx_small_phazer, sp_fx_vibe_pedal, sp_fx_lamp_tremolo, sp_fx_amp_sim;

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
    test_leslie147();
    test_vibe();
    test_pedal_flanger();
    if (getenv("SP_TEST_VPA") && *getenv("SP_TEST_VPA")) {
        test_small_phazer();
        test_vibe_pedal();
        test_lamp_tremolo();
        test_amp_sim();
    } else {    /* their curves are not shipped: transparent without the file */
        static const float raw[8] = {1, 100, 64, 64, 64, 64, 100, 1};
        test_same(&sp_fx_small_phazer, raw, "small phazer without its curve");
        test_same(&sp_fx_vibe_pedal, raw, "vibe pedal without its curve");
        test_same(&sp_fx_lamp_tremolo, raw, "lamp tremolo without its curve");
        test_same(&sp_fx_amp_sim, raw, "amp sim without its curves");
    }
    printf(g_fail ? "FAILED (%d)\n" : "PASSED\n", g_fail);
    return g_fail != 0;
}
