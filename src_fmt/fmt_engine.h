/* fmt_engine.h - region engine: plays an fmt_inst_t (SF2 / SFZ) (0.2.x).
 *
 * Written from the public format specifications (SoundFont 2.04, SFZ v1
 * opcode reference); no code from another sampler. Separate from the voice
 * engines of the original instruments: those are not touched, only the
 * stereo output of this engine is mixed into the part bus by the caller.
 *
 * Model: every note-on scans all regions; each matching region starts one
 * voice (layers, velocity splits, round robin, random, keyswitches). A voice
 * = sample reader (4-point cubic interpolation, loops), 3 DAHDSR envelopes
 * (amplitude, filter, pitch), 3 triangle LFOs, one filter, pan. Modulation
 * is computed every FMT_CTRL frames, the amplitude is ramped per frame.
 *
 * Samples are decoded to float in RAM at load time when they fit in the
 * byte budget. Otherwise the engine streams: every sample keeps the same
 * number of first frames in RAM (head, whole chunks), each voice owns
 * FMT_STRM_SLOTS buffers of FMT_STRM_CHUNK frames that fmt_engine_stream()
 * fills from disk along the playback path (loops followed, release tail of a
 * held sustain loop prefetched). Frames the stream has not delivered in time
 * play as silence and are counted (fmt_engine_underruns).
 * Threads: one audio thread (note / cc / render calls: no allocation, no
 * I/O, no lock) and one stream thread (fmt_engine_stream, file I/O). Load,
 * unload and destroy: neither of the two running.
 */
#ifndef FMT_ENGINE_H
#define FMT_ENGINE_H

#include <stddef.h>
#include "fmt_region.h"

#define FMT_CTRL 32               /* frames per modulation update */
#define FMT_MAX_VOICES 128
#define FMT_STRM_SLOTS 8          /* stream buffers per voice */
#define FMT_STRM_CHUNK 4096       /* frames per stream buffer */

typedef struct fmt_engine fmt_engine_t;

/* rate = output sample rate (Hz); voices = polyphony (1..FMT_MAX_VOICES). */
fmt_engine_t *fmt_engine_create(float rate, int voices);
void fmt_engine_destroy(fmt_engine_t *e);

/* Decodes the samples used by the regions of 'in' (the engine keeps the
 * pointer: 'in' must outlive the engine or the next load). ram_max = byte
 * budget of the decoded samples and stream buffers (0 = no limit). Above the
 * budget the engine streams (voices x FMT_STRM_SLOTS x FMT_STRM_CHUNK x 2 x 4
 * bytes of buffers, the rest shared out as heads). Returns FMT_OK, or
 * FMT_ERR_MEM when malloc fails or the budget cannot hold the buffers plus one
 * chunk per sample (nothing loaded).
 * Samples MISSING / BAD / unreadable are skipped: their regions are silent.
 * report (optional) receives a one-line summary. */
int fmt_engine_load(fmt_engine_t *e, const fmt_inst_t *in, size_t ram_max, char *report, size_t report_len);
void fmt_engine_unload(fmt_engine_t *e);
size_t fmt_engine_ram(const fmt_engine_t *e);      /* bytes of decoded samples */

/* MIDI-like controls. ch = 1..16, key 0..127, vel 1..127 (0 = note off),
 * bend -8192..8191 (range +/- 200 cents, SFZ / SF2 default). */
void fmt_engine_note_on(fmt_engine_t *e, int ch, int key, int vel);
void fmt_engine_note_off(fmt_engine_t *e, int ch, int key);
void fmt_engine_cc(fmt_engine_t *e, int ch, int cc, int val);  /* 1 mod wheel, 64 sustain, 120/123 all off */
void fmt_engine_bend(fmt_engine_t *e, int ch, int bend);
void fmt_engine_pressure(fmt_engine_t *e, int ch, int val);   /* channel pressure 0..127 */
void fmt_engine_all_off(fmt_engine_t *e, int hard);              /* hard: silence now */
/* seeds the random generator (lorand/hirand); fixed seed at create */
void fmt_engine_seed(fmt_engine_t *e, uint32_t seed);

/* Reader of all the regions of in (SYNTH engine: 1 RESAMP, 2 PS/TS, 3 STRETCH,
 * 0 nothing to do). Loader thread, after fmt_engine_load, before the first note.
 * Samples that stream from the disk stay resampled. */
void fmt_engine_set_reader(fmt_engine_t *e, fmt_inst_t *in, int reader);

