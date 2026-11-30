/* test_sp_voice.c - unit test of the voice engine (lot L3), host gcc.
 *
 * Synthetic presets only (engine_vectors.md 1: the reference renders are
 * internal). Checked: zone selection by key and velocity, silence outside
 * the key map, pitch (step from root/rate), loop wrap, end of a dry zone,
 * envelope machine, pan table, S1869 bit trick, Keys control weights,
 * 4-tap kernel sums, kernel choice, voice stealing and CC64/CC123.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sp_voice.h"

static int g_fail, g_n;

#define CHECK(c, ...) do { g_n++; if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- synthetic preset ---------------------------------------------------- */

static int16_t g_pcm_a[4096], g_pcm_b[4096], g_pcm_c[4096];
static sp_zone_t g_zone[3];
static sp_layer_t g_layer[2];
static sp_preset_t g_p;

static void build_preset(void)
{
    int i;
    memset(&g_p, 0, sizeof g_p);
    memset(g_zone, 0, sizeof g_zone);
    memset(g_layer, 0, sizeof g_layer);
    /* zone 1: DC 8192, looped [1000, 2000); zone 2: DC -16384, dry, 500 frames;
     * zone 3: ramp i, dry, rate 22050 */
    for (i = 0; i < 4096; i++) {
        g_pcm_a[i] = 8192;
        g_pcm_b[i] = -16384;
        g_pcm_c[i] = (int16_t)i;
    }
    g_zone[0].ch = 1; g_zone[0].rate = 44100; g_zone[0].frames = 2000; g_zone[0].loop_start = 1000; g_zone[0].pcm = g_pcm_a;
    g_zone[1].ch = 1; g_zone[1].rate = 44100; g_zone[1].frames = 500; g_zone[1].loop_start = SP_NO_LOOP; g_zone[1].pcm = g_pcm_b;
    g_zone[2].ch = 1; g_zone[2].rate = 22050; g_zone[2].frames = 4096; g_zone[2].loop_start = SP_NO_LOOP; g_zone[2].pcm = g_pcm_c;
    /* layer 0: two velocity splits (vel < 64 -> zone 1, else zone 2), root 60 */
    g_layer[0].w0 = 0xffffffffu;
    g_layer[0].nch = 1;
    g_layer[0].vel_hi[0][0] = 64;
    g_layer[0].vel_hi[0][1] = 128;
    for (i = 1; i < SP_SPLITS; i++) if (i > 1) g_layer[0].vel_hi[0][i] = 128;
    g_layer[0].zidx[0][0] = 1;
    g_layer[0].zidx[0][1] = 2;
    g_layer[0].root[0][0] = 60;
    g_layer[0].root[0][1] = 60;
    g_layer[0].keytrack[0] = 1.0f;
    g_layer[0].pan = 0.5f;
    g_layer[0].fx_index = 99;              /* no record: default entry only */
    /* layer 1: one zone (ramp at 22050 Hz), root 72 */
    g_layer[1] = g_layer[0];
    for (i = 0; i < SP_SPLITS; i++) {
        g_layer[1].vel_hi[0][i] = 128;
        g_layer[1].zidx[0][i] = 3;
        g_layer[1].root[0][i] = 72;
    }
    for (i = 0; i < SP_NOTES; i++) g_p.keymap[i] = -1;
    for (i = 48; i < 72; i++) g_p.keymap[i] = 0;
    for (i = 72; i < 84; i++) g_p.keymap[i] = 1;
    g_p.nlayer = 2;
    g_p.nzone = 3;
    g_p.layers = g_layer;
    g_p.zones = g_zone;
    for (i = 0; i < SP_MACROS; i++) g_p.macro_init[i] = -1.0f;
}

static void note(sp_voices_t *e, int st, int n, int v)
{
    uint8_t m[3];
    m[0] = (uint8_t)st; m[1] = (uint8_t)n; m[2] = (uint8_t)v;
    sp_voices_midi(e, m, 3);
}

static float g_buf[2 * 8192];

static float peak(const float *b, int frames)
{
    float m = 0.0f;
    int i;
    for (i = 0; i < 2 * frames; i++) if (fabsf(b[i]) > m) m = fabsf(b[i]);
    return m;
}

