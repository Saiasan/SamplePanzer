/* ui_keys.h - texts and key rules of the UI.
 *
 * Words that the keys read by layout.conf answer with. Only generic music terms
 * here; nothing taken from the original program.
 */
#ifndef UI_KEYS_H
#define UI_KEYS_H

#include <stdio.h>
#include <string.h>

/* Buttons that act on a press: they always read back as "0". */
static inline int ui_momentary(const char *key)
{
    static const char *const k[] = {"sound_prev", "sound_next", "rescan", "reset_edits", "bpage_prev",
                                    "bpage_next", "gpage_prev", "gpage_next", "bkpage_prev", "bkpage_next"};
    size_t i;
    for (i = 0; i < sizeof k / sizeof k[0]; i++)
        if (!strcmp(key, k[i])) return 1;
    return 0;
}

/* "mod_info": mod wheel value and last controller (-1: none received yet). */
static inline int ui_mod_info(char *buf, int len, int modw, int cc, int ccv)
{
    /* short: it shares the LFO 1 header with the BPM SYNC switch */
    if (cc < 0) return snprintf(buf, len, "MOD -");
    if (modw < 0) return snprintf(buf, len, "MOD -  CC%d %d", cc, ccv);
    return snprintf(buf, len, "MOD %d  CC%d %d", modw, cc, ccv);
}

/* Effect slot list entry: "N  TYPE", "  (off)" or "  (n/a)", "---" when empty. */
static inline int ui_fx_slot_text(char *buf, int len, int n, const char *type, int ok, int on)
{
    if (!type || !type[0]) return snprintf(buf, len, "%d  ---", n);
    return snprintf(buf, len, "%d  %s%s", n, type, !ok ? "  (n/a)" : !on ? "  (off)" : "");
}

static inline int ui_fx_slot_display(char *buf, int len, int slot)
{
    return snprintf(buf, len, "SLOT %d", slot + 1);
}

static inline int ui_fx_page_display(char *buf, int len, int page, int npages)
{
    return snprintf(buf, len, "PAGE %d / %d", page + 1, npages > 0 ? npages : 1);
}

/* Red line under the effect knobs: empty when the slot plays normally. */
static inline int ui_fx_info(char *buf, int len, int has_effect, int available)
{
    return snprintf(buf, len, "%s",
                    !has_effect ? "Empty slot: choose an effect" : !available ? "Not available in this edition" : "");
}

/* The same line for the effects that play impulse responses: state is
 * fmt_st3_app_state(). 0 = nothing to say. */
static inline int ui_fx_pak_info(char *buf, int len, int state)
{
    if (!state) return 0;
    return snprintf(buf, (size_t)len, "%s", state == 1 ? "Copy SampleTank 3.vpa to your library"
                                     : state == 3 ? "Some IRs need a newer SampleTank 3.app.pak"
                                                       : "Copy SampleTank 3.app.pak next to the .vpa");
}

/* "fx_sync_display": "-" when the effect has no tempo. */
static inline int ui_fx_sync_display(char *buf, int len, int has_tempo, int sync)
{
    return snprintf(buf, len, "%s", !has_tempo ? "-" : sync ? "BPM SYNC" : "120 BPM");
}

/* Delay time with BPM SYNC: musical divisions, stored as beats * 30 (one
 * stored value per division), knob 0..127 spread over the 9 entries. */
static const float UI_DIV_T[9] = {5.0f, 7.5f, 10.0f, 15.0f, 20.0f, 30.0f, 40.0f, 60.0f, 120.0f};
static const char *const UI_DIV_N[9] = {"1/16t", "1/16", "1/8t", "1/8", "1/4t", "1/4", "1/2t", "1/2", "1/1"};

/* LFO rate with BPM SYNC: the relative RATE knob (-63 .. 63) picks one of
 * the 9 divisions above (centre = 1/4t); the LFO then runs at
 * (120 / UI_DIV_T) * BPM / 240 Hz, so 1/16 at 120 BPM = 8 Hz. */
static inline int ui_lfo_div(int n)
{
    int i = (int)((n + 63) * 8 / 126.0 + 0.5);
    return i < 0 ? 0 : i > 8 ? 8 : i;
}

static inline float ui_lfo_sync_hz(int n, float bpm)
{
    return 120.0f / UI_DIV_T[ui_lfo_div(n)] * bpm / 240.0f;
}

static inline int ui_div_index(float raw)
{
    int i = 0;
    while (i < 8 && UI_DIV_T[i + 1] <= raw + 1e-3f) i++;
    return i;
}

