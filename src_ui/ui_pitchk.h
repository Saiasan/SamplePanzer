/* ui_pitchk.h - pitch amount knobs (0.2.9).
 *
 * The amounts are stored in tenths of a semitone (+-480 or +-240), too many
 * for one turn: slow moves crept and fast ones jumped by 3 semitones. The
 * knobs have 63 positions a side: 0.1 semitone up to 2, 0.5 further up, then
 * 1 and 2 semitones on the LFO knobs, which go up to 48. */
#ifndef UI_PITCHK_H
#define UI_PITCHK_H

#include <string.h>

/* "env2_pitch_k" and "vel_pitch_k": the edit it moves and its limit, NULL else. */
static inline const char *ui_pitchk_edit(const char *key, size_t n, int *max)
{
    static const struct { const char *k, *ed; int max; } t[] = {
        {"env2_pitch_k", "env2_pitch", 240}, {"vel_pitch_k", "vel_pitch", 240},
    };
    size_t i;
    for (i = 0; i < sizeof t / sizeof t[0]; i++)
        if (strlen(t[i].k) == n && !strncmp(key, t[i].k, n)) return *max = t[i].max, t[i].ed;
    return 0;
}

/* Tenths of a semitone of knob position k, -63..63. */
static inline int ui_pitchk_val(int k, int max)
{
    int a = k < 0 ? -k : k, u;
    if (a > 63) a = 63;
    if (a <= 20) u = a;
    else if (max <= 240) u = a < 63 ? 20 + 5 * (a - 20) : 240;
    else u = a <= 40 ? 20 + 5 * (a - 20) : a <= 50 ? 120 + 10 * (a - 40) : 220 + 20 * (a - 50);
    return k < 0 ? -u : u;
}

/* Knob position nearest to a value. */
static inline int ui_pitchk_pos(int u, int max)
{
    int a = u < 0 ? -u : u, k = 0;
    while (k < 63 && 2 * a >= ui_pitchk_val(k, max) + ui_pitchk_val(k + 1, max)) k++;
    return u < 0 ? -k : k;
}

/* ---- LFO amounts (0.2.9.1): Level 0 .. 60 dB, Pitch 0 .. 48 semitones, Filter
 * 0 .. 10 octaves, as the original: the knob stands at the amount itself.
 * The edit stays a difference with the preset, so that the zones keep theirs:
 * UI_AMT_BASE + thousandths of the unit shown. Smaller values are the edits
 * of older projects, in steps of 1 dB or 0.1. A negative amount of a preset
 * is shown and played until the knob moves. */
#define UI_AMT_BASE 1000000
#define UI_AMT_SPAN 100000      /* +-100 units */

typedef struct { const char *k, *ed; int per; } ui_amtk_t;   /* per: steps of the old edits in one unit */

/* Edit value in old steps, with fractions. */
static inline float ui_amt_units(float n, int per)
{
    return n > UI_AMT_BASE / 2 ? (n - (float)UI_AMT_BASE) * 0.001f * (float)per : n;
}

/* The knob of a key, with "_display" in *disp; NULL for another key. */
static inline const ui_amtk_t *ui_amtk(const char *key, int *disp)
{
    static const ui_amtk_t t[] = {
        {"lfo_level_k", "lfo_level", 1}, {"lfo_pitch_k", "lfo_pitch", 10}, {"lfo_filter_k", "lfo_filter", 10},
        {"lfo2_level_k", "lfo2_level", 1}, {"lfo2_pitch_k", "lfo2_pitch", 10}, {"lfo2_filter_k", "lfo2_filter", 10},
    };
    size_t i, n;
    if (strncmp(key, "lfo", 3)) return 0;
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        n = strlen(t[i].k);
        if (strncmp(key, t[i].k, n) || (key[n] && strcmp(key + n, "_display"))) continue;
        *disp = key[n] != 0;
        return &t[i];
    }
    return 0;
}

static inline int ui_amtk_max(const ui_amtk_t *a)
{
    return a->per == 1 ? 60 : strstr(a->k, "pitch") ? 63 : 100;
}

/* Amount shown at position k, and the position nearest to an amount. */
static inline float ui_amtk_val(const ui_amtk_t *a, int k)
{
    int m = ui_amtk_max(a);
    k = k < 0 ? 0 : k > m ? m : k;
    return a->per == 1 ? (float)k : (float)(m == 63 ? ui_pitchk_val(k, 480) : k) * 0.1f;
}

static inline int ui_amtk_pos(const ui_amtk_t *a, float x)
{
    int m = ui_amtk_max(a), n;
    if (!(x > 0.0f)) return 0;
    if (x > 60.0f) x = 60.0f;
    n = (int)(x * (float)a->per + 0.5f);
    return m == 63 ? ui_pitchk_pos(n, 480) : n > m ? m : n;
}

/* Edit that brings the amount of the preset to position k. */
static inline int ui_amtk_edit(const ui_amtk_t *a, int k, float preset)
{
    float d = (ui_amtk_val(a, k) - preset) * 1000.0f;
    if (!(d > -(float)UI_AMT_SPAN)) d = -(float)UI_AMT_SPAN;
    if (d > (float)UI_AMT_SPAN) d = (float)UI_AMT_SPAN;
    return UI_AMT_BASE + (int)(d < 0.0f ? d - 0.5f : d + 0.5f);
}

#endif
