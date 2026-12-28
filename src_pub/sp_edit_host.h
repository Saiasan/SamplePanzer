/* sp_edit_host.h - SamplePanzer, editor host glue (P3-L5).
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
#include "ui_knobstep.h"
#include "ui_keys.h"
#include "fmt_region.h"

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
    int worker;                 /* a thread calls sp_editor_make: effects are made there */
    int busy;                   /* a sound asked for is not in play yet (kept while a state waits) */
} sp_play_t;

#define SP_ED_OLD 32

/* An effect made by the worker, on its way to the render. own (atomic):
 * 0 empty, 1 full, 2 held by the worker, 3 held by the render. */
typedef struct {
    int own;
    unsigned seq;
    const sp_fx_vt *vt;
    void *st;
    float spb;
} sp_fx_made_t;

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
    /* effect changes made off the audio path (sp_editor_make) */
    unsigned seq;
    sp_fx_job_t job[SP_MAX_SLOTS];   /* control lock: effects to make (seq != 0) */
    sp_fx_old_t old[SP_ED_OLD];      /* control lock: effects taken out, to destroy */
    int nold;
    sp_fx_made_t made[SP_MAX_SLOTS];
    float fs;
    int macro[UI_MACROS];       /* knob values: CC12..15 for ST2, the 8 macros of ST3 */
    int macro_hold;             /* restored macros wait for their preset */
    int await;                  /* 0.2.9.3: state restored, sounds still load: what ends meanwhile adopts nothing */
    int macro_old;              /* they come from a state older than 0.2.9 (4 values) */
    /* ST3 macros, control lock: instrument (serial) and knobs its regions were
     * last read for, effects they gave */
    unsigned mac_of;
    int mac_done[UI_MACROS];
    int mac_keep;               /* restored: the effects are in the state */
    fmt_fx_t mfx[FMT_FX_SLOTS];
    ui_knobstep_t ks;           /* choice knob being turned */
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
/* Worker thread, without the control lock (lock / unlock take it for the
 * mailbox only): destroys the effects taken out and makes the new ones. */
void sp_editor_make(sp_editor_t *ed, void (*lock)(void *), void (*unlock)(void *), void *ctx);
/* Render side, before each block: puts the effects just made in play. */
void sp_editor_adopt(sp_editor_t *ed, sp_fx_chain_t *live);
/* Render side, in place of sp_voices_set_preset when p goes in play. */
void sp_editor_swapped(sp_editor_t *ed, sp_voices_t *voices, const sp_preset_t *p);

/* Control side, after prepare(): views up to date, keys follow a newly
 * played preset. Returns 1 when displays changed (host bumps its rev). */
int sp_editor_sync(sp_editor_t *ed, const sp_play_t *pl, const sp_kvio_t *kv);
/* A key set by the host (already stored in kv). Returns -1 when the key is
 * not the editor's, 1 when displays changed, else 0. */
int sp_editor_set(sp_editor_t *ed, const sp_play_t *pl, const sp_kvio_t *kv, const char *key, const char *val);
/* Worker, 0.2.9: when the macro knobs of ST3 preset p (one reference held)
 * have moved, its regions are read again without the lock, then the effect
 * knobs they drive follow. io gives the host's store and what is played,
 * under the lock. 1 = displays changed. */
int sp_editor_macros(sp_editor_t *ed, const sp_preset_t *p, void (*lock)(void *), void (*unlock)(void *),
                     void (*io)(void *, sp_kvio_t *, sp_play_t *), void *ctx);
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
