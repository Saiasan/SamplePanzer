/* sp_edit_host.c - SamplePanzer, editor host glue (P3-L5).
 *
 * Clean-room: handoff/specs_pub/engine_edit.md, sp_voice.h, sp_fx_chain.h.
 * See sp_edit_host.h.
 */
#include "sp_edit_host.h"
#include "fmt_region.h"
#include "ui_fxsync.h"
#include "fmt_engine.h"
#include "ui_pitchk.h"
#include "ui_fx3.h"
#include "ui_keys.h"

#include <math.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NPAGE_KNOBS 8

/* effect names read in capitals */
static const char *upper(const char *s, char *t, int len)
{
    int i;
    for (i = 0; s && s[i] && i < len - 1; i++) t[i] = (char)(s[i] >= 'a' && s[i] <= 'z' ? s[i] - 32 : s[i]);
    t[i] = 0;
    return t;
}

static const char *kv_get(const sp_kvio_t *kv, const char *key)
{
    const char *v = kv && kv->get ? kv->get(kv->ctx, key) : NULL;
    return v ? v : "";
}

static int kv_int(const sp_kvio_t *kv, const char *key, int def)
{
    const char *v = kv_get(kv, key);
    return v[0] ? (int)lrint(atof(v)) : def;
}

static void kv_put(const sp_kvio_t *kv, const char *key, const char *val)
{
    if (kv && kv->set) kv->set(kv->ctx, key, val);
}

static void kv_put_int(const sp_kvio_t *kv, const char *key, int v)
{
    char b[16];
    snprintf(b, sizeof b, "%d", v);
    kv_put(kv, key, b);
}

static int put(char *buf, int len, const char *text)
{
    int n = snprintf(buf, (size_t)len, "%s", text);
    return n < 0 ? 0 : (n < len ? n : len - 1);
}

static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

/* ---- life cycle ------------------------------------------------------ */

static void set_level(sp_editor_t *ed, const char *val);

int sp_editor_init(sp_editor_t *ed, float fs)
{
    int k;
    memset(ed, 0, sizeof *ed);
    ed->fs = fs;
    sp_edit_clear(&ed->edit);
    sp_fxedit_clear(&ed->fxe);
    ed->tmp = malloc(sizeof *ed->tmp);
    if (!ed->tmp) return -1;
    sp_fx_chain_init(ed->tmp, fs);
    for (k = 0; k < UI_MACROS; k++) ed->macro[k] = 64;
    for (k = 0; k < 128; k++) ed->note_map[k] = -1;
    ed->vcurve = UI_VCURVE_NORMAL;
    ed->bal_l = ed->bal_r = 1.0f;
    set_level(ed, "100");               /* default part level */
    ed->gl = ed->bal_l * ed->level_g;
    ed->gr = ed->bal_r * ed->level_g;
    return 0;
}

/* Render side: a view leaves play; it is freed later by sp_editor_reap.
 * One swap retires at most two views and every build reaps first, so a free
 * slot is always there; the free in place is a guard only. */
