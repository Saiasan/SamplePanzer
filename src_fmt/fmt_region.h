/* fmt_region.h - common region model of the SF2 and SFZ readers (0.2.x).
 *
 * Written from the public format specifications only: SoundFont 2.04
 * (sfspec24) and the SFZ opcode reference (sfzformat.com). Shared by both
 * editions, independent of the sample engine of the original instruments:
 * the readers fill an fmt_inst_t, the region engine plays it.
 *
 * Units: times in seconds, pitch in cents, levels in dB, pan -100..100,
 * percentages 0..100, frequencies in Hz. A region describes one sample
 * played on a key/velocity range, with its envelopes, filter and LFOs.
 * SF2 zones are converted at load time (preset + instrument generators
 * added, units converted), so the engine sees one model for both formats.
 */
#ifndef FMT_REGION_H
#define FMT_REGION_H

#include <stdint.h>
#include "st3_voice.h"
#include <stdio.h>

#define FMT_PATH 1024
#define FMT_NAME 64

enum { FMT_OK = 0, FMT_ERR_OPEN = -1, FMT_ERR_FORMAT = -2, FMT_ERR_MEM = -3, FMT_ERR_RANGE = -4 };

/* ---- samples ------------------------------------------------------------- */

/* sample encodings read by fmt_sample_read() */
enum {
    FMT_ENC_NONE = 0,
    FMT_ENC_U8,          /* WAV 8 bits, unsigned */
    FMT_ENC_S8,          /* AIFF 8 bits, signed */
    FMT_ENC_S16LE, FMT_ENC_S16BE,
    FMT_ENC_S24LE, FMT_ENC_S24BE,
    FMT_ENC_S32LE, FMT_ENC_S32BE,
    FMT_ENC_F32LE, FMT_ENC_F32BE,
    FMT_ENC_F64LE, FMT_ENC_F64BE,
    FMT_ENC_SF2          /* SF2 smpl 16 bits, plus the sm24 low byte when present */
};

enum { FMT_SMP_UNREAD = 0, FMT_SMP_OK = 1, FMT_SMP_MISSING = 2, FMT_SMP_BAD = 3 };

/* voice waveshaper curves */
#define FMT_WS_NONE      0
#define FMT_WS_HARDCLIP1 1   /* clip at +-0.5 */
#define FMT_WS_HARDCLIP2 2   /* clip at +-1 */
#define FMT_WS_SOFTSYM   3   /* soft knee, symmetric */
#define FMT_WS_SOFTASYM  4   /* soft knee, asymmetric */
#define FMT_WS_RECTIFY1  5   /* half wave */
#define FMT_WS_RECTIFY2  6   /* full wave */
#define FMT_WS_SQUARE    7   /* x*x */
/* stage order: A = amplifier (gain, pan), F = filter, W = waveshaper */
#define FMT_WSP_AF  0
#define FMT_WSP_AFW 1
#define FMT_WSP_AWF 2
#define FMT_WSP_WAF 3
#define FMT_WSP_FA  4
#define FMT_WSP_WFA 5
#define FMT_WSP_FAW 6
#define FMT_WSP_FWA 7

typedef struct {
    char    *path;        /* audio file (WAV/AIFF) or the .sf2 itself */
    int      status;      /* FMT_SMP_* */
    int      enc;         /* FMT_ENC_* */
    int      ch;          /* 1 or 2 (SF2: always 1, stereo = two linked regions) */
    uint32_t rate;        /* Hz */
    uint32_t frames;      /* frames in the file (SF2: frames of this sample) */
    uint64_t data_off;    /* byte offset of frame 0 */
    uint64_t data24_off;  /* SF2 sm24: byte offset of frame 0 in sm24, 0 = none */
    int64_t  loop_start;  /* loop of the file (WAV smpl / AIFF INST / SF2 shdr), -1 = none */
    int64_t  loop_end;    /* last frame of the loop + 1 */
    int      root;        /* root key of the file, -1 = none (SFZ ignores it) */
    float    tune;        /* cents (SF2 pitch correction) */
    uint64_t base, size;  /* audio file stored at [base, base + size) of path
                           * (ST3 .pak); size 0 = the whole file */
} fmt_sample_t;

/* ---- regions ------------------------------------------------------------- */

