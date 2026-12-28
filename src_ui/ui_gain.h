/* ui_gain.h - level per sound engine (SETUP page, 0.2.6).
 *
 * One dB setting per engine: ST2 (SampleTank 2 sounds), ST3, SF2, SFZ.
 * Added to the instrument before the inserts. Defaults put the ST3 sounds at
 * the level of the same ST2 sounds: median of 9 pianos found in both
 * libraries, measured with the inserts off (tests/tmp/run_pair.sh).
 */
#ifndef UI_GAIN_H
#define UI_GAIN_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { UI_GAIN_ST2, UI_GAIN_ST3, UI_GAIN_SF2, UI_GAIN_SFZ, UI_GAIN_N };
#define UI_GAIN_MIN (-24)
#define UI_GAIN_MAX 24

static const char *const UI_GAIN_KEYS[UI_GAIN_N] = { "gain_st2", "gain_st3", "gain_sf2", "gain_sfz" };
static const int UI_GAIN_DEF[UI_GAIN_N] = { 0, 7, 0, 0 };

/* index of a gain key ("gain_st3"), -1 if key is not one */
static inline int ui_gain_index(const char *key)
{
    int i;
    for (i = 0; i < UI_GAIN_N; i++)
        if (!strcmp(key, UI_GAIN_KEYS[i])) return i;
    return -1;
}

/* index of the first n characters of key, -1 if they are not a gain key */
static inline int ui_gain_index_n(const char *key, size_t n)
{
    int i;
    for (i = 0; i < UI_GAIN_N; i++)
        if (n && strlen(UI_GAIN_KEYS[i]) == n && !strncmp(key, UI_GAIN_KEYS[i], n)) return i;
    return -1;
}

static inline int ui_gain_clamp(int v)
{
    return v < UI_GAIN_MIN ? UI_GAIN_MIN : v > UI_GAIN_MAX ? UI_GAIN_MAX : v;
}

static inline void ui_gain_defaults(int *g)
{
    int i;
    for (i = 0; i < UI_GAIN_N; i++) g[i] = UI_GAIN_DEF[i];
}

static inline int ui_gain_text(char *buf, size_t len, int db)
{
    return snprintf(buf, len, db ? "%+d dB" : "0 dB", db);
}

/* state: ";gn=a,b,c,d" written by ui_gain_put, read back by ui_gain_get
 * (states without it keep the defaults) */
static inline int ui_gain_put(char *buf, size_t len, const int *g)
{
    return snprintf(buf, len, ";gn=%d,%d,%d,%d", g[0], g[1], g[2], g[3]);
}

static inline void ui_gain_get(const char *state, int *g)
{
    const char *p = strstr(state, ";gn=");
    int i;
    if (!p) return;              /* older state or .pnz: settings kept */
    p += 4;
    for (i = 0; i < UI_GAIN_N && *p && *p != ';'; i++) {
        char *q;
        long v = strtol(p, &q, 10);
        if (q == p) break;
        g[i] = ui_gain_clamp((int)v);
        p = *q == ',' ? q + 1 : q;
    }
}

/* removes the gains from a state text before it is saved as a user preset
 * (.pnz): they are settings of the plugin, not of a sound. Both forms:
 * ";gn=..." and "gain_xxx=...\n" lines. */
static inline void ui_gain_strip(char *st)
{
    char *p = strstr(st, ";gn="), *q;
    if (p) {
        q = strchr(p + 1, ';');
        memmove(p, q ? q : p + strlen(p), strlen(q ? q : p + strlen(p)) + 1);
    }
    for (p = st; *p;) {
        q = strchr(p, '\n');
        if (!strncmp(p, "gain_", 5) && ui_gain_index_n(p, (size_t)(strchr(p, '=') ? strchr(p, '=') - p : 0)) >= 0) {
            memmove(p, q ? q + 1 : p + strlen(p), strlen(q ? q + 1 : p + strlen(p)) + 1);
            continue;
        }
        if (!q) break;
        p = q + 1;
    }
}

#endif
