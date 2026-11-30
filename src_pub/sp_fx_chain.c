/* sp_fx_chain.c - effect slots and registry (see sp_fx_chain.h).
 * Clean-room: handoff/specs_pub only (_primitives.md 7, engine_load.md 3.2,
 * engine_stip.md 4.1, eqcomp.md 1-3). */
/* The group tables are always served unless a build says otherwise. The
 * MPC build puts vst.json "defines" in the generated params.h, which this
 * file does not include: without this default every implemented effect
 * showed as unavailable on the device. Unit tests of lot L2 set it to 0. */
#ifndef SP_FX_GROUPS
#define SP_FX_GROUPS 1
#endif

#include "sp_fx_chain.h"

#include <stdlib.h>
#include <string.h>

/* ---- registry -----------------------------------------------------------
 * One line per effect id of specs_pub. vt NULL = not implemented yet: the
 * slot is bypassed and labelled "Effect unavailable".
 * Lots L6-L8: declare "extern const sp_fx_vt sp_fx_<name>;" below and put
 * &sp_fx_<name> in the vt column of its line. Nothing else changes.
 */
static const sp_fx_reg_t k_reg[] = {
    {0x4b1, "EQ/Comp", NULL},
    {0x4b2, "Distortion", NULL},
    {0x4b3, "Envelope Filter", NULL},
    {0x4b4, "Stereo Echo", NULL},
    {0x4b5, "Tremolo", NULL},
    {0x4b6, "Auto Pan", NULL},
    {0x4b7, "Phonograph", NULL},
    {0x4b8, "Slicer", NULL},
    {0x4b9, "Lo-Fi", NULL},
    {0x4ba, "Flanger", NULL},
    {0x4bb, "Stereo Chorus", NULL},
    {0x4bc, "AM Modulation", NULL},
    {0x4bd, "FM Modulation", NULL},
    {0x4c4, "Plate Reverb", NULL},
    {0x4c5, "Hall Reverb", NULL},
    {0x4c7, "Channel Strip", NULL},
    {0x4c8, "Multi Chorus", NULL},
    {0x4c9, "Room Reverb", NULL},
    {0x4ca, "Rotary Speaker", NULL},
    {0x4cb, "Wah-Wah", NULL},
    {0x4e2, "Envelope Flanger", NULL},
    {0x4e3, "Multi Filter", NULL},
    {0x4e4, "Tone Control", NULL},
    {0x4e5, "Cabinet", NULL},
    {0x4e6, "Spring Reverb", NULL},
    {0x4e7, "Parametric EQ", NULL},
    {0x4e8, "Pre Amp", NULL},
    {0x4e9, "Multiband Limiter", NULL},
    {0x4eb, "Compressor", NULL},
    {0x4ec, "Overdrive", NULL},
    {0x4ed, "Phaser", NULL},
    {0x4ee, "Crusher", NULL},
    {0x4ef, "CSR Plate", NULL},
#ifdef SP_FX_TEST_EXTRA_REG
    SP_FX_TEST_EXTRA_REG   /* unit tests only: extra entries */
#endif
};
#define NREG ((int)(sizeof k_reg / sizeof k_reg[0]))

#if SP_FX_GROUPS
/* Group hook (lot L3). Built with SP_FX_GROUPS (vst.json), the registry
 * served is a copy of k_reg where each NULL vt is replaced by the vt of the
 * same id found in the group tables of sp_fx_grp.h. The copy is filled
 * once, on first use (pthread_once), and never changes afterwards. An id
 * that sp_fx_available() rejects stays NULL. Without SP_FX_GROUPS (unit
 * tests of L2) k_reg is served as is. */
#include <pthread.h>

#include "sp_fx_avail.h"
#include "sp_fx_grp.h"

static sp_fx_reg_t k_reg_live[NREG];
static pthread_once_t k_reg_once = PTHREAD_ONCE_INIT;

static void reg_fill_from(const sp_fx_vt *const *grp)
{
    int i;
    for (; grp && *grp; grp++)
        for (i = 0; i < NREG; i++)
            if (k_reg_live[i].id == (*grp)->id && !k_reg_live[i].vt && sp_fx_available((*grp)->id))
                k_reg_live[i].vt = *grp;
}

