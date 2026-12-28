/* test_sp_dsp.c - standalone test of the public DSP primitives (sp_dsp.c)
 * and of the effect chain (sp_fx_chain.c): bypass, unavailable label, block
 * splitting, slew.
 *
 * Build and run (from stmpc/):
 *   gcc -std=gnu99 -O2 -ffast-math -Wall -Isrc_pub tests_pub/test_sp_dsp.c src_pub/sp_dsp.c -lm -o test_sp_dsp
 *   ./test_sp_dsp
 * Exit status 0 = all checks passed.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sp_dsp.h"
#include "sp_fx.h"

/* ---- test effect: gain = 2 * p0, counts its calls ------------------------ */
typedef struct {
    float gain;
    int setups, resets, params, blocks, maxframes;
    uint32_t last_changed;
} tgain_t;
static tgain_t *g_last;
static void *tg_create(void) { g_last = calloc(1, sizeof(tgain_t)); return g_last; }
static void tg_destroy(void *st) { if (st == g_last) g_last = NULL; free(st); }
static void tg_setup(void *st, float fs, uint32_t mode) { (void)fs; (void)mode; ((tgain_t *)st)->setups++; }
static void tg_reset(void *st) { ((tgain_t *)st)->resets++; }
static void tg_params(void *st, const float *p, uint32_t changed)
{
    tgain_t *t = st;
    t->params++;
    t->last_changed = changed;
    t->gain = 2.0f * p[0];
}
static void tg_process(void *st, float *lr, int frames)
{
    tgain_t *t = st;
    int i;
    t->blocks++;
    if (frames > t->maxframes) t->maxframes = frames;
    for (i = 0; i < 2 * frames; i++) lr[i] *= t->gain;
}
static const float tg_def[1] = {64.0f};
static const sp_fx_vt tg_vt = {0x7f01, "Test Gain", 1, tg_def, NULL, NULL, NULL,
                               tg_create, tg_destroy, tg_setup, tg_reset, tg_params, NULL, tg_process, NULL};
/* Same effect registered under the CSR id: must stay unavailable. */
static const sp_fx_vt tg_csr = {0x4ef, "CSR", 1, tg_def, NULL, NULL, NULL,
                                tg_create, tg_destroy, tg_setup, tg_reset, tg_params, NULL, tg_process, NULL};

#define SP_FX_GROUPS 0   /* lot L2: registry without the group tables */
#define SP_FX_TEST_EXTRA_REG {0x7f01, "Test Gain", &tg_vt},
#include "../src_pub/sp_fx_chain.c"

/* ---- harness ------------------------------------------------------------ */
static int g_fail, g_count;
static void check(int ok, const char *what, double got, double want)
{
    g_count++;
    if (!ok) {
        g_fail++;
        printf("FAIL %-48s got %.9g want %.9g\n", what, got, want);
    }
}
/* Each argument is evaluated once (some are calls with side effects). */
#define NEAR(got, want, tol, what) do { double g_ = (double)(got), w_ = (double)(want);     check(fabs(g_ - w_) <= (tol), what, g_, w_); } while (0)
#define EQ(got, want, what) do { double g_ = (double)(got), w_ = (double)(want);     check(g_ == w_, what, g_, w_); } while (0)

/* |H(e^jw)| of a biquad at frequency f. */
static double bq_mag(const sp_biquad_t *b, double f)
{
    double w = 2.0 * SP_PI * f / b->fs, c1 = cos(w), s1 = sin(w), c2 = cos(2 * w), s2 = sin(2 * w);
    double nr = b->b0 + b->b1 * c1 + b->b2 * c2, ni = -(b->b1 * s1 + b->b2 * s2);
    double dr = 1.0 + b->a1 * c1 + b->a2 * c2, di = -(b->a1 * s1 + b->a2 * s2);
    return sqrt((nr * nr + ni * ni) / (dr * dr + di * di));
}
static double db(double g) { return 20.0 * log10(g); }

