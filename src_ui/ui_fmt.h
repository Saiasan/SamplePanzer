/* ui_fmt.h - number and name formats of the value texts, shared by both
 * editions. The rules come from what the original shows on screen
 * (handoff/specs_pub/ui_display.md, sections 0.4 and 1):
 *
 *  - effect knobs: one decimal, no trailing ".0", whole number from 100,
 *    "KHz" (capital K) above 1000 Hz, a space before the unit, rounding to
 *    the nearest with halves away from zero ("5.25 dB" -> "5.3 dB"), "Off"
 *    for a level of zero;
 *  - voice editor: no space before the unit, envelope times in "ms" (one
 *    decimal under 10 ms) then "s" with one decimal, "dB" and "Hz" with one
 *    decimal.
 */
#ifndef UI_FMT_H
#define UI_FMT_H

#include <math.h>
#include <stdio.h>
#include <string.h>

/* x rounded to the nearest tenth, halves away from zero. The small offset
 * keeps 0.05 or 5.25 (not exact in binary) on the upper side. */
static inline double ui_fmt_round1(double x)
{
    double a = floor(fabs(x) * 10.0 + 0.5 + 1e-9) / 10.0;
    return x < 0.0 ? -a : a;
}

/* Number in the effect knob format. sep: text between number and unit. */
static inline int ui_fmt_num_sep(char *buf, int len, double x, const char *unit, const char *sep)
{
    char n[32];
    double r;
    if (!unit) unit = "";
    if (!strcmp(unit, "Hz") && fabs(x) >= 999.95) {
        x /= 1000.0;
        unit = "KHz";
    }
    if (fabs(x) >= 99.95) {
        r = floor(fabs(x) + 0.5 + 1e-9);
        snprintf(n, sizeof n, "%.0f", x < 0.0 ? -r : r);
    } else {
        r = ui_fmt_round1(x);
        snprintf(n, sizeof n, "%.1f", r);
        if (strlen(n) > 2 && !strcmp(n + strlen(n) - 2, ".0")) n[strlen(n) - 2] = 0;
    }
    if (!strcmp(n, "-0")) strcpy(n, "0");
    return snprintf(buf, (size_t)len, "%s%s%s", n, *unit ? sep : "", unit);
}

/* Effect knob: "529 Hz", "19.5 KHz", "-5.3 dB", "0.2 s". */
static inline int ui_fmt_num(char *buf, int len, double x, const char *unit)
{
    return ui_fmt_num_sep(buf, len, x, unit, " ");
}

/* Voice editor frequency: "905Hz", "4.3KHz" (no space, as the other voice
 * fields) [INFERE for the spacing]. */
static inline int ui_fmt_vfreq(char *buf, int len, double hz)
{
    return ui_fmt_num_sep(buf, len, hz, "Hz", "");
}

/* Voice editor time in seconds: "0.0ms", "9.5ms", "550ms", "1.2s", max
 * "30.0s". */
static inline int ui_fmt_vtime(char *buf, int len, double t)
{
    double ms = t * 1000.0;
    if (!(ms > 0.0)) ms = 0.0;
    if (ms < 9.95) return snprintf(buf, (size_t)len, "%.1fms", ui_fmt_round1(ms));
    if (ms < 999.5) return snprintf(buf, (size_t)len, "%.0fms", floor(ms + 0.5));
    if (t > 30.0) t = 30.0;
    return snprintf(buf, (size_t)len, "%.1fs", ui_fmt_round1(t));
}

/* Voice editor "0.0dB", "-12.0dB". */
static inline int ui_fmt_vdb(char *buf, int len, double db)
{
    double r = ui_fmt_round1(db);
    return snprintf(buf, (size_t)len, "%.1fdB", r > -0.05 && r < 0.05 ? 0.0 : r);   /* no "-0.0dB" */
}

/* Voice editor "4.7Hz". */
static inline int ui_fmt_vhz(char *buf, int len, double hz)
{
    return snprintf(buf, (size_t)len, "%.1fHz", ui_fmt_round1(hz));
}

/* Voice editor amount without unit: "0.0", "-2.2". */
static inline int ui_fmt_vamt(char *buf, int len, double x)
{
    double r = ui_fmt_round1(x);
    return snprintf(buf, (size_t)len, "%.1f", r > -0.05 && r < 0.05 ? 0.0 : r);   /* fast-math keeps -0 in a == test */
}

/* Voice editor number without unit, 1 decimal under 100, whole above:
 * LFO 1 Delay in ms "0.0", "30.7", "1000". */
static inline int ui_fmt_vnum(char *buf, int len, double x)
{
    if (!(x > 0.0)) x = 0.0;
    if (x >= 99.95) return snprintf(buf, (size_t)len, "%.0f", floor(x + 0.5 + 1e-9));
    return snprintf(buf, (size_t)len, "%.1f", ui_fmt_round1(x));
}

/* Voice editor Res: the stored resonance value itself, 0.0 .. 40.0, one
 * decimal (the filter reads it as its Q, held to 0.3 .. 30). */
static inline int ui_fmt_vres(char *buf, int len, double q)
{
    if (!(q > 0.0)) q = 0.0;
    if (q > 40.0) q = 40.0;
    return ui_fmt_vamt(buf, len, q);
}

/* Knob laws max (r^p - 1) / (r - 1), p = position 0..1.
 * Res of the original: 40 (1000^p - 1) / 999,
 * so 1.2 at the middle. A relative edit of n steps (-63 .. 63) moves the
 * knob position from the preset value p0 toward the end of the knob:
 * n > 0 -> p0 + (1 - p0) n / 63, n < 0 -> p0 (1 + n / 63), so +63 always
 * reaches 40.0 and -63 always reaches 0.0, whatever the preset value. */