enum { FMT_LFO1_TRI = 0, FMT_LFO1_SQUARE, FMT_LFO1_SAW, FMT_LFO1_SINE, FMT_LFO1_RANDOM };
/* ST3 modulation matrix: connections, sources and curves of st3_voice.h */
#define FMT_FM_MAX 8
typedef st3v_conn_t fmt_fm_t;
#define FMT_ACC_MAX 4
#define FMT_ACC_VEL (-2)            /* acc[].cc: the note velocity */

enum { FMT_LOOP_DEFAULT = -1, FMT_LOOP_NONE = 0, FMT_LOOP_ONE_SHOT, FMT_LOOP_CONTINUOUS, FMT_LOOP_SUSTAIN };
enum { FMT_TRIG_ATTACK = 0, FMT_TRIG_RELEASE, FMT_TRIG_FIRST, FMT_TRIG_LEGATO };
enum { FMT_OFF_FAST = 0, FMT_OFF_NORMAL };
enum { FMT_VEL_SFZ = 0,   /* gain = (vel/127)^2 scaled by amp_veltrack */
       FMT_VEL_SF2 };     /* SF2 default modulator: concave curve, 96 dB */
enum {
    FMT_FIL_LPF_2P = 0, FMT_FIL_LPF_1P, FMT_FIL_HPF_1P, FMT_FIL_HPF_2P,
    FMT_FIL_BPF_2P, FMT_FIL_BRF_2P,
    /* played by st3_voice.c */
    FMT_FIL_LPF_4P, FMT_FIL_HPF_4P, FMT_FIL_BPF_4P,
    FMT_FIL_LPF_3P, FMT_FIL_HPF_3P, FMT_FIL_BPF_3P,
    FMT_FIL_LPF_1S, FMT_FIL_HPF_1S
};
/* DAHDSR envelope. eg[0] amplitude, eg[1] filter (SFZ fileg, SF2 modEnv,
 * which also drives the pitch), eg[2] pitch (SFZ pitcheg). */
typedef struct {
    float delay, start, attack, hold, decay, sustain, release; /* s; start, sustain in % */
    float hold_key, decay_key;    /* SF2 keynumTo*: timecents per key from key 60 */
    float to_pitch;               /* cents at full level */
    float to_cutoff;              /* cents at full level */
} fmt_eg_t;

/* LFO, triangle. lfo[0] amplitude (SFZ amplfo, SF2 modLFO, which drives the
 * three destinations), lfo[1] filter (SFZ fillfo), lfo[2] pitch (SFZ
 * pitchlfo, SF2 vibLFO). */
typedef struct {
    float delay, fade, freq;      /* s, s, Hz; freq 0 = off */
    float to_pitch;               /* cents */
    float to_cutoff;              /* cents */
    float to_volume;              /* dB */
    float cc1_pitch;              /* extra cents at mod wheel 127 (SF2 default modulator) */
} fmt_lfo_t;

