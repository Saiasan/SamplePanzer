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
    return snprintf(buf, (size_t)len, "%.1fdB", r == 0.0 ? 0.0 : r);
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
    return snprintf(buf, (size_t)len, "%.1f", r == 0.0 ? 0.0 : r);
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

/* Res knob law of the original: position p (0..1) -> 40 (1000^p - 1) / 999,
 * so 1.2 at the middle. A relative edit of n steps (-63 .. 63) moves the
 * knob position from the preset value p0 toward the end of the knob:
 * n > 0 -> p0 + (1 - p0) n / 63, n < 0 -> p0 (1 + n / 63), so +63 always
 * reaches 40.0 and -63 always reaches 0.0, whatever the preset value. */
static inline double ui_res_edit(double q, int n)
{
    double p;
    if (!(q > 0.0)) q = 0.0;
    if (q > 40.0) q = 40.0;
    if (!n) return q;
    p = log(1.0 + q * 999.0 / 40.0) / log(1000.0);
    p = n > 0 ? p + (1.0 - p) * n / 63.0 : p * (1.0 + n / 63.0);
    if (p < 0.0) p = 0.0;
    if (p > 1.0) p = 1.0;
    return 40.0 * (pow(1000.0, p) - 1.0) / 999.0;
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