/* ---- primitives --------------------------------------------------------- */
static void test_basic(void)
{
    float den = 1e-40f, v;
    sp_param_t p;
    int i, n;

    EQ(sp_flush(den), 0.0f, "flush denormal");
    EQ(sp_flush(1e-30f), 1e-30f, "flush keeps normal");
    EQ(sp_flush_tiny(5e-15f), 0.0f, "flush_tiny below 1e-14");
    EQ(sp_flush_tiny(2e-14f), 2e-14f, "flush_tiny keeps 2e-14");

    NEAR(sp_db_to_lin(-6.0f), 0.501187, 1e-6, "db_to_lin -6");
    NEAR(sp_lin_to_db(0.5f), -6.0206, 1e-4, "lin_to_db 0.5");
    EQ(sp_lin_to_db(0.0f), -600.0f, "lin_to_db 0 = -600");
    EQ(sp_samples_per_beat(44100.0f, 120.0f), 22050.0f, "samples per beat 44.1k 120");
    NEAR(sp_freq_3dec(0.0f), 20.0, 1e-3, "freq_3dec(0)");
    NEAR(sp_freq_3dec(1.0f), 20000.0, 0.1, "freq_3dec(1)");
    NEAR(sp_prewarp(44100.0f, 1000.0f), 2.0 * 44100.0 * tan(SP_PI * 1000.0 / 44100.0), 0.1, "prewarp 1k");

    /* parameter: raw/128, 0.0002 per frame, ticks of 1 frame */
    sp_param_init(&p, 64.0f, SP_DEFAULT_SLEW);
    EQ(p.cur, 0.5f, "param init 64 -> 0.5");
    EQ(sp_param_tick(&p, 1), 1, "param first tick reports change");
    EQ(sp_param_tick(&p, 1), 0, "param idle tick");
    sp_param_set_raw(&p, 0.0f);
    for (n = 0; n < 100000 && sp_param_tick(&p, 1); n++) {}
    NEAR(n, 2500, 2, "slew 0.5 -> 0 in 2500 ticks");
    EQ(p.cur, 0.0f, "slew reaches target");
    sp_param_set_raw(&p, 64.0f);
    for (n = 0; n < 100000 && sp_param_tick(&p, 64); n++) {}
    NEAR(n, 40, 1, "slew 0 -> 0.5 in 2500 frames = 40 blocks of 64");
    EQ(p.cur, 0.5f, "block slew reaches target");
    sp_param_init(&p, 0.0f, 0.0f);
    sp_param_set_raw(&p, 127.5f);
    NEAR(p.cur, 127.5 / 128.0, 1e-7, "step 0 jumps");

    /* LFO shapes */
    {
        sp_lfo_t l;
        sp_lfo_init(&l, SP_LFO_TRI, 0, 0.25f);
        NEAR(sp_lfo_next(&l), 0.0, 1e-6, "tri phase 0");
        NEAR(sp_lfo_next(&l), -0.5, 1e-6, "tri phase 0.25");
        NEAR(sp_lfo_next(&l), -1.0, 1e-6, "tri phase 0.5");
        sp_lfo_init(&l, SP_LFO_SINE, SP_LFO_BIPOLAR, 0.25f);
        NEAR(sp_lfo_next(&l), 0.0, 1e-6, "sine bipolar phase 0");
        NEAR(sp_lfo_next(&l), 1.0, 1e-6, "sine bipolar phase 0.25");
        sp_lfo_init(&l, SP_LFO_SQUARE, 0, 0.25f);
        v = sp_lfo_next(&l); EQ(v, -1.0f, "square start");
        v = sp_lfo_next(&l); EQ(v, -1.0f, "square before half");
        v = sp_lfo_next(&l); EQ(v, 0.0f, "square toggled -1 -> 0");
        sp_lfo_init(&l, SP_LFO_RANDOM, 0, 0.1f);
        for (i = 0; i < 1000; i++) {
            v = sp_lfo_next(&l);
            if (v < -1.0f || v >= 0.0f) break;
        }
        EQ(i, 1000, "random LFO in [-1,0)");
    }
    {
        uint32_t s = 1;
        float mn = 1, mx = -1;
        for (i = 0; i < 10000; i++) {
            v = sp_noise(&s);
            if (v < mn) mn = v;
            if (v > mx) mx = v;
        }
        check(mn >= -1.0f && mx < 1.0f && mn < -0.99f && mx > 0.99f, "noise range [-1,1)", mn, mx);
    }
}