static void reg_build(void)
{
    memcpy(k_reg_live, k_reg, sizeof k_reg_live);
    reg_fill_from(sp_fx_grp_mod);
    reg_fill_from(sp_fx_grp_filt);
    reg_fill_from(sp_fx_grp_rev);
}

static const sp_fx_reg_t *reg_table(void)
{
    pthread_once(&k_reg_once, reg_build);
    return k_reg_live;
}
#else
static const sp_fx_reg_t *reg_table(void)
{
    return k_reg;
}
#endif

const sp_fx_reg_t *sp_fx_registry(int *count)
{
    if (count) *count = NREG;
    return reg_table();
}

const sp_fx_reg_t *sp_fx_lookup(uint32_t id)
{
    const sp_fx_reg_t *r = reg_table();
    int i;
    for (i = 0; i < NREG; i++)
        if (r[i].id == id) return &r[i];
    return NULL;
}

/* .stip slot type -> effect id (engine_stip.md 10.1). Index 0 = no effect,
 * except slot 0 where type 0 is EQ/COMP (engine_stip.md 4.1). Types 6 and 7
 * both give 0x4b3; type 7 also sets bit 2 of the mode (sp_fx_stip_mode). */
#define SP_STIP_NTYPES 34
static const uint16_t k_stip_type[SP_STIP_NTYPES] = {
    0x000, 0x4c4, 0x4c9, 0x4c5, 0x4e6, 0x4b4, 0x4b3, 0x4b3,
    0x4e3, 0x4cb, 0x4bb, 0x4c8, 0x4ed, 0x4bc, 0x4bd, 0x4ba,
    0x4e2, 0x4b6, 0x4b5, 0x4ca, 0x4b9, 0x4b2, 0x4b7, 0x4ee,
    0x4ec, 0x4e8, 0x4e4, 0x4e5, 0x4e7, 0x4c7, 0x4eb, 0x4e9,
    0x4b8, 0x4ef,
};

uint32_t sp_fx_id_from_reg(int slot_index, int32_t reg_type)
{
    /* Index outside 0..33: slot ignored (degrade, no error). */
    if (reg_type < 0 || reg_type >= SP_STIP_NTYPES) return SP_FX_ID_EMPTY;
    if (reg_type == 0) return slot_index == 0 ? SP_FX_ID_EQCOMP : SP_FX_ID_EMPTY;
    return k_stip_type[reg_type];
}

uint32_t sp_fx_stip_mode(int32_t reg_type, uint32_t mode)
{
    return reg_type == 7 ? (mode | 4u) : mode;
}

uint32_t sp_fx_resolve_id(const sp_fx_slot_t *s, int slot_index)
{
    if (s->effect_id != SP_FX_ID_EMPTY && s->effect_id != SP_FX_ID_UNSET) return s->effect_id;
    if (s->reg_type >= 0) return sp_fx_id_from_reg(slot_index, s->reg_type);
    if (s->effect_id == SP_FX_ID_UNSET && slot_index == 0 && s->source == SP_SLOT_SRC_STH)
        return SP_FX_ID_EQCOMP;
    return SP_FX_ID_EMPTY;
}

/* ---- instances --------------------------------------------------------- */

static void inst_free(sp_fx_inst_t *in)
{
    if (in->st && in->vt && in->vt->destroy) in->vt->destroy(in->st);
    memset(in, 0, sizeof *in);
    in->label = "";
}

static void inst_push_all(sp_fx_inst_t *in)
{
    float p[SP_FX_MAX_PARAMS];
    int i;
    if (!in->st || !in->vt->set_params) return;
    for (i = 0; i < in->nparams; i++) {
        p[i] = in->prm[i].cur;
        in->prm[i].changed = 0;
    }
    in->vt->set_params(in->st, p, in->nparams ? (uint32_t)((1u << in->nparams) - 1u) : 0u);
}

/* Tempo seen by a slot: the host's with BPM SYNC (mode bit 0), else 120 BPM
 * (specs_pub/_primitives.md 7.4). */