static inline double ui_knob_edit(double x, double max, double r, int n)
{
    double p;
    if (!(x > 0.0)) x = 0.0;
    if (x > max) x = max;
    if (!n) return x;
    p = log(1.0 + x * (r - 1.0) / max) / log(r);
    p = n > 0 ? p + (1.0 - p) * n / 63.0 : p * (1.0 + n / 63.0);
    if (p < 0.0) p = 0.0;
    if (p > 1.0) p = 1.0;
    return max * (pow(r, p) - 1.0) / (r - 1.0);
}

static inline double ui_res_edit(double q, int n)
{
    return ui_knob_edit(q, 40.0, 1000.0, n);
}

/* LFO 1 Depth, 0..1: n steps toward 1 (n > 0, +63 always reaches 100) or
 * toward 0 (n < 0, -64 always reaches 0), whatever the preset value. */
#define UI_DEPTH_ABS 1000   /* 0.2.9: n = 1000 + the depth itself, 0..100 (knobs lfo_depth_k, lfo2_depth_k) */
static inline double ui_depth_edit(double d, int n)
{
    if (n >= UI_DEPTH_ABS) return (n < UI_DEPTH_ABS + 100 ? n - UI_DEPTH_ABS : 100) / 100.0;
    if (n > 0) return d < 1.0 ? d + (1.0 - d) * (n < 63 ? n : 63) / 63.0 : d;
    return n < 0 ? d * (64 + n) / 64.0 : d;
}

/* LFO 2 Depth: add = its edit / 100, added to the preset, or the depth itself. */
static inline float ui_depth2(float d, float add)
{
    return add > 5.0f ? add - (float)UI_DEPTH_ABS / 100.0f : d + add;
}

/* "lfo_depth_k", "lfo2_depth_k", with "_display" in *disp: their edit, NULL else. */
static inline const char *ui_depthk_edit(const char *key, int *disp)
{
    int two = !strncmp(key, "lfo2_depth_k", 12);
    if (!two && strncmp(key, "lfo_depth_k", 11)) return 0;
    key += two ? 12 : 11;
    if (*key && strcmp(key, "_display")) return 0;
    *disp = *key != 0;
    return two ? "lfo2_depth" : "lfo_depth";
}

/* LFO 1 Delay knob of the original: the same position law, 0.0 .. 1000 ms
 * (30.7 at the middle), in seconds here. +63 reaches 1000 and -63 reaches
 * 0.0. Some presets store more than 1000: the knob then ends at their own
 * value, so nothing jumps on the first step. */
static inline double ui_delay_edit(double t, int n)
{
    return ui_knob_edit(t, t > 1.0 ? t : 1.0, 1000.0, n);
}

/* LFO 1 Fade knob of SampleTank 3: 0 .. 10 s, 1 s at the middle, so
 * 10 (81^p - 1) / 80; seconds. */
static inline double ui_fade_edit(double t, int n)
{
    return ui_knob_edit(t, t > 10.0 ? t : 10.0, 81.0, n);
}

/* Cutoff knob (0.2.8): the frequency itself, 20 Hz .. 20 kHz on the law of
 * SampleTank 3, 20 * 1000^p. k is -63..63: the middle is p = 65/128 (667 Hz)
 * and both ends are exact. */
static inline double ui_cut_hz(int k)
{
    const double m = 65.0 / 128.0;
    double p = k <= 0 ? m * (k + 63) / 63.0 : m + (1.0 - m) * k / 63.0;
    p = 20.0 * pow(1000.0, p < 0.0 ? 0.0 : p > 1.0 ? 1.0 : p);
    return p >= 100.0 && p < 999.0 ? floor(p + 1e-6) : p;   /* 667.5 reads 667, as the original */
}

/* Knob position nearest to a frequency. */
static inline int ui_cut_knob(double hz)
{
    const double m = 65.0 / 128.0;
    double p = hz > 20.0 ? log(hz / 20.0) / log(1000.0) : 0.0;
    if (p > 1.0) p = 1.0;
    return (int)floor((p <= m ? p / m * 63.0 - 63.0 : (p - m) / (1.0 - m) * 63.0) + 0.5);
}

/* The two cutoff edits as one relative edit in 1/8 octave. cut3: 0 none,
 * else knob position + 64; old: the relative edit of the projects made before
 * 0.2.8; ref: cutoff of the sound the page shows, so that the layers of a
 * sound keep their distance (0 or off: 20 kHz). */
static inline double ui_cut_steps(int cut3, double old, double ref)
{
    if (cut3 <= 0) return old;
    if (!(ref > 0.0) || ref >= 60000.0) ref = 20000.0;
    return 8.0 * log(ui_cut_hz(cut3 - 64) / ref) / log(2.0);
}

/* Names in the order of the stored field (type 0..2, LFO wave 0..4, voice
 * mode menu). */
static const char *const UI_FTYPE_NAMES[3] = {"LPF", "BPF", "HPF"};
static const char *const UI_LFO_WAVES[5] = {"Triangle", "Square", "Saw", "Sine", "Random"};
static const char *const UI_VMODE_NAMES[4] = {"MONO", "LEGATO 1", "LEGATO 2", "POLY"};

/* Slope field 1 / 2 / 4 -> "6" / "12" / "24", NULL otherwise. */
static inline const char *ui_slope_name(unsigned topo)
{
    return topo == 1 ? "6" : topo == 2 ? "12" : topo == 4 ? "24" : NULL;
}

#endif
