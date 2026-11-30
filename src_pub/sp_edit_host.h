/* sp_edit_host.h - SamplePanzer public edition, editor host glue (P3-L5).
 *
 * Ties the preset editor (sp_edit.h) and the FX page (sp_edit_fx.h) to the
 * host layer of sp_engine.c:
 *   - edited views of the played and of the next preset, rebuilt on the
 *     control side when an edit changes, handed to the voices;
 *   - FX page keys (fxs, fx_type, fx_on, fxon_N, fx_ppage, fx_pN) applied to
 *     the live insert chain and kept as overrides of the played preset;
 *   - macro knobs (macro_a..d -> CC12..15), note filter, part level and
 *     part pan (output gain, ramped per block);
 *   - display keys of all of the above.
 *
 * Threads: same rule as sp_engine.c. Everything except sp_editor_swapped,
 * sp_editor_midi and sp_editor_output runs in control calls (set/get),
 * which the framework serializes with the render.
 */
#ifndef SP_EDIT_HOST_H
#define SP_EDIT_HOST_H

#include "sp_edit.h"
#include "sp_edit_fx.h"
#include "sp_voice.h"

#include <stdint.h>

/* Access to the host's key/value store. */
typedef struct {
    void *ctx;
    const char *(*get)(void *ctx, const char *key);       /* NULL = absent */
    void (*set)(void *ctx, const char *key, const char *val);
} sp_kvio_t;

/* What the host plays (pointers owned by the host). */
typedef struct {
    sp_voices_t *voices;
    sp_fx_chain_t *chain;       /* live chain of cur */
    sp_fx_chain_t *spare;       /* chain of next while next != NULL */
    sp_preset_t *cur, *next;
    float bpm;
} sp_play_t;

typedef struct {
    sp_edit_t edit;
    unsigned rev;               /* bumped on every edit needing a view */
    unsigned cur_rev, next_rev;
    sp_preset_t *cur_view;      /* edited view of cur, NULL = cur as is */
    sp_preset_t *next_view;     /* edited view of next_src */
    const sp_preset_t *next_src;
    sp_preset_t *dead[4];       /* atomic: views retired by the render, freed by sp_editor_reap */
    sp_fxedit_t fxe;            /* FX overrides */
    uint32_t seen;              /* ident of the last cur the keys follow */
    sp_fx_chain_t *tmp;         /* scratch chain for FX type changes */
    float fs;
    int macro[SP_MACROS];       /* knob values sent as CC12..15 */
    int macro_hold;             /* restored macros wait for their preset */
    int note_map[128];          /* input note -> played note, -1 = none */
    int vcurve;                 /* atomic: VELOCITY CURVE 0..5 (ui_vel_curve), set by the engine */
    float level_g, bal_l, bal_r;
    float gl, gr;               /* gains reached at the last block end */
    /* Views that left play on the control side (knob edits): the render
     * may still read one during the block in progress, so each is freed
     * only once two more render calls have ended (rblk, atomic, counted by
     * sp_editor_rendered). */
    sp_preset_t *grave[16];
    unsigned grave_blk[16];
    unsigned rblk;
} sp_editor_t;

int sp_editor_init(sp_editor_t *ed, float fs);
/* Off the audio path: frees the views sp_editor_swapped retired. */
void sp_editor_reap(sp_editor_t *ed);
void sp_editor_free(sp_editor_t *ed);

/* Control side: build the chain of p into spare (in place of
 * sp_fx_chain_load) and the edited view of p. The render fallback may call
 * it too (it allocates, as the chain load already does). */
void sp_editor_load_next(sp_editor_t *ed, sp_fx_chain_t *spare, const sp_preset_t *p, float bpm);
/* Render side, in place of sp_voices_set_preset when p goes in play. */
void sp_editor_swapped(sp_editor_t *ed, sp_voices_t *voices, const sp_preset_t *p);

/* Control side, after prepare(): views up to date, keys follow a newly
 * played preset. Returns 1 when displays changed (host bumps its rev). */
int sp_editor_sync(sp_editor_t *ed, const sp_play_t *pl, const sp_kvio_t *kv);
/* A key set by the host (already stored in kv). Returns -1 when the key is
 * not the editor's, 1 when displays changed, else 0. */
int sp_editor_set(sp_editor_t *ed, const sp_play_t *pl, const sp_kvio_t *kv, const char *key, const char *val);
/* Host tempo for the LFO BPM SYNC edit (the views follow it). */
void sp_editor_set_bpm(sp_editor_t *ed, const sp_play_t *pl, float bpm);
/* After a "state" restore into kv. */
void sp_editor_state(sp_editor_t *ed, const sp_play_t *pl, const sp_kvio_t *kv);
/* Display / live keys. Returns -1 when the key is not the editor's, else
 * the length written (0 = let the host show the value). */
int sp_editor_get(sp_editor_t *ed, const sp_play_t *pl, const sp_kvio_t *kv, const char *key, char *buf, int len);

/* Note filter on one MIDI message: returns the message to play (msg or
 * tmp), or NULL to drop it. */
const uint8_t *sp_editor_midi(sp_editor_t *ed, const uint8_t *msg, int len, uint8_t tmp[3]);
/* Part level and pan on the rendered block (interleaved stereo). */
void sp_editor_output(sp_editor_t *ed, float *lr, int frames);
/* Render side, at the end of each render call (see grave). */
void sp_editor_rendered(sp_editor_t *ed);

#endif /* SP_EDIT_HOST_H */
