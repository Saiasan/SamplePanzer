/* sp_fx_slicer.c - Slicer (effect id 0x4b8).
 *
 * Clean-room: handoff/specs_pub/0x4b8_slicer.md only.
 * Pattern gate: a table of 50 patterns of 64 binary steps (plus the
 * overflow row 50) is read at a set rate; a step at 1 passes the signal, a
 * step at 0 multiplies it by Depth. The gate is smoothed by a mono one-pole
 * low-pass (Envelope) and applied to both channels. 100 % wet.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sp_dsp.h"
#include "sp_fx.h"

#define SLICER_NPAT 51

typedef struct {
    float fs;
    float spb;               /* tempo entry: samples per beat */
    int tempo_dirty;
    int have;
    int pattern;             /* 0..50 */
    uint32_t step;           /* frames per step (+0x44), >= 1 */
    float div;               /* ST3 tempo division in beats, 0 = none */
    float gain0;             /* gain of the 0 steps (+0x48) */
    uint32_t phase;          /* 0..63 (+0x4c) */
    uint32_t left;           /* frames left in the current step (+0x50) */
    float b0, b1, a1;        /* gate one-pole */
    float x1, y1;
    float trig;              /* last Trigger value */
} slicer_t;

static const float k_def[5] = {14, 127, 8, 0, 75};
static const float k_slew[5] = {-1.0f, SP_DEFAULT_SLEW, SP_DEFAULT_SLEW, -1.0f, SP_DEFAULT_SLEW};
static const char *const k_name[5] = {"Pattern", "Depth", "Envelope", "Trigger", "Freq"};
static const char *const k_unit[5] = {"", "dB", "", "", "Hz"};

/* Table T_4b8_motifs (fiche section 8), step 0 first. Row 50 is the
 * overflow onto the descriptor, kept as delivered (anomaly 1). */
static const char k_pat[SLICER_NPAT][65] = {
    "1010101010101010101010101010101010101010101010101010101010101010",
    "1100110011001100110011001100110011001100110011001100110011001100",
    "0011001100110011001100110011001100110011001100110011001100110011",
    "1111000011110000111100001111000011110000111100001111000011110000",
    "0000111100001111000011110000111100001111000011110000111100001111",
    "1010101000101010101010100010101010101010001010101010101000101010",
    "1010110010101100101011001010110010101100101011001010110010101100",
    "1010110010101100101100101100110010101100101011001011001011001100",
    "1100101011001010110010101100101011001010110010101100101011001010",
    "1100101011001010101100101100101011001010110010101011001011001010",
    "0000100010101010000010001111000000001000101010100000100011110000",
    "1010001010001010001010001010000010100010100010100010100010100000",
    "1100110000110011001100001100101100001100001100110011000011001100",
    "0011001100001111111110111100111100110011000011111111101111001100",
    "0000111111111111111111110000111100001111111111111100111111110000",
    "0000111100001111111111111111111100001111000011110000111111111111",
    "0000001100001111111111111111111100001100001100001100001111111111",
    "0010000011111111111100000000111111111111000010000000100000000010",
    "1100001100001100001100001100110011000011000011110011000011001100",
    "0000111100001111000000001111000000001111000011110011110011110000",
    "1111000000000010000011000011110011110000000000110000110000111100",
    "0000111111110000000011111111000011111110000011111110000011111110",
    "0000000000001111111111111111111111111100000000000000111111111111",
    "1000001000001000001000001000100010001000111110100000100010001000",
    "1111000000001111111111111100001000001100001000001000000000001111",
    "0000110011001100000000001000001000001100110011001111110010000011",
    "0011001100001111001100110000110000110011000011000011110010000011",
    "0000001100001111000000110000111100000011000011000011110011001010",
    "1100110011110011000000000000000000001100111100110000110000110000",
    "0000110000001100001100001100000011111100000011110000111100000000",
    "0000111111001111000000000000001100000011000011000011000011000011",
    "0000110011110011000000000011001100000000111100110000110000110011",
    "1100110000110000111111111111110010001000100011110011001100110000",
    "0000001100110010111111000000001100000011001100110000000000000011",
    "1111110011110000110010000010000011111100111111001100100000110000",
    "1000001000110000001111110011111010000010001100000011110000111111",
    "0000110000110000000011111111000011111111111111000000111100000000",
    "1111000010000010000010000010000011110000000010000010000010001000",
    "1111000000001100000011110000000011110011110000000011110000001100",
    "0000111100001111000011110010001000001111110011110000001000100000",
    "1100110000110011001100001100001010001100001100110011000011001100",
    "0010000000001000000010000000000000001111111111110000000011111010",
    "0000111100111100111100001111000000001111000000001111000011110000",
    "0000110000110000110000110000110000001100000000000000001111000011",
    "0000111111100000111111100000111111100000111111100000000011111110",
    "1000100010000010000011101000100010001000001000001000001000001000",
    "0000110000100000001110110011001100001000001000000000001100110011",
    "1100001100001100001110110000000000000000000011000011101100110000",
    "0000001100000000000000110011001100000011000000000000101000110011",
    "1100000000111100000000111100111100000000111100001100000000001111",
    "1000110011111100000000000000000000000000000000000000000000000000",
};

/* ST3 division: two steps per division; else 1/8 beat. */
static uint32_t step_from_tempo(float spb, float div)
{
    int s = (int)(spb * (div > 0.0f ? div * 0.5f : 0.125f));
    return s < 1 ? 1u : (uint32_t)s;
}

