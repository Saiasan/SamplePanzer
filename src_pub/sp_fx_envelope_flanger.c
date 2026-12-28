/* sp_fx_envelope_flanger.c - Envelope Flanger (effect id 0x4e2).
 *
 * Clean-room: handoff/specs_pub/0x4e2_envelope_flanger.md only (sections 4-8).
 * One sine LFO (double phase) shared by L and R, two 8192-float lines with
 * the write head 230 samples ahead of the read head, +/-221 samples of
 * excursion around the read head. Output = 0.2 oldest - 0.2 input + 0.6 tap.
 * The original envelope follower never reaches the sound (dead code): it is
 * not implemented. "Envelope Depth" only scales the feedback (floor -0.9).
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sp_dsp.h"
#include "sp_fx.h"

#define EF_LEN 8192
#define EF_MASK 0x1fff
#define EF_NOMINAL 230
#define EF_EXC 221.0

typedef struct {
    float fs;
    double ph;
    float rate, depth, fb;
    float rate_k;        /* rate from the Rate knob */
    float div, spb;      /* ST3 tempo division in beats, 0 = none */
    int rd[2], wr[2];
    float line[2][EF_LEN];
} ef_t;

static const float k_def[3] = {5, 82, 111};
static const char *const k_name[3] = {"Rate", "Envelope Depth", "Feedback"};
static const char *const k_unit[3] = {"Hz", "", "%"};

static void *ef_create(void)
{
    ef_t *e = (ef_t *)calloc(1, sizeof *e);
    if (!e) return NULL;
    e->fs = 44100.0f;
    e->spb = 22050.0f;
    return e;
}

static void ef_destroy(void *st)
{
    free(st);
}

static void ef_setup(void *st, float fs, uint32_t mode)
{
    ef_t *e = (ef_t *)st;
    int c;
    e->fs = fs;
    e->div = sp_fx_div_beats(mode);
    for (c = 0; c < 2; c++) e->wr[c] = (e->rd[c] + EF_NOMINAL) & EF_MASK;
}

static void ef_reset(void *st)
{
    ef_t *e = (ef_t *)st;
    memset(e->line, 0, sizeof e->line);   /* indexes kept */
    e->ph = 0.0;
}

/* Cycles per sample: one per ST3 tempo division, else the knob. */
static float ef_rate(const ef_t *e)
{
    return e->div > 0.0f && e->spb > 0.0f ? 1.0f / (e->spb * e->div) : e->rate_k;
}

static void ef_set_tempo(void *st, float spb)
{
    ef_t *e = (ef_t *)st;
    e->spb = spb;
    e->rate = ef_rate(e);
}

static void ef_set_params(void *st, const float *p, uint32_t changed)
{
    ef_t *e = (ef_t *)st;
    if (changed & 1u) e->rate_k = (float)(p[0] * 128.0f * 0.02f / e->fs);
    e->rate = ef_rate(e);
    if (changed & 2u) e->depth = p[1] + p[1];
    if (changed & 4u) e->fb = (float)(-(p[2] * 0.9));
}

/* Linear tap around the read head (section 6). */
static double ef_tap(const float *b, int rd, double s, int k)
{
    double fr;
    if (s < 0.0) {
        fr = -(s - k);
        return (1.0 - fr) * b[(rd + k) & EF_MASK] + fr * b[(rd + k - 1) & EF_MASK];
    }
    fr = s - k;
    return (1.0 - fr) * b[(rd + k) & EF_MASK] + fr * b[(rd + k + 1) & EF_MASK];
}

static void ef_process(void *st, float *lr, int frames)
{
    ef_t *e = (ef_t *)st;
    float *bl = e->line[0], *br = e->line[1];
    int i;
    for (i = 0; i < frames; i++) {
        double g = e->fb, s, y, xo, xi;
        float yf;
        int k;
        if (e->depth != 0.0f) {
            g = g * e->depth;
            if (g < -0.9) g = (double)-0.9f;
        }
        /* left */
        xo = bl[e->rd[0]];
        e->rd[0] = (e->rd[0] + 1) & EF_MASK;
        e->ph = e->rate + e->ph;
        if (e->ph > 1.0) e->ph = e->ph - 1.0;
        s = sin(e->ph * 2.0 * SP_PI) * EF_EXC;
        k = (int)s;
        y = ef_tap(bl, e->rd[0], s, k);
        xi = lr[2 * i];
        bl[e->wr[0]] = (float)(y * g + xi);
        e->wr[0] = (e->wr[0] + 1) & EF_MASK;
        lr[2 * i] = (float)(0.2 * xo - 0.2 * xi + 0.6 * y);
        /* right: same s and k, tap rounded to float */
        xo = br[e->rd[1]];
        e->rd[1] = (e->rd[1] + 1) & EF_MASK;
        yf = (float)ef_tap(br, e->rd[1], s, k);
        xi = lr[2 * i + 1];
        br[e->wr[1]] = (float)(yf * g + xi);
        e->wr[1] = (e->wr[1] + 1) & EF_MASK;
        lr[2 * i + 1] = (float)(0.2 * xo - 0.2 * xi + 0.6 * yf);
    }
}

static float ef_law(int idx, float p)
{
    if (idx == 0) return p * 128.0f * 0.02f;   /* LFO Hz */
    if (idx == 1) return p + p;
    if (idx == 2) return p * 90.0f;            /* negative feedback, % */
    return p;
}

const sp_fx_vt sp_fx_envelope_flanger = {
    0x4e2, "Envelope Flanger", 3, k_def, NULL, k_name, k_unit,
    ef_create, ef_destroy, ef_setup, ef_reset, ef_set_params,
    ef_set_tempo, ef_process, ef_law,
};
