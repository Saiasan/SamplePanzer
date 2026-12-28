/* sp_edit_fx.c - SamplePanzer, FX page of the editor (P3-L5).
 *
 * Clean-room: handoff/specs_pub (engine_edit.md, effect registry of
 * sp_fx_chain.h). See sp_edit_fx.h.
 */
#include "sp_edit_fx.h"
#include "ui_fmt.h"
#include "ui_fx3.h"
#include "ui_fxsync.h"
#include "ui_fxtypes.h"
#include "ui_keys.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void sp_fxedit_clear(sp_fxedit_t *f)
{
    int i;
    memset(f, 0, sizeof *f);
    for (i = 0; i < SP_FXE_SLOTS; i++) f->s[i].on = f->s[i].sync = -1;
}

int sp_fxedit_any(const sp_fxedit_t *f)
{
    int i;
    for (i = 0; i < SP_FXE_SLOTS; i++)
        if (f->s[i].type || f->s[i].on >= 0 || f->s[i].mask || f->s[i].sync >= 0) return 1;
    return 0;
}

static uint32_t fnv(uint32_t h, const char *s)
{
    while (*s) {
        h ^= (uint8_t)*s++;
        h *= 16777619u;
    }
    return h;
}

uint32_t sp_fxedit_ident(const sp_preset_t *p)
{
    uint32_t h;
    if (!p) return 0;
    h = fnv(2166136261u, p->sth_path);
    h = fnv(h ^ 0x7cu, p->stip_path);
    return h ? h : 1u;
}

/* Override type: 0 = none, 1 = empty, 2 + k = shared menu entry k
 * (src_ui/ui_fxtypes.h), i.e. fx_type value + 1. */
int sp_fxedit_type_count(void)
{
    return 2 + UI_FX_NTYPES;
}

/* Menu id 0 (EQ/COMP) is effect 0x4b1 here. */
uint32_t sp_fxedit_menu_id(uint32_t ui_id) { return ui_id ? ui_id : 0x4b1u; }

int sp_fxedit_type_value(uint32_t id, uint32_t mode)
{
    return ui_fx_type_index(id == 0x4b1u ? 0u : id, mode);
}

static const sp_fx_reg_t *type_reg(int type)
{
    int n = 0, i;
    const sp_fx_reg_t *r = sp_fx_registry(&n);
    const ui_fx_type_t *t = ui_fx_type(type - 1);
    if (!r || !t) return NULL;
    for (i = 0; i < n; i++)
        if (r[i].id == sp_fxedit_menu_id(t->id)) return &r[i];
    return NULL;
}

const char *sp_fxedit_type_name(int type)
{
    const ui_fx_type_t *t;
    if (type <= 0) return "PRESET";
    if (type == 1) return "EMPTY";
    t = ui_fx_type(type - 1);
    return t ? t->name : "-";
}

void sp_fxedit_set_type(sp_fxedit_t *f, int slot, int type)
{
    if (slot < 0 || slot >= SP_FXE_SLOTS) return;
    if (type < 0) type = 0;
    if (type >= sp_fxedit_type_count()) type = sp_fxedit_type_count() - 1;
    if (f->s[slot].type == type) return;
    f->s[slot].type = type;
    f->s[slot].mask = 0;          /* knobs restart from the type's defaults */
    f->s[slot].div = 0;
    f->s[slot].sync = -1;         /* BPM SYNC comes from the preset slot again (0.1.24) */
}

