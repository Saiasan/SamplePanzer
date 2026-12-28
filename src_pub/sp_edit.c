/* sp_edit.c - SamplePanzer, preset editor (lot P3-L5).
 *
 * Clean-room: handoff/specs_pub/engine_edit.md only. See sp_edit.h.
 *
 * Record words used (header of the v0x200 runtime image, word = offset/4):
 *   +0x00/+0x04 tune (octaves, channel 0/1)   +0x48 volume dB
 *   +0x4c cutoff Hz   +0x50 resonance   +0x58 filter type   +0x5c slope
 *   +0x60..+0x70 amp A/H/D/S/R   +0x74..+0x84 mod A/H/D/S/R
 *   +0x88 LFO shape   +0x8c LFO rate   +0x90 LFO delay   +0x94 LFO depth
 *   +0x98 flags (bit 0 = LFO free running)
 * The voice engine of this edition reads only the tune words and the entry
 * list today; the other header words are written for the lots that will
 * read them (amp/mod envelopes, filter, LFO).
 */
#include "sp_edit.h"
#include "ui_pitchk.h"
#include "ui_env.h"
#include "ui_fmt.h"
#include "ui_keys.h"
#include "ui_filter3.h"
#include "fmt_engine.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W_TUNE0   (0x00 / 4)
#define W_TUNE1   (0x04 / 4)
#define W_VOLUME  (0x48 / 4)
#define W_CUTOFF  (0x4c / 4)
#define W_RESO    (0x50 / 4)
#define W_FTYPE   (0x58 / 4)
#define W_SLOPE   (0x5c / 4)
#define W_AMP_A   (0x60 / 4)
#define W_MOD_A   (0x74 / 4)
#define W_LFO_SHP (0x88 / 4)
#define W_LFO_RT  (0x8c / 4)
#define W_LFO_DL  (0x90 / 4)
#define W_LFO_DP  (0x94 / 4)

#define FILTER_OFF_HZ 60000.0f   /* cutoff at or above: filter off (2) */
#define ENV_T_MIN 0.01f
#define ENV_T_MAX 30.0f

enum { K_HDR, K_STD, K_STORE, K_NOTE };

typedef struct {
    const char *key;
    int kind;
    int lo, hi;            /* knob range (params.json) */
    int src, dst;          /* K_STD: entry source / destination */
    float step;            /* K_STD: entry amount per knob unit */
} ed_def_t;

/* Standard knob amounts (engine_edit.md 3): pitch destinations are in
 * octaves, so a 0.1 semitone step is 0.1/12 [INFERE units]. */
static const ed_def_t k_def[SP_ED_COUNT] = {
    {"transpose", K_HDR, -24, 24, 0, 0, 0},
    {"fine", K_HDR, -50, 50, 0, 0, 0},
    {"volume", K_HDR, -24, 12, 0, 0, 0},
    {"pan", K_STORE, -64, 63, 0, 0, 0},          /* output balance, host layer */
    {"cutoff", K_HDR, -63, 63, 0, 0, 0},
    {"reso", K_HDR, -63, 63, 0, 0, 0},
    {"ftype", K_HDR, 0, 3, 0, 0, 0},
    {"slope", K_HDR, 0, 3, 0, 0, 0},
    {"amp_a", K_HDR, -63, 63, 0, 0, 0},
    {"amp_h", K_HDR, -63, 63, 0, 0, 0},
    {"amp_d", K_HDR, -63, 63, 0, 0, 0},
    {"amp_s", K_HDR, -63, 63, 0, 0, 0},
    {"amp_r", K_HDR, -63, 63, 0, 0, 0},
    {"mod_a", K_HDR, -63, 63, 0, 0, 0},
    {"mod_h", K_HDR, -63, 63, 0, 0, 0},
    {"mod_d", K_HDR, -63, 63, 0, 0, 0},
    {"mod_s", K_HDR, -63, 63, 0, 0, 0},
    {"mod_r", K_HDR, -63, 63, 0, 0, 0},
    {"lfo_shape", K_HDR, 0, 5, 0, 0, 0},
    {"lfo_rate", K_HDR, -63, 63, 0, 0, 0},
    {"lfo_depth", K_HDR, -64, 1100, 0, 0, 0},
    {"lfo_delay", K_HDR, -63, 63, 0, 0, 0},
    {"lfo_free", K_HDR, 0, 2, 0, 0, 0},
    {"env2_filter", K_STD, -100, 100, 5, 4, 0.1f},
    {"env2_pitch", K_STD, -240, 240, 5, 0, 0.1f / 12.0f},
    {"bender", K_STD, -24, 24, 6, 0, 1.0f / 12.0f},
    {"vel_amp", K_STD, -60, 60, 1, 3, 1.0f},
    {"vel_filter", K_STD, -100, 100, 1, 4, 0.1f},
    {"vel_pitch", K_STD, -240, 240, 1, 0, 0.1f / 12.0f},
    {"vel_env2s", K_STD, -60, 60, 1, 24, 1.0f},   /* dest 24: stored, not read */
    {"vel_lfo", K_STD, -100, 100, 1, 7, 0.2f},
    {"vel_res", K_STD, -100, 100, 1, 5, 0.1f},
    {"lfo_level", K_STD, -60, 1100000, 2, 3, 1.0f},
    {"lfo_pitch", K_STD, -480, 1100000, 2, 0, 0.1f / 12.0f},
    {"lfo_filter", K_STD, -100, 1100000, 2, 4, 0.1f},
    {"lfo2_level", K_STD, -60, 1100000, 3, 3, 1.0f},
    {"lfo2_pitch", K_STD, -480, 1100000, 3, 0, 0.1f / 12.0f},
    {"lfo2_filter", K_STD, -100, 1100000, 3, 4, 0.1f},
    {"lfo2_pan", K_STD, -60, 60, 3, 8, 1.0f / 60.0f},
    {"vmode", K_STORE, 0, 4, 0, 0, 0},
    {"ptime", K_STORE, -63, 63, 0, 0, 0},
    {"pcurve", K_STORE, -90, 200, 0, 0, 0},
    {"lfo2_shape", K_STORE, 0, 5, 0, 0, 0},
    {"lfo2_rate", K_STORE, -63, 63, 0, 0, 0},
    {"lfo2_depth", K_STORE, -100, 1100, 0, 0, 0},
    {"part_transp", K_NOTE, -48, 48, 0, 0, 0},
    {"key_lo", K_NOTE, 0, 127, 0, 0, 0},
    {"key_hi", K_NOTE, -127, 0, 0, 0, 0},
    {"vel_lo", K_NOTE, 0, 126, 0, 0, 0},
    {"vel_hi", K_NOTE, -126, 0, 0, 0, 0},
    {"lfo_sync", K_HDR, 0, 1, 0, 0, 0},
    {"lfo2_sync", K_STORE, 0, 1, 0, 0, 0},
    {"ftype3", K_HDR, 0, UI_F3_N - 1, 0, 0, 0},
    {"slope3", K_HDR, 0, UI_S3_N - 1, 0, 0, 0},
    {"lfo_phase", K_STORE, -180, 180, 0, 0, 0},
    {"lfo_fade", K_STORE, -63, 63, 0, 0, 0},
    {"cut3", K_HDR, 0, 127, 0, 0, 0},
};