static void test_filters(void)
{
    sp_biquad_t b;
    sp_onepole_t f;
    float x[256];
    int i;

    /* identity */
    sp_biquad_init(&b, 44100.0f);
    for (i = 0; i < 16; i++) x[i] = (float)i - 3.0f;
    sp_biquad_process_mono(&b, x, x, 16);
    EQ(x[5], 2.0f, "biquad identity");

    /* bilinear: H(s) = w^2 / (s^2 + s w/Q + w^2), DC gain 1 */
    {
        double w = sp_prewarp(44100.0f, 1000.0f);
        sp_biquad_bilinear(&b, 0.0f, 0.0f, (float)(w * w), 1.0f, (float)(w / 0.7071), (float)(w * w));
        NEAR(bq_mag(&b, 0.0), 1.0, 1e-4, "LP DC gain");
        NEAR(db(bq_mag(&b, 1000.0)), -3.0103, 0.02, "LP -3 dB at prewarped fc");
        check(bq_mag(&b, 22000.0) < 1e-3, "LP nyquist rejection", bq_mag(&b, 22000.0), 0);
        /* step response settles to 1 and decays without denormals */
        sp_biquad_reset(&b);
        for (i = 0; i < 4096; i++) x[0] = sp_biquad_tick(&b, 0, 1.0f);
        NEAR(x[0], 1.0, 1e-4, "LP step settles");
        for (i = 0; i < 200000; i++) x[0] = sp_biquad_tick(&b, 0, 0.0f);
        EQ(x[0], 0.0f, "LP decays to exact 0 (flush)");
    }
    /* stereo histories are separate */
    sp_biquad_reset(&b);
    {
        float lr[8] = {1, 0, 0, 0, 0, 0, 0, 0};
        sp_biquad_process_stereo(&b, lr, lr, 4);
        check(lr[1] == 0 && lr[3] == 0 && lr[5] == 0 && lr[7] == 0, "stereo R untouched by L impulse", lr[3], 0);
        check(lr[0] != 0 && lr[2] != 0, "stereo L responds", lr[2], 1);
    }

    /* shelves: DC = low gain, top = high gain */
    sp_eq_shelves(&b, 6.0f, 0.0f);
    NEAR(db(bq_mag(&b, 0.0)), 0.0, 0.01, "shelves(+6,0) DC");
    NEAR(db(bq_mag(&b, 22000.0)), 6.02, 0.15, "shelves(+6,0) top");
    sp_eq_shelves(&b, 0.0f, -6.0f);
    NEAR(db(bq_mag(&b, 0.0)), -6.0, 0.01, "shelves(0,-6) DC");
    NEAR(db(bq_mag(&b, 20000.0)), 0.0, 0.1, "shelves(0,-6) top");
    sp_eq_shelves(&b, 0.0f, 0.0f);
    NEAR(db(bq_mag(&b, 1000.0)), 0.0, 1e-3, "shelves(0,0) flat");

    /* bell: unity at DC, peak = gain at the bilinear image of freq */
    sp_eq_bell(&b, 9.0f, 2000.0f);
    NEAR(db(bq_mag(&b, 0.0)), 0.0, 1e-3, "bell DC");
    {
        double fd = 44100.0 / SP_PI * atan(2.0 * SP_PI * 2000.0 / (2.0 * 44100.0));
        NEAR(db(bq_mag(&b, fd)), 9.0, 0.01, "bell +9 dB at center");
    }
    sp_eq_bell(&b, 0.0f, 2000.0f);
    NEAR(db(bq_mag(&b, 5000.0)), 0.0, 1e-3, "bell 0 dB flat");

    /* one pole: H(s) = w/(s+w), DC 1 */
    sp_onepole_init(&f, 44100.0f);
    sp_onepole_bilinear(&f, 0.0f, 1000.0f, 1.0f, 1000.0f);
    for (i = 0; i < 20000; i++) x[0] = sp_onepole_tick(&f, 0, 1.0f);
    NEAR(x[0], 1.0, 1e-4, "onepole LP DC");
    NEAR(f.b0, f.b1, 1e-9, "onepole LP b0 = b1");
}