static float slot_spb(const sp_fx_chain_t *c, const sp_fx_inst_t *in)
{
    return (in->mode & 1u) ? c->spb : sp_samples_per_beat(c->fs, 120.0f);
}

static void inst_setup(sp_fx_chain_t *c, sp_fx_inst_t *in)
{
    if (!in->st) return;
    if (in->vt->setup) in->vt->setup(in->st, c->fs, in->mode);
    if (in->vt->set_tempo) in->vt->set_tempo(in->st, slot_spb(c, in));
    if (in->vt->reset) in->vt->reset(in->st);
    inst_push_all(in);
    in->need_reset = 0;
}

static void inst_load(sp_fx_chain_t *c, sp_fx_inst_t *in, const sp_fx_slot_t *s, int index)
{
    const sp_fx_reg_t *reg;
    int i, nraw;
    memset(in, 0, sizeof *in);
    in->label = "";
    in->id = sp_fx_resolve_id(s, index);
    in->mode = s->reg_type >= 0 ? sp_fx_stip_mode(s->reg_type, s->mode) : s->mode;
    in->on = s->present != 0;
    if (in->id == SP_FX_ID_EMPTY) {
        in->state = SP_FX_SLOT_EMPTY;
        return;
    }
    reg = sp_fx_lookup(in->id);
    nraw = s->nraw < 0 ? 0 : (s->nraw > SP_SLOT_KNOBS ? SP_SLOT_KNOBS : s->nraw);
    for (i = 0; i < SP_FX_MAX_PARAMS; i++) in->raw[i] = i < nraw ? s->raw[i] : 64.0f;
    if (!reg || !reg->vt || !reg->vt->process || !reg->vt->create || !sp_fx_available(in->id)) {
        in->state = SP_FX_SLOT_UNAVAILABLE;
        in->label = SP_FX_UNAVAILABLE_LABEL;
        return;
    }
    in->vt = reg->vt;
    in->st = in->vt->create();
    if (!in->st) {
        in->vt = NULL;
        in->state = SP_FX_SLOT_UNAVAILABLE;
        in->label = SP_FX_UNAVAILABLE_LABEL;
        return;
    }
    in->label = in->vt->name ? in->vt->name : reg->name;
    in->nparams = in->vt->nparams > SP_FX_MAX_PARAMS ? SP_FX_MAX_PARAMS : in->vt->nparams;
    for (i = 0; i < in->nparams; i++) {
        float def = in->vt->def_raw ? in->vt->def_raw[i] : 64.0f;
        float slew = in->vt->slew ? in->vt->slew[i] : SP_DEFAULT_SLEW;
        /* the live table starts at the effect's default (specs _primitives.md 7:
           current value = default*0.0078125), the preset value is a target the
           smoother glides to (0.1.23) */
        sp_param_init(&in->prm[i], def, slew);
        if (i < nraw) sp_param_set_raw(&in->prm[i], s->raw[i]);
        else in->raw[i] = def;
    }
    in->state = in->on ? SP_FX_SLOT_ACTIVE : SP_FX_SLOT_OFF;
    inst_setup(c, in);
}

/* ---- chain ------------------------------------------------------------- */

void sp_fx_chain_init(sp_fx_chain_t *c, float fs)
{
    int i;
    memset(c, 0, sizeof *c);
    c->fs = fs > 0.0f ? fs : 44100.0f;
    c->spb = sp_samples_per_beat(c->fs, 120.0f);
    for (i = 0; i < SP_MAX_SLOTS; i++) c->slot[i].label = "";
}

void sp_fx_chain_free(sp_fx_chain_t *c)
{
    int i;
    for (i = 0; i < SP_MAX_SLOTS; i++) inst_free(&c->slot[i]);
    c->nslots = 0;
}

