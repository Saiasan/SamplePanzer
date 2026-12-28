/* sp_fx_chain.h - effect slots of a preset and the effect registry.
 *
 * Input: the fx slots of a loaded preset (sp_preset.h, owned by L1, ABI 1):
 * sp_preset_t.slots[0..nslots-1]. The chain resolves each slot to an effect
 * id, creates the effect when SamplePanzer implements it, keeps the
 * live parameter table (raw/128 with slew, _primitives.md section 7) and
 * runs the slots in order on an interleaved stereo float buffer.
 *
 * Slot resolution (sp_fx_resolve_id):
 *  - effect_id other than SP_FX_ID_EMPTY / SP_FX_ID_UNSET: that id;
 *  - .stip slot (reg_type >= 0): type -> id table (sp_fx_id_from_reg),
 *    type 7 also sets mode bit 2, index >= 34 = ignored (empty);
 *  - .sth slot 0 with effect_id 0: EQ/COMP, id 0x4b1 (eqcomp.md 1, 3);
 *  - otherwise: empty.
 * A slot whose id is not implemented, or excluded by sp_fx_available()
 * (sp_fx_avail.h: CSR 0x4ef), is bypassed and labelled
 * SP_FX_UNAVAILABLE_LABEL. A switched-off slot keeps its effect and knobs.
 *
 * Threading: sp_fx_chain_load/free/set_rate allocate and must not run on the
 * audio thread nor concurrently with sp_fx_chain_process. The usual pattern
 * is to load a second chain on the loader thread and swap pointers at a block
 * boundary. set_param/set_on/set_bpm/process are real-time safe and must be
 * called from the audio thread (or serialized with it).
 *
 * Wiring (L1 / L3): after the voices of a part are summed into a float
 * stereo buffer lr[2*frames] (full scale 1.0), call
 *     sp_fx_chain_process(&chain, lr, frames);
 * then convert to int16 with clipping. Any frames value is accepted; the
 * chain splits it into SP_FX_BLOCK (64) frame blocks itself.
 */
#ifndef SP_FX_CHAIN_H
#define SP_FX_CHAIN_H

#include <stdint.h>

#include "sp_dsp.h"
#include "sp_fx.h"
#include "sp_fx_avail.h"
#include "sp_preset.h"

#define SP_FX_ID_EQCOMP 0x4b1u
#define SP_FX_ID_UNKNOWN 0xfffffffeu   /* slot used, id not resolvable */

enum {
    SP_FX_SLOT_EMPTY = 0,        /* no effect in the slot */
    SP_FX_SLOT_ACTIVE = 1,       /* effect running */
    SP_FX_SLOT_OFF = 2,          /* effect present, switched off (bypass) */
    SP_FX_SLOT_UNAVAILABLE = 3   /* effect not provided: bypass + label */
};

typedef struct {
    int state;                   /* SP_FX_SLOT_* */
    uint32_t id;                 /* resolved effect id */
    uint32_t mode;               /* slot mode word */
    int on;                      /* switch as loaded / set */
    int need_reset;              /* reset before the next processed block */
    unsigned job;                /* effect being made elsewhere (sp_fx_chain_update), 0 = none */
    const sp_fx_vt *vt;          /* NULL unless the effect exists */
    void *st;                    /* effect state, NULL unless created */
    int nparams;
    sp_param_t prm[SP_FX_MAX_PARAMS];
    float raw[SP_FX_MAX_PARAMS]; /* last raw values (display) */
    float mw[SP_FX_MAX_PARAMS];  /* mod wheel amounts, knob units (0 = none) */
    const char *label;           /* name, SP_FX_UNAVAILABLE_LABEL or "" */
} sp_fx_inst_t;

typedef struct {
    float fs;
    float spb;                   /* samples per beat */
    int nslots;
    float wheel;                 /* mod wheel cc1 / 127 - 1, -1 at rest */
    sp_fx_inst_t slot[SP_MAX_SLOTS];
} sp_fx_chain_t;