/* region engine UI order (src_fmt/fmt_engine.h FMT_UI_*) */
static const int k_fe_map[FMT_UI_L1SYNC_HZ] = {
    SP_ED_TRANSPOSE, SP_ED_FINE, SP_ED_VOLUME, SP_ED_CUTOFF, SP_ED_RESO, SP_ED_FTYPE, SP_ED_SLOPE,
    SP_ED_AMP_A, SP_ED_AMP_H, SP_ED_AMP_D, SP_ED_AMP_S, SP_ED_AMP_R,
    SP_ED_MOD_A, SP_ED_MOD_H, SP_ED_MOD_D, SP_ED_MOD_S, SP_ED_MOD_R,
    SP_ED_LFO_SHAPE, SP_ED_LFO_RATE, SP_ED_LFO_DEPTH, SP_ED_LFO_DELAY, SP_ED_LFO_FREE,
    SP_ED_ENV2_FILTER, SP_ED_ENV2_PITCH, SP_ED_BENDER, SP_ED_VEL_AMP, SP_ED_VEL_FILTER,
    SP_ED_VEL_PITCH, SP_ED_VEL_ENV2S, SP_ED_VEL_LFO, SP_ED_VEL_RES,
    SP_ED_LFO_LEVEL, SP_ED_LFO_PITCH, SP_ED_LFO_FILTER,
    SP_ED_LFO2_LEVEL, SP_ED_LFO2_PITCH, SP_ED_LFO2_FILTER, SP_ED_LFO2_PAN,
    SP_ED_LFO2_SHAPE, SP_ED_LFO2_RATE, SP_ED_LFO2_DEPTH,
    SP_ED_VMODE, SP_ED_PTIME, SP_ED_PCURVE };

void sp_edit_fmt_ui(const sp_edit_t *e, float bpm, float ref_cut, float *u)
{
    const float *v = e->v;
    int i;
    for (i = 0; i < FMT_UI_L1SYNC_HZ; i++) u[i] = v[k_fe_map[i]];
    u[FMT_UI_L1SYNC_HZ] = v[SP_ED_LFO_SYNC] != 0.0f && bpm > 0.0f ? ui_lfo_sync_hz((int)v[SP_ED_LFO_RATE], bpm) : 0.0f;
    u[FMT_UI_L2SYNC_HZ] = v[SP_ED_LFO2_SYNC] != 0.0f && bpm > 0.0f ? ui_lfo_sync_hz((int)v[SP_ED_LFO2_RATE], bpm) : 0.0f;
    u[FMT_UI_FTYPE3] = v[SP_ED_FTYPE3];
    u[FMT_UI_SLOPE3] = v[SP_ED_SLOPE3];
    u[FMT_UI_LPHASE] = v[SP_ED_LFO_PHASE];
    u[FMT_UI_LFADE] = v[SP_ED_LFO_FADE];
    u[FMT_UI_CUTOFF] = (float)ui_cut_steps((int)v[SP_ED_CUT3], v[SP_ED_CUTOFF], ref_cut);
}

/* An edit in knob steps (LFO amounts: ui_pitchk.h). */
static float units(int idx, float v)
{
    return ui_amt_units(v, k_def[idx].step == 1.0f ? 1 : 10);
}

/* FMT_UI index of an edit, -1 none */
static int fe_index(int idx)
{
    int i;
    if (idx == SP_ED_LFO_PHASE) return FMT_UI_LPHASE;
    if (idx == SP_ED_LFO_FADE) return FMT_UI_LFADE;
    for (i = 0; i < FMT_UI_L1SYNC_HZ; i++)
        if (k_fe_map[i] == idx) return i;
    return -1;
}

int sp_edit_index(const char *key)
{
    int i;
    if (!key) return -1;
    for (i = 0; i < SP_ED_COUNT; i++)
        if (strcmp(k_def[i].key, key) == 0) return i;
    return -1;
}

const char *sp_edit_key(int idx)
{
    return (idx >= 0 && idx < SP_ED_COUNT) ? k_def[idx].key : NULL;
}

void sp_edit_clear(sp_edit_t *e)
{
    float b = e->bpm;
    memset(e, 0, sizeof *e);
    e->bpm = b;
}

