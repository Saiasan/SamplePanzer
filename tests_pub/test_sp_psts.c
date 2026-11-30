/* test_sp_psts.c - standalone tests of the PS-TS / STRETCH reader (lot L4).
 * Laws of handoff/specs_pub/engine_psts.md; behaviour checks on synthetic
 * sines (pitch, tempo, end of zone, no NaN) and a CPU measure.
 * Build: sh tests_pub/run_test_sp_psts.sh (from stmpc/). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "sp_psts.h"
#include "sp_voice.h"

static int g_fail, g_n;

#define CHECK(c, ...) do { g_n++; if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define FS 44100.0f
#define ZLEN (3 * 44100)

static int16_t g_sine[ZLEN];
static int16_t g_st[2 * ZLEN];

static void make_sine(int16_t *x, int n, int ch, double hz, double amp)
{
    int i, c;
    for (i = 0; i < n; i++)
        for (c = 0; c < ch; c++)
            x[i * ch + c] = (int16_t)lrint(amp * 32767.0 * sin(2.0 * M_PI * hz * (c ? 1.5 : 1.0) * i / FS));
}

static sp_zone_t zone(int16_t *pcm, int ch, uint32_t frames, uint32_t loop)
{
    sp_zone_t z;
    memset(&z, 0, sizeof z);
    z.codec = SP_CODEC_PCM16;
    z.ch = (uint32_t)ch;
    z.rate = (uint32_t)FS;
    z.frames = frames;
    z.loop_start = loop;
    z.pcm = pcm;
    return z;
}

/* Frequency by positive zero crossings (linear interpolation). */
static double freq_of(const float *x, int n)
{
    double first = -1.0, last = -1.0;
    int i, k = 0;
    for (i = 1; i < n; i++)
        if (x[i - 1] < 0.0f && x[i] >= 0.0f) {
            double t = (i - 1) + (double)(-x[i - 1]) / (double)(x[i] - x[i - 1]);
            if (first < 0.0) first = t;
            last = t;
            k++;
        }
    return k > 1 ? (k - 1) * FS / (last - first) : 0.0;
}

static double rms_of(const float *x, int n)
{
    double s = 0.0;
    int i;
    for (i = 0; i < n; i++) s += (double)x[i] * x[i];
    return sqrt(s / (n > 0 ? n : 1));
}

static int finite_all(const float *x, int n)
{
    int i;
    for (i = 0; i < n; i++)
        if (!(x[i] == x[i]) || fabsf(x[i]) > 100.0f) return 0;
    return 1;
}

static void test_laws(void)
{
    uint32_t w[64];
    sp_fx_record_t r;
    sp_psts_prm_t p;
    union { float f; uint32_t u; } c;
    CHECK(sp_psts_hann(0) < 1e-6f, "hann[0] = %g", sp_psts_hann(0));
    CHECK(fabsf(sp_psts_hann(4096) - 1.0f) < 1e-6f, "hann[4096] = %g", sp_psts_hann(4096));
    CHECK(fabsf(sp_psts_hann(1000) - sp_psts_hann(8192 - 999)) < 1e-6f, "hann symmetric");
    CHECK(sp_psts_grain_step(1.0f, 0.0f, 0.5f) == 1.0f, "g: corr 1, f 0 -> 1");
    CHECK(fabsf(sp_psts_grain_step(0.0f, 0.0f, 0.5f) - 0.5f) < 1e-6f, "g: corr 0 -> inv");
    CHECK(fabsf(sp_psts_grain_step(0.5f, 12.0f, 0.5f) - 0.375f) < 1e-6f, "g: corr .5 f 12 inv .5 = %f",
          sp_psts_grain_step(0.5f, 12.0f, 0.5f));
    CHECK(fabsf(sp_psts_grain_step(-1.0f, 0.0f, 0.5f) - 2.0f) < 1e-6f, "g: corr -1 inv .5 = %f",
          sp_psts_grain_step(-1.0f, 0.0f, 0.5f));
    /* record fields (2) */
    memset(w, 0, sizeof w);
    memset(&r, 0, sizeof r);
    r.w = w;
    r.nwords = 64;
    w[10] = 0; w[11] = 2;
    w[14] = (uint32_t)(int32_t)-30;
    w[16] = 500; w[17] = (uint32_t)(int32_t)-4;
    w[42] = 1;                                     /* na = 1 */
    c.f = 0.75f; w[28 + 6] = c.u;                  /* class A */
    c.f = 300.0f; w[34 + 6] = c.u;
    c.f = 50.0f; w[40 + 6] = c.u;
    sp_psts_params(&r, 0, &p);
    CHECK(p.mode == 0 && p.tempo == 500, "ch0: mode %d tempo %d", p.mode, p.tempo);
    sp_psts_params(&r, 1, &p);
    CHECK(p.mode == 2 && p.tempo == 1000 && p.cls == 0, "ch1: mode %d tempo %d cls %d", p.mode, p.tempo, p.cls);
    CHECK(fabsf(p.fshift + 3.0f) < 1e-6f && p.freq == 300.0f && fabsf(p.corr - 0.5f) < 1e-6f,
          "fields f %f freq %f corr %f", p.fshift, p.freq, p.corr);
    w[11] = 3;
    CHECK(sp_psts_mode(&r, 1) == 0, "mode 3 -> 0");
    CHECK(sp_psts_mode(NULL, 0) == 0, "no record -> mode 0");
}