/* Empty chain at rate fs, 120 BPM. */
void sp_fx_chain_init(sp_fx_chain_t *c, float fs);
/* Replace the slots (frees the previous effects). Not real-time. Raw values
 * are applied without slew. Returns the number of active effects. */
int sp_fx_chain_load(sp_fx_chain_t *c, const sp_fx_slot_t *slots, int nslots);
/* Effect change while the chain plays: making an effect takes up to 16 ms, too
 * long for a control call the audio may wait for. sp_fx_chain_update brings
 * the slots to the given ones without making anything: a slot whose effect
 * stays goes on playing, any other is described at once (displays) and passes
 * the sound through until sp_fx_chain_adopt gives it the effect made by
 * sp_fx_job_make on another thread. job[i].seq = 0: nothing to make. The
 * effects taken out are in old[], for the caller to destroy. Returns the
 * number of effects to make. */
typedef struct {
    unsigned seq;
    const sp_fx_vt *vt;
    float fs, spb;
    uint32_t mode;
    int nparams;
    float p[SP_FX_MAX_PARAMS];
} sp_fx_job_t;
typedef struct {
    const sp_fx_vt *vt;
    void *st;
} sp_fx_old_t;
int sp_fx_chain_update(sp_fx_chain_t *c, const sp_fx_slot_t *slots, int nslots, unsigned *seq,
                       sp_fx_job_t job[SP_MAX_SLOTS], sp_fx_old_t old[SP_MAX_SLOTS]);
void *sp_fx_job_make(const sp_fx_job_t *j);
/* Real-time. 1 = taken, 0 = the slot no longer waits for seq. */
int sp_fx_chain_adopt(sp_fx_chain_t *c, int slot, unsigned seq, void *st, float spb);
/* Free every effect; the chain becomes empty. */
void sp_fx_chain_free(sp_fx_chain_t *c);
/* New sample rate: setup + reset of every effect. Not real-time. */
void sp_fx_chain_set_rate(sp_fx_chain_t *c, float fs);
/* Host tempo, samples per beat = fs*60/bpm. */
void sp_fx_chain_set_bpm(sp_fx_chain_t *c, float bpm);
/* Knob edit, raw 0..127.5; the value slews toward it. */
void sp_fx_chain_set_param(sp_fx_chain_t *c, int slot, int idx, float raw);
/* Mod wheel 0..127 (negative: none received, read as 0). Each knob with a
 * mod wheel amount plays raw + mw (cc1 / 127 - 1), limited to 0..127.5. */
void sp_fx_chain_set_wheel(sp_fx_chain_t *c, int cc1);
/* Switch a slot on or off (an effect switched on starts from reset). */
void sp_fx_chain_set_on(sp_fx_chain_t *c, int slot, int on);
/* Clear the audio state of every effect (all notes off, transport). */
void sp_fx_chain_reset(sp_fx_chain_t *c);
/* Run the slots in order, in place, lr interleaved stereo. */
void sp_fx_chain_process(sp_fx_chain_t *c, float *lr, int frames);

/* SP_FX_SLOT_* of a slot (EMPTY when out of range). */
int sp_fx_chain_slot_state(const sp_fx_chain_t *c, int slot);
/* Display label: effect name, SP_FX_UNAVAILABLE_LABEL, or "" when empty. */
const char *sp_fx_chain_label(const sp_fx_chain_t *c, int slot);

/* Registry. */
const sp_fx_reg_t *sp_fx_registry(int *count);
const sp_fx_reg_t *sp_fx_lookup(uint32_t id);
/* .stip slot type (0..33) -> effect id (engine_stip.md 10.1);
 * SP_FX_ID_EMPTY for "no effect" and for an index outside 0..33 (ignored). */
uint32_t sp_fx_id_from_reg(int slot_index, int32_t reg_type);
/* Mode word of a .stip slot: type 7 (Envelope Filter) sets bit 2. */
uint32_t sp_fx_stip_mode(int32_t reg_type, uint32_t mode);
/* Effect id of a preset slot (see the rules above); SP_FX_ID_EMPTY = none. */
uint32_t sp_fx_resolve_id(const sp_fx_slot_t *s, int slot_index);

#endif