int sp_edit_set_bpm(sp_edit_t *e, float bpm)
{
    if (!e || !(bpm >= 0.0f) || bpm == e->bpm) return 0;
    e->bpm = bpm;
    return e->v[SP_ED_LFO_SYNC] != 0.0f ? SP_EDF_VIEW : 0;
}

int sp_edit_set(sp_edit_t *e, int idx, const char *val)
{
    float v;
    if (!e || idx < 0 || idx >= SP_ED_COUNT || !val) return 0;
    v = (float)lrint(atof(val));                  /* integer knobs */
    if (v < (float)k_def[idx].lo) v = (float)k_def[idx].lo;
    if (v > (float)k_def[idx].hi) v = (float)k_def[idx].hi;
    if (v == e->v[idx]) return 0;
    e->v[idx] = v;
    switch (k_def[idx].kind) {
    case K_HDR:
    case K_STD: return SP_EDF_VIEW;
    case K_NOTE: return SP_EDF_NOTE;
    default: return 0;
    }
}

int sp_edit_has_view(const sp_edit_t *e)
{
    int i;
    for (i = 0; i < SP_ED_COUNT; i++)
        if ((k_def[i].kind == K_HDR || k_def[i].kind == K_STD) && e->v[i] != 0.0f) return 1;
    return 0;
}

/* ---- laws (engine_edit.md 2) -------------------------------------------- */

static float oct(float v, float d)
{
    return exp2f(v / d);
}

static float getf(const uint32_t *w, int i)
{
    union { uint32_t u; float f; } c;
    c.u = w[i];
    return c.f;
}

static void setf(uint32_t *w, int i, float f)
{
    union { uint32_t u; float f; } c;
    c.f = f;
    w[i] = c.u;
}

static float env_time(float t, float v)
{
    if (v == 0.0f) return t;
    t = (t > ENV_T_MIN ? t : ENV_T_MIN) * oct(v, 8.0f);
    return t > ENV_T_MAX ? ENV_T_MAX : t;
}

static float clampf(float x, float lo, float hi)
{
    return x < lo ? lo : (x > hi ? hi : x);
}

/* One envelope (A, H, D, S, R at words a..a+4). */
static void env_laws(uint32_t *w, int a, const float *v)
{
    int k;
    for (k = 0; k < 5; k++) {
        if (v[k] == 0.0f) continue;
        if (k == 3) setf(w, a + 3, clampf(getf(w, a + 3) + v[3] / 63.0f, -1.0f, 0.0f));
        else setf(w, a + k, env_time(getf(w, a + k), v[k]));
    }
}

static void tune_laws(uint32_t *w, const sp_edit_t *e)
{
    float d = e->v[SP_ED_TRANSPOSE] / 12.0f + e->v[SP_ED_FINE] / 1200.0f;
    if (d == 0.0f) return;
    /* the law names +0x00; channel 1 tune (+0x04) moves with it so that a
     * two-channel layer stays in tune with itself [INFERE] */
    setf(w, W_TUNE0, getf(w, W_TUNE0) + d);
    setf(w, W_TUNE1, getf(w, W_TUNE1) + d);
}

static void header_laws(uint32_t *w, const sp_edit_t *e)
{
    static const uint32_t slope_of[4] = {0, 1, 2, 4};
    const float *v = e->v;
    float c;
    tune_laws(w, e);
    if (v[SP_ED_VOLUME] != 0.0f) setf(w, W_VOLUME, getf(w, W_VOLUME) + v[SP_ED_VOLUME]);
    c = getf(w, W_CUTOFF);
    if (c >= FILTER_OFF_HZ) {
        /* a filter that is off turns on when the cutoff is lowered or a type
         * or slope is forced (2) */
        if (v[SP_ED_CUTOFF] < 0.0f || v[SP_ED_FTYPE] != 0.0f || v[SP_ED_SLOPE] != 0.0f ||
            ui_f3_st2_type((int)v[SP_ED_FTYPE3]) >= 0 || v[SP_ED_SLOPE3] != 0.0f)
            setf(w, W_CUTOFF, 20000.0f * oct(v[SP_ED_CUTOFF] < 0.0f ? v[SP_ED_CUTOFF] : 0.0f, 8.0f));
    } else if (v[SP_ED_CUTOFF] != 0.0f) {
        setf(w, W_CUTOFF, clampf(c * oct(v[SP_ED_CUTOFF], 8.0f), 20.0f, 40000.0f));
    }
    if (v[SP_ED_RESO] != 0.0f)   /* knob law of the original (src_ui/ui_fmt.h) */
        setf(w, W_RESO, (float)ui_res_edit(getf(w, W_RESO), (int)v[SP_ED_RESO]));
    /* type / slope / shape are integer fields (engine_sti 8 copies 0/1/2 and
     * 1/2/4 there) [INFERE] */
    if (v[SP_ED_FTYPE] != 0.0f) w[W_FTYPE] = (uint32_t)(v[SP_ED_FTYPE] - 1.0f);
    if (v[SP_ED_SLOPE] != 0.0f) w[W_SLOPE] = slope_of[(int)v[SP_ED_SLOPE] & 3];
    /* 0.2.6 type and slope over the ones above: family, poles 1/2/4 */
    if (ui_f3_st2_type((int)v[SP_ED_FTYPE3]) >= 0) w[W_FTYPE] = (uint32_t)ui_f3_st2_type((int)v[SP_ED_FTYPE3]);
    if (ui_s3_st2_topo((int)v[SP_ED_SLOPE3])) w[W_SLOPE] = ui_s3_st2_topo((int)v[SP_ED_SLOPE3]);
    if ((int)v[SP_ED_FTYPE3] == UI_F3_OFF) { setf(w, W_CUTOFF, FILTER_OFF_HZ); w[W_FTYPE] = 0; w[W_SLOPE] = 1; }
    env_laws(w, W_AMP_A, &v[SP_ED_AMP_A]);
    env_laws(w, W_MOD_A, &v[SP_ED_MOD_A]);
    if (v[SP_ED_LFO_SHAPE] != 0.0f) w[W_LFO_SHP] = (uint32_t)(v[SP_ED_LFO_SHAPE] - 1.0f);
    if (v[SP_ED_LFO_SYNC] != 0.0f) {
        /* BPM SYNC: the rate knob is a division; no host tempo = preset rate */
        if (e->bpm > 0.0f)
            setf(w, W_LFO_RT, clampf(ui_lfo_sync_hz((int)v[SP_ED_LFO_RATE], e->bpm), 0.01f, 50.0f));
    } else if (v[SP_ED_LFO_RATE] != 0.0f)
        setf(w, W_LFO_RT, clampf(getf(w, W_LFO_RT) * oct(v[SP_ED_LFO_RATE], 8.0f), 0.01f, 50.0f));
    if (v[SP_ED_LFO_DELAY] != 0.0f) setf(w, W_LFO_DL, (float)ui_delay_edit(getf(w, W_LFO_DL), (int)v[SP_ED_LFO_DELAY]));
    if (v[SP_ED_LFO_DEPTH] != 0.0f)
        setf(w, W_LFO_DP, (float)ui_depth_edit(getf(w, W_LFO_DP), (int)v[SP_ED_LFO_DEPTH]));
    if (v[SP_ED_LFO_FREE] == 1.0f) w[SP_FXR_FLAGS_W] &= ~1u;
    else if (v[SP_ED_LFO_FREE] == 2.0f) w[SP_FXR_FLAGS_W] |= 1u;
}

