/* sp_fx_vibe_chorus.c - 0x4fc "Vibe Chorus": one delay line modulated by one
 * LFO (sine = vibrato, triangle = chorus).
 *
 * Stereo mode delays the right channel only; mono mode adds a fixed and a
 * modulated tap of the same line, so a single buffer serves both modes.
 * No recursion anywhere: silence in gives exact silence out once the line
 * is empty.
 */
/* Clean-room: written from a behaviour sheet and test measurements only, by an
 * author who had access neither to the original program nor to any earlier
 * version of this effect. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "sp_fx.h"

#define LINE 512                /* > 2.9425 ms at 96 kHz, power of two */
#define MASK (LINE - 1)
#define SEGS 104                /* LFO segments per cycle */
#define NCURVE 51
#define POS_MID 4.46938f

/* Delay in ms for pos = 0, 0.3 ... 15. */
static const float curve_ms[NCURVE] = {
    1.1378f, 1.1419f, 1.1537f, 1.1727f, 1.1984f, 1.2307f, 1.2691f, 1.3135f,
    1.3633f, 1.4181f, 1.4768f, 1.5382f, 1.6001f, 1.6602f, 1.7167f, 1.7691f,
    1.8171f, 1.8608f, 1.9001f, 1.9353f, 1.9671f, 1.9958f, 2.0224f, 2.0477f,
    2.0726f, 2.0984f, 2.1259f, 2.1554f, 2.1867f, 2.2199f, 2.2548f, 2.2914f,
    2.3295f, 2.3690f, 2.4099f, 2.4518f, 2.4946f, 2.5381f, 2.5820f, 2.6259f,
    2.6693f, 2.7118f, 2.7527f, 2.7915f, 2.8274f, 2.8597f, 2.8878f, 2.9108f,
    2.9280f, 2.9388f, 2.9425f
};

typedef struct {
    float fs, spb, div;
    float r1, r2, depth;        /* knob values */
    int triangle, stereo;

    int n, period;              /* LFO frame counter and length */
    float seg_inc;              /* SEGS / period */
    float mid, amp;             /* curve abscissa = mid + amp * u, in cells */

    int fixed;                  /* fixed tap of the mono mode, frames */
    unsigned w;
    float shape[2][SEGS + 2];   /* sine, triangle; one guard point */
    float delay[NCURVE + 1];    /* curve in frames; one guard point */
    float line[LINE];
} vibe_t;

static float clamp01(float x)
{
    return x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x;
}

static void vibe_restart(vibe_t *s)
{
    memset(s->line, 0, sizeof s->line);
    s->w = 0;
    s->n = 0;
}

/* LFO length and excursion from the knobs, the tempo and the shape. */
static void vibe_update(vibe_t *s)
{
    float r1 = s->r1, r2 = s->r2;
    double f;
    int period;

    if (s->div > 0.0f && s->spb > 0.0f) {
        const float fd = s->fs / (s->spb * s->div);
        r1 = clamp01((fd - 1.0f) / 2.0f);
        /* not the constants of the knob law, on purpose */
        r2 = clamp01((fd - 3.38f) / 8.92f);
    }
    if (s->triangle) {
        f = 1.0 + 2.0 * r1;
        s->mid = POS_MID / 0.3f;
        s->amp = 6.598004f / 0.3f;
    } else {
        f = 3.4 + 9.1 * r2;
        s->mid = s->depth * (POS_MID / 0.3f);
        s->amp = s->depth * (0.59981859f / 0.3f)
               * (11.0f * (1.0f - r2) + 2.5f * r2);
    }
    period = (int)(s->fs / f);
    if (period != s->period) {
        /* keep the phase, to the nearest frame */
        if (s->n > 0) {
            s->n = (int)((double)s->n * period / s->period + 0.5);
            if (s->n >= period) s->n = 0;
        }
        s->period = period;
        s->seg_inc = (float)SEGS / (float)period;
    }
}

static void *vibe_create(void)
{
    vibe_t *s = calloc(1, sizeof *s);
    int i;

    if (!s) return NULL;
    for (i = 0; i <= SEGS + 1; i++) {
        const int k = i % SEGS, q = SEGS / 4;
        s->shape[0][i] = (float)sin(2.0 * 3.14159265358979323846 * k / SEGS);
        s->shape[1][i] = (float)(k <= q ? k : k <= 3 * q ? 2 * q - k
                                                         : k - 4 * q) / (float)q;
    }
    s->r1 = s->r2 = s->depth = 0.5f;
    s->stereo = 1;
    return s;
}

