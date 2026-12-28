/* ui_fx3.h - knob texts of the SampleTank 3 effects (0x4f3..0x50b)
 * (0.2.8). Scales as the original shows them: amps and pedals
 * 0..10, reverbs and utilities in their unit. raw is the stored knob value,
 * 0..127.5; 127 and up is the end of the knob, so the maximum reads 100 %,
 * 10 or 20 KHz and not one step less. Choice knobs hold a choice number. */
#ifndef UI_FX3_H
#define UI_FX3_H

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ui_fmt.h"

static inline int ui_fx3_is(uint32_t id) { return id >= 0x4f3u && id <= 0x50bu; }

/* The IR effects: they read "SampleTank 3.app.pak" of the user. */
static inline int ui_fx3_needs_pak(uint32_t id) { return id == 0x509u || id == 0x50au || id == 0x4f6u; }

/* Effects that read tables in the user's vpa. */
static inline int ui_fx3_reads_vpa(uint32_t id)
{
    return id == 0x4f3u || (id >= 0x4f6u && id <= 0x4fbu) || (id >= 0x4fdu && id <= 0x4ffu) ||
           (id >= 0x502u && id <= 0x504u) || id == 0x506u;
}

/* Stored value of a knob position 0..127: the last one is the full range. */
static inline float ui_fx3_raw(int v) { return v >= 127 ? 127.5f : (float)v; }

/* Labels of a choice knob ("a|b|c"), NULL for a continuous one. */
static inline const char *ui_fx3_labels(uint32_t id, int j)
{
    static const struct { uint16_t id; uint8_t j; const char *s; } k[] = {
        {0x4f3, 0, "Bypass|Clean|Crunch|Lead|Bass"}, {0x4f3, 7, "Bypass|1x12|2x12|4x12|1x15"},
        {0x4f6, 3, "Stop|Slow|Fast"}, {0x4fa, 7, "Off|Vibrato|Chorus"},
        {0x4fb, 1, "Off|Hi|Lo|Hi+Lo"}, {0x4fb, 4, "1|2|3|4|5"},
        {0x4fc, 0, "Sine|Triangle"}, {0x4fc, 4, "Mono|Stereo"},
        {0x4fe, 2, "Cho|Vib"}, {0x4ff, 0, "1|2"}, {0x500, 2, "Off|On"},
        {0x502, 1, "4|8|12|20|All"}, {0x503, 2, "Limit|Compress"},
        {0x504, 0, "1|2|3|4|5|6"},
        {0x505, 1, "20 Hz|30 Hz|60 Hz|100 Hz"},
        {0x505, 4, "3 KHz|4 KHz|5 KHz|8 KHz|10 KHz|12 KHz|16 KHz"}, {0x505, 6, "5 KHz|10 KHz|20 KHz"},
        {0x506, 7, "On|Off"},
        {0x509, 0, "Vocal Booth|Overheads|Mid Room|Far Room|Bright Church 1|Bright Church 2|Warm Church 1|"
                   "Warm Church 2|Warm Church 3|Amp Closet|Small Studio|Mid Studio|Large Studio|Hall|"
                   "Church|Concert Hall|Studio|Theater"},
        {0x50a, 0, "Piano D|Piano C5|Piano U3|Ac Gtr 1|Ac Gtr 2|Nylon Gtr 1|Nylon Gtr 2|Art Deco|Brandenburg|Piano 6"},
        {0x50a, 5, "Off|On"}, {0x50b, 1, "Off|On"},
    };
    size_t i;
    for (i = 0; i < sizeof k / sizeof k[0]; i++)
        if (k[i].id == id && k[i].j == j) return k[i].s;
    return NULL;
}

/* Text of continuous knob j; raw: the knob values of the slot (at least 8).
 * Returns the length, -1 when the effect or knob is not one of these. */