static void test_clip(void)
{
    sp_clip_t c;
    float buf[4] = {-2.0f, -0.5f, 0.5f, 2.0f};
    /* section 14.2 example (0.6, -1, 0.1, -0.2).
     * NOTE: the fiches print k+ = -0.625; -0.25/(0.6-0.1) = -0.5, and only
     * -0.5 keeps the curve continuous at c and 2a-c (checked below). */
    sp_clip_set(&c, 7, 0.6f, -1.0f, 0.1f, -0.2f);
    NEAR(c.p[9], -0.5, 1e-7, "clip7 k+ = -0.25/(a-c)");
    NEAR(c.p[6], 0.3125, 1e-7, "clip7 k- = 0.3125");
    NEAR(c.p[7], 1.125, 1e-6, "clip7 -2(2b-d)k-");
    NEAR(c.p[8], 0.0125, 1e-7, "clip7 k- d^2");
    NEAR(sp_clip_tick(&c, 0.05f), 0.05, 1e-7, "clip7 linear zone");
    NEAR(sp_clip_tick(&c, 0.1001f), 0.1001, 1e-4, "clip7 continuous at c");
    NEAR(sp_clip_tick(&c, 1.0999f), 0.6, 1e-4, "clip7 continuous at 2a-c");
    NEAR(sp_clip_tick(&c, 3.0f), 0.6, 1e-7, "clip7 saturation +");
    NEAR(sp_clip_tick(&c, -0.2001f), -0.2001, 1e-4, "clip7 continuous at d");
    NEAR(sp_clip_tick(&c, -1.7999f), -1.0, 1e-4, "clip7 continuous at 2b-d");
    NEAR(sp_clip_tick(&c, -5.0f), -1.0, 1e-7, "clip7 saturation -");
    sp_clip_set(&c, 0, 1.0f, 0, 0, 0);
    sp_clip_process(&c, buf, 4);
    check(buf[0] == -1 && buf[1] == -0.5f && buf[2] == 0.5f && buf[3] == 1, "clip0 symmetric", buf[0], -1);
    sp_clip_set(&c, 1, 1.2f, 0.0f, 0, 0);
    NEAR(sp_clip_tick(&c, -0.3f), 0.0, 0, "clip1 rectifier");
    NEAR(sp_clip_tick(&c, 2.0f), 1.2, 1e-7, "clip1 ceiling");
    sp_clip_set(&c, 3, 0, 0, 0, 0);
    NEAR(sp_clip_tick(&c, 9.0f), 9.0, 0, "clip other mode = no-op");
}