static void vibe_reset(void *st)
{
    vibe_restart(st);
}

static void vibe_setup(void *st, float fs, uint32_t mode)
{
    vibe_t *s = st;
    int i;

    s->fs = fs;
    s->div = sp_fx_div_beats(mode);
    s->fixed = (int)(50.0 * fs / 44100.0);
    for (i = 0; i < NCURVE; i++) s->delay[i] = curve_ms[i] * 0.001f * fs;
    s->delay[NCURVE] = s->delay[NCURVE - 1];
    vibe_restart(s);
    vibe_update(s);
}

static int choice01(float p)
{
    return 128.0f * p + 0.5f >= 1.0f;
}

static void vibe_set_params(void *st, const float *p, uint32_t changed)
{
    vibe_t *s = st;

    if (changed & 16u) {
        const int stereo = choice01(p[4]);
        if (stereo != s->stereo) {
            s->stereo = stereo;
            vibe_restart(s);
        }
    }
    if (!(changed & 15u)) return;
    if (changed & 1u) s->triangle = choice01(p[0]);
    if (changed & 2u) s->r1 = clamp01(p[1]);
    if (changed & 4u) s->depth = clamp01(p[2]);
    if (changed & 8u) s->r2 = clamp01(p[3]);
    vibe_update(s);
}

static void vibe_set_tempo(void *st, float spb)
{
    vibe_t *s = st;

    if (spb == s->spb) return;
    s->spb = spb;
    if (s->div > 0.0f) vibe_update(s);
}

/* Modulated tap for LFO frame n; the newest sample is at index w. */
static inline float vibe_tap(const vibe_t *s, const float *shape, int n,
                             unsigned w)
{
    const float x = (float)n * s->seg_inc;
    const int i = (int)x;
    const float u = shape[i] + (x - (float)i) * (shape[i + 1] - shape[i]);
    float c = s->mid + s->amp * u, d, a, b;
    int j;

    c = c < 0.0f ? 0.0f : c;
    c = c > (float)(NCURVE - 1) ? (float)(NCURVE - 1) : c;
    j = (int)c;
    d = s->delay[j] + (c - (float)j) * (s->delay[j + 1] - s->delay[j]);
    j = (int)d;
    a = s->line[(w - (unsigned)j) & MASK];
    b = s->line[(w - (unsigned)j - 1u) & MASK];
    return a + (d - (float)j) * (b - a);
}

static void vibe_process(void *st, float *lr, int frames)
{
    vibe_t *s = st;
    const float *shape = s->shape[s->triangle];
    const int period = s->period, stereo = s->stereo;
    const unsigned fixed = (unsigned)s->fixed;
    unsigned w = s->w;
    int n = s->n;

    for (; frames > 0; frames--, lr += 2) {
        if (stereo) {
            s->line[w] = lr[1];
            lr[1] = vibe_tap(s, shape, n, w);
        } else {
            s->line[w] = 0.25f * (lr[0] + lr[1]);
            lr[0] = lr[1] = s->line[(w - fixed) & MASK]
                          + vibe_tap(s, shape, n, w);
        }
        w = (w + 1u) & MASK;
        if (++n >= period) n = 0;
    }
    s->w = w;
    s->n = n;
}

static float vibe_law(int idx, float p)
{
    switch (idx) {
    case 1: return 1.0f + 2.0f * p;
    case 2: return 100.0f * p;
    case 3: return 3.4f + 9.1f * p;
    default: return p;
    }
}

static const float vibe_def[5] = { 0.0f, 64.0f, 64.0f, 64.0f, 1.0f };
static const float vibe_slew[5] = { -1.0f, -1.0f, -1.0f, -1.0f, -1.0f };
static const char *const vibe_pname[5] = {
    "Shape", "Rate 1", "Depth", "Rate 2", "Mode"
};
static const char *const vibe_units[5] = { "", "Hz", "%", "Hz", "" };

extern const sp_fx_vt sp_fx_vibe_chorus;
const sp_fx_vt sp_fx_vibe_chorus = {
    0x4fc, "Chorus C1", 5, vibe_def, vibe_slew, vibe_pname, vibe_units,
    vibe_create, free, vibe_setup, vibe_reset, vibe_set_params, vibe_set_tempo,
    vibe_process, vibe_law
};