int sp_fxedit_slots(const sp_fxedit_t *f, const sp_preset_t *p, sp_fx_slot_t *out)
{
    int n = p ? p->nslots : 0, i, k;
    if (n < 0) n = 0;
    if (n > SP_MAX_SLOTS) n = SP_MAX_SLOTS;
    memset(out, 0, SP_MAX_SLOTS * sizeof *out);
    for (i = 0; i < SP_MAX_SLOTS; i++) {
        out[i].effect_id = SP_FX_ID_EMPTY;
        out[i].reg_type = -1;
    }
    if (p) memcpy(out, p->slots, (size_t)n * sizeof *out);
    if (!f || !p || f->ident != sp_fxedit_ident(p)) return n;
    for (i = 0; i < SP_FXE_SLOTS; i++) {
        const sp_fxo_t *o = &f->s[i];
        sp_fx_slot_t *s = &out[i];
        if (!o->type && o->on < 0 && !o->mask && o->sync < 0) continue;
        if (i >= n) n = i + 1;
        if (o->type == 1) {
            memset(s, 0, sizeof *s);
            s->effect_id = SP_FX_ID_EMPTY;
            s->reg_type = -1;
            continue;
        }
        if (o->type >= 2) {
            const sp_fx_reg_t *r = type_reg(o->type);
            const sp_fx_vt *vt = r ? r->vt : NULL;
            /* keep the preset slot's tempo / CC1 flags; bit 2 = Filter or Envelope Filter */
            const ui_fx_type_t *ft = ui_fx_type(o->type - 1);
            uint32_t m = ui_fx_type_mode(ft, i < p->nslots ? s->mode : 0u);
            sp_fx_inst_t def;            /* choice knobs store the choice number */
            if (!ft || !ft->sync) m &= ~1u;   /* no tempo: BPM SYNC off (0.1.24) */
            m &= 0xffu;                  /* an ST3 tempo division belongs to the old effect */
            memset(&def, 0, sizeof def);
            def.id = r ? r->id : SP_FX_ID_EMPTY;
            memset(s, 0, sizeof *s);
            s->present = 1;
            s->mode = m;
            s->effect_id = r ? r->id : SP_FX_ID_EMPTY;
            s->reg_type = -1;
            s->source = SP_SLOT_SRC_STH;
            s->nraw = SP_SLOT_KNOBS;
            /* defaults: a choice knob's default is a knob
               position turned into its choice number (Delay Mode 80 -> 2 Mono),
               the Filter mode keeps its code (0.1.24) */
            for (k = 0; k < SP_SLOT_KNOBS; k++) {
                float d = (vt && vt->def_raw && k < vt->nparams) ? vt->def_raw[k] : 64.0f;
                s->raw[k] = (def.id == 0x4b3u || !(vt && k < vt->nparams)) ? d : sp_fxedit_knob_raw(&def, k, (int)d);
            }
        }
        if (o->on >= 0) s->present = o->on;
        if (o->sync >= 0) s->mode = (s->mode & ~1u) | (o->sync ? 1u : 0u);
        if (o->div) s->mode = (s->mode & ~UI_FXS_DIVS) | o->div;
        if (o->type >= 2 && !(ui_fx_type(o->type - 1) && ui_fx_type(o->type - 1)->sync)) s->mode &= ~1u;
        for (k = 0; k < SP_SLOT_KNOBS; k++) {
            if (!(o->mask & (1u << k))) continue;
            if (k >= s->nraw) {                /* fill the knobs in between */
                int j;
                for (j = s->nraw; j < k; j++) s->raw[j] = 64.0f;
                s->nraw = k + 1;
            }
            s->raw[k] = o->raw[k];
        }
    }
    return n;
}

int sp_fxedit_save(const sp_fxedit_t *f, int slot, char *buf, int len)
{
    const sp_fxo_t *o;
    int n, k;
    if (slot < 0 || slot >= SP_FXE_SLOTS || !buf || len <= 0) return 0;
    o = &f->s[slot];
    n = snprintf(buf, (size_t)len, "%d,%d,%u", o->type, o->on, o->mask);
    for (k = 0; k < SP_SLOT_KNOBS && n > 0 && n < len; k++)
        n += snprintf(buf + n, (size_t)(len - n), ",%d", (int)lrintf(o->raw[k]));
    if (n > 0 && n < len) n += snprintf(buf + n, (size_t)(len - n), ",%d", o->sync);
    if (o->div && n > 0 && n < len) n += snprintf(buf + n, (size_t)(len - n), ",%u", (unsigned)o->div);
    return n < len ? n : len - 1;
}