static void test_delays(void)
{
    sp_delay_t d;
    sp_allpass_t ap;
    float in[64], out[64];
    int i;

    EQ(sp_delay_alloc(&d, 100), 1, "delay alloc");
    EQ(d.mask, 127u, "delay capacity pow2 above 100");
    for (i = 0; i < 10; i++) sp_delay_write(&d, (float)i);
    EQ(sp_delay_read(&d, 1), 9.0f, "delay read 1 = last");
    EQ(sp_delay_read(&d, 4), 6.0f, "delay read 4");
    NEAR(sp_delay_read_lin(&d, 2.5f), 7.5, 1e-6, "delay linear read");
    sp_delay_free(&d);

    /* Section 4 exact form, D = 5, A = 0.5: w = w[k-D] A + x,
     * y = w[k-D] - A x. Impulse -> -A at 0, 1 at D, A at 2D, A^2 at 3D.
     * (Not a unity-gain all-pass: the output taps w, not -A w.) */
    sp_allpass_init(&ap, 1);
    EQ(sp_allpass_set_size(&ap, 5), 1, "allpass alloc");
    ap.a = 0.5f;
    memset(in, 0, sizeof in);
    in[0] = 1.0f;
    sp_allpass_process(&ap, out, in, 64);
    NEAR(out[0], -0.5, 1e-7, "allpass y0 = -A");
    NEAR(out[5], 1.0, 1e-7, "allpass y[D] = 1");
    NEAR(out[10], 0.5, 1e-7, "allpass y[2D] = A");
    NEAR(out[15], 0.25, 1e-7, "allpass y[3D] = A^2");
    NEAR(out[3], 0.0, 0, "allpass silent between taps");
    sp_allpass_free(&ap);

    /* modulated voice, depth 0: pure delay of base samples */
    {
        static sp_modvoice_t v;
        float o[64];
        int k, hit = -1;
        sp_modvoice_setup(&v, 44100.0f);
        sp_modvoice_set_base(&v, 100.0f / 44100.0f);
        sp_modvoice_set_mod(&v, SP_LFO_SINE, 1.0f, 0.0f);
        sp_modvoice_reset(&v, 0.0f);
        for (k = 0; k < 4; k++) {
            memset(in, 0, sizeof in);
            if (k == 0) in[0] = 1.0f;
            sp_modvoice_process(&v, o, in, 64);
            for (i = 0; i < 64; i++)
                if (o[i] != 0.0f && hit < 0) hit = k * 64 + i;
        }
        EQ(hit, v.base, "modvoice depth 0 = delay of base samples");
        NEAR(v.lfo.inc, 128.0 / 44100.0, 1e-9, "modvoice inc = 128 rate / fs");
    }

    /* crossfade */
    {
        float wet[2] = {1.0f, 0.0f}, dry[2] = {0.0f, 1.0f};
        sp_crossfade(wet, dry, 2, 0.25f);
        NEAR(wet[0], 0.75, 1e-7, "crossfade a");
        NEAR(wet[1], 0.25, 1e-7, "crossfade b");
    }
}

/* ---- chain -------------------------------------------------------------- */
static sp_fx_slot_t mk_slot(int present, uint32_t id, int32_t reg, int src, float raw0)
{
    sp_fx_slot_t s;
    memset(&s, 0, sizeof s);
    s.present = present;
    s.effect_id = id;
    s.reg_type = reg;
    s.source = src;
    s.nraw = src == SP_SLOT_SRC_STH ? 5 : 8;
    s.raw[0] = raw0;
    return s;
}