static void test_maps(void)
{
    sp_zone_t z;
    sp_psts_map_t m;
    sp_psts_pt_t pt;
    int cls;
    make_sine(g_sine, ZLEN, 1, 220.5, 0.5);        /* period 200 frames */
    z = zone(g_sine, 1, ZLEN, SP_NO_LOOP);
    for (cls = 0; cls < 2; cls++) {
        clock_t t0 = clock();
        int rc = sp_psts_map_build(&m, &z, cls);
        double ms = 1000.0 * (double)(clock() - t0) / CLOCKS_PER_SEC;
        CHECK(rc == 0, "map %c build", cls ? 'B' : 'A');
        if (rc) continue;
        CHECK(m.nfft == 4096 && m.hop == (cls ? 4096 : 1024), "map %c N %d hop %d", cls ? 'B' : 'A', m.nfft, m.hop);
        CHECK(m.n == (cls ? 33 : 130), "map %c points %d", cls ? 'B' : 'A', m.n);
        pt = sp_psts_map_at(&m, 44100.0, 0);
        CHECK(fabsf(pt.per - 200.0f) < 2.0f && pt.clar > 0.7f, "map %c per %f clar %f",
              cls ? 'B' : 'A', pt.per, pt.clar);
        printf("map %c: %d points, per %.2f, build %.1f ms\n", cls ? 'B' : 'A', m.n, pt.per, ms);
        sp_psts_map_free(&m);
    }
}

#define OUTN (56320)
static float g_l[OUTN + 64], g_r[OUTN + 64];

/* Render a reader block by block. Returns frames before the end flag. */
static int render(sp_psts_bank_t *b, sp_psts_rd_t *rd, float ratio, int frames)
{
    int k, rc = 0;
    for (k = 0; k < frames; k += 64) {
        rc = sp_psts_render(b, rd, ratio, g_l + k, g_r + k, 64);
        if (rc < 0) return k;
    }
    return frames;
}

/* One-layer preset on zone z, reader mode `mode`, tempo per mille. */
static sp_layer_t g_layer;
static sp_preset_t g_p;
static uint32_t g_w[SP_FXR_HDR_WORDS];
static sp_fx_record_t g_rec;
static sp_zone_t g_z;

static void preset(sp_zone_t z, int mode, int tempo, float freq, float corr)
{
    union { float f; uint32_t u; } c;
    int i;
    memset(&g_layer, 0, sizeof g_layer);
    sp_voices_unprepare(&g_p);   /* bank of the previous test preset */
    memset(&g_p, 0, sizeof g_p);
    memset(g_w, 0, sizeof g_w);
    g_z = z;
    g_rec.w = g_w;
    g_rec.nwords = SP_FXR_HDR_WORDS;
    g_rec.nent = 0;
    g_w[10] = g_w[11] = (uint32_t)mode;
    g_w[16] = g_w[17] = (uint32_t)tempo;
    c.f = freq; g_w[34] = c.u;
    c.f = corr * 100.0f; g_w[40] = c.u;            /* class B (selector 0) */
    g_layer.nch = 1;
    for (i = 0; i < SP_SPLITS; i++) {
        g_layer.vel_hi[0][i] = 128;
        g_layer.zidx[0][i] = 1;
        g_layer.root[0][i] = 60;
    }
    g_layer.keytrack[0] = 1.0f;
    g_layer.pan = 0.5f;
    g_p.nlayer = 1;
    g_p.nzone = 1;
    g_p.nfxrec = 1;
    g_p.layers = &g_layer;
    g_p.zones = &g_z;
    g_p.fxrec = &g_rec;
    for (i = 0; i < SP_NOTES; i++) g_p.keymap[i] = 0;
    for (i = 0; i < SP_MACROS; i++) g_p.macro_init[i] = -1.0f;
}