void sp_fxedit_load(sp_fxedit_t *f, int slot, const char *text)
{
    sp_fxo_t *o;
    char *end;
    int k;
    if (slot < 0 || slot >= SP_FXE_SLOTS || !text) return;
    o = &f->s[slot];
    o->type = (int)strtol(text, &end, 10);
    if (*end == ',') o->on = (int)strtol(end + 1, &end, 10);
    if (*end == ',') o->mask = (unsigned)strtoul(end + 1, &end, 10) & 0xffu;
    for (k = 0; k < SP_SLOT_KNOBS && *end == ','; k++) {
        long v = strtol(end + 1, &end, 10);
        o->raw[k] = v < 0 ? 0.0f : v > 127 ? 127.5f : (float)v;   /* 128: the end of the knob */
    }
    o->sync = *end == ',' ? (int)strtol(end + 1, &end, 10) : -1;   /* older states: none */
    o->div = *end == ',' ? (uint32_t)strtoul(end + 1, &end, 10) & UI_FXS_DIVS : 0u;   /* 0.2.9 */
    if (!(o->div & UI_FXS_USER)) o->div = 0;
    if (o->sync > 1) o->sync = 1;
    if (o->sync < -1) o->sync = -1;
    if (o->type < 0 || o->type >= sp_fxedit_type_count()) o->type = 0;
    if (o->on > 1) o->on = 1;
    if (o->on < -1) o->on = -1;
}

int sp_fxedit_has_tempo(uint32_t id)
{
    /* Delay, Filter / Envelope Filter, Flanger, Auto Pan, Tremolo, Slicer */
    return id == 0x4b4u || id == 0x4b3u || id == 0x4bau || id == 0x4b6u || id == 0x4b5u || id == 0x4b8u
           || ui_fxsync_has(id);   /* 0.2.9: ST3 effects with a rate or a time */
}

int sp_fxedit_div_knob(const sp_fx_inst_t *in, int i)
{
    return in && in->vt && in->id == 0x4b4u && i == 2 && (in->mode & 1u);
}

static int is_reverb(const sp_fx_inst_t *in)
{
    return in && (in->id == 0x4c4u || in->id == 0x4c5u);
}

int sp_fxedit_vis(const sp_fx_inst_t *in, int i)
{
    static const int8_t REV[5] = {0, 1, 2, 4, 3};
    /* Channel Strip shows Low Gain, Mid Freq, Mid Gain, High Gain, Comp, Gain
     * (screen capture of the original, 2026-11-30) */
    static const int8_t CS[6] = {3, 2, 1, 0, 4, 5};
    if (in && (in->id == 0x4c7u || in->id == 0x4b1u) && i >= 0 && i < 6) return CS[i];
    return is_reverb(in) && i >= 0 && i < 5 ? REV[i] : i;
}

static const sp_fx_inst_t *live(const sp_fx_chain_t *c, int slot, int i)
{
    const sp_fx_inst_t *in;
    if (!c || slot < 0 || slot >= c->nslots || slot >= SP_MAX_SLOTS) return NULL;
    in = &c->slot[slot];
    if (!in->vt || i < 0 || i >= in->vt->nparams || i >= SP_FX_MAX_PARAMS) return NULL;
    return in;
}

/* Choice knobs and the names their choices show. The knob holds the choice
 * number; the filter mode holds a code (slope in bits 0-2, type in bits 3-4). */