static void retire(sp_editor_t *ed, sp_preset_t *v)
{
    int i;
    if (!v) return;
    for (i = 0; i < 4; i++) {
        sp_preset_t *z = NULL;
        if (__atomic_compare_exchange_n(&ed->dead[i], &z, v, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    }
    sp_edit_view_free(v);
}

void sp_editor_reap(sp_editor_t *ed)
{
    int i;
    for (i = 0; i < 4; i++) sp_edit_view_free(__atomic_exchange_n(&ed->dead[i], NULL, __ATOMIC_ACQ_REL));
}

void sp_editor_rendered(sp_editor_t *ed)
{
    __atomic_add_fetch(&ed->rblk, 1u, __ATOMIC_ACQ_REL);
}

/* Control side: frees the buried views the render can no longer hold
 * (all = 1: every one, no render running). */
static void dig(sp_editor_t *ed, int all)
{
    unsigned b = __atomic_load_n(&ed->rblk, __ATOMIC_ACQUIRE);
    int i;
    for (i = 0; i < 16; i++)
        if (ed->grave[i] && (all || b - ed->grave_blk[i] >= 2u)) {
            sp_edit_view_free(ed->grave[i]);
            ed->grave[i] = NULL;
        }
}

/* Control side: a view the render may be reading leaves play. Without a
 * free place (no render for 16 edits) the oldest goes: the render is not
 * running then. */
static void bury(sp_editor_t *ed, sp_preset_t *v)
{
    unsigned b;
    int i, old = 0;
    if (!v) return;
    dig(ed, 0);
    b = __atomic_load_n(&ed->rblk, __ATOMIC_ACQUIRE);
    for (i = 0; i < 16; i++) {
        if (!ed->grave[i]) break;
        if (b - ed->grave_blk[i] > b - ed->grave_blk[old]) old = i;
    }
    if (i == 16) {
        sp_edit_view_free(ed->grave[old]);
        i = old;
    }
    ed->grave[i] = v;
    ed->grave_blk[i] = b;
}

void sp_editor_make(sp_editor_t *ed, void (*lock)(void *), void (*unlock)(void *), void *ctx)
{
    sp_fx_old_t old[SP_ED_OLD];
    sp_fx_job_t job[SP_MAX_SLOTS];
    int i, n;
    lock(ctx);
    n = ed->nold;
    memcpy(old, ed->old, (size_t)n * sizeof *old);
    ed->nold = 0;
    for (i = 0; i < SP_MAX_SLOTS; i++) {
        job[i].seq = 0;
        if (!ed->job[i].seq) continue;
        job[i] = ed->job[i];
        ed->job[i].seq = 0;
    }
    unlock(ctx);
    for (i = 0; i < n; i++)
        if (old[i].vt->destroy) old[i].vt->destroy(old[i].st);
    for (i = 0; i < SP_MAX_SLOTS; i++) {
        sp_fx_made_t *m = &ed->made[i];
        void *st;
        int z;
        if (!job[i].seq) continue;
        st = sp_fx_job_make(&job[i]);
        if (!st) continue;                   /* no memory: the slot stays a bypass */
        /* the box: empty, or full of an effect nobody waits for any more; the
         * render holds it for a few instructions only */
        for (;;) {
            z = 0;
            if (__atomic_compare_exchange_n(&m->own, &z, 2, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break;
            z = 1;
            if (__atomic_compare_exchange_n(&m->own, &z, 2, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break;
            sched_yield();
        }
        if (m->st && m->vt->destroy) m->vt->destroy(m->st);
        m->seq = job[i].seq;
        m->vt = job[i].vt;
        m->st = st;
        m->spb = job[i].spb;
        __atomic_store_n(&m->own, 1, __ATOMIC_RELEASE);
    }
}

void sp_editor_adopt(sp_editor_t *ed, sp_fx_chain_t *live)
{
    int i;
    for (i = 0; i < SP_MAX_SLOTS; i++) {
        sp_fx_made_t *m = &ed->made[i];
        int z = 1;
        if (__atomic_load_n(&m->own, __ATOMIC_RELAXED) != 1) continue;
        if (!__atomic_compare_exchange_n(&m->own, &z, 3, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) continue;
        if (sp_fx_chain_adopt(live, i, m->seq, m->st, m->spb)) {
            m->st = NULL;
            __atomic_store_n(&m->own, 0, __ATOMIC_RELEASE);
        } else
            __atomic_store_n(&m->own, 1, __ATOMIC_RELEASE);   /* replaced meanwhile: freed by the worker */
    }
}

void sp_editor_free(sp_editor_t *ed)
{
    int i;
    for (i = 0; i < ed->nold; i++)
        if (ed->old[i].vt->destroy) ed->old[i].vt->destroy(ed->old[i].st);
    ed->nold = 0;
    for (i = 0; i < SP_MAX_SLOTS; i++) {
        if (ed->made[i].st && ed->made[i].vt->destroy) ed->made[i].vt->destroy(ed->made[i].st);
        ed->made[i].st = NULL;
    }
    sp_editor_reap(ed);
    dig(ed, 1);
    sp_edit_view_free(ed->cur_view);
    sp_edit_view_free(ed->next_view);
    ed->cur_view = ed->next_view = NULL;
    if (ed->tmp) {
        sp_fx_chain_free(ed->tmp);
        free(ed->tmp);
        ed->tmp = NULL;
    }
}

/* ---- preset switch --------------------------------------------------- */

static void load_chain(const sp_editor_t *ed, sp_fx_chain_t *c, const sp_preset_t *p, float bpm)
{
    sp_fx_slot_t slots[SP_MAX_SLOTS];
    int n = sp_fxedit_slots(&ed->fxe, p, slots);
    sp_fx_chain_set_bpm(c, bpm);
    sp_fx_chain_load(c, slots, n);
}

void sp_editor_load_next(sp_editor_t *ed, sp_fx_chain_t *spare, const sp_preset_t *p, float bpm)
{
    load_chain(ed, spare, p, bpm);
    sp_edit_view_free(ed->next_view);
    ed->next_view = sp_edit_view(&ed->edit, p);
    ed->next_src = p;
    ed->next_rev = ed->rev;
}

static void send_macros(sp_editor_t *ed, sp_voices_t *voices)
{
    int k;
    for (k = 0; k < SP_MACROS; k++) {
        uint8_t m[3] = {0xB0, (uint8_t)(12 + k), (uint8_t)clampi(ed->macro[k], 0, 127)};
        sp_voices_midi(voices, m, 3);
    }
}

void sp_editor_swapped(sp_editor_t *ed, sp_voices_t *voices, const sp_preset_t *p)
{
    sp_preset_t *view = NULL;
    int k;
    if (p && ed->next_src == p) {
        view = ed->next_view;
        ed->cur_rev = ed->next_rev;
    } else {
        retire(ed, ed->next_view);
        ed->cur_rev = ed->rev - 1u;         /* rebuilt by the next sync */
    }
    ed->next_view = NULL;
    ed->next_src = NULL;
    sp_voices_set_preset(voices, view ? view : p);
    retire(ed, ed->cur_view);
    ed->cur_view = view;
    /* restored macro knobs win over the preset's initial values; otherwise
     * the preset's values (.sth +0x5e, else 64) drive CC12..15, the values
     * the macro knobs show */
    if (p && ed->macro_hold && sp_fxedit_ident(p) == ed->fxe.ident) send_macros(ed, voices);
    else if (p) {
        for (k = 0; k < SP_MACROS; k++) {
            float m = p->macro_init[k];
            uint8_t c[3] = {0xB0, (uint8_t)(12 + k), (uint8_t)(m >= 0.0f ? clampi((int)lrintf(m), 0, 127) : 64)};
            sp_voices_midi(voices, c, 3);
        }
    }
    for (k = 0; k < 128; k++) ed->note_map[k] = -1;   /* every voice was cut */
}

/* Control side: views of cur and next follow the edits. */
static void refresh(sp_editor_t *ed, const sp_play_t *pl)
{
    if (pl->cur && ed->cur_rev != ed->rev) {
        sp_preset_t *old = ed->cur_view;
        ed->cur_view = sp_edit_view(&ed->edit, pl->cur);
        /* zones and layer order are shared with cur: running voices go on
         * with the new words at their next block [INFERE] */
        __atomic_store_n(&pl->voices->p, ed->cur_view ? ed->cur_view : pl->cur, __ATOMIC_RELEASE);
        bury(ed, old);   /* the block in progress may still read it */
        ed->cur_rev = ed->rev;
    }
    if (pl->next && (ed->next_src != pl->next || ed->next_rev != ed->rev)) {
        bury(ed, ed->next_view);
        ed->next_view = sp_edit_view(&ed->edit, pl->next);
        ed->next_src = pl->next;
        ed->next_rev = ed->rev;
    }
}

/* ---- FX page --------------------------------------------------------- */

static int page_slot(const sp_kvio_t *kv)
{
    return clampi(kv_int(kv, "fxs", 0), 0, SP_FXE_SLOTS - 1);
}

static void save_slot(sp_editor_t *ed, const sp_kvio_t *kv, int slot)
{
    char key[24], val[64];
    snprintf(key, sizeof key, "fxe_%d", slot + 1);
    sp_fxedit_save(&ed->fxe, slot, val, sizeof val);
    kv_put(kv, key, val);
}

static void save_ident(sp_editor_t *ed, const sp_kvio_t *kv)
{
    char v[16];
    snprintf(v, sizeof v, "%08x", (unsigned)ed->fxe.ident);
    kv_put(kv, "fxe_id", v);
}

/* The overrides belong to cur from now on (dropped if they were another's). */
static void own(sp_editor_t *ed, const sp_play_t *pl, const sp_kvio_t *kv)
{
    uint32_t id = sp_fxedit_ident(pl->cur);
    int i;
    if (ed->fxe.ident == id) return;
    sp_fxedit_clear(&ed->fxe);
    ed->fxe.ident = id;
    for (i = 0; i < SP_FXE_SLOTS; i++) save_slot(ed, kv, i);
    save_ident(ed, kv);
}

/* Switch of a slot: the live effect's; an empty slot shows on unless it was
 * switched off here. */
static int slot_on(const sp_editor_t *ed, const sp_play_t *pl, int slot)
{
    const sp_fx_chain_t *c = pl->chain;
    if (slot < 0 || slot >= SP_FXE_SLOTS) return 0;
    if (c && slot < c->nslots && slot < SP_MAX_SLOTS && c->slot[slot].vt) return c->slot[slot].on != 0;
    if (pl->cur && ed->fxe.ident == sp_fxedit_ident(pl->cur) && ed->fxe.s[slot].on >= 0) return ed->fxe.s[slot].on;
    return 1;
}

/* Live effect of a slot, NULL when empty. */
static const sp_fx_inst_t *slot_inst(const sp_play_t *pl, int slot)
{
    const sp_fx_chain_t *c = pl->chain;
    if (!c || slot < 0 || slot >= c->nslots || slot >= SP_MAX_SLOTS || !c->slot[slot].vt) return NULL;
    return &c->slot[slot];
}

/* Page keys mirror the live chain for the selected slot. */
static void page_kv(sp_editor_t *ed, const sp_play_t *pl, const sp_kvio_t *kv)
{
    int slot = page_slot(kv), i;
    char key[24];
    if (!pl->cur) return;
    {
        const sp_fx_inst_t *in = slot_inst(pl, slot);   /* shared menu value of the live slot */
        kv_put_int(kv, "fx_type", in ? sp_fxedit_type_value(in->id, in->mode) : 0);
    }
    kv_put_int(kv, "fx_on", slot_on(ed, pl, slot));
    for (i = 0; i < SP_FXE_SLOTS; i++) {
        snprintf(key, sizeof key, "fxon_%d", i + 1);
        kv_put_int(kv, key, slot_on(ed, pl, i));
        snprintf(key, sizeof key, "fxsync_%d", i + 1);
        {
            const sp_fx_inst_t *si = slot_inst(pl, i);
            kv_put_int(kv, key, si && ui_fxsync_on(si->id, si->mode) ? 1 : 0);
        }
    }
    if (kv_int(kv, "fx_ppage", 0) != 0) return;
    for (i = 0; i < NPAGE_KNOBS; i++) {
        const sp_fx_inst_t *in = slot < pl->chain->nslots ? &pl->chain->slot[slot] : NULL;
        int d = sp_fxedit_vis(in, i);
        snprintf(key, sizeof key, "fx_p%d", i + 1);
        if (!in || !in->vt || d >= in->vt->nparams || d >= SP_FX_MAX_PARAMS) {
            kv_put(kv, key, "");        /* no knob here: no value left from another slot */
            continue;
        }
        {
            int nc = 0, cur = sp_fxedit_choice(in, d, pl->bpm, &nc);
            kv_put_int(kv, key, cur >= 0 ? ui_ks_pos(cur, nc) : sp_fxedit_raw_knob(in, d, in->raw[d]));
        }
    }
}

/* Reload the live chain of cur with the overrides (type change). */
static void apply_cur(sp_editor_t *ed, const sp_play_t *pl)
{
    sp_fx_chain_t t;
    if (!pl->cur) return;
    if (pl->worker) {
        /* the caller may share a lock with the audio: only the change of plan
         * is made here, the worker makes the effects */
        sp_fx_slot_t slots[SP_MAX_SLOTS];
        sp_fx_job_t job[SP_MAX_SLOTS];
        sp_fx_old_t old[SP_MAX_SLOTS];
        int i, n = sp_fxedit_slots(&ed->fxe, pl->cur, slots);
        sp_fx_chain_update(pl->chain, slots, n, &ed->seq, job, old);
        for (i = 0; i < SP_MAX_SLOTS; i++) {
            if (job[i].seq) ed->job[i] = job[i];
            else if (!pl->chain->slot[i].job) ed->job[i].seq = 0;   /* nothing awaited any more */
            if (!old[i].st) continue;
            if (ed->nold < SP_ED_OLD) ed->old[ed->nold++] = old[i];
            else if (old[i].vt->destroy) old[i].vt->destroy(old[i].st);
        }
        if (pl->next && pl->spare && sp_fxedit_ident(pl->next) == ed->fxe.ident)
            load_chain(ed, pl->spare, pl->next, pl->bpm);
        return;
    }
    if (!ed->tmp) return;
    load_chain(ed, ed->tmp, pl->cur, pl->bpm);
    t = *pl->chain;                 /* no self pointers: swap by value */
    *pl->chain = *ed->tmp;
    *ed->tmp = t;
    sp_fx_chain_free(ed->tmp);
    /* a prepared next preset with the same identity gets the overrides too */
    if (pl->next && pl->spare && sp_fxedit_ident(pl->next) == ed->fxe.ident)
        load_chain(ed, pl->spare, pl->next, pl->bpm);
}

/* ---- sync / state ---------------------------------------------------- */

static void macros_from(sp_editor_t *ed, const sp_preset_t *p, const sp_kvio_t *kv)
{
    const fmt_inst_t *in = p ? p->fmt_inst : NULL;
    char key[] = "macro_a";
    int k;
    for (k = 0; k < UI_MACROS; k++) {
        float m = p && k < SP_MACROS ? p->macro_init[k] : -1.0f;
        if (in) m = k < in->nmac ? 127.0f * in->mac[k] : -1.0f;
        ed->macro[k] = m >= 0.0f ? clampi((int)(m + 0.5f), 0, 127) : 64;
        key[6] = (char)('a' + k);
        kv_put_int(kv, key, ed->macro[k]);
    }
}

static void set_on(sp_editor_t *ed, const sp_play_t *pl, const sp_kvio_t *kv, int slot, int on);

/* Restored macros: those of a state older than 0.2.9 never acted on an ST3
 * sound, which keeps its own. */
static int macros_kept(const sp_editor_t *ed, const sp_preset_t *p)
{
    const fmt_inst_t *in = p->fmt_inst;
    return !(ed->macro_old && in && in->nmac);
}

int sp_editor_macros(sp_editor_t *ed, const sp_preset_t *p, void (*lock)(void *), void (*unlock)(void *),
                     void (*io)(void *, sp_kvio_t *, sp_play_t *), void *ctx)
{
    const fmt_inst_t *in = p ? p->fmt_inst : NULL;
    fmt_fx_t fx[FMT_FX_SLOTS];
    sp_kvio_t kv;
    sp_play_t pl;
    float v[UI_MACROS];
    int m[UI_MACROS], k, j, moved = 0, ch = 0, keep;
    if (!in || !in->nmac || !p->fmt) return 0;
    lock(ctx);
    io(ctx, &kv, &pl);
    if (pl.cur != p || ed->seen != sp_fxedit_ident(p)) {   /* the knobs are not its own yet */
        unlock(ctx);
        return 0;
    }
    if (ed->mac_of != in->serial) {
        ed->mac_of = in->serial;
        for (k = 0; k < UI_MACROS; k++) ed->mac_done[k] = (int)(127.0f * in->mac[k] + 0.5f);
        memcpy(ed->mfx, in->fx, sizeof ed->mfx);
    }
    for (k = 0; k < UI_MACROS; k++) {
        m[k] = ed->macro[k];
        moved |= m[k] != ed->mac_done[k];
        v[k] = ui_macro_val(m[k], in->mac[k]);
    }
    keep = ed->mac_keep;
    ed->mac_keep = 0;
    if (moved) memcpy(ed->mac_done, m, sizeof m);
    unlock(ctx);
    if (!moved) return 0;
    fmt_engine_refold(p->fmt, v);
    if (fmt_st3_fx(in, v, fx) != 0) return 0;
    lock(ctx);
    io(ctx, &kv, &pl);
    if (pl.cur == p && ed->mac_of == in->serial) {
        for (k = 0; k < FMT_FX_SLOTS && k < SP_FXE_SLOTS && !keep; k++) {
            const sp_fx_inst_t *si = slot_inst(&pl, k);
            const fmt_fx_t *n = &fx[k], *o = &ed->mfx[k];
            int kch = 0;
            if (!n->id || !si || si->id != n->id) continue;   /* another effect was chosen */
            own(ed, &pl, &kv);
            for (j = 0; j < FMT_FX_KNOBS && j < SP_SLOT_KNOBS && j < si->vt->nparams; j++) {
                if (n->raw[j] == o->raw[j] && n->mw[j] == o->mw[j]) continue;
                ed->fxe.s[k].mask |= 1u << j;
                ed->fxe.s[k].raw[j] = n->raw[j];
                pl.chain->slot[k].mw[j] = n->mw[j];
                sp_fx_chain_set_param(pl.chain, k, j, n->raw[j]);
                kch = 1;
            }
            if (n->on != o->on) set_on(ed, &pl, &kv, k, n->on), kch = 1;
            if (kch) save_slot(ed, &kv, k), ch = 1;
        }
        memcpy(ed->mfx, fx, sizeof ed->mfx);
        if (ch) page_kv(ed, &pl, &kv);
    }
    unlock(ctx);
    return ch;
}

int sp_editor_sync(sp_editor_t *ed, const sp_play_t *pl, const sp_kvio_t *kv)
{
    uint32_t id;
    int same;
    refresh(ed, pl);
    if (!pl->cur) return 0;
    if (ed->await) {
        if (pl->busy) return 0;   /* the restored edits wait for their own sound */
        ed->await = 0;
    }
    id = sp_fxedit_ident(pl->cur);
    if (id == ed->seen) return 0;
    ed->seen = id;
    same = ed->fxe.ident == id;
    if (!(same && ed->macro_hold && macros_kept(ed, pl->cur))) macros_from(ed, pl->cur, kv);
    ed->mac_keep = same && ed->macro_hold;
    ed->macro_hold = 0;
    own(ed, pl, kv);
    page_kv(ed, pl, kv);
    return 1;
}

static void set_pan(sp_editor_t *ed)
{
    float v = ed->edit.v[SP_ED_PAN];
    /* part pan as an output balance [INFERE]: the side away from the pan
     * goes down linearly, the other stays at unity */
    ed->bal_l = v > 0.0f ? 1.0f - v / 63.0f : 1.0f;
    ed->bal_r = v < 0.0f ? 1.0f + v / 64.0f : 1.0f;
    if (ed->bal_l < 0.0f) ed->bal_l = 0.0f;
    if (ed->bal_r < 0.0f) ed->bal_r = 0.0f;
}

static void set_level(sp_editor_t *ed, const char *val)
{
    float v = (float)atof(val);
    if (v < 0.0f) v = 0.0f;
    if (v > 127.0f) v = 127.0f;
    /* part level: square law, 127 = unity (the default
     * level 100 is -4.1 dB) */
    ed->level_g = (v / 127.0f) * (v / 127.0f);
}

void sp_editor_state(sp_editor_t *ed, const sp_play_t *pl, const sp_kvio_t *kv)
{
    char key[24];
    const char *v;
    int i;
    sp_edit_clear(&ed->edit);
    for (i = 0; i < SP_ED_COUNT; i++) {
        v = kv_get(kv, sp_edit_key(i));
        if (v[0]) sp_edit_set(&ed->edit, i, v);
    }
    set_pan(ed);
    v = kv_get(kv, "level");
    set_level(ed, v[0] ? v : "100");
    sp_fxedit_clear(&ed->fxe);
    v = kv_get(kv, "fxe_id");
    ed->fxe.ident = v[0] ? (uint32_t)strtoul(v, NULL, 16) : 0u;
    for (i = 0; i < SP_FXE_SLOTS; i++) {
        snprintf(key, sizeof key, "fxe_%d", i + 1);
        v = kv_get(kv, key);
        if (v[0]) sp_fxedit_load(&ed->fxe, i, v);
    }
    for (i = 0; i < UI_MACROS; i++) {
        snprintf(key, sizeof key, "macro_%c", 'a' + i);
        ed->macro[i] = clampi(kv_int(kv, key, 64), 0, 127);
    }
    ed->macro_old = !kv_get(kv, key)[0];
    ed->rev++;
    refresh(ed, pl);
    if (pl->cur && sp_fxedit_ident(pl->cur) == ed->fxe.ident && ed->fxe.ident) {
        /* the restored preset is already playing */
        apply_cur(ed, pl);
        if (!macros_kept(ed, pl->cur)) macros_from(ed, pl->cur, kv);
        ed->mac_keep = 1;
        send_macros(ed, pl->voices);
        ed->seen = pl->busy ? 0 : ed->fxe.ident;   /* busy: another one may play before it comes back */
        ed->macro_hold = pl->busy;
        page_kv(ed, pl, kv);
    } else {
        ed->macro_hold = 1;
        ed->seen = 0;
    }
    ed->await = pl->busy;
}

/* ---- set ------------------------------------------------------------- */

static int key_num(const char *key, const char *prefix, int lo, int hi)
{
    size_t n = strlen(prefix);
    char *end;
    long v;
    if (strncmp(key, prefix, n) != 0 || !key[n]) return -1;
    v = strtol(key + n, &end, 10);
    if (*end || v < lo || v > hi) return -1;
    return (int)v;
}

static int macro_idx(const char *key)
{
    const char *suf;
    int k = ui_macro_key(key, &suf);
    return k >= 0 && !*suf ? k : -1;
}

static void set_on(sp_editor_t *ed, const sp_play_t *pl, const sp_kvio_t *kv, int slot, int on)
{
    char key[24];
    own(ed, pl, kv);
    ed->fxe.s[slot].on = on;
    sp_fx_chain_set_on(pl->chain, slot, on);
    snprintf(key, sizeof key, "fxon_%d", slot + 1);
    kv_put_int(kv, key, on);
    if (slot == page_slot(kv)) kv_put_int(kv, "fx_on", on);
    save_slot(ed, kv, slot);
}

/* Tempo switch (mode bit 0) of a slot, applied by the caller's apply_cur;
 * 0 when its effect has no tempo. */
static int set_sync(sp_editor_t *ed, const sp_play_t *pl, const sp_kvio_t *kv, int slot, int on)
{
    const sp_fx_inst_t *in = slot_inst(pl, slot);
    sp_fxo_t *o;
    if (!in || !sp_fxedit_has_tempo(in->id)) return 0;
    own(ed, pl, kv);
    o = &ed->fxe.s[slot];
    o->sync = on;
    if (ui_fxsync_has(in->id) && on) {     /* 0.2.9: a preset division comes back, else the nearest one */
        uint32_t m = ui_fxsync_switch(in->id, in->mode, 1, in->raw, pl->bpm);
        if (m & UI_FXS_USER) o->div = m & UI_FXS_DIVS;
    }
    if (in->id == 0x4b4u && on) {          /* Delay D. Time snaps to a division */
        o->mask |= 1u << 2;
        o->raw[2] = UI_DIV_T[ui_div_index(in->raw[2])];
    }
    return 1;
}

void sp_editor_set_bpm(sp_editor_t *ed, const sp_play_t *pl, float bpm)
{
    if (sp_edit_set_bpm(&ed->edit, bpm) & SP_EDF_VIEW) {
        ed->rev++;
        refresh(ed, pl);
    }
}

int sp_editor_set(sp_editor_t *ed, const sp_play_t *pl, const sp_kvio_t *kv, const char *key, const char *val)
{
    int idx = sp_edit_index(key), k;
    if (idx >= 0) {
        int f = sp_edit_set(&ed->edit, idx, val);
        if (idx == SP_ED_PAN) set_pan(ed);
        if (f & SP_EDF_VIEW) {
            ed->rev++;
            refresh(ed, pl);
        }
        return f ? 1 : 0;
    }
    if (strcmp(key, "cut_abs") == 0) {   /* 0.2.8: cutoff knob, -63..63 = 20 Hz .. 20 kHz */
        char cv[16];
        int f;
        snprintf(cv, sizeof cv, "%d", clampi((int)lrint(atof(val)), -63, 63) + 64);
        f = sp_edit_set(&ed->edit, SP_ED_CUT3, cv) | sp_edit_set(&ed->edit, SP_ED_CUTOFF, "0");
        kv_put(kv, sp_edit_key(SP_ED_CUT3), cv);   /* the key saved with the project */
        if (kv_get(kv, sp_edit_key(SP_ED_CUTOFF))[0]) kv_put(kv, sp_edit_key(SP_ED_CUTOFF), "0");
        if (f & SP_EDF_VIEW) {
            ed->rev++;
            refresh(ed, pl);
        }
        return f ? 1 : 0;
    }
    {   /* 0.2.9.1: LFO amounts, 0 to the maximum, saved under the key of their edit */
        int f = 0, i;
        const ui_amtk_t *a = ui_amtk(key, &f);
        if (a && !f) {
            char cv[16];
            i = sp_edit_index(a->ed);
            snprintf(cv, sizeof cv, "%d", ui_amtk_edit(a, (int)lrint(atof(val)), sp_edit_amount(pl->cur, i)));
            f = sp_edit_set(&ed->edit, i, cv);
            kv_put(kv, a->ed, cv);
            if (f & SP_EDF_VIEW) {
                ed->rev++;
                refresh(ed, pl);
            }
            return f ? 1 : 0;
        }
    }
    {   /* 0.2.9: LFO depths; pitch amount knobs, saved under the key of their edit */
        int f = 0;
        const char *pk = ui_pitchk_edit(key, strlen(key), &k), *dk = ui_depthk_edit(key, &f);
        if (dk && !f) pk = dk;
        else dk = NULL;
        if (pk) {
            char cv[16];
            snprintf(cv, sizeof cv, "%d", dk ? UI_DEPTH_ABS + clampi((int)lrint(atof(val)), 0, 100) : ui_pitchk_val(clampi((int)lrint(atof(val)), -63, 63), k));
            f = sp_edit_set(&ed->edit, sp_edit_index(pk), cv);
            kv_put(kv, pk, cv);
            if (f & SP_EDF_VIEW) {
                ed->rev++;
                refresh(ed, pl);
            }
            return f ? 1 : 0;
        }
    }
    if (strcmp(key, "lfo_free_sw") == 0) {   /* 0.2.6 switch: OFF / ON edit */
        const char *fv = atof(val) >= 0.5 ? "2" : "1";
        int f = sp_edit_set(&ed->edit, SP_ED_LFO_FREE, fv);
        kv_put(kv, sp_edit_key(SP_ED_LFO_FREE), fv);   /* the key saved with the project */
        if (f & SP_EDF_VIEW) {
            ed->rev++;
            refresh(ed, pl);
        }
        return f ? 1 : 0;
    }
    if (strcmp(key, "reset_edits") == 0) {
        if (atof(val) < 0.5) return 0;
        for (k = 0; k < SP_ED_COUNT; k++)
            if (kv_get(kv, sp_edit_key(k))[0]) kv_put(kv, sp_edit_key(k), "0");
        sp_edit_clear(&ed->edit);
        set_pan(ed);
        macros_from(ed, pl->cur, kv);   /* 0.2.9 */
        send_macros(ed, pl->voices);
        ed->rev++;
        refresh(ed, pl);
        return 1;
    }
    if (strcmp(key, "level") == 0) {
        set_level(ed, val);
        return 0;
    }
    if ((k = macro_idx(key)) >= 0) {
        ed->macro[k] = clampi((int)lrint(atof(val)), 0, 127);
        if (pl->cur && k < SP_MACROS) {
            uint8_t m[3] = {0xB0, (uint8_t)(12 + k), (uint8_t)ed->macro[k]};
            sp_voices_midi(pl->voices, m, 3);
        }
        return 0;
    }
    if (strcmp(key, "fxs") == 0) {
        page_kv(ed, pl, kv);
        return 1;
    }
    if ((k = key_num(key, "fxs_tsel_", 1, SP_FXE_SLOTS)) >= 0) {
        kv_put_int(kv, "fxs", k - 1);
        page_kv(ed, pl, kv);
        return 1;
    }
    if (strcmp(key, "fx_ppage") == 0) {
        page_kv(ed, pl, kv);
        return 1;
    }
    if (strcmp(key, "fx_type") == 0) {
        int slot = page_slot(kv);
        if (!pl->cur) return 1;
        int v = (int)lrint(atof(val));
        const sp_fx_inst_t *in = slot_inst(pl, slot);
        if (v < 0) v = 0;
        if (v == (in ? sp_fxedit_type_value(in->id, in->mode) : 0)) {
            page_kv(ed, pl, kv);                  /* already this type */
            return 1;
        }
        own(ed, pl, kv);
        sp_fxedit_set_type(&ed->fxe, slot, v + 1);   /* 0 -> empty (1), v -> v + 1 */
        apply_cur(ed, pl);
        save_slot(ed, kv, slot);
        page_kv(ed, pl, kv);
        return 1;
    }
    if (strcmp(key, "fx_on") == 0) {
        if (pl->cur) set_on(ed, pl, kv, page_slot(kv), atof(val) >= 0.5);
        return 1;
    }
    if ((k = key_num(key, "fxon_", 1, SP_FXE_SLOTS)) >= 0) {
        if (pl->cur) set_on(ed, pl, kv, k - 1, atof(val) >= 0.5);
        return 1;
    }
    if (strcmp(key, "fx_sync") == 0 || (k = key_num(key, "fxsync_", 1, SP_FXE_SLOTS)) >= 0) {
        /* slot mode bit 0: the effect follows the host tempo, else 120 BPM.
           fx_sync = the slot shown on the FX page, fxsync_N = slot N (0.1.23) */
        int slot = key[2] == '_' ? page_slot(kv) : k - 1;
        if (pl->cur && set_sync(ed, pl, kv, slot, atof(val) >= 0.5)) {
            apply_cur(ed, pl);
            save_slot(ed, kv, slot);
            page_kv(ed, pl, kv);
        }
        return 1;
    }
    if (strcmp(key, "fx_gsync") == 0) {
        /* BPM SYNC global (0.2.0): every slot whose effect can follow the tempo */
        int on = atof(val) >= 0.5, any = 0, i;
        if (!pl->cur) return 1;
        for (i = 0; i < SP_FXE_SLOTS; i++) any |= set_sync(ed, pl, kv, i, on);
        if (any) {
            apply_cur(ed, pl);
            for (i = 0; i < SP_FXE_SLOTS; i++) save_slot(ed, kv, i);
            page_kv(ed, pl, kv);
        }
        return 1;
    }
    if ((k = key_num(key, "fx_p", 1, NPAGE_KNOBS)) >= 0) {
        int slot = page_slot(kv), i = k - 1;
        const sp_fx_inst_t *in;
        float raw;
        if (!pl->cur || kv_int(kv, "fx_ppage", 0) != 0) return 0;
        in = slot < pl->chain->nslots ? &pl->chain->slot[slot] : NULL;
        i = sp_fxedit_vis(in, i);       /* page knob -> parameter */
        if (!in || !in->vt || i >= in->vt->nparams || i >= SP_FX_MAX_PARAMS) return 0;
        own(ed, pl, kv);
        raw = (float)clampi((int)lrint(atof(val)), 0, 127);
        {
            int n = 0, cur = sp_fxedit_choice(in, i, pl->bpm, &n), x;
            if (cur >= 0) {               /* 0.2.9: one choice after the other */
                x = ui_knobstep(&ed->ks, in->id << 16 | (uint32_t)(slot << 8 | i), n, cur, (int)raw);
                if (ui_fxsync_knob(in->id, i)) {   /* BPM SYNC: a division */
                    if (x != cur) {
                        ed->fxe.s[slot].sync = 1;
                        ed->fxe.s[slot].div = ui_fxsync_set(in->id, in->mode, i, in->raw, pl->bpm, x) & UI_FXS_DIVS;
                        apply_cur(ed, pl);
                        save_slot(ed, kv, slot);
                    }
                    page_kv(ed, pl, kv);
                    return 1;
                }
                if (x == cur) {
                    page_kv(ed, pl, kv);
                    return 0;
                }
                raw = sp_fxedit_choice_raw(in, i, x);
            } else
                raw = sp_fxedit_knob_raw(in, i, (int)raw);
        }
        ed->fxe.s[slot].mask |= 1u << i;
        ed->fxe.s[slot].raw[i] = raw;
        sp_fx_chain_set_param(pl->chain, slot, i, raw);
        save_slot(ed, kv, slot);
        page_kv(ed, pl, kv);            /* a choice reads back at its own place */
        return 0;
    }
    return -1;
}

/* ---- get ------------------------------------------------------------- */

/* "<base><suffix>" -> base into out; 0 when key does not end with suffix. */
static int strip(const char *key, const char *suffix, char *out, int len)
{
    size_t n = strlen(key), s = strlen(suffix);
    if (n <= s || strcmp(key + n - s, suffix) != 0 || (int)(n - s) >= len) return 0;
    memcpy(out, key, n - s);
    out[n - s] = 0;
    return 1;
}

/* Macros of a sound: 4, or the 8 of ST3; name (0) or description (1) of one. */
static int macro_n(const sp_preset_t *p)
{
    const fmt_inst_t *in = p ? p->fmt_inst : NULL;
    return in && in->nmac ? in->nmac : SP_MACROS;
}

static const char *macro_word(const sp_preset_t *p, int k, int desc)
{
    const fmt_inst_t *in = p ? p->fmt_inst : NULL;
    if (in && k < in->nmac) return desc ? in->mac_desc[k] : in->mac_name[k];
    if (!p || k >= SP_MACROS) return "";
    return desc ? p->macro_desc[k] : p->macro_name[k];
}

int sp_editor_get(sp_editor_t *ed, const sp_play_t *pl, const sp_kvio_t *kv, const char *key, char *buf, int len)
{
    const sp_preset_t *played = ed->cur_view ? ed->cur_view : pl->cur;
    char base[32], t[96];
    int k, v;
    {   /* LFO amounts */
        const ui_amtk_t *a = ui_amtk(key, &k);
        int i = a ? sp_edit_index(a->ed) : 0;
        if (a && k) return sp_edit_display(&ed->edit, i, played, buf, len);
        if (a) return snprintf(buf, (size_t)len, "%d", ui_amtk_pos(a, sp_edit_amount(pl->cur, i) + ui_amt_units(ed->edit.v[i], a->per) / (float)a->per));
    }
    {   /* LFO depths (0.2.9): the knob stands at the value shown */
        const char *dk = ui_depthk_edit(key, &k);
        int r = dk ? sp_edit_display(&ed->edit, sp_edit_index(dk), played, buf, len) : 0;
        if (dk) return k ? r : snprintf(buf, (size_t)len, "%d", r > 0 ? clampi(atoi(buf), 0, 100) : 0);
    }
    if (strncmp(key, "envw_", 5) == 0) {
        if (!sp_edit_envw(&ed->edit, played, key, &v)) return -1;
        snprintf(t, sizeof t, "%d", v);
        return put(buf, len, t);
    }
    if (strcmp(key, "mod_info") == 0) return sp_edit_mod_info(&ed->edit, played, buf, len);
    if (strcmp(key, "cut_abs") == 0)
        return snprintf(buf, (size_t)len, "%d", sp_edit_cut_knob(&ed->edit, played));
    {
        const char *z = strstr(key, "_k");
        const char *pk = z && (!z[2] || !strcmp(z + 2, "_display")) ? ui_pitchk_edit(key, (size_t)(z + 2 - key), &k) : NULL;
        if (pk && z[2]) return sp_edit_display(&ed->edit, sp_edit_index(pk), played, buf, len);
        if (pk) return snprintf(buf, (size_t)len, "%d", ui_pitchk_pos((int)ed->edit.v[sp_edit_index(pk)], k));
    }
    if (strcmp(key, "cut_abs_display") == 0) return sp_edit_display(&ed->edit, SP_ED_CUTOFF, played, buf, len);
    if (strcmp(key, "lfo_free_sw") == 0) return put(buf, len, sp_edit_lfo_free_on(&ed->edit, played) ? "1" : "0");
    if (strcmp(key, "lfo_free_sw_display") == 0)
        return put(buf, len, sp_edit_lfo_free_on(&ed->edit, played) ? "ON" : "OFF");
    if (strcmp(key, "fx_info") == 0) {
        int slot = page_slot(kv), st;
        const char *lb;
        if (!pl->cur) return 0;
        lb = sp_fx_chain_label(pl->chain, slot);
        st = sp_fx_chain_slot_state(pl->chain, slot);
        {
            const sp_fx_inst_t *in = slot_inst(pl, slot);
            if (in && ui_fx3_needs_pak(in->id) && ui_fx_pak_info(t, sizeof t, fmt_st3_app_state()))
                return put(buf, len, t);
            if (in && ui_fx3_reads_vpa(in->id) && ui_fx_pak_info(t, sizeof t, fmt_st3_vpa_state()))
                return put(buf, len, t);
        }
        ui_fx_info(t, sizeof t, lb && lb[0], st != SP_FX_SLOT_UNAVAILABLE);
        return put(buf, len, t);
    }
    if (strcmp(key, "fxs") == 0) return snprintf(buf, len, "%d", page_slot(kv));
    if (strcmp(key, "fx_sync") == 0) {
        const sp_fx_inst_t *in = pl->cur ? slot_inst(pl, page_slot(kv)) : NULL;
        return put(buf, len, in && ui_fxsync_on(in->id, in->mode) ? "1" : "0");
    }
    if ((k = key_num(key, "fxsync_", 1, SP_FXE_SLOTS)) >= 0) {
        const sp_fx_inst_t *in = pl->cur ? slot_inst(pl, k - 1) : NULL;
        return put(buf, len, in && ui_fxsync_on(in->id, in->mode) ? "1" : "0");
    }
    if (strcmp(key, "fx_gsync") == 0) {
        /* on when every slot that can follow the tempo does (and there is one) */
        int any = 0, all = 1;
        for (k = 0; pl->cur && k < SP_FXE_SLOTS; k++) {
            const sp_fx_inst_t *in = slot_inst(pl, k);
            if (!in || !sp_fxedit_has_tempo(in->id)) continue;
            any = 1;
            all &= ui_fxsync_on(in->id, in->mode);
        }
        return put(buf, len, any && all ? "1" : "0");
    }
    if (strcmp(key, "fx_ppage") == 0) return snprintf(buf, len, "%d", kv_int(kv, "fx_ppage", 0));
    if ((k = key_num(key, "fxs_tsel_", 1, SP_FXE_SLOTS)) >= 0) {
        const char *lb = pl->cur ? sp_fx_chain_label(pl->chain, k - 1) : "";
        const sp_fx_inst_t *in = pl->cur ? slot_inst(pl, k - 1) : NULL;
        int ty = in ? sp_fxedit_type_value(in->id, in->mode) : 0;
        char u[64];
        if (ty > 0 && lb && lb[0]) lb = sp_fxedit_type_name(ty + 1);   /* menu name, as fx_type shows */
        ui_fx_slot_text(t, sizeof t, k, upper(lb, u, sizeof u),
                        sp_fx_chain_slot_state(pl->chain, k - 1) != SP_FX_SLOT_UNAVAILABLE, slot_on(ed, pl, k - 1));
        return put(buf, len, t);
    }
    if ((k = key_num(key, "fx_p", 1, NPAGE_KNOBS)) >= 0 && !kv_get(kv, key)[0]) return put(buf, len, "0");
    if (strncmp(key, "macro_d", 7) == 0 && key[7] >= 'a' && key[7] < 'a' + UI_MACROS && !key[8]) {
        /* macro_da..dd: description of macro a..d */
        k = key[7] - 'a';
        if (k >= macro_n(pl->cur)) return put(buf, len, "-");
        ui_macro_desc(t, sizeof t, macro_word(pl->cur, k, 0), macro_word(pl->cur, k, 1));
        return t[0] ? put(buf, len, t) : 0;
    }
    if ((k = key_num(key, "fxs_tsel_", 1, SP_FXE_SLOTS)) < 0 && strip(key, "_on", base, sizeof base) &&
        (k = key_num(base, "fxs_tsel_", 1, SP_FXE_SLOTS)) >= 0)
        return put(buf, len, page_slot(kv) == k - 1 ? "1" : "0");
    if (!strip(key, "_display", base, sizeof base)) {
        if (strip(key, "_name", base, sizeof base) && (k = macro_idx(base)) >= 0) {
            if (k >= macro_n(pl->cur)) return put(buf, len, "-");
            ui_macro_name(t, sizeof t, macro_word(pl->cur, k, 0), k);
            return put(buf, len, t);
        }
        if (strip(key, "_name", base, sizeof base) && (k = key_num(base, "fx_p", 1, NPAGE_KNOBS)) >= 0) {
            if (!pl->cur || kv_int(kv, "fx_ppage", 0) != 0) return -1;
            v = sp_fxedit_pname(pl->chain, page_slot(kv), k - 1, buf, len);
            return v > 0 ? v : -1;
        }
        return -1;
    }
    /* "<key>_display" */
    if ((k = sp_edit_index(base)) >= 0) {
        v = sp_edit_display(&ed->edit, k, played, buf, len);
        return v > 0 ? v : -1;
    }
    if (strcmp(base, "fxs") == 0) {
        ui_fx_slot_display(t, sizeof t, page_slot(kv));
        return put(buf, len, t);
    }
    if (strcmp(base, "fx_type") == 0) {
        /* menu name, else the effect's own name, else EMPTY (as internal) */
        int ty = kv_int(kv, "fx_type", 0);
        if (ty <= 0) {
            const char *lb = pl->cur ? sp_fx_chain_label(pl->chain, page_slot(kv)) : "";
            return put(buf, len, lb && lb[0] ? lb : "EMPTY");
        }
        return put(buf, len, sp_fxedit_type_name(ty + 1));
    }
    if (strcmp(base, "fx_sync") == 0) {
        const sp_fx_inst_t *in = pl->cur ? slot_inst(pl, page_slot(kv)) : NULL;
        ui_fx_sync_display(t, sizeof t, in && sp_fxedit_has_tempo(in->id), in && ui_fxsync_on(in->id, in->mode));
        return put(buf, len, t);
    }
    if (strcmp(base, "fx_ppage") == 0) {
        ui_fx_page_display(t, sizeof t, 0, 1);   /* one page: .sth 5 knobs, .stip 8 */
        return put(buf, len, t);
    }
    if ((k = key_num(base, "fx_p", 1, NPAGE_KNOBS)) >= 0) {
        if (!pl->cur || kv_int(kv, "fx_ppage", 0) != 0) return 0;
        return sp_fxedit_pdisplay(pl->chain, page_slot(kv), k - 1, pl->bpm, buf, len);
    }
    if ((k = macro_idx(base)) >= 0) {
        if (k >= macro_n(pl->cur)) return put(buf, len, "-");
        snprintf(t, sizeof t, "%d", clampi(kv_int(kv, base, 64), 0, 127));   /* raw CC value */
        return put(buf, len, t);
    }
    return -1;
}

/* ---- audio side ------------------------------------------------------ */

const uint8_t *sp_editor_midi(sp_editor_t *ed, const uint8_t *msg, int len, uint8_t tmp[3])
{
    int st, in, out, vel;
    if (!msg || len < 3) return msg;
    st = msg[0] & 0xf0;
    if (st != 0x90 && st != 0x80) return msg;
    in = msg[1] & 0x7f;
    vel = msg[2];
    if (st == 0x90 && msg[2] > 0) {
        out = sp_edit_note(&ed->edit, in, msg[2], 1);   /* window on the played velocity */
        ed->note_map[in] = out;
        vel = ui_vel_curve(__atomic_load_n(&ed->vcurve, __ATOMIC_RELAXED), msg[2]);
    } else {
        out = ed->note_map[in];        /* off goes to the note that was played */
        ed->note_map[in] = -1;
    }
    if (out < 0) return NULL;
    if (out == in && vel == msg[2]) return msg;
    tmp[0] = msg[0];
    tmp[1] = (uint8_t)out;
    tmp[2] = (uint8_t)vel;
    return tmp;
}

void sp_editor_output(sp_editor_t *ed, float *lr, int frames)
{
    float tl = ed->level_g * ed->bal_l, tr = ed->level_g * ed->bal_r;
    float dl, dr, gl = ed->gl, gr = ed->gr;
    int i;
    if (frames <= 0) return;
    if (gl == 1.0f && gr == 1.0f && tl == 1.0f && tr == 1.0f) return;   /* unity: untouched */
    dl = (tl - gl) / (float)frames;
    dr = (tr - gr) / (float)frames;
    for (i = 0; i < frames; i++) {
        gl += dl;
        gr += dr;
        lr[2 * i] *= gl;
        lr[2 * i + 1] *= gr;
    }
    ed->gl = tl;
    ed->gr = tr;
}