static void test_reader(void)
{
    sp_psts_bank_t *b;
    sp_psts_rd_t rd;
    sp_psts_prm_t prm;
    double f;
    int n;

    /* mode 1, looped sine 441 Hz (period 100), freq 441 */
    make_sine(g_sine, ZLEN, 1, 441.0, 0.5);
    preset(zone(g_sine, 1, 44100, 0), 1, 1000, 441.0f, 1.0f);
    b = sp_psts_bank_create(&g_p, 4, FS);
    CHECK(b != NULL, "bank mode 1");
    if (!b) return;
    printf("bank mode 1, 4 voices: %lu bytes\n", (unsigned long)sp_psts_bank_bytes(b));
    sp_psts_params(&g_rec, 0, &prm);
    CHECK(sp_psts_start(b, &rd, 0, 0, &g_z, &prm, FS) == 1, "start mode 1");
    n = render(b, &rd, 1.0f, OUTN);
    f = freq_of(g_l + 4096, OUTN - 4096);
    CHECK(n == OUTN && fabs(f - 441.0) < 2.0, "mode 1 ratio 1: %f Hz", f);
    CHECK(finite_all(g_l, OUTN), "mode 1 finite");
    CHECK(rms_of(g_l + 4096, OUTN - 4096) > 0.1, "mode 1 rms %f", rms_of(g_l + 4096, OUTN - 4096));
    printf("mode 1 ratio 1: %.2f Hz rms %.3f (source 0.354)\n", f, rms_of(g_l + 4096, OUTN - 4096));
    /* source position: speed r / t = 1 */
    CHECK(fabs(rd.seg[0]->p - OUTN) < 300.0, "mode 1 source pos %f", rd.seg[0]->p);
    sp_psts_start(b, &rd, 1, 0, &g_z, &prm, FS);
    render(b, &rd, 2.0f, OUTN);
    f = freq_of(g_l + 4096, OUTN - 4096);
    CHECK(fabs(f - 882.0) < 4.0, "mode 1 ratio 2: %f Hz", f);
    CHECK(fabs(rd.seg[0]->p - OUTN) < 300.0, "mode 1 ratio 2 speed unchanged: pos %f", rd.seg[0]->p);
    printf("mode 1 ratio 2: %.2f Hz rms %.3f\n", f, rms_of(g_l + 4096, OUTN - 4096));
    sp_psts_bank_free(b);

    /* tempo 500 per mille: half speed, same pitch */
    preset(zone(g_sine, 1, 44100, 0), 1, 500, 441.0f, 1.0f);
    b = sp_psts_bank_create(&g_p, 1, FS);
    sp_psts_params(&g_rec, 0, &prm);
    sp_psts_start(b, &rd, 0, 0, &g_z, &prm, FS);
    render(b, &rd, 1.0f, OUTN);
    f = freq_of(g_l + 4096, OUTN - 4096);
    CHECK(fabs(f - 441.0) < 2.0 && fabs(rd.seg[0]->p - OUTN / 2) < 300.0, "tempo 500: %f Hz pos %f",
          f, rd.seg[0]->p);
    sp_psts_bank_free(b);

    /* mode 2, non-looped sine 220.5 Hz, 1 s, corr 1 */
    make_sine(g_sine, ZLEN, 1, 220.5, 0.5);
    preset(zone(g_sine, 1, 44100, SP_NO_LOOP), 2, 1000, 200.0f, 1.0f);
    b = sp_psts_bank_create(&g_p, 1, FS);
    CHECK(b != NULL, "bank mode 2");
    if (!b) return;
    sp_psts_params(&g_rec, 0, &prm);
    CHECK(sp_psts_start(b, &rd, 0, 0, &g_z, &prm, FS) == 1, "start mode 2");
    n = render(b, &rd, 1.5f, OUTN);
    f = freq_of(g_l + 4096, 30000);
    CHECK(fabs(f - 330.75) < 3.0, "mode 2 ratio 1.5: %f Hz", f);
    CHECK(n > 44100 && n < 50000, "mode 2 end after %d frames (source 44100 at speed 1)", n);
    CHECK(finite_all(g_l, n), "mode 2 finite");
    printf("mode 2 ratio 1.5: %.2f Hz rms %.3f, end at %d\n", f, rms_of(g_l + 4096, 30000), n);
    sp_psts_bank_free(b);

    /* mode 2 on a stereo zone */
    make_sine(g_st, ZLEN, 2, 220.5, 0.5);
    preset(zone(g_st, 2, 44100, 0), 2, 1000, 200.0f, 0.0f);
    b = sp_psts_bank_create(&g_p, 1, FS);
    sp_psts_params(&g_rec, 0, &prm);
    CHECK(b && sp_psts_start(b, &rd, 0, 0, &g_z, &prm, FS) == 1 && rd.nseg == 2, "start stereo");
    if (b) {
        render(b, &rd, 1.0f, OUTN);
        CHECK(finite_all(g_l, OUTN) && finite_all(g_r, OUTN), "stereo finite");
        printf("stereo mode 2: L %.2f Hz R %.2f Hz\n", freq_of(g_l + 4096, 30000), freq_of(g_r + 4096, 30000));
        sp_psts_bank_free(b);
    }
}