static const struct { uint16_t id; uint8_t i, n; const char *s; } k_choices[] = {
    {0x4b2u, 1, 5, "Clip 1|Clip 2|Rect|Dist1|Dist2"},
    {0x4b3u, 4, 9, "6dB LP|6dB BP|6dB HP|12dB LP|12dB BP|12dB HP|24dB LP|24dB BP|24dB HP"},
    {0x4b4u, 0, 4, "Dly LCR|Dly LR|Mono|Doubler"},
    {0x4b8u, 0, 50, NULL},                      /* pattern 1 .. 50 */
    {0x4c4u, 4, 2, "Medium|Large"},
    {0x4c5u, 4, 2, "Medium|Large"},
    {0x4e4u, 0, 5, "Tube 1|Tube 2|Tube 3|Tube 4|Tube 5"},
    {0x4e5u, 0, 9, "Little|1x12|1x12 II|4x10 V|4x10 M|4x12 V|4x12 M|2x12|Direct"},
    {0x4e5u, 1, 2, "Cndenser|Dynamic"},
    {0x4e5u, 2, 2, "Near|Far"},
    {0x4e5u, 3, 2, "In Axis|Off Axis"},
    {0x4e8u, 0, 7, "Clean|Brit AC|Mellow|Crunch|Lead1|Lead2|Fuzz"},
    /* SampleTank 3 effects: names in src_ui/ui_fx3.h */
    {0x4f3u, 0, 5, NULL}, {0x4f3u, 7, 5, NULL}, {0x4f6u, 3, 3, NULL}, {0x4fau, 7, 3, NULL},
    {0x4fbu, 1, 4, NULL}, {0x4fbu, 4, 5, NULL}, {0x4fcu, 0, 2, NULL}, {0x4fcu, 4, 2, NULL},
    {0x4feu, 2, 2, NULL}, {0x4ffu, 0, 2, NULL}, {0x500u, 2, 2, NULL}, {0x502u, 1, 5, NULL},
    {0x503u, 2, 2, NULL}, {0x504u, 0, 6, NULL}, {0x505u, 1, 4, NULL}, {0x505u, 4, 7, NULL},
    {0x505u, 6, 3, NULL}, {0x506u, 7, 2, NULL}, {0x509u, 0, 18, NULL}, {0x50au, 0, 10, NULL},
    {0x50au, 5, 2, NULL}, {0x50bu, 1, 2, NULL},
};

static const uint8_t k_filtcodes[9] = {1, 9, 17, 2, 10, 18, 4, 12, 20};

static int choice_of(const sp_fx_inst_t *in, int i)
{
    size_t k;
    for (k = 0; in && k < sizeof k_choices / sizeof k_choices[0]; k++)
        if (k_choices[k].id == in->id && k_choices[k].i == i) return (int)k;
    return -1;
}

/* choice number of a stored value */
static int choice_index(const sp_fx_inst_t *in, int k, float raw)
{
    int x = (int)lrintf(raw);
    if (in->id == 0x4b3u) {                     /* slope 1: 6 dB, 4: 24 dB, else 12 dB */
        int t = x & 7, y = x & 0x18;
        x = (t == 1 ? 0 : (t == 4 ? 6 : 3)) + (y == 8 ? 1 : (y == 0x10 ? 2 : 0));
    }
    if (x < 0) x = 0;
    if (x > k_choices[k].n - 1) x = k_choices[k].n - 1;
    return x;
}

float sp_fxedit_knob_raw(const sp_fx_inst_t *in, int i, int v)
{
    int k = choice_of(in, i), x;
    if (v < 0) v = 0;
    if (v > 127) v = 127;
    if (k < 0) return ui_fx3_is(in->id) ? ui_fx3_raw(v) : (float)v;
    x = (int)((k_choices[k].n - 1 + 0.999999) * v / 127.0);   /* the original's rounding */
    if (x > k_choices[k].n - 1) x = k_choices[k].n - 1;
    return in->id == 0x4b3u ? (float)k_filtcodes[x] : (float)x;
}

int sp_fxedit_choice(const sp_fx_inst_t *in, int i, float bpm, int *n)
{
    int k = choice_of(in, i);
    if (k >= 0) return *n = k_choices[k].n, choice_index(in, k, in->raw[i]);
    if (sp_fxedit_div_knob(in, i)) return *n = 9, ui_div_index(in->raw[i]);
    return ui_fxsync_get(in->id, in->mode, i, in->raw, bpm, n);
}

