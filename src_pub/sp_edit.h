/* sp_edit.h - SamplePanzer, preset editor (lot P3-L5).
 *
 * Clean-room: handoff/specs_pub/engine_edit.md (edit laws 2-7) and the voice
 * model of sp_voice.h. Every law marked [INFERE] is a port decision.
 *
 * Model
 *   The editor never writes into a loaded preset (it is shared with the
 *   library). It builds an edited "view": a shallow copy of the preset whose
 *   layers and modulation records are private copies, the header words
 *   changed by the laws of engine_edit.md 2 and the standard knobs of 3
 *   appended as mode-0 entries. Zones (PCM) stay shared with the source, so
 *   the view is only valid while the source preset is held.
 *   With every edit at 0 there is no view (NULL): the original words are
 *   played as they are (engine_edit.md 7).
 *
 * Threads: none. sp_edit_view allocates and is called on the control side
 * (or by the render fallback, as the insert chain already is).
 */
#ifndef SP_EDIT_H
#define SP_EDIT_H

#include "sp_preset.h"

/* Edit keys (params.json keys, same names). */
enum {
    SP_ED_TRANSPOSE, SP_ED_FINE, SP_ED_VOLUME, SP_ED_PAN,
    SP_ED_CUTOFF, SP_ED_RESO, SP_ED_FTYPE, SP_ED_SLOPE,
    SP_ED_AMP_A, SP_ED_AMP_H, SP_ED_AMP_D, SP_ED_AMP_S, SP_ED_AMP_R,
    SP_ED_MOD_A, SP_ED_MOD_H, SP_ED_MOD_D, SP_ED_MOD_S, SP_ED_MOD_R,
    SP_ED_LFO_SHAPE, SP_ED_LFO_RATE, SP_ED_LFO_DEPTH, SP_ED_LFO_DELAY, SP_ED_LFO_FREE,
    /* standard knobs (engine_edit.md 3) */
    SP_ED_ENV2_FILTER, SP_ED_ENV2_PITCH, SP_ED_BENDER,
    SP_ED_VEL_AMP, SP_ED_VEL_FILTER, SP_ED_VEL_PITCH, SP_ED_VEL_ENV2S, SP_ED_VEL_LFO, SP_ED_VEL_RES,
    SP_ED_LFO_LEVEL, SP_ED_LFO_PITCH, SP_ED_LFO_FILTER,
    SP_ED_LFO2_LEVEL, SP_ED_LFO2_PITCH, SP_ED_LFO2_FILTER, SP_ED_LFO2_PAN,
    /* stored only, no field in the public model (engine_edit.md 4) */
    SP_ED_VMODE, SP_ED_PTIME, SP_ED_PCURVE, SP_ED_LFO2_SHAPE, SP_ED_LFO2_RATE, SP_ED_LFO2_DEPTH,
    /* note filter (engine_edit.md 5), applied to MIDI */
    SP_ED_PART_TRANSP, SP_ED_KEY_LO, SP_ED_KEY_HI, SP_ED_VEL_LO, SP_ED_VEL_HI,
    /* BPM SYNC switches (0 off, 1 on): the rate knob of that LFO picks a
     * division (src_ui/ui_keys.h); LFO 1 then runs from the host tempo,
     * LFO 2 is stored only like its other fields */
    SP_ED_LFO_SYNC, SP_ED_LFO2_SYNC,
    /* 0.2.6: filter type popup (src_ui/ui_filter3.h) and slope 6..24 dB;
     * an SP sound plays the nearest family, 18 dB as 24 dB */
    SP_ED_FTYPE3, SP_ED_SLOPE3,
    /* 0.2.6: LFO 1 phase (degrees) and fade (octave law), region engine
     * sounds only (an SP sound has neither) */
    SP_ED_LFO_PHASE, SP_ED_LFO_FADE,
    /* 0.2.8: cutoff knob as a frequency, position + 64, 0 = none
     * (src_ui/ui_fmt.h ui_cut_steps); replaces SP_ED_CUTOFF, still read from
     * older projects */
    SP_ED_CUT3,
    SP_ED_COUNT
};

/* What a change asks the host layer to do. */
#define SP_EDF_VIEW  1    /* rebuild the edited view */
#define SP_EDF_NOTE  2    /* note filter changed */

typedef struct {
    float v[SP_ED_COUNT];
    float bpm;                  /* host tempo for LFO BPM SYNC, 0 = none (kept by sp_edit_clear) */
} sp_edit_t;

/* Index of an edit key, -1 when key is not one. */
int sp_edit_index(const char *key);
/* Key of an index (NULL out of range). */
const char *sp_edit_key(int idx);
/* All edits to 0. */
void sp_edit_clear(sp_edit_t *e);
/* Set one edit from its text value (clamped to its range); returns
 * SP_EDF_* flags of what changed, 0 when nothing did. */
int sp_edit_set(sp_edit_t *e, int idx, const char *val);
/* Host tempo; returns SP_EDF_VIEW when the view must follow it. */
int sp_edit_set_bpm(sp_edit_t *e, float bpm);
/* 1 when some edit needs a view. */
int sp_edit_has_view(const sp_edit_t *e);

/* Edited view of src, or NULL (no edit, no source, or out of memory: the
 * source is then played unedited). Free with sp_edit_view_free. */
sp_preset_t *sp_edit_view(const sp_edit_t *e, const sp_preset_t *src);
void sp_edit_view_free(sp_preset_t *view);

/* Display text of edit idx for preset p (the played view or the source; may
 * be NULL). Returns the length written, 0 to let the host show the value. */
float sp_edit_amount(const sp_preset_t *p, int idx);   /* LFO amount of the preset as shown */
int sp_edit_display(const sp_edit_t *e, int idx, const sp_preset_t *p, char *buf, int len);

/* Note filter (engine_edit.md 5) [INFERE]: the incoming note must lie in
 * [key_lo, 127 + key_hi] and a note-on velocity in [1 + vel_lo, 127 + vel_hi];
 * the note is then moved by part_transp. Returns the note to play, or -1. */
int sp_edit_note(const sp_edit_t *e, int note, int vel, int is_on);

/* Envelope picture of layer 0 of p (64 columns, engine_edit.md 6) for keys
 * "envw_<a|m>_<h|l|d>_<01..64>": value 0..127 into *out. Returns 1 when key
 * is such a key (out = 0 without a preset), else 0. */
int sp_edit_envw(const sp_edit_t *e, const sp_preset_t *p, const char *key, int *out);

/* 0.2.6: region engine UI vector (FMT_UI_N floats, src_fmt/fmt_engine.h) of
 * the edits; bpm 0 leaves the synced rates at 0. ref_cut: cutoff
 * (Hz) shown for the sound without edits (fmt_base_t). */
void sp_edit_fmt_ui(const sp_edit_t *e, float bpm, float ref_cut, float *u);

/* 0.2.8: position -63..63 of the cutoff knob (20 Hz .. 20 kHz). */
int sp_edit_cut_knob(const sp_edit_t *e, const sp_preset_t *p);

/* 0.2.6: LFO 1 FREE RUN switch: 1 when the LFO runs free (edit, else the
 * preset). */
int sp_edit_lfo_free_on(const sp_edit_t *e, const sp_preset_t *p);

/* "mod_info" line for p. */
int sp_edit_mod_info(const sp_edit_t *e, const sp_preset_t *p, char *buf, int len);

#endif /* SP_EDIT_H */