/* Tempo ratio of the PS/TS and STRETCH readers (1 = the sample's own
 * speed), applied from the next block. Audio thread. */
void fmt_engine_set_tempo(fmt_engine_t *e, float ratio);
/* Host tempo in BPM for the tempo-synced LFO2 (0 = none: 60 BPM). */
void fmt_engine_set_bpm(fmt_engine_t *e, float bpm);

/* Renders n frames, ADDED to l / r. */
void fmt_engine_render(fmt_engine_t *e, float *l, float *r, int n);
int  fmt_engine_active(const fmt_engine_t *e);                   /* playing voices */

/* Stream thread, streaming mode: reads the chunks the voices need next.
 * Call every few ms (the buffers hold ~0.5 s ahead at the original pitch).
 * Returns the chunks read (0 = nothing to do, or not streaming). */
int fmt_engine_stream(fmt_engine_t *e);
int fmt_engine_streaming(const fmt_engine_t *e);
/* pct (optional, owned by the caller): fmt_engine_load stores there the share
 * of samples read so far, 0..100, for a loading indicator read by another thread. */
void fmt_engine_set_progress(fmt_engine_t *e, int *pct);
uint64_t fmt_engine_underruns(const fmt_engine_t *e);

/* SYNTH page edits (0.2.5), the same knobs as for the original instruments,
 * applied on top of the regions: offsets, 0 / 1 = as loaded. The laws are
 * port choices [INFERE], the ones of src/st_edit.h where they make sense.
 * Pitch, level, filter amounts and LFOs act on playing voices; envelope
 * times, sustain, LFO1 shape / free run and the voice mode act from the
 * next note. Velocity, envelope 2 and LFO sources are bipolar like the
 * matrix sources (envelope 2 as 0 at rest .. 1 at peak). */
typedef struct {
    float cents;                  /* transpose + fine */
    float db;                     /* volume */
    float cut_oct;                /* cutoff offset (octaves) */
    int   res_n;                  /* resonance knob steps (ui_res_edit) */
    int   ftype, slope;           /* 0 region; 1 LP 2 BP 3 HP; 1 6 dB 2 12 dB 3 24 dB */
    int   f3, s3;                 /* 0.2.6 type (src_ui/ui_filter3.h UI_F3_*), slope 1..4 = 6..24 dB; 0 = above */
    float env_mul[2][4];          /* amp / mod envelope: attack hold decay release factor */
    float env_sus[2];             /* sustain offset, share of the range (amp: 1 = 96 dB) */
    int   lfo_shape;              /* -1 region, else FMT_LFO1_* */
    float lfo_rate_mul;
    int lfo_depth_n;                     /* LFO1 depth knob steps (ui_depth_edit) */
    int lfo_delay_n;                     /* LFO1 delay knob steps (ui_delay_edit) */
    float lfo_sync_hz;            /* LFO1 BPM SYNC rate, 0 = off */
    float lfo_phase_add;                 /* 0.2.6: cycles added to LFO1Phase */
    int lfo_fade_n;                      /* LFO1Fade knob steps (ui_fade_edit) */
    int   lfo_free;               /* -1 region, 0 off, 1 random start phase */
    /* amounts added: octaves of cutoff, semitones, dB, Q, pan share */
    float e2_cut, e2_pitch, bend, v_db, v_cut, v_pitch, v_e2sus_db, v_lfo_db, v_res;
    float l1_db, l1_pitch, l1_cut, l2_db, l2_pitch, l2_cut, l2_pan;
    int   lfo2_shape;             /* -1 region */
    float lfo2_rate_mul, lfo2_depth_add, lfo2_sync_hz;
    int   mode;                   /* -1 region, 0 poly, 1 mono, 2 legato */
    int   gl_prop;                /* legato glide time proportional to the interval */
    float ptime_mul, pcurve;      /* glide time factor, glide exponent (1 = region) */
} fmt_edit_t;