static inline int ui_fx3_text(uint32_t id, int j, const float *raw, char *buf, int len)
{
    const double v = raw[j] >= 127.0f ? 1.0 : raw[j] > 0.0f ? raw[j] / 128.0 : 0.0;
    double x = 10.0 * v;
    const char *u = "";
    if (!ui_fx3_is(id) || j < 0) return -1;
    switch (id) {
    case 0x4f7: case 0x4f8: case 0x4f9: case 0x4fa: case 0x4fb:   /* amps: the cabinet in % (0.2.9) */
        if (j == (id == 0x4f7 ? 6 : id <= 0x4f9 ? 7 : 8)) x = 100.0 * v, u = "%";
        break;
    case 0x4f5:                                              /* piano lid */
        if (j == 0) {
            x = 4100.0 * pow(20000.0 / 4100.0, v), u = "Hz";
            if (x > 19845.0) x = 19845.0;
        } else x = 30.0 * v - 15.0, u = "dB";
        break;
    case 0x4fc:                                              /* chorus */
        if (j == 1) x = 1.0 + 2.0 * v, u = "Hz";
        else if (j == 2) x = 100.0 * v, u = "%";
        else x = 3.4 + 9.1 * v, u = "Hz";
        break;
    case 0x4fd:                                              /* optical tremolo */
        if (j == 0) x = 9.5 * v * v + 0.5, u = "Hz";
        else x = 100.0 * v, u = "%";
        break;
    case 0x4fe:                                              /* vibe */
        if (j == 0) x = 100.0 * v, u = "%";
        else x = 7.0 * v + 1.0, u = "Hz";
        break;
    case 0x4ff:                                              /* phaser: rate law of its mode */
        x = raw[0] >= 0.5f ? 9.20152664 * pow(v, 4.53840542) + 0.0484731011
                           : 13.4288759 * pow(v, 4.58942842) + 0.0711237565;
        u = "Hz";
        break;
    case 0x500:                                              /* flanger */
        if (j == 0) x = 6.24675512 * pow(v, 2.23460197) + 0.0425531901, u = "Hz";
        else if (j == 1) x = 0.488995633 * (0.1 + 10.56 * v) + 0.498251582, u = "ms";
        break;
    case 0x502:                                              /* FET compressor */
        if (j == 0 || j == 4) {
            if (v <= 0.0) return snprintf(buf, (size_t)len, "Off");
            x = (j == 0 ? 80.0 : 50.0) * log10(v); u = "dB";
        } else if (j == 5) return snprintf(buf, (size_t)len, "-");
        else x = 6.0 * v + 1.0;
        break;
    case 0x503:                                              /* optical compressor */
        if (j == 3) return snprintf(buf, (size_t)len, "-");
        x = 100.0 * v;
        break;
    case 0x504:                                              /* tube limiter */
        if (j == 1) x = 20.0 * v - 20.0, u = "dB";
        else if (j == 3) x = 30.0 * v - 15.0, u = "dB";
        else if (j == 4) return snprintf(buf, (size_t)len, "-");
        break;
    case 0x506:                                              /* tape echo */
        if (j == 0) x = 30.0 * v - 15.0, u = "dB";
        else if (j <= 2) x = 913.0 * v + 26.0, u = "ms";
        else x = 100.0 * v, u = "%";
        break;
    case 0x507: case 0x508:                                  /* hall, plate */
        if (j <= 1) x = 100.0 * v, u = "%";
        else if (j == 2) {                                   /* the time depends on Size */
            double s = raw[6] >= 127.0f ? 1.0 : raw[6] / 128.0;
            x = (0.0004 * pow(5.0259, 6.0024 * v) + 7.92625e-5) * (9.0 * s + 1.0);
            u = "s";
            if (x < 1.0) x *= 1000.0, u = "ms";
        } else if (j == 3) x = 3.8 * v + 0.2, u = "x";
        else if (j == 4) x = 20.0 * pow(1000.0, v), u = "Hz";
        else if (j == 5) x = 24.0 * v, u = "dB";
        else x = 36.0 * v + 4.0, u = "m";
        break;
    case 0x509:                                              /* convolution */
        if (j == 2) x = 20.0 * pow(15.0, v), u = "Hz";
        else if (j == 3) x = 1000.0 * pow(20.0, v), u = "Hz";
        else if (j == 4) x = 200.0 * v - 100.0, u = "%";
        else x = 100.0 * v, u = "%";
        break;
    case 0x50a: x = 100.0 * v; u = "%"; break;
    case 0x50b: x = 200.0 * v; u = "%"; break;
    default: break;                                          /* amps, pedals, EQ: 0..10 */
    }
    return ui_fmt_num(buf, len, x, u);
}

#endif