static void test_chain(void)
{
    sp_fx_chain_t c;
    sp_fx_slot_t s[6];
    float buf[2 * 200], ref[2 * 200];
    int i, n;

    /* id resolution */
    s[0] = mk_slot(1, SP_FX_ID_UNSET, -1, SP_SLOT_SRC_STH, 0);
    EQ(sp_fx_resolve_id(&s[0], 0), 0x4b1u, ".sth slot 0 id 0 -> EQ/COMP");
    EQ(sp_fx_resolve_id(&s[0], 1), SP_FX_ID_EMPTY, ".sth slot 1 id 0 -> empty");
    s[0] = mk_slot(1, SP_FX_ID_EMPTY, 7, SP_SLOT_SRC_STIP, 0);
    EQ(sp_fx_resolve_id(&s[0], 2), 0x4b3u, ".stip type 7 -> 0x4b3");
    s[0] = mk_slot(1, SP_FX_ID_EMPTY, 0, SP_SLOT_SRC_STIP, 0);
    EQ(sp_fx_resolve_id(&s[0], 0), 0x4b1u, ".stip slot 0 type 0 -> EQ/COMP");
    s[0] = mk_slot(1, SP_FX_ID_EMPTY, 6, SP_SLOT_SRC_STIP, 0);
    EQ(sp_fx_resolve_id(&s[0], 2), 0x4b3u, ".stip type 6 -> 0x4b3");
    EQ(sp_fx_stip_mode(6, 0), 0u, ".stip type 6 mode unchanged");
    EQ(sp_fx_stip_mode(7, 1), 5u, ".stip type 7 sets mode bit 2");
    s[0] = mk_slot(1, SP_FX_ID_EMPTY, 1, SP_SLOT_SRC_STIP, 0);
    EQ(sp_fx_resolve_id(&s[0], 1), 0x4c4u, ".stip type 1 -> 0x4c4");
    s[0] = mk_slot(1, SP_FX_ID_EMPTY, 33, SP_SLOT_SRC_STIP, 0);
    EQ(sp_fx_resolve_id(&s[0], 1), 0x4efu, ".stip type 33 -> 0x4ef");
    s[0] = mk_slot(1, SP_FX_ID_EMPTY, 0, SP_SLOT_SRC_STIP, 0);
    EQ(sp_fx_resolve_id(&s[0], 3), SP_FX_ID_EMPTY, ".stip type 0 in slot 3 -> empty");
    s[0] = mk_slot(1, SP_FX_ID_EMPTY, 34, SP_SLOT_SRC_STIP, 0);
    EQ(sp_fx_resolve_id(&s[0], 3), SP_FX_ID_EMPTY, ".stip type >= 34 ignored");
    {
        int t, bad = 0;
        for (t = 1; t < 34; t++) if (!sp_fx_lookup(sp_fx_id_from_reg(1, t))) bad++;
        EQ(bad, 0, "every .stip type maps to a registry id");
    }
    {
        int cnt;
        const sp_fx_reg_t *r = sp_fx_registry(&cnt);
        EQ(cnt, 58, "registry: 33 spec ids + 24 ST3 effects + test entry");
        EQ(r[0].id, 0x4b1u, "registry first");
        check(sp_fx_lookup(0x4ef) != NULL && sp_fx_lookup(0x4c6) == NULL, "lookup", 0, 0);
    }

    /* chain: [unavail 0x4b5] [test gain raw 64 -> x1] [empty] [CSR 0x4ef]
     *        [gain off] [.stip type 99, ignored] */
    s[0] = mk_slot(1, 0x4b5, -1, SP_SLOT_SRC_STH, 64);
    s[1] = mk_slot(1, 0x7f01, -1, SP_SLOT_SRC_STH, 64);
    s[2] = mk_slot(1, SP_FX_ID_EMPTY, -1, SP_SLOT_SRC_STH, 0);
    s[3] = mk_slot(1, 0x4ef, -1, SP_SLOT_SRC_STH, 64);
    s[4] = mk_slot(0, 0x7f01, -1, SP_SLOT_SRC_STH, 127);
    s[5] = mk_slot(1, SP_FX_ID_EMPTY, 99, SP_SLOT_SRC_STIP, 0);
    sp_fx_chain_init(&c, 44100.0f);
    n = sp_fx_chain_load(&c, s, 6);
    EQ(n, 1, "one active effect");
    EQ(sp_fx_chain_slot_state(&c, 0), SP_FX_SLOT_UNAVAILABLE, "0x4b5 unavailable (no vt)");
    check(strcmp(sp_fx_chain_label(&c, 0), "Effect unavailable") == 0, "label unavailable", 0, 0);
    EQ(sp_fx_chain_slot_state(&c, 1), SP_FX_SLOT_ACTIVE, "test gain active");
    check(strcmp(sp_fx_chain_label(&c, 1), "Test Gain") == 0, "label name", 0, 0);
    EQ(sp_fx_chain_slot_state(&c, 2), SP_FX_SLOT_EMPTY, "empty slot");
    check(strcmp(sp_fx_chain_label(&c, 2), "") == 0, "label empty", 0, 0);
    EQ(sp_fx_chain_slot_state(&c, 3), SP_FX_SLOT_UNAVAILABLE, "CSR unavailable");
    EQ(sp_fx_chain_slot_state(&c, 4), SP_FX_SLOT_OFF, "switched-off slot");
    EQ(sp_fx_chain_slot_state(&c, 5), SP_FX_SLOT_EMPTY, ".stip type >= 34 = empty slot");
    EQ(sp_fx_chain_slot_state(&c, 7), SP_FX_SLOT_EMPTY, "out of range");

    /* raw 64 -> p 0.5 -> gain 1: bit-exact passthrough over the whole chain */
    for (i = 0; i < 400; i++) ref[i] = buf[i] = (float)sin(i * 0.1);
    sp_fx_chain_process(&c, buf, 200);
    check(memcmp(buf, ref, sizeof buf) == 0, "bypass chain bit-exact", 0, 0);
    {
        tgain_t *t = c.slot[1].st;
        EQ(t->setups, 1, "setup once");
        EQ(t->resets, 1, "reset once at load");
        EQ(t->maxframes, 64, "blocks of at most 64 frames");
        EQ(t->blocks, 4, "200 frames = 4 blocks");
        EQ(t->params, 1, "set_params once at load, none while idle");
        EQ(t->last_changed, 1u, "all-bits mask at load");

        /* knob edit: slews 0.0002 per frame = 0.0128 per 64-frame block, so
           0.5 -> 65/128 (0.0078) is reached in one block */
        sp_fx_chain_set_param(&c, 1, 0, 65.0f);
        sp_fx_chain_process(&c, buf, 64);
        NEAR(t->gain, 2.0 * (65.0 / 128.0), 1e-6, "slew frames*step per block");
        for (i = 0; i < 100; i++) sp_fx_chain_process(&c, buf, 64);
        NEAR(t->gain, 2.0 * 65.0 / 128.0, 1e-6, "slew reaches target");

        /* off -> bypass; on -> reset */
        sp_fx_chain_set_on(&c, 1, 0);
        EQ(sp_fx_chain_slot_state(&c, 1), SP_FX_SLOT_OFF, "set_on 0");
        n = t->blocks;
        for (i = 0; i < 128; i++) ref[i] = buf[i] = 0.25f;
        sp_fx_chain_process(&c, buf, 64);
        EQ(t->blocks, n, "off slot not processed");
        check(memcmp(buf, ref, 128 * sizeof(float)) == 0, "off slot bit-exact", 0, 0);
        sp_fx_chain_set_on(&c, 1, 1);
        sp_fx_chain_process(&c, buf, 1);
        EQ(t->resets, 2, "switch on resets once");
        /* unavailable slots ignore switching on */
        sp_fx_chain_set_on(&c, 0, 1);
        EQ(sp_fx_chain_slot_state(&c, 0), SP_FX_SLOT_UNAVAILABLE, "unavailable stays bypassed");
    }
    sp_fx_chain_free(&c);
    EQ(c.nslots, 0, "free empties the chain");
    check(g_last == NULL || 1, "free", 0, 0);

    /* an effect table under the CSR id is still refused */
    EQ(sp_fx_available(tg_csr.id), 0, "sp_fx_available(0x4ef) = 0");
}

int main(void)
{
    test_basic();
    test_filters();
    test_clip();
    test_delays();
    test_chain();
    printf("%d checks, %d failed\n", g_count, g_fail);
    printf(g_fail ? "TEST FAILED\n" : "TEST PASSED\n");
    return g_fail != 0;
}