float sp_fxedit_choice_raw(const sp_fx_inst_t *in, int i, int x)
{
    if (sp_fxedit_div_knob(in, i)) return UI_DIV_T[x];
    return in->id == 0x4b3u ? (float)k_filtcodes[x] : (float)x;
}

int sp_fxedit_raw_knob(const sp_fx_inst_t *in, int i, float raw)
{
    int k = choice_of(in, i), v;
    if (k >= 0) return (int)lrint(choice_index(in, k, raw) * 127.0 / (k_choices[k].n - 1));
    v = (int)lrintf(raw);
    return v < 0 ? 0 : (v > 127 ? 127 : v);
}

static int choice_text(const sp_fx_inst_t *in, int i, char *buf, int len)
{
    int k = choice_of(in, i), x, n;
    const char *p;
    if (k < 0) return -1;
    x = choice_index(in, k, in->raw[i]);
    p = k_choices[k].s ? k_choices[k].s : ui_fx3_labels(in->id, i);
    if (!p) {                      /* numbered choices */
        n = snprintf(buf, (size_t)len, "%d", x + 1);
        return n < len ? n : len - 1;
    }
    {
        for (; x > 0 && *p; p++)
            if (*p == '|') x--;
        n = 0;
        while (p[n] && p[n] != '|' && n < len - 1) {
            buf[n] = p[n];
            n++;
        }
        buf[n] = 0;
        return n;
    }
}

/* Mix knobs shown 0 .. 100 % (whole part of raw * 100 / 128) */
static int mix_knob(const sp_fx_inst_t *in, int i)
{
    return (in->id == 0x4b4u && i == 3) || (in->id == 0x4bau && i == 3) || (in->id == 0x4bbu && i == 2)
           || (in->id == 0x4c8u && i == 2);
}

int sp_fxedit_pname(const sp_fx_chain_t *c, int slot, int i, char *buf, int len)
{
    const sp_fx_inst_t *in = c && slot >= 0 && slot < c->nslots && slot < SP_MAX_SLOTS ? &c->slot[slot] : NULL;
    int n;
    i = sp_fxedit_vis(in, i);
    in = live(c, slot, i);
    if (!in || !in->vt->pname || !in->vt->pname[i]) return 0;
    /* every mix knob named Level reads Dry/Wet on the original, except the
     * tone control's output level */
    n = snprintf(buf, (size_t)len, "%s",
                 !strcmp(in->vt->pname[i], "Level") && in->id != 0x4e4u ? "Dry/Wet" : in->vt->pname[i]);
    return n < len ? n : len - 1;
}