/* ---- view --------------------------------------------------------------- */

static void put_entry(uint32_t *w, uint32_t src, uint32_t dst, float off)
{
    w[0] = src;
    w[1] = dst;
    setf(w, 2, off);
    w[3] = 0xffffffffu;          /* idx -1: no table factor */
    setf(w, 4, 0.0f);            /* mul */
    w[5] = 0;                    /* mode 0 */
}

static int std_count(const sp_edit_t *e)
{
    int i, n = 0;
    for (i = 0; i < SP_ED_COUNT; i++)
        if (k_def[i].kind == K_STD && e->v[i] != 0.0f) n++;
    return n;
}

static int hdr_any(const sp_edit_t *e)
{
    int i;
    for (i = 0; i < SP_ED_COUNT; i++)
        if (k_def[i].kind == K_HDR && e->v[i] != 0.0f) return 1;
    return 0;
}

/* Copy record r into d with the edits. synth = 1: r is the empty record of a
 * layer that has none; only the tune law and the entries apply to it (the
 * other header words have no source value) [INFERE]. */
static int edit_record(sp_fx_record_t *d, const sp_fx_record_t *r, const sp_edit_t *e, int synth)
{
    uint32_t nent = r ? r->nent : 0, nw = r ? r->nwords : 0, end, add, need, tail, i;
    int k = std_count(e), need_std = nent == 0;
    uint32_t *w;
    if (r && !r->w) nw = 0;
    if (nw < SP_FXR_HDR_WORDS) nent = 0, need_std = 1;
    end = SP_FXR_HDR_WORDS + SP_FXR_ENT_WORDS * nent;   /* first word after the entries */
    if (end > nw) {                                      /* short record: keep what is there */
        nent = nw > SP_FXR_HDR_WORDS ? (nw - SP_FXR_HDR_WORDS) / SP_FXR_ENT_WORDS : 0;
        end = SP_FXR_HDR_WORDS + SP_FXR_ENT_WORDS * nent;
        if (end > nw) end = nw;
    }
    add = (uint32_t)k + (need_std && k > 0 ? 1u : 0u);
    tail = nw > end ? nw - end : 0;
    need = (end > SP_FXR_HDR_WORDS ? end : SP_FXR_HDR_WORDS) + SP_FXR_ENT_WORDS * add + tail;
    w = calloc(need ? need : 1, sizeof *w);
    if (!w) return -1;
    if (nw) memcpy(w, r->w, (size_t)(end < nw ? end : nw) * sizeof *w);
    if (end < SP_FXR_HDR_WORDS) end = SP_FXR_HDR_WORDS;
    if (tail) memcpy(w + end + SP_FXR_ENT_WORDS * add, r->w + (nw - tail), (size_t)tail * sizeof *w);
    if (synth) tune_laws(w, e);
    else if (hdr_any(e)) header_laws(w, e);
    i = end;
    if (need_std && k > 0) {
        /* a record without entries plays the standard envelope entry
         * (4, 3, 96); keep it before the knobs (sp_voice.c default) */
        put_entry(w + i, 4, 3, 96.0f);
        i += SP_FXR_ENT_WORDS;
    }
    {
        int j;
        for (j = 0; j < SP_ED_COUNT; j++) {
            if (k_def[j].kind != K_STD || e->v[j] == 0.0f) continue;
            put_entry(w + i, (uint32_t)k_def[j].src, (uint32_t)k_def[j].dst, units(j, e->v[j]) * k_def[j].step);
            i += SP_FXR_ENT_WORDS;
        }
    }
    /* entry end word follows the count when it held it [INFERE] */
    if (!synth && nw > SP_FXR_END_W && r->w[SP_FXR_END_W] == nent) w[SP_FXR_END_W] = nent + add;
    d->nwords = need;
    d->w = w;
    d->nent = nent + add;
    d->from_v101 = r ? r->from_v101 : 0;
    return 0;
}

static const sp_fx_record_t *rec0(const sp_preset_t *p);