/* ---- laws ------------------------------------------------------------------ */

static void test_laws(void)
{
    int16_t w[4];
    float L, R;
    int k;
    /* S1869: 0 dB -> 0.9768715 (-0.203 dB); +20 dB -> x10 */
    CHECK(fabsf(sp_s1869(0.0f) - 0.9768715f) < 1e-6f, "s1869(0) = %f", sp_s1869(0.0f));
    /* exponent shift: x10 per unit of x within the piecewise-linear error */
    CHECK(fabsf(sp_s1869(1.0f) / sp_s1869(0.0f) - 10.0f) < 0.6f, "s1869(1) ratio = %f", sp_s1869(1.0f) / sp_s1869(0.0f));
    CHECK(sp_s1869(-4.8f) > 0.0f && sp_s1869(-4.8f) < 1e-4f, "s1869(-96 dB) = %g", sp_s1869(-4.8f));
    /* pan table */
    sp_pan_pair(64, &L, &R);
    CHECK(L == 1.0f && R == 1.0f, "pan 64 = %f %f", L, R);
    sp_pan_pair(0, &L, &R);
    CHECK(R == 0.0f && fabsf(L - sqrtf(2.0f)) < 1e-6f, "pan 0 = %f %f", L, R);
    sp_pan_pair(127, &L, &R);
    CHECK(L == 0.0f && fabsf(R - sqrtf(2.0f)) < 1e-6f, "pan 127 = %f %f", L, R);
    /* Keys controls (engine_voice.md 4.4) */
    sp_keys_weights(0, w);
    CHECK(w[0] == 0 && w[1] == 32767 && w[2] == 0 && w[3] == 0, "keys e=0: %d %d %d %d", w[0], w[1], w[2], w[3]);
    sp_keys_weights(4096, w);
    CHECK(w[0] == -2048 && w[1] == 18432 && w[2] == 18432 && w[3] == -2048, "keys e=4096: %d %d %d %d", w[0], w[1], w[2], w[3]);
    /* kernel choice */
    CHECK(sp_kernel_for_step(28834) == 0 && sp_kernel_for_step(28835) == 1, "kernel 0/1 bound");
    CHECK(sp_kernel_for_step(41614) == 1 && sp_kernel_for_step(41615) == 2, "kernel 1/2 bound");
    CHECK(sp_kernel_for_step(65535) == 2 && sp_kernel_for_step(65536) == 3, "kernel 2/3 bound");
    /* 4-tap sums on DC 32767 / unit check of the weights at pos 0 */
    {
        int16_t one[4] = {1000, 1000, 1000, 1000};
        int16_t imp[4] = {0, 32767, 0, 0};
        int32_t y2 = sp_kernel_tap(2, one, 0), y3 = sp_kernel_tap(3, one, 0);
        /* sum of weights: 32768 (A=6675) and 32767 (A=8077) */
        CHECK(2 * 6675 + 19418 == 32768 && 2 * 8077 + 16613 == 32767, "4-tap weight sums");
        CHECK(y2 == 1000 && (y3 == 999 || y3 == 1000), "4-tap DC: %d %d", y2, y3);
        CHECK(sp_kernel_tap(1, imp, 0) == 32767 && sp_kernel_tap(0, imp, 0) == 32766, "lin/keys at pos 0: %d %d",
              sp_kernel_tap(1, imp, 0), sp_kernel_tap(0, imp, 0));
        /* 4 taps: symmetric [A, B, A, 0] at pos 0 */
        CHECK(sp_kernel_tap(2, imp, 0) == (19418 * 32767 >> 15), "4-tap centre %d", sp_kernel_tap(2, imp, 0));
        for (k = 0; k < 4; k++) {
            int16_t x[4] = {0, 0, 0, 0};
            x[k] = 32767;
            if (k == 3) CHECK(sp_kernel_tap(2, x, 0) == 0, "4-tap x3 weight at pos 0");
        }
    }
    /* random table: MSVC rand, first value 41 -> 41/16384-1 */
    CHECK(fabsf(sp_rand_value(0) - (float)(41.0 / 16384.0 - 1.0)) < 2e-6f, "rand[0] = %f", sp_rand_value(0));
}