typedef struct {
    int   sample;                 /* index in fmt_inst_t.smp */
    int   muted;                  /* 1: silent with the macros as they are, not played (ST3, 0.2.9) */
    /* mapping */
    int   lokey, hikey, lovel, hivel;
    int   lochan, hichan;         /* 1..16 */
    float lorand, hirand;         /* 0..1 */
    int   seq_length, seq_position;
    int   seq_key;                /* 1: round robin counter per note number (ST3), not per region */
    int   rr_grp, rr_n, rr_idx, rr_rand; /* ST3 oscillator round robin: shared counter rr_grp (-1 none),
                                          rr_n takes, this region plays take rr_idx; rr_rand: random */
    int   sw_lokey, sw_hikey, sw_last, sw_down, sw_up, sw_previous, sw_default; /* -1 = none */
    int   trigger;                /* FMT_TRIG_* */
    float rt_decay;               /* dB/s, release trigger */
    int64_t group, off_by;        /* 0 = none */
    int   elem;                   /* ST3 element index (0 for SFZ / SF2); modes for the first FMT_ELEMS */
    int   off_mode;               /* FMT_OFF_* */
    /* pitch */
    int   pitch_keycenter;
    float pitch_keytrack;         /* cents per key */
    int   transpose;              /* keys */
    float tune;                   /* cents */
    int   fixed_key;              /* SF2 keynum generator, -1 = none */
    int   fixed_vel;              /* SF2 velocity generator, -1 = none */
    /* amplitude */
    float volume;                 /* dB */
    float pan;                    /* -100..100 */
    float amp_veltrack;           /* % */
    int   vel_curve;              /* FMT_VEL_* */
    float amp_keytrack;           /* dB per key */
    int   amp_keycenter;
    /* sample playback */
    int64_t offset, end;          /* frames; end = last frame played, -1 = sample end */
    int   loop_mode;              /* FMT_LOOP_*, DEFAULT = from the sample */
    int64_t loop_start, loop_end; /* frames, loop_end = last frame of the loop; -1 = from the sample */
    /* filter */
    int   fil_type;               /* FMT_FIL_* */
    float cutoff;                 /* Hz, 0 = no filter */
    float resonance;              /* dB */
    float fil_keytrack;           /* cents per key */
    int   fil_keycenter;
    float fil_veltrack;           /* cents at velocity 127 */
    fmt_eg_t  eg[3];
    fmt_lfo_t lfo[3];
    /* voice waveshaper: FMT_WS_* curve, FMT_WSP_* stage order */
    int   ws_shape, ws_patch;
    /* ST3 filter model: vcf 0 = fil_type above, else the ST3V_* kind of vm */
    int   vcf;
    st3v_fmodel_t vm;
    /* time stretch / pitch shift reader: psts 0 resample, 1 PS/TS, 2 STRETCH
     * (pitch map psts_map FMT_PMAP_*). rd_base: Stretch, Grain, HarmPres,
     * Formant as st3v_reader(), rd[k] adds to rd_base[rd_dst[k]] each block */
    int   psts, psts_map;
    float rd_base[4];
    int   rd_n;
    fmt_fm_t rd[FMT_FM_MAX];
    unsigned char rd_dst[FMT_FM_MAX];
    /* ST3 envelopes: attack, hold, decay (s), sustain [-1, 0], release (s) */
    float env2[5], env1[5];
    int   lfo1_shape, lfo1_sym;   /* FMT_LFO1_*, symmetric: v * 2 + 1 */
    int   lfo1_inv, lfo1_free;    /* invert (saw: -p, others: phase + 1/2), random start phase */
    float lfo1_rate, lfo1_depth, lfo1_phase, lfo1_fade;   /* Hz, 0..1, cycles, s */
    /* ST3 matrix connections, summed each block (st3v_sum). Cutoff, in
     * octaves; fm_oct: fixed part */
    int   fm_n;
    fmt_fm_t fm[FMT_FM_MAX];
    float fm_oct;
    /* amplitude, dB (st3v_vca_gain); va_db: fixed part */
    int   va_n;
    fmt_fm_t va[FMT_FM_MAX];
    float va_db, vca_base;
    /* oscillator level, dB */
    int   lv_n;
    fmt_fm_t lv[FMT_FM_MAX];
    /* balance of the two oscillators (st3v_balance_gain) */
    int   bl_n, bl_osc;
    fmt_fm_t bl[FMT_FM_MAX];
    float bl_b0;
    /* ST3 region: no eg[0] envelope, the gain is the matrix alone and the
     * voice ends when envelope 1 is back at rest */
    int   st3_amp;
    /* pan, 0..1 scale (pan moves by 200 * sum) */
    int   pa_n;
    fmt_fm_t pa[FMT_FM_MAX];
    /* pitch, cents; an ST3 region bends only by these connections */
    int   pf_n;
    fmt_fm_t pf[FMT_FM_MAX];
    /* LFO1 tempo sync: cycles per bar, 0 = lfo1_rate */
    float lfo1_sync;
    /* resonance, raw 0..40: rq_base + sum */
    int   rq_n;
    fmt_fm_t rq[FMT_FM_MAX];
    float rq_base;
    /* sample start, seconds, evaluated at note on (st3v_start_frame): the
     * voice is not played when it is past the sample end */
    int   ss_n, ss_grid;
    fmt_fm_t ss[FMT_FM_MAX];
    float ss_base;
    /* ST3 articulation weights at note on, multiplied (st3v_zone_gain of the
     * value of CC 'cc', -1 until a message is received; FMT_ACC_VEL: note
     * velocity). Below 1e-4 the region is not played. */
    int   acc_n;
    struct { int cc, lo, hi, flo, fhi; } acc[FMT_ACC_MAX];
    /* envelope settings (env1 then env2): at note on each value is multiplied
     * by 10^(et_st[d] + sum of the et[k] with et_dst[k] == d) */
    int   et_n;
    float et_st[10];
    fmt_fm_t et[FMT_FM_MAX];
    unsigned char et_dst[FMT_FM_MAX];
} fmt_region_t;