void sp_edit_view_free(sp_preset_t *v)
{
    uint32_t i;
    if (!v) return;
    if (v->fxrec)
        for (i = 0; i < v->nfxrec; i++) free(v->fxrec[i].w);
    free(v->fxrec);
    free(v->layers);
    free(v);
}

sp_preset_t *sp_edit_view(const sp_edit_t *e, const sp_preset_t *src)
{
    sp_preset_t *v;
    uint32_t i, nrec, orphan = 0;
    int need_synth;
    sp_edit_t rel;
    if (!e || !src || !src->layers || src->nlayer == 0 || !sp_edit_has_view(e)) return NULL;
    nrec = src->fxrec ? src->nfxrec : 0;
    if (e->v[SP_ED_CUT3] != 0.0f) {   /* one interval for every layer */
        const sp_fx_record_t *r0 = rec0(src);
        rel = *e;
        rel.v[SP_ED_CUTOFF] = (float)ui_cut_steps((int)e->v[SP_ED_CUT3], 0.0, r0 ? sp_fxr_f(r0, W_CUTOFF) : 0.0f);
        e = &rel;
    }
    for (i = 0; i < src->nlayer; i++)
        if (src->layers[i].fx_index >= nrec) orphan++;
    /* a layer without a record needs one for the knobs or the tune */
    need_synth = orphan > 0 && (std_count(e) > 0 || e->v[SP_ED_TRANSPOSE] != 0.0f || e->v[SP_ED_FINE] != 0.0f);
    v = malloc(sizeof *v);
    if (!v) return NULL;
    *v = *src;
    v->layers = malloc(src->nlayer * sizeof *v->layers);
    v->nfxrec = 0;
    v->fxrec = calloc(nrec + (need_synth ? 1u : 0u) + 1u, sizeof *v->fxrec);
    if (!v->layers || !v->fxrec) {
        sp_edit_view_free(v);
        return NULL;
    }
    memcpy(v->layers, src->layers, src->nlayer * sizeof *v->layers);
    for (i = 0; i < nrec; i++) {
        if (edit_record(&v->fxrec[i], &src->fxrec[i], e, 0) != 0) {
            sp_edit_view_free(v);
            return NULL;
        }
        v->nfxrec = i + 1;
    }
    if (need_synth) {
        if (edit_record(&v->fxrec[nrec], NULL, e, 1) != 0) {
            sp_edit_view_free(v);
            return NULL;
        }
        v->nfxrec = nrec + 1;
        for (i = 0; i < src->nlayer; i++)
            if (src->layers[i].fx_index >= nrec) v->layers[i].fx_index = nrec;
    }
    return v;
}

/* ---- note filter (engine_edit.md 5) ------------------------------------- */

int sp_edit_note(const sp_edit_t *e, int note, int vel, int is_on)
{
    int lo = (int)e->v[SP_ED_KEY_LO], hi = 127 + (int)e->v[SP_ED_KEY_HI];
    if (note < lo || note > hi) return -1;
    if (is_on) {
        /* Vel Lo 0 and 1 both let every velocity through (minimum 0 as on the original) */
        int vlo = (int)e->v[SP_ED_VEL_LO], vhi = 127 + (int)e->v[SP_ED_VEL_HI];
        if (vel < vlo || vel > vhi) return -1;
    }
    note += (int)e->v[SP_ED_PART_TRANSP];
    return (note < 0 || note > 127) ? -1 : note;
}

/* ---- display (engine_edit.md 6) ----------------------------------------- */

static const sp_fx_record_t *rec0(const sp_preset_t *p)
{
    uint32_t f;
    if (!p || !p->layers || p->nlayer == 0 || !p->fxrec) return NULL;
    f = p->layers[0].fx_index;
    if (f >= p->nfxrec || !p->fxrec[f].w || p->fxrec[f].nwords < SP_FXR_HDR_WORDS) return NULL;
    return &p->fxrec[f];
}

static int fmt_time(char *buf, int len, float t)
{
    return ui_fmt_vtime(buf, len, t);   /* format of the original (src_ui/ui_fmt.h) */
}