static sp_voices_t g_e;
static float g_mix[2 * 64];

static void test_voices(void)
{
    sp_voices_t *e = &g_e;
    uint8_t on[3] = {0x90, 60, 100};
    int k, blocks, i, act;
    double s = 0.0, ms;
    clock_t t0;
    int nan = 0;

    make_sine(g_sine, ZLEN, 1, 220.5, 0.5);
    /* corr 0: this record has na = 0, so the correction word (+0xa0+24na)
     * is also the voice-filter placement word +0xa0 (engine_voice 17.6),
     * where a value > 2 mutes the voice. Bank records all have na >= 25. */
    preset(zone(g_sine, 1, ZLEN, 0), 2, 1000, 200.0f, 0.0f);
    sp_voices_init(e, FS);
    CHECK(sp_voices_prepare(&g_p, FS) == 1, "voices: bank prepared off the audio path");
    sp_voices_set_preset(e, &g_p);
    CHECK(e->psts != NULL && e->psts == g_p.voice_data, "voices: bank taken from the preset");
    sp_voices_midi(e, on, 3);
    CHECK(sp_voices_active(e) == 1 && e->v[0].rd[0].ps.mode == 2, "voices: note in mode 2");
    for (k = 0; k < 200; k++) {
        sp_voices_render(e, g_mix, 64);
        for (i = 0; i < 128; i++) {
            if (!(g_mix[i] == g_mix[i])) nan = 1;
            s += (double)g_mix[i] * g_mix[i];
        }
    }
    CHECK(!nan && s > 1.0, "voices: mode 2 output, energy %f", s);

    /* CPU: 64 voices in mode 2 (keys 36..99), 1 s at 44.1 kHz */
    sp_voices_set_preset(e, &g_p);
    for (k = 0; k < 64; k++) {
        on[1] = (uint8_t)(36 + k);
        sp_voices_midi(e, on, 3);
    }
    act = sp_voices_active(e);
    blocks = (int)(FS / 64.0f);
    t0 = clock();
    for (k = 0; k < blocks; k++) sp_voices_render(e, g_mix, 64);
    ms = 1000.0 * (double)(clock() - t0) / CLOCKS_PER_SEC;
    CHECK(act == 64, "voices: %d active", act);
    printf("CPU: %d PS-TS voices, 1 s of audio in %.1f ms (%.2f %% of real time on this host)\n",
           act, ms, ms / 10.0);
    printf("bank for 64 voices: %lu bytes\n", (unsigned long)sp_psts_bank_bytes(e->psts));

    /* PCM fallback: mode 0 preset builds no bank */
    preset(zone(g_sine, 1, ZLEN, 0), 0, 1000, 200.0f, 1.0f);
    CHECK(sp_voices_prepare(&g_p, FS) == 0, "voices: no bank in mode 0");
    sp_voices_set_preset(e, &g_p);
    CHECK(e->psts == NULL, "voices: mode 0 plays without a bank");
    sp_voices_free(e);
    CHECK(e->psts == NULL && e->p == NULL, "voices: free");

    /* a PS-TS preset that was not prepared plays in PCM, set_preset never
     * builds the bank */
    preset(zone(g_sine, 1, ZLEN, 0), 2, 1000, 200.0f, 1.0f);
    sp_voices_set_preset(e, &g_p);
    CHECK(e->psts == NULL && g_p.voice_data == NULL, "voices: set_preset allocates no bank");
    on[1] = 60;
    sp_voices_midi(e, on, 3);
    CHECK(sp_voices_active(e) == 1 && e->v[0].rd[0].ps.mode == 0, "voices: unprepared PS-TS layer in PCM");
    sp_voices_free(e);
    sp_voices_unprepare(&g_p);
}

int main(void)
{
    test_laws();
    test_maps();
    test_reader();
    test_voices();
    printf("%d/%d checks passed\n", g_n - g_fail, g_n);
    return g_fail ? 1 : 0;
}