int sp_fxedit_pdisplay(const sp_fx_chain_t *c, int slot, int i, float bpm, char *buf, int len)
{
    const sp_fx_inst_t *in = c && slot >= 0 && slot < c->nslots && slot < SP_MAX_SLOTS ? &c->slot[slot] : NULL;
    const char *u;
    float x;
    int n;
    i = sp_fxedit_vis(in, i);
    in = live(c, slot, i);
    if (!in) {                 /* no knob here: empty */
        if (len > 0) buf[0] = 0;
        return 0;
    }
    u = in->vt->units && in->vt->units[i] ? in->vt->units[i] : "";
    if ((n = choice_text(in, i, buf, len)) >= 0) return n;
    if (mix_knob(in, i)) {
        n = snprintf(buf, (size_t)len, "%d %%", (int)(in->raw[i] * 100.0f / 128.0f));
        return n < len ? n : len - 1;
    }
    if (sp_fxedit_div_knob(in, i)) {            /* BPM SYNC: a division */
        n = snprintf(buf, (size_t)len, "%s", UI_DIV_N[ui_div_index(in->raw[i])]);
        return n < len ? n : len - 1;
    }
    if ((n = ui_fxsync_display(in->id, in->mode, i, in->raw, bpm, buf, len)) > 0) return n < len ? n : len - 1;
    {   /* ST3 tempo division in the slot mode (0.2.3): the synced knob shows it */
        unsigned dn = (in->mode >> 8) & 0xffu, dk = (in->mode >> 16) & 3u;
        int sj = in->id == 0x4b8u ? 4 : (in->id == 0x4e2u || in->id == 0x4edu) ? 0
               : (in->id == 0x4b5u || in->id == 0x4b6u || in->id == 0x4bbu) ? 1 : -1;
        if (dn && (in->mode & 1u) && i == sj) {
            n = snprintf(buf, (size_t)len, "1/%u%s", dn, dk == 1u ? "t" : dk == 2u ? "d" : "");
            return n < len ? n : len - 1;
        }
    }
    if ((in->id == 0x4b5u || in->id == 0x4b6u) && i == 1 && (in->mode & 1u)) {
        /* Speed with BPM SYNC: rate per beat, as the effect runs it.
         * Tremolo: cycles per beat 1.5 * 2^(1.7 v); Auto Pan: sweeps per beat
         * 1 / (0.11 * 7^(1.42 (1 - v))), v = raw / 128. */
        float v = in->raw[i] / 128.0f;
        x = in->id == 0x4b5u ? 1.5f * powf(2.0f, 1.7f * v) : 1.0f / (0.11f * powf(7.0f, 1.42f * (1.0f - v)));
        n = ui_fmt_num(buf, len, x, "/beat");
        return n < len ? n : len - 1;
    }
    if (in->id == 0x4b3u && i == 3) {
        /* Filter Rate: the original shows BPM / 60 * v * 2.84375 Hz (0 .. 5.6 Hz
         * at 120 BPM, ui_display.md), not the LFO law of the effect */
        float bpm = (in->mode & 1u) && c->spb > 0.0f ? c->fs * 60.0f / c->spb : 120.0f;
        n = ui_fmt_num(buf, len, bpm / 60.0f * (in->raw[i] / 128.0f) * 2.84375f, u);
        return n < len ? n : len - 1;
    }
    if (is_reverb(in) && i >= 2) {
        /* Density: 0..100, Dry/Wet: 0..100 %, Size: Medium (0) or Large,
         * as the original shows them (whole part of raw * 100 / 128) */
        if (i == 4)
            n = snprintf(buf, (size_t)len, "%s", in->raw[i] < 1.0f ? "Medium" : "Large");
        else
            n = snprintf(buf, (size_t)len, "%d%s", (int)(in->raw[i] * 100.0f / 128.0f), i == 3 ? " %" : "");
        return n < len ? n : len - 1;
    }
    if (in->id == 0x4b4u && i == 2) {
        /* Delay time without sync: the original shows the knob / 60 s,
         * unclamped (ui_display.md 0.4) */
        n = ui_fmt_num(buf, len, in->raw[i] / 60.0f, u);
        return n < len ? n : len - 1;
    }
    if ((n = ui_fx3_text(in->id, i, in->raw, buf, len)) >= 0) return n < len ? n : len - 1;
    if (in->vt->law) {
        /* law input = raw / 128, the parameter table's scale [INFERE] */
        x = in->vt->law(i, in->raw[i] / 128.0f);
        if ((!strcmp(u, "dB") && !(x > -150.0f))   /* level 0: "Off" (ui_display.md 0.4) */
            || ((in->id == 0x4b1u || in->id == 0x4c7u) && i == 4 && in->raw[i] == 0.0f))   /* Comp off */
            n = snprintf(buf, (size_t)len, "Off");
        else if ((in->id == 0x4b5u && i == 0) || (in->id == 0x4b8u && i == 1))
            n = snprintf(buf, (size_t)len, "%d%s%s", (int)x, u[0] ? " " : "", u);   /* Depth: whole, truncated */
        else
            n = ui_fmt_num(buf, len, x, u);   /* format of the original (src_ui/ui_fmt.h) */
    } else {
        n = snprintf(buf, (size_t)len, "%d%s%s", (int)lrintf(in->raw[i]), u[0] ? " " : "", u);
    }
    return n < len ? n : len - 1;
}
