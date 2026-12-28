/* ui_fxsync.h - BPM SYNC of the SampleTank 3 effects that have a rate or a
 * time (0.2.9).
 *
 * The division chosen by the user is kept in the slot mode; the effect itself
 * runs unsynced (ui_fxsync_dsp) and its rate knob is held at the value that
 * gives the division at the host tempo. A division that comes with a preset
 * (no user flag) stays with the effect, as before.
 *
 * Slot mode: bit 0 sync; bits 8-15 n of 1/n and 16-17 kind (0 straight,
 * 1 triplet, 2 dotted); bits 18-23 and 24-25 the same for the second knob;
 * bit 28 chosen by the user. */
#ifndef UI_FXSYNC_H
#define UI_FXSYNC_H

#include <math.h>
#include <stdint.h>
#include <stdio.h>

#define UI_FXS_USER 0x10000000u
#define UI_FXS_DIVS 0x13ffff00u   /* everything but the low mode byte */
#define UI_FXS_MAX 18

/* 1: knob j holds the first division of the effect, 2: the second, 0: none. */
static inline int ui_fxsync_knob(uint32_t id, int j)
{
    switch (id) {
    case 0x4fc: return j == 1 ? 1 : j == 3 ? 2 : 0;
    case 0x506: return j == 1 ? 1 : j == 2 ? 2 : 0;
    case 0x4fd: case 0x500: return j == 0;
    case 0x4fe: case 0x4ff: return j == 1;
    default: return 0;
    }
}

static inline int ui_fxsync_has(uint32_t id)
{
    return id == 0x506u || id == 0x500u || (id >= 0x4fcu && id <= 0x4ffu);
}

/* State of the switch: these effects follow the tempo by a division only. */
static inline int ui_fxsync_on(uint32_t id, uint32_t mode)
{
    return (mode & 1u) && (!ui_fxsync_has(id) || (mode & 0xff00u));
}

/* Mode the effect is given. */
static inline uint32_t ui_fxsync_dsp(uint32_t mode)
{
    return mode & UI_FXS_USER ? mode & 0xfeu : mode;
}

/* Rate (Hz) or time (ms) of knob j at v 0..1; raw0: first knob of the slot. */
static inline double ui_fxsync_law(uint32_t id, int j, float raw0, double v)
{
    switch (id) {
    case 0x4fc: return j == 1 ? 1.0 + 2.0 * v : 3.4 + 9.1 * v;
    case 0x4fd: return 9.5 * v * v + 0.5;
    case 0x4fe: return 7.0 * v + 1.0;
    case 0x4ff: return raw0 >= 0.5f ? 9.20152664 * pow(v, 4.53840542) + 0.0484731011
                                    : 13.4288759 * pow(v, 4.58942842) + 0.0711237565;
    case 0x500: return 6.24675512 * pow(v, 2.23460197) + 0.0425531901;
    default: return 913.0 * v + 26.0;
    }
}

/* v of a rate or time inside the range. */
static inline double ui_fxsync_inv(uint32_t id, int j, float raw0, double x)
{
    double lo = 0.0, hi = 1.0;
    int i;
    for (i = 0; i < 40; i++) {      /* every law rises with v */
        double m = 0.5 * (lo + hi);
        if (ui_fxsync_law(id, j, raw0, m) < x) lo = m;
        else hi = m;
    }
    return 0.5 * (lo + hi);
}

/* A division code is n | kind << 8. */
static inline double ui_fxsync_beats(unsigned code)
{
    unsigned k = (code >> 8) & 3u, n = code & 0xffu;
    return 4.0 / (n ? n : 1u) * (k == 1u ? 2.0 / 3.0 : k == 2u ? 1.5 : 1.0);
}

static inline unsigned ui_fxsync_code(uint32_t mode, int head)
{
    return head == 2 ? ((mode >> 18) & 0x3fu) | (((mode >> 24) & 3u) << 8) : (mode >> 8) & 0x3ffu;
}

static inline uint32_t ui_fxsync_put(uint32_t mode, int head, unsigned code)
{
    if (head == 2) return (mode & ~0x03fc0000u) | (code & 0x3fu) << 18 | ((code >> 8) & 3u) << 24;
    return (mode & ~0x0003ff00u) | (code & 0x3ffu) << 8;
}

static inline double ui_fxsync_x(uint32_t id, unsigned code, float bpm)
{
    double s = ui_fxsync_beats(code) * 60.0 / (bpm > 0.0f ? bpm : 120.0f);
    return id == 0x506u ? 1000.0 * s : 1.0 / s;
}

/* Divisions the knob reaches at this tempo, in the direction of the knob. */
static inline int ui_fxsync_list(uint32_t id, int j, float raw0, float bpm, unsigned out[UI_FXS_MAX])
{
    double lo = ui_fxsync_law(id, j, raw0, 0.0) * 0.9999, hi = ui_fxsync_law(id, j, raw0, 1.0) * 1.0001;
    unsigned n, k;
    int c = 0, i;
    for (n = 1; n <= 32; n *= 2)
        for (k = 0; k < 3; k++) {
            unsigned code = n | k << 8;
            double x = ui_fxsync_x(id, code, bpm);
            if (x < lo || x > hi) continue;
            for (i = c++; i > 0 && ui_fxsync_x(id, out[i - 1], bpm) > x; i--) out[i] = out[i - 1];
            out[i] = code;
        }
    return c;
}