static uint32_t step_from_freq(float fs, float v)
{
    int s = (int)(fs / (float)(1.5 * pow(2.0, 1.7 * v)));
    return s < 1 ? 1u : (uint32_t)s;
}

/* Section 10 design, with the measured rounding. */
static void slicer_design(slicer_t *s, float v)
{
    float wc = (float)(5000.0 * pow(2.0, -7.0 * v));
    float k = 2.0f * s->fs;
    float inv = (float)(1.0 / (double)(float)(k + wc));
    s->b0 = s->b1 = wc * inv;
    s->a1 = (float)(wc - k) * inv;
}

static void *slicer_create(void)
{
    slicer_t *s = (slicer_t *)calloc(1, sizeof *s);
    if (!s) return NULL;
    s->fs = 44100.0f;
    s->spb = 22050.0f;
    s->step = step_from_tempo(s->spb, 0.0f);
    s->left = s->step;
    return s;
}

static void slicer_destroy(void *st) { free(st); }

static void slicer_setup(void *st, float fs, uint32_t mode)
{
    slicer_t *s = (slicer_t *)st;
    s->div = sp_fx_div_beats(mode);
    s->fs = fs;
    s->spb = fs * 0.5f;           /* fs*60/120, section 6 */
    s->tempo_dirty = 1;
}

/* Tempo entry (section 6 path: samples per beat, 64 steps = 8 beats). */
static void slicer_set_tempo(void *st, float spb)
{
    slicer_t *s = (slicer_t *)st;
    if (!(spb > 0.0f)) return;
    if (spb != s->spb) {
        s->spb = spb;
        s->tempo_dirty = 1;
    }
}

static void slicer_reset(void *st)
{
    slicer_t *s = (slicer_t *)st;
    s->x1 = s->y1 = 0.0f;
    s->phase = 0;
    s->left = s->step;
}

static void slicer_set_params(void *st, const float *p, uint32_t changed)
{
    slicer_t *s = (slicer_t *)st;
    if (changed & 1u) {
        int n = (int)(p[0] * 128.0f);
        s->pattern = n < 50 ? (n < 0 ? 0 : n) : 50;
    }
    if (changed & 2u) s->gain0 = p[1] < 0.99140626f ? (float)pow(10.0, -2.0 * p[1]) : 0.0f;
    if (changed & 4u) slicer_design(s, p[2]);
    /* Trigger: restarts the pattern (phase only, the step ends normally,
     * anomaly 2) when the knob moves after the first call [INFERE]. */
    if ((changed & 8u) && s->have && p[3] != s->trig) s->phase = 0;
    s->trig = p[3];
    if ((changed & 16u) && s->div > 0.0f) s->tempo_dirty = 1;   /* division wins */
    else if (changed & 16u) s->step = step_from_freq(s->fs, p[4]);
    if (s->tempo_dirty) {         /* tempo after Freq: it wins (section 11) */
        s->step = step_from_tempo(s->spb, s->div);
        s->tempo_dirty = 0;
    }
    if (!s->have) {
        s->left = s->step;
        /* A preset Freq other than the default reaches the effect as a knob
         * move after the setup (the knob leaves its default value), so the
         * Freq law then replaces the tempo step; the step under way keeps
         * its length. */
        if (p[4] != k_def[4] * SP_RAW_SCALE && !(s->div > 0.0f)) s->step = step_from_freq(s->fs, p[4]);
    }
    s->have = 1;
}

static void slicer_process(void *st, float *lr, int frames)
{
    slicer_t *s = (slicer_t *)st;
    float gate[SP_FX_BLOCK];
    double y1 = s->y1;            /* kept unrounded over the slice */
    float x1 = s->x1;
    int i = 0, k;
    if (frames > SP_FX_BLOCK) frames = SP_FX_BLOCK;
    while (i < frames) {
        uint32_t c = s->left < (uint32_t)(frames - i) ? s->left : (uint32_t)(frames - i);
        float g = k_pat[s->pattern][s->phase] == '1' ? 1.0f : s->gain0;
        for (k = 0; k < (int)c; k++) gate[i + k] = g;
        i += (int)c;
        s->left -= c;
        if (s->left == 0) {
            s->phase = (s->phase + 1u) & 63u;
            s->left = s->step;
        }
    }
    for (i = 0; i < frames; i++) {
        double y = (double)s->b0 * gate[i] + (double)s->b1 * x1 - (double)s->a1 * y1;
        x1 = gate[i];
        y1 = y;
        gate[i] = (float)y;
    }
    s->x1 = x1;
    s->y1 = sp_flush((float)y1);
    for (i = 0; i < frames; i++) {
        lr[2 * i] *= gate[i];
        lr[2 * i + 1] *= gate[i];
    }
}

static float slicer_law(int idx, float p)
{
    switch (idx) {
    case 0: { int n = (int)(p * 128.0f); return (float)(n < 50 ? n : 50); }
    case 1: return -40.0f * p;                       /* display law (vt2) */
    case 2: return (float)(int)(100.0f * p);
    case 3: return 0.0f;
    case 4: return (float)(1.5 * pow(2.0, 1.7 * p));
    default: return p;
    }
}

const sp_fx_vt sp_fx_slicer = {
    0x4b8, "Slicer", 5, k_def, k_slew, k_name, k_unit,
    slicer_create, slicer_destroy, slicer_setup, slicer_reset, slicer_set_params,
    slicer_set_tempo, slicer_process, slicer_law,
};
