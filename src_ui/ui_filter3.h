/* SYNTH filter type and slope of the ST3 editor (0.2.6), shared by both
 * editions: the "ftype3" popup (PRESET + the 17 types of the ST3 filter
 * menu) and the "slope3" knob (PRESET, 6, 12, 18, 24 dB).
 *
 * The region engine (src_fmt) plays every type (fmt_engine.c fmt_ftype3);
 * an ST2 sound has a low / band / high pass of 1, 2 or 4 poles only, so it
 * plays the nearest family and 18 dB plays 24 dB (ui_f3_st2_*). These
 * headers only name and map: no DSP here. */
#ifndef UI_FILTER3_H
#define UI_FILTER3_H

enum {
    UI_F3_PRESET, UI_F3_OFF,
    UI_F3_VCF_LP, UI_F3_VCF_HP, UI_F3_VCF_BP,
    UI_F3_ML_LP, UI_F3_ML_HP, UI_F3_ML_BP,
    UI_F3_PEAK, UI_F3_NOTCH, UI_F3_FORMANT, UI_F3_PHASER,
    UI_F3_O_LP, UI_F3_O_HP, UI_F3_O_BP, UI_F3_O_NOTCH,
    UI_F3_C_LP, UI_F3_R_LP,
    UI_F3_N
};

static const char *const UI_F3_NAMES[UI_F3_N] = {
    "PRESET", "Off",
    "VCF Low Pass", "VCF High Pass", "VCF Band Pass",
    "M Ladder Low Pass", "M Ladder High Pass", "M Ladder Band Pass",
    "Ladder Peak", "Ladder Notch", "Formant", "Phaser",
    "O-Type Low Pass", "O-Type High Pass", "O-Type Band Pass", "O-Type Notch",
    "C-Type Low Pass", "R-Type Low Pass"
};

enum { UI_S3_PRESET, UI_S3_6, UI_S3_12, UI_S3_18, UI_S3_24, UI_S3_N };
static const char *const UI_S3_NAMES[UI_S3_N] = { "PRESET", "6 dB", "12 dB", "18 dB", "24 dB" };

static inline int ui_f3_clamp(int t) { return t < 0 ? 0 : t >= UI_F3_N ? UI_F3_N - 1 : t; }
static inline int ui_s3_clamp(int s) { return s < 0 ? 0 : s >= UI_S3_N ? UI_S3_N - 1 : s; }

/* family of a type: 1 low pass, 2 band pass, 3 high pass, 0 other (notch,
 * phaser) or none */
static inline int ui_f3_family(int t)
{
    switch (t) {
    case UI_F3_VCF_LP: case UI_F3_ML_LP: case UI_F3_O_LP: case UI_F3_C_LP: case UI_F3_R_LP: return 1;
    case UI_F3_VCF_BP: case UI_F3_ML_BP: case UI_F3_O_BP: case UI_F3_PEAK: case UI_F3_FORMANT: return 2;
    case UI_F3_VCF_HP: case UI_F3_ML_HP: case UI_F3_O_HP: return 3;
    default: return 0;
    }
}

/* 1 when the slope acts on the type (0.2.8): the page shows "-" otherwise */
static inline int ui_f3_has_slope(int t)
{
    switch (t) {
    case UI_F3_OFF: case UI_F3_PEAK: case UI_F3_NOTCH: case UI_F3_FORMANT: case UI_F3_PHASER: case UI_F3_O_NOTCH: return 0;
    default: return 1;
    }
}

/* ST2 record word 0x58 (0 LPF, 1 BPF, 2 HPF) for a type, -1 = the preset's
 * (PRESET, Off, and the types an ST2 sound has no family for) */
static inline int ui_f3_st2_type(int t)
{
    int f = ui_f3_family(t);
    return f ? f - 1 : -1;
}

/* ST2 record word 0x5c (poles 1, 2, 4) for a slope, 0 = the preset's */
static inline unsigned ui_s3_st2_topo(int s)
{
    static const unsigned topo[UI_S3_N] = { 0, 1, 2, 4, 4 };
    return topo[ui_s3_clamp(s)];
}

#endif