int sp_fx_chain_load(sp_fx_chain_t *c, const sp_fx_slot_t *slots, int nslots)
{
    int i, active = 0;
    sp_fx_chain_free(c);
    if (!slots || nslots < 0) nslots = 0;
    if (nslots > SP_MAX_SLOTS) nslots = SP_MAX_SLOTS;
    c->nslots = nslots;
    for (i = 0; i < nslots; i++) {
        inst_load(c, &c->slot[i], &slots[i], i);
        if (c->slot[i].state == SP_FX_SLOT_ACTIVE) active++;
    }
    return active;
}

void sp_fx_chain_set_rate(sp_fx_chain_t *c, float fs)
{
    int i;
    if (!(fs > 0.0f)) return;
    c->spb = c->spb * (fs / c->fs);
    c->fs = fs;
    for (i = 0; i < c->nslots; i++) inst_setup(c, &c->slot[i]);
}

void sp_fx_chain_set_bpm(sp_fx_chain_t *c, float bpm)
{
    int i;
    c->spb = sp_samples_per_beat(c->fs, bpm);
    for (i = 0; i < c->nslots; i++) {
        sp_fx_inst_t *in = &c->slot[i];
        if (in->st && in->vt->set_tempo && (in->mode & 1u)) in->vt->set_tempo(in->st, c->spb);
    }
}

void sp_fx_chain_set_param(sp_fx_chain_t *c, int slot, int idx, float raw)
{
    sp_fx_inst_t *in;
    if (slot < 0 || slot >= c->nslots || idx < 0 || idx >= SP_FX_MAX_PARAMS) return;
    in = &c->slot[slot];
    if (raw < 0.0f) raw = 0.0f;
    if (raw > 127.5f) raw = 127.5f;
    in->raw[idx] = raw;
    if (idx < in->nparams) sp_param_set_raw(&in->prm[idx], raw);
}

void sp_fx_chain_set_on(sp_fx_chain_t *c, int slot, int on)
{
    sp_fx_inst_t *in;
    if (slot < 0 || slot >= c->nslots) return;
    in = &c->slot[slot];
    on = on != 0;
    if (on && !in->on) in->need_reset = 1;
    in->on = on;
    if (in->state == SP_FX_SLOT_ACTIVE || in->state == SP_FX_SLOT_OFF)
        in->state = on ? SP_FX_SLOT_ACTIVE : SP_FX_SLOT_OFF;
}

void sp_fx_chain_reset(sp_fx_chain_t *c)
{
    int i;
    for (i = 0; i < c->nslots; i++) {
        sp_fx_inst_t *in = &c->slot[i];
        if (in->st && in->vt->reset) in->vt->reset(in->st);
        in->need_reset = 0;
    }
}

static void inst_block(sp_fx_inst_t *in, float *lr, int frames)
{
    float p[SP_FX_MAX_PARAMS];
    uint32_t changed = 0;
    int i;
    if (in->need_reset) {
        if (in->vt->reset) in->vt->reset(in->st);
        in->need_reset = 0;
    }
    for (i = 0; i < in->nparams; i++) {
        if (sp_param_tick(&in->prm[i], frames)) changed |= 1u << i;
        p[i] = in->prm[i].cur;
    }
    if (changed && in->vt->set_params) in->vt->set_params(in->st, p, changed);
    in->vt->process(in->st, lr, frames);
}

void sp_fx_chain_process(sp_fx_chain_t *c, float *lr, int frames)
{
    int done = 0, i;
    if (!c || !lr) return;
    while (done < frames) {
        int n = frames - done;
        if (n > SP_FX_BLOCK) n = SP_FX_BLOCK;
        for (i = 0; i < c->nslots; i++) {
            sp_fx_inst_t *in = &c->slot[i];
            if (in->state == SP_FX_SLOT_ACTIVE) inst_block(in, lr + 2 * done, n);
        }
        done += n;
    }
}

int sp_fx_chain_slot_state(const sp_fx_chain_t *c, int slot)
{
    if (!c || slot < 0 || slot >= c->nslots) return SP_FX_SLOT_EMPTY;
    return c->slot[slot].state;
}

const char *sp_fx_chain_label(const sp_fx_chain_t *c, int slot)
{
    if (!c || slot < 0 || slot >= c->nslots || !c->slot[slot].label) return "";
    return c->slot[slot].label;
}