static void test_env(void)
{
    sp_env_t m;
    int i, n;
    double x = 0.0;
    const float B = 64.0f / 44100.0f;    /* one block in seconds */
    /* 5.0: attack 10, delay 2, decay 4 blocks, sustain -0.25, release 5 */
    sp_env_init(&m, 44100.0f, 10 * B, 2 * B, 4 * B, -0.25f, 5 * B);
    CHECK(m.attack == 10 && m.delay == 2 && m.decay == 4 && m.release == 5, "env durations %d %d %d %d",
          m.attack, m.delay, m.decay, m.release);
    CHECK(m.state == 0 && m.out == -0.666f && fabs(m.step - pow(10.0, -0.3)) < 1e-6, "env trigger %f %f", m.out, m.step);
    x = sp_env_tick(&m);                 /* exponential attack */
    CHECK(fabs(x + 0.666 * pow(10.0, -0.3)) < 1e-6, "env first tick %f", x);
    for (i = 1; i < 10; i++) x = sp_env_tick(&m);
    CHECK(m.state == 0 && fabs(x + 0.000666) < 1e-6, "env attack end %f", x);
    x = sp_env_tick(&m);
    CHECK(m.state == 1 && x == 0.0, "env delay %f state %d", x, m.state);
    /* the count is loaded on the tick that switches: a segment of n blocks
     * lasts n + 1 ticks (decay ends one step below the sustain level) */
    for (i = 0; i < 3; i++) x = sp_env_tick(&m);
    CHECK(m.state == 2 && fabs(x + 0.0625) < 1e-6, "env decay first step %f state %d", x, m.state);
    for (i = 0; i < 4; i++) x = sp_env_tick(&m);
    CHECK(m.state == 2 && fabs(x + 0.3125) < 1e-6, "env decay last step %f", x);
    x = sp_env_tick(&m);
    CHECK(m.state == 3 && fabs(x + 0.25) < 1e-6, "env sustain %f state %d", x, m.state);
    for (i = 0; i < 100; i++) { x = sp_env_tick(&m); if (x > 0.0) break; }
    CHECK(x <= 0.0, "env never above 0 dB");
    sp_env_release(&m);
    for (n = 0; n < 20 && x != -1.0; n++) x = sp_env_tick(&m);
    CHECK(x == -1.0 && n >= 5 && n <= 7, "env end after %d ticks (%f)", n, x);
    /* sustain clamp and no segment: sustain at once */
    sp_env_init(&m, 44100.0f, 0.0f, 0.0f, 0.0f, 0.8f, 0.1f);
    x = sp_env_tick(&m);
    CHECK(m.state == 3 && x == 0.0, "env no segment, sustain 0.8 clamped to 0: %f", x);
    sp_env_init(&m, 44100.0f, 0.0f, 0.0f, 0.0f, -3.0f, 0.1f);
    CHECK(m.sustain == -1.0f, "env sustain clamped to -1");
}

/* ---- voices ---------------------------------------------------------------- */

static sp_voices_t g_e;