static void note_name(int n, char *b, int len)
{
    static const char *nm[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    if (n < 0) n = 0;
    if (n > 127) n = 127;
    snprintf(b, (size_t)len, "%s%d", nm[n % 12], n / 12 - 2);
}

static int out(char *buf, int len, int n)
{
    (void)buf;
    if (n < 0) return 0;
    return n >= len ? len - 1 : n;
}

/* Time edit at header word wi: edited time when the played preset has it,
 * else the factor. */
static int disp_time(char *buf, int len, const sp_preset_t *p, int wi, float v)
{
    const sp_fx_record_t *r = rec0(p);
    if (v == 0.0f && !r) return snprintf(buf, (size_t)len, "PRESET");
    if (r) return fmt_time(buf, len, sp_fxr_f(r, (uint32_t)wi));
    return snprintf(buf, (size_t)len, "x%.2f", oct(v, 8.0f));
}

/* Preset amount of a standard knob (engine_edit.md 3): the first window of
 * the 21 standard entries in the record of the first layer; 0 without one.
 * Entry 10 is (1,24), or (1,28) in a renumbered v0x101 record. */
static float std_amount(const sp_preset_t *p, int src, int dst)
{
    static const uint8_t seq[21][2] = {{5, 4}, {5, 0}, {5, 1}, {6, 0}, {6, 1}, {1, 3}, {1, 4}, {1, 0}, {1, 1},
        {1, 24}, {1, 7}, {1, 5}, {2, 3}, {2, 0}, {2, 1}, {2, 4}, {3, 3}, {3, 0}, {3, 1}, {3, 4}, {3, 8}};
    const sp_fx_record_t *r = rec0(p);
    uint32_t n, j, i;
    if (!r) return 0.0f;
    n = r->nent;
    if (n > (r->nwords - SP_FXR_HDR_WORDS) / SP_FXR_ENT_WORDS) n = (r->nwords - SP_FXR_HDR_WORDS) / SP_FXR_ENT_WORDS;
    for (j = 0; j + 21 <= n; j++) {
        const uint32_t *w = r->w + SP_FXR_HDR_WORDS + SP_FXR_ENT_WORDS * j;
        for (i = 0; i < 21; i++) {
            const uint32_t *x = w + SP_FXR_ENT_WORDS * i;
            if (x[0] != seq[i][0] || (x[1] != seq[i][1] && !(i == 9 && x[1] == 28))) break;
        }
        if (i < 21) continue;
        for (i = 0; i < 21; i++) {
            const uint32_t *x = w + SP_FXR_ENT_WORDS * i;
            float f = getf(x, 2);
            /* the first entry of a pitch pair feeds the knob */
            if ((int)seq[i][0] == src && ((int)seq[i][1] == dst || (dst == 24 && x[1] == 28)))
                return f == f ? f : 0.0f;
        }
        return 0.0f;
    }
    return 0.0f;
}

int sp_edit_cut_knob(const sp_edit_t *e, const sp_preset_t *p)
{
    float c = 0.0f, old = e->v[SP_ED_CUTOFF];
    const sp_fx_record_t *r;
    if (e->v[SP_ED_CUT3] != 0.0f) return (int)e->v[SP_ED_CUT3] - 64;
    if (p && p->fmt_base) c = ((const fmt_base_t *)p->fmt_base)->cutoff;
    else if ((r = rec0(p)) != NULL) { c = sp_fxr_f(r, W_CUTOFF); old = 0.0f; }   /* the view already has it */
    if (!(c > 0.0f) || c >= FILTER_OFF_HZ) c = 20000.0f;
    return ui_cut_knob(c * oct(old, 8.0f));
}

float sp_edit_amount(const sp_preset_t *p, int idx)
{
    if (!p || idx < 0 || idx >= SP_ED_COUNT || k_def[idx].kind != K_STD) return 0.0f;
    if (p->fmt_base) return fmt_edit_amount((const fmt_base_t *)p->fmt_base, fe_index(idx));
    return std_amount(p, k_def[idx].src, k_def[idx].dst) / k_def[idx].step * (k_def[idx].step == 1.0f ? 1.0f : 0.1f);
}

int sp_edit_display(const sp_edit_t *e, int idx, const sp_preset_t *p, char *buf, int len)
{
    /* names of the original, in the order of the stored field (value 1.. =
     * field 0..); 0 keeps the preset */
    static const char *slopes[4] = {"PRESET", "6", "12", "24"};
    float v;
    char nb[8];
    int n = 0;
    if (!e || idx < 0 || idx >= SP_ED_COUNT || !buf || len <= 0) return 0;
    v = e->v[idx];
    buf[0] = 0;
    if (p && p->fmt_base && fe_index(idx) >= 0) {   /* 0.2.6: ST3 / SF2 / SFZ values */
        float u[FMT_UI_N];
        sp_edit_fmt_ui(e, 0.0f, ((const fmt_base_t *)p->fmt_base)->cutoff, u);
        /* a synced rate shows its division (below) */
        if (e->v[SP_ED_LFO_SYNC] != 0.0f) u[FMT_UI_L1SYNC_HZ] = 1.0f;
        if (e->v[SP_ED_LFO2_SYNC] != 0.0f) u[FMT_UI_L2SYNC_HZ] = 1.0f;
        n = fmt_edit_display((const fmt_base_t *)p->fmt_base, u, fe_index(idx), buf, len);
        if (n >= 0) return out(buf, len, n);
        if (idx == SP_ED_LFO_RATE && e->v[SP_ED_LFO_SYNC] != 0.0f)
            return out(buf, len, snprintf(buf, (size_t)len, "%s", UI_DIV_N[ui_lfo_div((int)v)]));
    }
    if (idx == SP_ED_LFO_PHASE || idx == SP_ED_LFO_FADE)   /* no SP equivalent */
        return out(buf, len, snprintf(buf, (size_t)len, "-"));
    if (k_def[idx].kind == K_STD) {
        /* preset amount + edit, in knob units; shown without unit or sign
         * like the original (engine_edit.md 6) */
        float t = std_amount(p, k_def[idx].src, k_def[idx].dst) / k_def[idx].step + units(idx, v);
        switch (idx) {
        case SP_ED_BENDER: case SP_ED_VEL_LFO: case SP_ED_LFO2_PAN:
            n = snprintf(buf, (size_t)len, "%.0f", t); break;
        case SP_ED_VEL_AMP: case SP_ED_VEL_ENV2S: case SP_ED_LFO_LEVEL: case SP_ED_LFO2_LEVEL:
            n = ui_fmt_vamt(buf, len, t); break;
        default:
            n = ui_fmt_vamt(buf, len, t * 0.1f); break;
        }
        return out(buf, len, n);
    }
    switch (idx) {
    case SP_ED_TRANSPOSE: case SP_ED_PART_TRANSP:
        n = snprintf(buf, (size_t)len, "%+d st", (int)v); break;
    case SP_ED_FINE: n = snprintf(buf, (size_t)len, "%+d ct", (int)v); break;
    case SP_ED_VOLUME:
        n = snprintf(buf, (size_t)len, "%+d dB", (int)v); break;
    case SP_ED_PAN:
        if (v == 0.0f) n = snprintf(buf, (size_t)len, "C");
        else n = snprintf(buf, (size_t)len, "%c%d", v < 0.0f ? 'L' : 'R', (int)fabsf(v));
        break;
    case SP_ED_CUTOFF: {
        const sp_fx_record_t *r = rec0(p);
        float c = r ? sp_fxr_f(r, W_CUTOFF) : 0.0f;
        if (r && c > 0.0f && c < FILTER_OFF_HZ)
            n = ui_fmt_vfreq(buf, len, c);
        else if (r && c >= FILTER_OFF_HZ) n = snprintf(buf, (size_t)len, "Off");
        else n = snprintf(buf, (size_t)len, "%+.2f oct", v / 8.0f);
        break;
    }
    case SP_ED_RESO: {   /* stored value 0.0 .. 40.0 */
        const sp_fx_record_t *r = rec0(p);
        if (r) n = ui_fmt_vres(buf, len, sp_fxr_f(r, W_RESO));   /* the view already has the edit */
        else n = snprintf(buf, (size_t)len, "%+d", (int)v);
        break;
    }
    case SP_ED_FTYPE:
        n = snprintf(buf, (size_t)len, "%s", v >= 1.0f && v <= 3.0f ? UI_FTYPE_NAMES[(int)v - 1] : "PRESET"); break;
    case SP_ED_SLOPE: n = snprintf(buf, (size_t)len, "%s", slopes[(int)v & 3]); break;
    case SP_ED_FTYPE3: n = snprintf(buf, (size_t)len, "%s", UI_F3_NAMES[ui_f3_clamp((int)v)]); break;
    case SP_ED_SLOPE3: {
        int s = ui_s3_clamp((int)v);
        if (!ui_f3_has_slope((int)e->v[SP_ED_FTYPE3])) { n = snprintf(buf, (size_t)len, "-"); break; }
        n = snprintf(buf, (size_t)len, "%s", UI_S3_NAMES[rec0(p) && s == UI_S3_18 ? UI_S3_24 : s]);
        break;
    }
    case SP_ED_LFO_SHAPE: case SP_ED_LFO2_SHAPE:
        n = snprintf(buf, (size_t)len, "%s", v >= 1.0f && v <= 5.0f ? UI_LFO_WAVES[(int)v - 1] : "PRESET"); break;
    case SP_ED_LFO_FREE: {   /* 0 = the preset's own switch */
        const sp_fx_record_t *r = rec0(p);
        if (v == 1.0f || v == 2.0f) n = snprintf(buf, (size_t)len, "%s", v == 2.0f ? "ON" : "OFF");
        else n = snprintf(buf, (size_t)len, "%s", !r ? "PRESET" : (r->w[SP_FXR_FLAGS_W] & 1u) ? "PRE ON" : "PRE OFF");
        break;
    }
    case SP_ED_AMP_A: case SP_ED_AMP_H: case SP_ED_AMP_D: case SP_ED_AMP_R:
        n = disp_time(buf, len, p, W_AMP_A + (idx - SP_ED_AMP_A), v); break;
    case SP_ED_MOD_A: case SP_ED_MOD_H: case SP_ED_MOD_D: case SP_ED_MOD_R:
        n = disp_time(buf, len, p, W_MOD_A + (idx - SP_ED_MOD_A), v); break;
    case SP_ED_LFO_DELAY: {   /* ms without unit, 0.0 .. 1000 */
        const sp_fx_record_t *r = rec0(p);
        if (r) n = ui_fmt_vnum(buf, len, sp_fxr_f(r, W_LFO_DL) * 1000.0f);
        else n = disp_time(buf, len, p, W_LFO_DL, v);
        break;
    }
    case SP_ED_AMP_S: case SP_ED_MOD_S: {
        const sp_fx_record_t *r = rec0(p);
        int wi = idx == SP_ED_AMP_S ? W_AMP_A + 3 : W_MOD_A + 3;
        if (r) n = ui_fmt_vdb(buf, len, sp_fxr_f(r, (uint32_t)wi) * 96.0f);
        else n = snprintf(buf, (size_t)len, "%+d dB", (int)lrintf(v / 63.0f * 96.0f));
        break;
    }
    case SP_ED_LFO_SYNC: case SP_ED_LFO2_SYNC:
        n = snprintf(buf, (size_t)len, "%s", v != 0.0f ? "ON" : "OFF"); break;
    case SP_ED_LFO_RATE: {
        const sp_fx_record_t *r = rec0(p);
        if (e->v[SP_ED_LFO_SYNC] != 0.0f) {
            n = snprintf(buf, (size_t)len, "%s", UI_DIV_N[ui_lfo_div((int)v)]);
            break;
        }
        if (r && sp_fxr_f(r, W_LFO_RT) > 0.0f) n = ui_fmt_vhz(buf, len, sp_fxr_f(r, W_LFO_RT));
        else n = snprintf(buf, (size_t)len, "x%.2f", oct(v, 8.0f));
        break;
    }
    case SP_ED_LFO2_RATE:
        if (e->v[SP_ED_LFO2_SYNC] != 0.0f) n = snprintf(buf, (size_t)len, "%s", UI_DIV_N[ui_lfo_div((int)v)]);
        else if (p) {   /* preset channel LFO rate * oct(v, 8), as played (sp_voices_clfo_edit) */
            float hz = p->clfo_hz;
            int j, any = 0;
            for (j = SP_ED_LFO2_LEVEL; j <= SP_ED_LFO2_PAN; j++) any |= e->v[j] != 0.0f;
            any |= e->v[SP_ED_LFO2_SHAPE] != 0.0f || v != 0.0f || e->v[SP_ED_LFO2_DEPTH] != 0.0f;
            if (!(hz == hz)) hz = 0.0f;
            if (!(hz > 0.0f) && !any) { n = snprintf(buf, (size_t)len, "Off"); break; }
            if (!(hz > 0.0f)) hz = 1.0f;
            if (v != 0.0f) hz *= oct(v, 8.0f);
            n = ui_fmt_vhz(buf, len, hz > 50.0f ? 50.0f : hz);
        } else n = snprintf(buf, (size_t)len, "x%.2f", oct(v, 8.0f));
        break;
    case SP_ED_PTIME:   /* preset glide time (>= 10 ms once edited) * oct(v, 8), engine_edit.md 4 */
        if (p) {
            float ms = p->glide_ms;
            if (v != 0.0f) ms = (ms < 10.0f ? 10.0f : ms) * oct(v, 8.0f);
            n = fmt_time(buf, len, ms * 0.001f);
        } else n = snprintf(buf, (size_t)len, "x%.2f", oct(v, 8.0f));
        break;
    case SP_ED_LFO_DEPTH: {   /* the depth factor x 100 (.stip value), whole: 0 .. 100 */
        const sp_fx_record_t *r = rec0(p);
        if (r) n = snprintf(buf, (size_t)len, "%.0f", floor(sp_fxr_f(r, W_LFO_DP) * 100.0f + 0.5f));
        else n = snprintf(buf, (size_t)len, "x%.2f", (v + 64.0f) / 64.0f);
        break;
    }
    case SP_ED_LFO2_DEPTH:   /* preset channel LFO depth + v/100, x 100 */
        if (p) n = snprintf(buf, (size_t)len, "%.0f", clampf(ui_depth2(p->clfo_depth, v * 0.01f), 0.0f, 1.0f) * 100.0f);
        else n = snprintf(buf, (size_t)len, "%+d %%", (int)v);
        break;
    case SP_ED_PCURVE: n = snprintf(buf, (size_t)len, "%.2f", (100 + (int)v) * 0.01); break;
    case SP_ED_KEY_LO: note_name((int)v, nb, sizeof nb); n = snprintf(buf, (size_t)len, "%s", nb); break;
    case SP_ED_KEY_HI: note_name(127 + (int)v, nb, sizeof nb); n = snprintf(buf, (size_t)len, "%s", nb); break;
    case SP_ED_VEL_LO: n = snprintf(buf, (size_t)len, "%d", (int)v); break;
    case SP_ED_VEL_HI: n = snprintf(buf, (size_t)len, "%d", 127 + (int)v); break;
    default: return 0;   /* vmode: the host shows its options */
    }
    return out(buf, len, n);
}

/* ---- envelope picture (engine_edit.md 6) -------------------------------- */

int sp_edit_lfo_free_on(const sp_edit_t *e, const sp_preset_t *p)
{
    const sp_fx_record_t *r;
    if (e && e->v[SP_ED_LFO_FREE] == 2.0f) return 1;
    if (e && e->v[SP_ED_LFO_FREE] == 1.0f) return 0;
    if (p && p->fmt_base) return ((const fmt_base_t *)p->fmt_base)->lfo_free != 0;
    r = rec0(p);
    return r ? (int)(r->w[SP_FXR_FLAGS_W] & 1u) : 0;
}

int sp_edit_envw(const sp_edit_t *ed, const sp_preset_t *p, const char *key, int *outv)
{
    /* shared picture (src_ui/ui_env.h), 64 columns */
    /* The host reads the 64 columns one key at a time: the picture is kept
     * per envelope (per thread) and drawn again only when its inputs change. */
    static __thread struct { int ok; float in[5]; uint8_t c[3][64]; } cache[2];
    const sp_fx_record_t *r;
    uint32_t a;
    int col, part, e;
    float in[5];
    if (!key || strncmp(key, "envw_", 5) != 0 || (key[5] != 'a' && key[5] != 'm') || key[6] != '_' ||
        (key[7] != 'h' && key[7] != 'l' && key[7] != 'd') || key[8] != '_')
        return 0;
    col = atoi(key + 9) - 1;
    if (col < 0 || col > 63) return 0;
    *outv = 0;
    e = key[5] == 'a' ? 0 : 1;
    part = key[7] == 'h' ? 0 : key[7] == 'l' ? 1 : 2;
    if (p && p->fmt_base && ed) {   /* 0.2.6: ST3 / SF2 / SFZ envelopes */
        float u[FMT_UI_N], q[5];
        sp_edit_fmt_ui(ed, 0.0f, 0.0f, u);
        fmt_base_env((const fmt_base_t *)p->fmt_base, u, e, q);
        in[0] = q[0];
        in[1] = q[1];
        in[2] = q[2];
        in[3] = 1.0f + q[3];
        in[4] = q[4];
        goto draw;
    }
    r = rec0(p);
    if (!r) return 1;
    a = e == 0 ? W_AMP_A : W_MOD_A;
    in[0] = sp_fxr_f(r, a + 0);
    in[1] = sp_fxr_f(r, a + 1);
    in[2] = sp_fxr_f(r, a + 2);
    in[3] = 1.0f + clampf(sp_fxr_f(r, a + 3), -1.0f, 0.0f);
    in[4] = sp_fxr_f(r, a + 4);
draw:
    if (!cache[e].ok || memcmp(cache[e].in, in, sizeof in) != 0) {
        ui_env_columns(in[0], in[1], in[2], in[3], in[4], 64, cache[e].c[0], cache[e].c[1], cache[e].c[2]);
        memcpy(cache[e].in, in, sizeof in);
        cache[e].ok = 1;
    }
    *outv = cache[e].c[part][col];
    return 1;
}

int sp_edit_mod_info(const sp_edit_t *e, const sp_preset_t *p, char *buf, int len)
{
    const sp_fx_record_t *r = rec0(p);
    int n, k = e ? std_count(e) : 0;
    if (!buf || len <= 0) return 0;
    if (!r) n = snprintf(buf, (size_t)len, "-");
    else if (k) n = snprintf(buf, (size_t)len, "%u mod lines (%d edited)", (unsigned)r->nent, k);
    else n = snprintf(buf, (size_t)len, "%u mod lines", (unsigned)r->nent);
    return out(buf, len, n);
}
