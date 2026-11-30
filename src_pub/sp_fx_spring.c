/* sp_fx_spring.c - Spring Reverb (effect id 0x4e6), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4e6_spring.md (rewrite of 2026-11-26) only.
 * Mono reverb, two knobs (Time, Level):
 *   A = (L + R) * 0.4 * 0.5,
 *   band-pass 2.12 kHz (bilinear slot, k = 2 fs),
 *   RBJ bell 700 Hz q 0.3 +8 dB (all double, direct form I),
 *   4 parallel feedback combs (29.7 / 33 / 41.1 / 43.7 ms), RT60 = Time,
 *   L' = L + B * wet * 0.5, R' = R + B * wet * 0.5.
 * Always stable (g < 1 for every Time), no limiter. The two allpasses the
 * original sets up but never runs are omitted (section 2).
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sp_dsp.h"
#include "sp_fx.h"

#define SPRING_NCOMB 4

typedef struct {
    float *buf;
    uint32_t size, mask, len, rd, wr;
    double g;
} spring_comb_t;

typedef struct {
    float fs;
    float time, wet;
    sp_biquad_t bp;
    double eb0, eb1, eb2, ea1, ea2;     /* RBJ bell */
    double ex1, ex2, ey1, ey2;
    spring_comb_t c[SPRING_NCOMB];
} spring_t;

static const float k_def[2] = {80, 41};
static const float k_slew[2] = {SP_DEFAULT_SLEW, SP_DEFAULT_SLEW};
static const char *const k_name[2] = {"Time", "Level"};
static const char *const k_unit[2] = {"s", ""};
static const double k_comb_s[SPRING_NCOMB] = {0.0297, 0.033, 0.0411, 0.0437};

/* Time (s) = cur * 127 * 0.0375 + 0.2, double arithmetic, f32 constants. */
static float spring_time(float p)
{
    return (float)((double)p * 127.0 * (double)0.0375f + (double)0.2f);
}

/* g = 0.001^(len / (fs Time)): RT60 = Time. */
static void spring_gains(spring_t *s)
{
    int k;
    for (k = 0; k < SPRING_NCOMB; k++)
        s->c[k].g = pow(0.001, (double)s->c[k].len / ((double)s->fs * s->time));
}

/* RBJ peaking EQ, 700 Hz, q 0.3, +8 dB, integer fs (section 2.3). */
static void spring_bell(spring_t *s)
{
    double A = pow(10.0, 8.0 * 0.025), w = 2.0 * SP_PI * 700.0 / (double)(int)s->fs;
    double alpha = sin(w) / (2.0 * 0.3), n = 1.0 + alpha / A;
    s->eb0 = (1.0 + alpha * A) / n;
    s->eb1 = s->ea1 = -2.0 * cos(w) / n;
    s->eb2 = (1.0 - alpha * A) / n;
    s->ea2 = (1.0 - alpha / A) / n;
}

static void spring_clear(spring_t *s)
{
    int k;
    sp_biquad_reset(&s->bp);
    s->ex1 = s->ex2 = s->ey1 = s->ey2 = 0.0;
    for (k = 0; k < SPRING_NCOMB; k++) {
        spring_comb_t *c = &s->c[k];
        if (c->buf) memset(c->buf, 0, sizeof(float) * c->size);
        c->rd = 0;
        c->wr = c->len & c->mask;
    }
}

/* Comb lengths trunc(fs * t), min 1, buffers of a power of two > len. */
static int spring_alloc(spring_t *s)
{
    int k;
    for (k = 0; k < SPRING_NCOMB; k++) {
        spring_comb_t *c = &s->c[k];
        uint32_t len = (uint32_t)((double)s->fs * k_comb_s[k]), size = 1;
        if (len < 1) len = 1;
        while (size <= len) size <<= 1;
        if (size != c->size || !c->buf) {
            float *nb = (float *)calloc(size, sizeof(float));
            if (!nb) return 0;
            free(c->buf);
            c->buf = nb;
            c->size = size;
            c->mask = size - 1;
        }
        c->len = len;
    }
    return 1;
}

static void spring_design(spring_t *s)
{
    sp_biquad_set_fs(&s->bp, s->fs);
    sp_biquad_bilinear(&s->bp, 0.0f, 34556.5f, 0.0f, 1.0f, 34556.5f, 1.776424e8f);
    spring_bell(s);
    spring_gains(s);
}

static void spring_destroy(void *st)
{
    spring_t *s = (spring_t *)st;
    int k;
    if (!s) return;
    for (k = 0; k < SPRING_NCOMB; k++) free(s->c[k].buf);
    free(s);
}

static void *spring_create(void)
{
    spring_t *s = (spring_t *)calloc(1, sizeof *s);
    if (!s) return NULL;
    s->fs = 44100.0f;
    s->time = spring_time(k_def[0] / 128.0f);
    s->wet = k_def[1] / 128.0f;
    sp_biquad_init(&s->bp, s->fs);
    if (!spring_alloc(s)) {
        spring_destroy(s);
        return NULL;
    }
    spring_design(s);
    spring_clear(s);
    return s;
}

static void spring_setup(void *st, float fs, uint32_t mode)
{
    spring_t *s = (spring_t *)st;
    (void)mode;
    if (fs > 0.0f) s->fs = fs;
    spring_alloc(s);       /* on failure the old buffers stay (lengths kept) */
    spring_design(s);
    spring_clear(s);
}

static void spring_reset(void *st) { spring_clear((spring_t *)st); }

static void spring_set_params(void *st, const float *p, uint32_t changed)
{
    spring_t *s = (spring_t *)st;
    if (changed & 1u) {
        s->time = spring_time(p[0]);
        spring_gains(s);
    }
    if (changed & 2u) s->wet = p[1];
}

static void spring_process(void *st, float *lr, int frames)
{
    spring_t *s = (spring_t *)st;
    int i, k;
    for (i = 0; i < frames; i++) {
        float l = lr[2 * i], r = lr[2 * i + 1], b = 0.0f, a;
        double y;
        a = (float)((double)((l + r) * 0.4f) * 0.5);
        a = sp_biquad_tick(&s->bp, 0, a);
        y = s->eb0 * a + s->eb1 * s->ex1 + s->eb2 * s->ex2 - s->ea1 * s->ey1 - s->ea2 * s->ey2;
        s->ex2 = s->ex1;
        s->ex1 = a;
        s->ey2 = s->ey1;
        s->ey1 = y;
        a = (float)y;
        for (k = 0; k < SPRING_NCOMB; k++) {
            spring_comb_t *c = &s->c[k];
            float o = c->buf[c->rd];
            c->buf[c->wr] = sp_flush((float)((double)o * c->g + a));
            c->rd = (c->rd + 1) & c->mask;
            c->wr = (c->wr + 1) & c->mask;
            b += o;
        }
        b = b * s->wet * 0.5f;
        lr[2 * i] = b + l;
        lr[2 * i + 1] = b + r;
    }
}

static float spring_law(int idx, float p)
{
    switch (idx) {
    case 0: return spring_time(p);            /* seconds */
    case 1: return p;                          /* wet */
    default: return p;
    }
}

const sp_fx_vt sp_fx_spring = {
    0x4e6, "Spring Reverb", 2, k_def, k_slew, k_name, k_unit,
    spring_create, spring_destroy, spring_setup, spring_reset, spring_set_params,
    NULL, spring_process, spring_law,
};