static void test_voices(void)
{
    sp_voices_t *e = &g_e;
    float p1, p2;
    int i;
    build_preset();
    sp_voices_init(e, 44100.0f);
    sp_voices_set_preset(e, &g_p);

    /* outside the key map: no voice */
    note(e, 0x90, 30, 100);
    CHECK(sp_voices_active(e) == 0, "note 30 outside map: %d voices", sp_voices_active(e));

    /* velocity split 0: zone 1 (DC +8192), loop keeps it alive */
    note(e, 0x90, 60, 40);
    CHECK(sp_voices_active(e) == 1, "note 60 on");
    CHECK(e->v[0].rd[0].z == &g_zone[0], "vel 40 -> zone 1");
    sp_voices_render(e, g_buf, 64);     /* the step is set by the first quantum */
    CHECK(e->v[0].rd[0].step == 32768 && e->v[0].rd[0].kernel == 1, "root pitch step %d kernel %d",
          e->v[0].rd[0].step, e->v[0].rd[0].kernel);
    sp_voices_render(e, g_buf, 256);    /* attack: never above the sustain level */
    CHECK(peak(g_buf, 256) <= 0.25f * 0.9768715f + 2e-3f, "attack overshoot: peak %f", peak(g_buf, 256));
    sp_voices_render(e, g_buf, 4096);   /* > 2000 frames: loop wraps */
    p1 = g_buf[2 * 4000];
    CHECK(sp_voices_active(e) == 1, "looped zone still playing");
    /* level: 8192/32768 * S1869(0) * pan 1.0 */
    CHECK(fabsf(p1 - 0.25f * 0.9768715f) < 2e-3f && g_buf[2 * 4000 + 1] == p1, "looped level %f", p1);
    CHECK(e->v[0].rd[0].pos >> 15 < 2000 && e->v[0].rd[0].pos >> 15 >= 1000, "loop position %lld",
          (long long)(e->v[0].rd[0].pos >> 15));
    note(e, 0x80, 60, 0);
    for (i = 0; i < 40 && sp_voices_active(e); i++) sp_voices_render(e, g_buf, 4096);
    CHECK(sp_voices_active(e) == 0, "released voice ends");

    /* velocity split 1: zone 2 (dry, 500 frames) ends by itself */
    note(e, 0x90, 60, 100);
    CHECK(e->v[0].rd[0].z == &g_zone[1], "vel 100 -> zone 2");
    sp_voices_render(e, g_buf, 1024);
    CHECK(g_buf[2 * 200] < -0.4f && g_buf[2 * 600] == 0.0f, "dry zone level %f then %f", g_buf[2 * 200], g_buf[2 * 600]);
    CHECK(sp_voices_active(e) == 0, "dry zone voice freed");

    /* pitch: layer 1, root 72, zone at 22050 Hz -> note 84 = 2 * 0.5 = step 32768 */
    note(e, 0x90, 83, 100);
    CHECK(e->v[0].rd[0].z == &g_zone[2], "note 83 -> zone 3");
    sp_voices_render(e, g_buf, 64);
    CHECK(abs(e->v[0].rd[0].step - (int)lrint(32768.0 * 0.5 * pow(2.0, 11.0 / 12.0))) <= 1, "step %d", e->v[0].rd[0].step);
    note(e, 0xB0, 123, 0);
    for (i = 0; i < 40 && sp_voices_active(e); i++) sp_voices_render(e, g_buf, 4096);
    CHECK(sp_voices_active(e) == 0, "CC123 releases");

    /* sustain pedal defers the release */
    note(e, 0xB0, 64, 127);
    note(e, 0x90, 50, 30);
    note(e, 0x80, 50, 0);
    sp_voices_render(e, g_buf, 44100 / 8 & ~63);
    CHECK(sp_voices_active(e) == 1 && e->v[0].held && !e->v[0].released, "CC64 holds");
    note(e, 0xB0, 64, 0);
    CHECK(e->v[0].released, "CC64 up releases");
    for (i = 0; i < 40 && sp_voices_active(e); i++) sp_voices_render(e, g_buf, 4096);

    /* stealing: 65 notes -> oldest faded, pending note started next block */
    for (i = 0; i < SP_VOICE_MAX; i++) note(e, 0x90, 48 + (i % 24), 30);
    CHECK(sp_voices_active(e) == SP_VOICE_MAX, "64 voices");
    note(e, 0x90, 71, 30);
    CHECK(e->npend == 1, "pending note");
    sp_voices_render(e, g_buf, 64);      /* stolen voice fades over this block */
    sp_voices_render(e, g_buf, 64);
    CHECK(e->npend == 0 && sp_voices_active(e) == SP_VOICE_MAX, "pending started: %d pend, %d active",
          e->npend, sp_voices_active(e));
    {
        int found = 0;
        for (i = 0; i < SP_VOICE_MAX; i++) if (e->v[i].active && e->v[i].note == 71) found = 1;
        CHECK(found, "note 71 playing after steal");
    }
    p2 = peak(g_buf, 64);
    CHECK(p2 > 0.0f && isfinite(p2), "mix finite %f", p2);
    sp_voices_set_preset(e, NULL);
    sp_voices_render(e, g_buf, 64);
    CHECK(peak(g_buf, 64) == 0.0f, "no preset: silence");
}

int main(void)
{
    test_laws();
    test_env();
    test_voices();
    printf("%d/%d checks passed\n", g_n - g_fail, g_n);
    return g_fail ? 1 : 0;
}