/* ---- insert effects (ST3) ------------------------------------------------ */

/* One insert effect slot read from a SampleTank 3 instrument, already in the
 * knob layout of the shared effect chain: id = effect id (0x4b1..0x4ee),
 * raw = knob values 0..127.5 in the order of the effect's parameters (the
 * Plate / Hall Reverb Size-Level swap of the preset files already done). */
#define FMT_FX_SLOTS  5
#define FMT_ELEMS     64          /* ST3 elements with their own voice mode and LFO2 */
#define FMT_FX_KNOBS  8
#define FMT_MACROS    8
typedef struct {
    uint32_t id;                  /* 0 = empty slot */
    int      on;                  /* 0 = bypassed */
    uint32_t mode;                /* slot mode word: bit 0 = BPM sync */
    float    raw[FMT_FX_KNOBS];
    float    mw[FMT_FX_KNOBS];    /* mod wheel: knob = raw + mw (cc1 / 127 - 1), limited to 0..127.5 */
} fmt_fx_t;

/* ---- instrument ---------------------------------------------------------- */

typedef struct {
    char name[FMT_NAME];
    char path[FMT_PATH];          /* .sfz or .sf2 file */
    fmt_region_t *rg;
    int nrg, caprg;
    fmt_sample_t *smp;
    int nsmp, capsmp;
    fmt_fx_t fx[FMT_FX_SLOTS];    /* ST3 insert effects; nfx = 0 for SFZ / SF2 */
    int nfx;
    /* ST3 loop tempo written in the file name ("... 80 bpm"), 0 = none: the
     * PS/TS and STRETCH readers follow host / loop_bpm when synced */
    float loop_bpm;
    /* voice assignment per ST3 element: 0 poly, 1 mono (retrigger), 2 legato
     * (glide, no retrigger), 3 legato with a glide time per octave */
    int   mono_mode[FMT_ELEMS];
    float porta_ms[FMT_ELEMS];    /* glide time */
    float porta_curve[FMT_ELEMS]; /* glide shape: exponent of the time fraction */
    /* ST3 LFO2 per element: matrix source shared by the voices of the element,
     * (2 v + 1) * depth, v in [-1, 0]; it runs while the element plays */
    int   lfo2_shape[FMT_ELEMS];  /* FMT_LFO1_* */
    float lfo2_rate[FMT_ELEMS], lfo2_depth[FMT_ELEMS], lfo2_phase[FMT_ELEMS];  /* Hz, 0..1, cycles */
    /* tempo sync: > 0 = cycles per bar (n of "BPMn", x 1.5 triplet, x 2/3
     * dotted); the rate is then lfo2_sync * BPM / 240 Hz */
    float lfo2_sync[FMT_ELEMS];
    /* ST3 macros 1..8 (0.2.9): values of the instrument 0..1, their words;
     * nmac = 0 for SFZ / SF2. st3: what fmt_st3_refold() reads again */
    int   nmac;
    unsigned serial;              /* another one for each instrument read, never 0 */
    float mac[FMT_MACROS];
    char  mac_name[FMT_MACROS][32], mac_desc[FMT_MACROS][64];
    void *st3;
    void (*st3_free)(void *);
    int  (*st3_refold)(const void *in, const float mac[FMT_MACROS], fmt_region_t *to);   /* fmt_st3_refold */
    int   reader;                 /* SYNTH engine (0.2.9.1): 0 of the instrument, 1 RESAMP, 2 PS/TS, 3 STRETCH */
    /* parse report: unknown opcodes / generators are ignored and counted */
    int nunknown;                 /* occurrences */
    char unknown[512];            /* first distinct names, space separated */
    int nwarn;                    /* other problems (bad values, missing includes) */
    char warn[256];               /* first warning */
} fmt_inst_t;