/* Index in the list of what plays for code: itself, else the same kind some
 * octaves away, else the nearest. */
static inline int ui_fxsync_index(const unsigned *l, int c, unsigned code)
{
    int i, best = 0;
    double b = 1e9;
    for (i = 0; i < c; i++) {
        double d = fabs(log2(ui_fxsync_beats(l[i]) / ui_fxsync_beats(code))) + ((l[i] ^ code) >> 8 ? 20.0 : 0.0);
        if (d < b) b = d, best = i;
    }
    return best;
}

/* Division nearest to the free value of the knob (straight ones first). */
static inline unsigned ui_fxsync_near(uint32_t id, int j, const float *raw, float bpm)
{
    unsigned l[UI_FXS_MAX], r = 4;
    int c = ui_fxsync_list(id, j, raw[0], bpm, l), i, p;
    double x = ui_fxsync_law(id, j, raw[0], raw[j] >= 127.0f ? 1.0 : raw[j] / 128.0), b = 1e9;
    for (p = 0; p < 2 && b > 1e8; p++)
        for (i = 0; i < c; i++) {
            double d = fabs(log(ui_fxsync_x(id, l[i], bpm) / x));
            if ((p || !(l[i] >> 8)) && d < b) b = d, r = l[i];
        }
    return r;
}

/* Mode with a division of the user on every synced knob. */
static inline uint32_t ui_fxsync_user(uint32_t id, uint32_t mode, const float *raw, float bpm)
{
    int j;
    for (j = 0; j < 4; j++) {
        int h = ui_fxsync_knob(id, j);
        if (h && !(ui_fxsync_code(mode, h) & 0xffu)) mode = ui_fxsync_put(mode, h, ui_fxsync_near(id, j, raw, bpm));
    }
    return mode | UI_FXS_USER | 1u;
}

/* The switch: a division known already (preset or user) comes back. */
static inline uint32_t ui_fxsync_switch(uint32_t id, uint32_t mode, int on, const float *raw, float bpm)
{
    if (!ui_fxsync_has(id) || !on || (mode & 0xff00u)) return (mode & ~1u) | (on ? 1u : 0u);
    return ui_fxsync_user(id, mode, raw, bpm);
}

/* The knob value the effect must get: raw[j], or the one of the division. */
static inline float ui_fxsync_raw(uint32_t id, uint32_t mode, int j, const float *raw, float bpm)
{
    unsigned l[UI_FXS_MAX];
    int h = ui_fxsync_knob(id, j), c;
    if (!h || !(mode & 1u) || !(mode & UI_FXS_USER)) return raw[j];
    c = ui_fxsync_list(id, j, raw[0], bpm, l);
    if (!c) return raw[j];
    return (float)(128.0 * ui_fxsync_inv(id, j, raw[0],
                                        ui_fxsync_x(id, l[ui_fxsync_index(l, c, ui_fxsync_code(mode, h))], bpm)));
}

/* Is knob j a division now? Then *n choices, the one in force returned. */
static inline int ui_fxsync_get(uint32_t id, uint32_t mode, int j, const float *raw, float bpm, int *n)
{
    unsigned l[UI_FXS_MAX], code;
    int h = ui_fxsync_knob(id, j);
    if (!h || !ui_fxsync_on(id, mode)) return -1;
    code = ui_fxsync_code(mode, h);
    if (!(code & 0xffu)) return -1;           /* preset: the second knob is free */
    *n = ui_fxsync_list(id, j, raw[0], bpm, l);
    return *n ? ui_fxsync_index(l, *n, code) : -1;
}

/* Mode once choice i of knob j is taken. */
static inline uint32_t ui_fxsync_set(uint32_t id, uint32_t mode, int j, const float *raw, float bpm, int i)
{
    unsigned l[UI_FXS_MAX];
    int c = ui_fxsync_list(id, j, raw[0], bpm, l), h = ui_fxsync_knob(id, j);
    mode = ui_fxsync_user(id, mode, raw, bpm);
    return c && i >= 0 && i < c ? ui_fxsync_put(mode, h, l[i]) : mode;
}

static inline int ui_fxsync_text(char *buf, int len, unsigned code)
{
    unsigned k = (code >> 8) & 3u;
    return snprintf(buf, (size_t)len, "1/%u%s", code & 0xffu, k == 1u ? "t" : k == 2u ? "d" : "");
}

/* "1/8t" for a synced knob, 0 when it shows its own value. A preset division
 * is run by the effect itself, whatever the range of the knob. */
static inline int ui_fxsync_display(uint32_t id, uint32_t mode, int j, const float *raw, float bpm, char *buf, int len)
{
    unsigned l[UI_FXS_MAX], code;
    int n, i = ui_fxsync_get(id, mode, j, raw, bpm, &n);
    if (i < 0) return 0;
    code = ui_fxsync_code(mode, ui_fxsync_knob(id, j));
    if (mode & UI_FXS_USER) {
        ui_fxsync_list(id, j, raw[0], bpm, l);
        code = l[i];
    }
    return ui_fxsync_text(buf, len, code);
}

#endif
