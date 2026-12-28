/* sp_edit_fx.h - SamplePanzer, FX page of the editor (P3-L5).
 *
 * The FX page edits the insert slots of the played preset: effect type,
 * switch and knobs per slot. Edits are kept as overrides of the preset's
 * own slots (sp_preset_t.slots are never written) and are tied to one
 * preset identity (hash of its .sth/.stip paths): loading another preset
 * drops them.
 *
 * fx_type value: 0 = PRESET (slot as loaded), 1 = NONE (slot emptied),
 * 2.. = registry entry (sp_fx_registry) index + 2 [INFERE].
 */
#ifndef SP_EDIT_FX_H
#define SP_EDIT_FX_H

#include "sp_fx_chain.h"
#include "sp_preset.h"

#define SP_FXE_SLOTS SP_STH_SLOTS     /* slots shown by the page ("fxs" 0..4) */

typedef struct {
    int type;                         /* fx_type value, 0 = preset */
    int on;                           /* -1 = as loaded, else 0/1 */
    unsigned mask;                    /* bit i: raw[i] edited */
    float raw[SP_SLOT_KNOBS];
    int sync;                         /* BPM SYNC: -1 = as loaded, else 0/1 */
    uint32_t div;                     /* divisions of the user (ui_fxsync.h mode bits), 0 = none */
} sp_fxo_t;

typedef struct {
    uint32_t ident;                   /* preset the overrides belong to */
    sp_fxo_t s[SP_FXE_SLOTS];
} sp_fxedit_t;

void sp_fxedit_clear(sp_fxedit_t *f);
int sp_fxedit_any(const sp_fxedit_t *f);
/* Identity of a preset (0 for NULL). */
uint32_t sp_fxedit_ident(const sp_preset_t *p);
/* Slots of p with the overrides applied when they belong to p; returns the
 * slot count. out has SP_MAX_SLOTS entries. */
int sp_fxedit_slots(const sp_fxedit_t *f, const sp_preset_t *p, sp_fx_slot_t *out);

/* Number of fx_type values and the name of one. */
int sp_fxedit_type_count(void);
const char *sp_fxedit_type_name(int type);
/* fx_type value (shared menu, 1..N) of a live effect, 0 = none or not in the menu. */
int sp_fxedit_type_value(uint32_t id, uint32_t mode);
uint32_t sp_fxedit_menu_id(uint32_t ui_id);
/* Set the type of a slot: the slot's knobs go back to the type's defaults. */
void sp_fxedit_set_type(sp_fxedit_t *f, int slot, int type);

/* Save / load one slot override as a short text ("t,o,mask,r0..r7,sync"). */
int sp_fxedit_save(const sp_fxedit_t *f, int slot, char *buf, int len);
void sp_fxedit_load(sp_fxedit_t *f, int slot, const char *text);

/* Effects that follow the tempo when their slot has BPM SYNC (mode bit 0). */
int sp_fxedit_has_tempo(uint32_t id);
/* Delay D. Time with BPM SYNC is a division (ui_keys.h): knob <-> raw. */
int sp_fxedit_div_knob(const sp_fx_inst_t *in, int i);
/* Choices of a knob (divisions of a synced one too) and the one in force,
 * -1 = continuous; stored value of a choice. */
int sp_fxedit_choice(const sp_fx_inst_t *in, int i, float bpm, int *n);
float sp_fxedit_choice_raw(const sp_fx_inst_t *in, int i, int x);
/* Choice knobs (delay mode, filter mode, models ..): stored value of a knob
 * position 0..127 and knob position of a stored value; other knobs unchanged. */
float sp_fxedit_knob_raw(const sp_fx_inst_t *in, int i, int v);
int sp_fxedit_raw_knob(const sp_fx_inst_t *in, int i, float raw);

/* Parameter shown on page knob i (0-based), as the original orders them:
 * Reverb and Reverb Delay show Time, Color, Density, Size, Dry/Wet. */
int sp_fxedit_vis(const sp_fx_inst_t *in, int i);

/* Knob name / value text of knob i of a live slot; 0 = nothing to show. */
int sp_fxedit_pname(const sp_fx_chain_t *c, int slot, int i, char *buf, int len);
int sp_fxedit_pdisplay(const sp_fx_chain_t *c, int slot, int i, float bpm, char *buf, int len);

#endif /* SP_EDIT_FX_H */