/* SF2 preset list entry */
typedef struct {
    char name[21];
    int bank, program;
    int index;                    /* index in the phdr list (for fmt_sf2_load) */
} fmt_sf2_preset_t;

void fmt_inst_init(fmt_inst_t *in);
void fmt_inst_free(fmt_inst_t *in);
void fmt_region_defaults(fmt_region_t *r);   /* SFZ defaults */
/* The region played with the reader chosen on the SYNTH page: 0 leaves its own */
void fmt_region_reader(fmt_region_t *r, int reader);
void fmt_region_limits(fmt_region_t *r);     /* SFZ / SF2: values out of any use held to sane bounds */

/* SFZ: whole instrument. Sample headers are read (fmt_sample_open) so that
 * missing or unreadable files are reported; no audio is loaded. */
int fmt_sfz_load(fmt_inst_t *in, const char *path);

/* SF2: list of presets (malloc'd, sorted by bank then program). */
int fmt_sf2_presets(const char *path, fmt_sf2_preset_t **out, int *n);
/* SF2: one preset (index in the phdr list) as regions. */
int fmt_sf2_load(fmt_inst_t *in, const char *path, int preset);
/* SampleTank 3 instrument (.st3i). The key is read from a copy of
 * "SampleTank 3.vpa" in a parent folder. */
int fmt_st3_load(fmt_inst_t *in, const char *path);
/* The regions and the effects of a loaded .st3i for other macro values. to:
 * in->nrg regions, same order and samples as in->rg. Worker thread; -1 when
 * the instrument has no macros. */
int fmt_st3_refold(const void *in, const float mac[FMT_MACROS], fmt_region_t *to);
int fmt_st3_fx(const fmt_inst_t *in, const float mac[FMT_MACROS], fmt_fx_t fx[FMT_FX_SLOTS]);
/* Path of that vpa once a key was found (0), else -1. */
int fmt_st3_vpa(char *out, size_t n);
/* Where fmt_st3_vpa() looks before any .st3i was read: dir (the library
 * folder) and the folders above it, the path kept in the file memo from an
 * earlier session (memo = "" : none), then two levels of folders below dir. */
void fmt_st3_vpa_hint(const char *dir, const char *memo);
/* n f32 at offset off of that file into out, when their FNV-1a hash is hash;
 * in another version of the file they are found by their content (off and hash
 * then only name the table). 0 = done. Reads the disk: never on the audio thread. */
int fmt_st3_vpa_f32(long off, unsigned hash, float *out, int n);
/* 1 when the last fmt_st3_vpa_f32 found no vpa, else 0. Any thread. */
int fmt_st3_vpa_state(void);

/* Entry `name` (e.g. "FX/ST4/Hall.wav") of the "SampleTank 3.app.pak" next to
 * that vpa, decrypted: 0 and a malloc'd buffer of *len bytes (free() it), -1
 * when unavailable. Worker thread only. */
int fmt_st3_app_file(const char *name, uint8_t **out, size_t *len);
/* Result of the last fmt_st3_app_file: 0 read (or never asked), 1 no
 * vpa (or no key in it), 2 the .app.pak is missing, 3 it has no such entry. Any thread. */
int fmt_st3_app_state(void);

/* Sample header of an audio file (WAV, AIFF/AIFC): fills enc, ch, rate,
 * frames, data_off, loops and root. Sets status. */
int fmt_sample_open(fmt_sample_t *s);
/* Reads n frames from frame 'first' as interleaved floats (-1..1, s->ch
 * channels). f = an open handle on s->path (the caller keeps it, so that a
 * streaming reader reuses it). Returns frames read. */
int fmt_sample_read(const fmt_sample_t *s, FILE *f, uint32_t first, uint32_t n, float *out);

/* helpers shared by the readers */
int  fmt_note_number(const char *s, int *key);     /* "60", "c4", "c#4", "eb-1"; middle C = c4 = 60 */
int  fmt_add_sample(fmt_inst_t *in, const fmt_sample_t *s);
fmt_region_t *fmt_add_region(fmt_inst_t *in);
void fmt_unknown(fmt_inst_t *in, const char *name);
void fmt_warn(fmt_inst_t *in, const char *fmt, ...);
FILE *fmt_fopen(const char *path);                 /* fopen "rb", case-insensitive fallback on POSIX */

#endif