static inline float ui_div_from_knob(int v)
{
    return UI_DIV_T[(int)(8.999999 * (v < 0 ? 0 : v > 127 ? 127 : v) / 127.0)];
}

static inline int ui_div_to_knob(float raw)
{
    return (int)(ui_div_index(raw) * 127.0 / 8.0 + 0.5);
}

static inline int ui_sync_info(char *buf, int len, float loop_bpm)
{
    return loop_bpm > 0.0f ? snprintf(buf, len, "LOOP %g BPM", loop_bpm) : snprintf(buf, len, "NO LOOP BPM");
}

/* Velocity curve (manual: COMP2, COMP1, NORMAL, EXP1, EXP2, FLAT). Each
 * curve is a few straight segments y = y0 + (n*(v-x0)+b)/d (integer
 * division); FLAT plays every note at 100. Never returns 0, so a note-on
 * stays a note-on. Default NORMAL leaves the velocity unchanged. */
#define UI_VCURVE_N 6
#define UI_VCURVE_NORMAL 2
static const char *const UI_VCURVE_NAMES[UI_VCURVE_N] = {"COMP2", "COMP1", "NORMAL", "EXP1", "EXP2", "FLAT"};

static inline int ui_vel_curve(int c, int v)
{
    /* x0, x1, y0, n, d, b; a curve ends with x1 = 127 */
    static const unsigned char seg[][6] = {
        {0, 127, 0, 1, 2, 1},                                                                         /* COMP2 */
        {0, 127, 0, 2, 3, 1},                                                                         /* COMP1 */
        {0, 34, 0, 2, 3, 1}, {34, 49, 23, 1, 1, 0}, {49, 57, 38, 3, 2, 1}, {57, 94, 50, 3, 2, 0}, {94, 127, 105, 2, 3, 2}, /* EXP1 */
        {0, 49, 0, 1, 2, 1}, {49, 90, 25, 2, 1, 0}, {90, 92, 107, 3, 2, 0}, {92, 127, 110, 1, 2, 0},  /* EXP2 */
    };
    static const unsigned char first[4] = {0, 1, 2, 7};
    int k, y = v;
    v = v < 0 ? 0 : v > 127 ? 127 : v;
    if (c == 5) return 100;
    if (c < 0 || c > 4 || c == UI_VCURVE_NORMAL) return v < 1 ? 1 : v;
    for (k = first[c > 2 ? c - 1 : c];; k++)
        if (v <= seg[k][1]) { y = seg[k][2] + (seg[k][3] * (v - seg[k][0]) + seg[k][5]) / seg[k][4]; break; }
    return y < 1 ? 1 : y > 127 ? 127 : y;
}

/* One LFO 1 fade-in knob (0.2.9.2), key "lfo_delay": the Delay of ST2 and the
 * Fade of ST3 are the same thing, so on an ST3 sound the knob is "lfo_fade". */
static inline const char *ui_lfo_in_key(const char *key, int st3)
{
    if (!st3 || strncmp(key, "lfo_delay", 9)) return key;
    return !key[9] ? "lfo_fade" : !strcmp(key + 9, "_display") ? "lfo_fade_display" : key;
}

/* MACRO knobs: 4 for SampleTank 2 (CC 12..15), 8 for SampleTank 3. */
#define UI_MACROS 8

/* "macro_a" .. "macro_h", with what follows in *suf; -1 else. */
static inline int ui_macro_key(const char *key, const char **suf)
{
    if (strncmp(key, "macro_", 6) || key[6] < 'a' || key[6] >= 'a' + UI_MACROS) return -1;
    *suf = key + 7;
    return key[6] - 'a';
}

/* Value 0..1 of an ST3 macro: its own until the knob leaves its place. */
static inline float ui_macro_val(int knob, float own)
{
    return knob == (int)(own * 127.0f + 0.5f) ? own : (float)knob / 127.0f;
}

/* Macro name and description: the sound's own words, else generic ones. */
static inline int ui_macro_name(char *buf, int len, const char *name, int m)
{
    return name && name[0] ? snprintf(buf, len, "%s", name) : snprintf(buf, len, "MACRO %c", 'A' + m);
}

static inline int ui_macro_desc(char *buf, int len, const char *name, const char *desc)
{
    return snprintf(buf, len, "%s", desc && desc[0] ? desc : name && name[0] ? "" : "-");
}

static inline int ui_version(char *buf, int len, const char *edition, const char *version)
{
    /* empty edition: name and version only (the public build shows no edition) */
    if (!edition || !edition[0]) return snprintf(buf, len, "SamplePanzer %s", version);
    return snprintf(buf, len, "SamplePanzer %s %s", edition, version);
}

#endif