/* UI values of the SYNTH page (params.json units), in this order. */
enum {
    FMT_UI_TRANSPOSE, FMT_UI_FINE, FMT_UI_VOLUME, FMT_UI_CUTOFF, FMT_UI_RESO, FMT_UI_FTYPE, FMT_UI_SLOPE,
    FMT_UI_AA, FMT_UI_AH, FMT_UI_AD, FMT_UI_AS, FMT_UI_AR, FMT_UI_MA, FMT_UI_MH, FMT_UI_MD, FMT_UI_MS, FMT_UI_MR,
    FMT_UI_LSHAPE, FMT_UI_LRATE, FMT_UI_LDEPTH, FMT_UI_LDELAY, FMT_UI_LFREE,
    FMT_UI_E2FILT, FMT_UI_E2PITCH, FMT_UI_BENDER, FMT_UI_VAMP, FMT_UI_VFILT, FMT_UI_VPITCH, FMT_UI_VE2S,
    FMT_UI_VLFO, FMT_UI_VRES, FMT_UI_L1LEVEL, FMT_UI_L1PITCH, FMT_UI_L1FILT,
    FMT_UI_L2LEVEL, FMT_UI_L2PITCH, FMT_UI_L2FILT, FMT_UI_L2PAN, FMT_UI_L2SHAPE, FMT_UI_L2RATE, FMT_UI_L2DEPTH,
    FMT_UI_VMODE, FMT_UI_PTIME, FMT_UI_PCURVE,
    FMT_UI_L1SYNC_HZ, FMT_UI_L2SYNC_HZ,   /* BPM SYNC rates computed by the caller, 0 = off */
    FMT_UI_FTYPE3, FMT_UI_SLOPE3,         /* 0.2.6 filter type popup, slope 6..24 dB */
    FMT_UI_LPHASE, FMT_UI_LFADE,          /* 0.2.6 LFO1 phase (degrees), fade (ui_fade_edit) */
    FMT_UI_N
};
void fmt_edit_neutral(fmt_edit_t *x);
void fmt_edit_from_ui(fmt_edit_t *x, const float *ui);
/* ST3 macros (0.2.9): the regions read again for values 0..1. Worker thread,
 * one at a time; the render takes them at its next block, held notes too
 * (their envelopes keep what they started with). 0 = done. */
int fmt_engine_refold(fmt_engine_t *e, const float mac[8]);
/* Audio thread (the struct is copied). */
void fmt_engine_set_edit(fmt_engine_t *e, const fmt_edit_t *x);

/* 0.2.6: level per instrument format (dB, added to every voice before the
 * inserts), format from the file name of the instrument loaded */
enum { FMT_KIND_ST3, FMT_KIND_SF2, FMT_KIND_SFZ, FMT_KIND_N };
#define FMT_GAIN_ST3_DEF 7.0f    /* ST3 at the level of the same ST2 sounds (median of 9 pianos) */
int fmt_engine_kind_of(const char *path);
int fmt_engine_kind(const fmt_engine_t *e);
void fmt_engine_set_gain(fmt_engine_t *e, int kind, float db);   /* audio thread or before load */

/* 0.2.6: values of the loaded instrument shown by the SYNTH page, read from
 * the region of key 60 / velocity 100 (else the first region). Call after
 * fmt_engine_load, before playing (the caller keeps the copy). */
typedef struct {
    int   ok;
    float env[2][5];              /* amp, mod: attack hold decay (s), sustain [-1, 0] (1 = 96 dB), release (s) */
    float cutoff, q;              /* Hz with the static matrix part (0 = no filter), Q */
    int   lfo_shape, lfo_free;    /* FMT_LFO1_*, random start phase */
    float lfo_rate, lfo_sync;     /* Hz (0 = off), cycles per bar (0 = free) */
    float lfo_depth, lfo_delay, lfo_phase, lfo_fade;   /* 0..1, s, cycles, s */
    float l1_db, l1_pitch, l1_cut;                     /* LFO1 amounts: dB, semitones, octaves */
    int   lfo2_shape;
    float lfo2_rate, lfo2_sync, lfo2_depth;            /* Hz (0 = off), cycles per bar, 0..1 */
    float l2_db, l2_pitch, l2_cut, l2_pan;             /* LFO2 amounts: dB, semitones, octaves, pan share */
} fmt_base_t;
void fmt_engine_base(const fmt_engine_t *e, fmt_base_t *b);
/* Text of SYNTH page value FMT_UI_<idx> for that instrument with the UI
 * values u (params.json units, FMT_UI_* order); -1 when the caller keeps its
 * own text (BPM SYNC divisions, keys without an instrument value). */
/* LFO amount of the instrument as shown: dB, semitones, octaves */
float fmt_edit_amount(const fmt_base_t *b, int idx);
int fmt_edit_display(const fmt_base_t *b, const float *u, int idx, char *buf, int len);
/* Edited envelope env (0 amp, 1 mod) as attack hold decay (s), sustain
 * [-1, 0], release (s), for the envelope picture. */
void fmt_base_env(const fmt_base_t *b, const float *u, int env, float out[5]);

#endif
