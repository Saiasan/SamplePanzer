/* fmt_st3.c - SampleTank 3 instruments (.st3i) as regions of fmt_region.h.
 *
 * fmt_st3_key.c gives the text of the file, st3_doc.c its zones and samples,
 * st3_params.c the settings of each voice, element and effect; this file puts
 * them together. Matrix connections are kept as read and played by
 * fmt_engine.c with the blocks of st3_voice.c. */
#include "fmt_region.h"
#include "st3_params.h"

#include <stdlib.h>
#include <string.h>

int fmt_st3_text(const char *path, char **out, int *nokey);      /* fmt_st3_key.c */

FILE *st3d_fopen(const char *path) { return fmt_fopen(path); }

static void on_warn(void *ctx, const char *msg) { fmt_warn(ctx, "%s", msg); }

static int list_get(fmt_fm_t *o, const st3p_list_t *l)
{
    int k, n = l->n < 0 ? 0 : l->n > FMT_FM_MAX ? FMT_FM_MAX : l->n;
    for (k = 0; k < n; k++) o[k] = l->c[k];
    return n;
}

/* sample of a waveform, opened on its first use; map: -2 = not seen yet */
static int wave_sample(fmt_inst_t *in, const st3d_inst_t *si, int id, int *map)
{
    const st3d_wave_t *w;
    fmt_sample_t s;
    const char *p;
    if (id < 0 || id >= si->nwaves) return -1;
    if (map[id] != -2) return map[id];
    map[id] = -1;
    w = &si->waves[id];
    if (w->node < 0) return -1;
    memset(&s, 0, sizeof s);
    s.root = -1;
    s.loop_start = s.loop_end = -1;
    p = w->status == ST3D_OK && w->pack ? w->pack : w->name ? w->name : "";
    if (w->status == ST3D_OK) { s.base = w->base; s.size = w->size; }
    else s.status = FMT_SMP_MISSING;
    if ((s.path = malloc(strlen(p) + 1)) == NULL) return -1;
    strcpy(s.path, p);
    if (s.status == FMT_SMP_UNREAD) fmt_sample_open(&s);
    if ((map[id] = fmt_add_sample(in, &s)) < 0) { free(s.path); return map[id] = -1; }
    if (in->smp[map[id]].status != FMT_SMP_OK) fmt_warn(in, "missing sample %s", w->name ? w->name : "");
    return map[id];
}

/* settings shared by the zones of one oscillator of a region */
static void voice_region(const st3p_voice_t *o, fmt_region_t *r)
{
    static const int bq[ST3V_BP4 + 1] = { FMT_FIL_LPF_1S, FMT_FIL_HPF_1S, FMT_FIL_LPF_2P, FMT_FIL_HPF_2P, FMT_FIL_BPF_2P,
        FMT_FIL_LPF_3P, FMT_FIL_HPF_3P, FMT_FIL_BPF_3P, FMT_FIL_LPF_4P, FMT_FIL_HPF_4P, FMT_FIL_BPF_4P };
    fmt_region_defaults(r);
    r->st3_amp = 1;
    r->amp_veltrack = 0.0f;                  /* velocity: matrix connections */
    r->volume = o->gain;
    r->vca_base = o->vca_base; r->va_db = o->vca_add; r->va_n = list_get(r->va, &o->vca);
    r->lv_n = list_get(r->lv, &o->level);
    r->bl_b0 = o->balance; r->bl_n = list_get(r->bl, &o->bal);
    r->pan = o->pan; r->pa_n = list_get(r->pa, &o->pans);
    r->tune = o->tune; r->pf_n = list_get(r->pf, &o->pitch);
    r->ss_base = o->start; r->ss_n = list_get(r->ss, &o->starts);
    r->vm = o->model;
    r->vcf = o->model.kind > ST3V_BP4 ? o->model.kind : 0;
    if (!r->vcf && o->filter) r->fil_type = bq[o->model.kind < 0 ? 0 : o->model.kind];
    r->cutoff = o->filter ? o->cutoff : 0.0f;
    r->fm_oct = o->cut_add; r->fm_n = list_get(r->fm, &o->cut);
    r->rq_base = o->res; r->rq_n = list_get(r->rq, &o->ress);
    r->ws_shape = o->ws; r->ws_patch = o->order;
    memcpy(r->env1, o->env1, sizeof r->env1);
    memcpy(r->env2, o->env2, sizeof r->env2);
    memcpy(r->et_st, o->env_st, sizeof r->et_st);
    r->et_n = list_get(r->et, &o->envs);
    memcpy(r->et_dst, o->env_dst, sizeof r->et_dst);
    r->lfo1_shape = o->lfo_shape; r->lfo1_inv = o->lfo_invert; r->lfo1_sym = o->lfo_sym; r->lfo1_free = o->lfo_free;
    r->lfo1_rate = o->lfo_hz; r->lfo1_sync = o->lfo_sync;
    r->lfo1_depth = o->lfo_depth; r->lfo1_phase = o->lfo_phase; r->lfo1_fade = o->lfo_fade;
    r->psts = o->reader == ST3P_RESAMPLE ? 0 : o->reader == ST3P_PSTS ? 1 : 2;
    r->psts_map = o->reader == ST3P_NOTE;
    memcpy(r->rd_base, o->rd, sizeof r->rd_base);
    r->rd_n = list_get(r->rd, &o->rds);
    memcpy(r->rd_dst, o->rd_dst, sizeof r->rd_dst);
}

static void zone_region(const st3d_zone_t *z, int smp, fmt_region_t *r)
{
    static const int tr[4] = { FMT_TRIG_ATTACK, FMT_TRIG_RELEASE, FMT_TRIG_FIRST, FMT_TRIG_LEGATO };
    int k;
    r->sample = smp;
    r->elem = z->elem;
    r->bl_osc = z->osc;
    r->lokey = z->lokey; r->hikey = z->hikey;
    r->lovel = z->lovel; r->hivel = z->hivel;
    r->pitch_keycenter = z->root;
    r->pitch_keytrack = z->keytrack ? 100.0f : 0.0f;
    r->tune += z->tune * 1200.0f;
    r->volume += z->gain;
    r->ss_base += z->start;
    r->ss_grid = z->grid;
    r->trigger = tr[z->trigger & 3];
    if (z->sw_key >= 0) {
        r->sw_lokey = z->sw_lo; r->sw_hikey = z->sw_hi;
        r->sw_last = z->sw_key;
        r->sw_default = z->sw_lo;
    }
    if (z->rr_n > 1) {
        r->rr_grp = z->rr_group; r->rr_n = z->rr_n; r->rr_idx = z->rr_idx; r->rr_rand = z->rr_random;
    }
    if (z->seq_n > 1) {
        if (z->seq_random) {
            r->lorand = (float)z->seq_idx / (float)z->seq_n;
            r->hirand = (float)(z->seq_idx + 1) / (float)z->seq_n;
        } else {
            r->seq_length = z->seq_n;
            r->seq_position = z->seq_idx + 1;
            r->seq_key = 1;
        }
    }
    r->acc_n = z->nweight < FMT_ACC_MAX ? z->nweight : FMT_ACC_MAX;
    for (k = 0; k < r->acc_n; k++) {
        const st3d_weight_t *w = &z->weight[k];
        r->acc[k].cc = w->cc < 0 ? FMT_ACC_VEL : w->cc;
        r->acc[k].lo = w->lo; r->acc[k].hi = w->hi;
        r->acc[k].flo = w->fade_lo; r->acc[k].fhi = w->fade_hi;
    }
    if (z->mute >= 0) r->group = r->off_by = (int64_t)z->elem * 1000000 + z->mute + 1;
}

static void element_get(fmt_inst_t *in, const st3d_doc_t *d, const st3d_zone_t *z, const st3d_warn_t *w)
{
    st3p_elem_t o;
    int el = z->elem;
    st3p_elem(d, z->elem_node, &o, w);
    if (el >= FMT_ELEMS) {
        if (o.mode != ST3V_POLY) fmt_warn(in, "voice mode of element %d played as poly", el + 1);
        return;
    }
    in->mono_mode[el] = o.mode == ST3V_MONO ? 1 : o.mode == ST3V_LEGATO ? (o.per_octave ? 3 : 2) : 0;
    in->porta_ms[el] = o.glide_ms;
    in->porta_curve[el] = o.glide_curve;
    in->lfo2_shape[el] = o.lfo_shape;
    in->lfo2_rate[el] = o.lfo_hz;
    in->lfo2_sync[el] = o.lfo_sync;
    in->lfo2_depth[el] = o.lfo_depth;
    in->lfo2_phase[el] = o.lfo_phase;
}

/* ---- macros (0.2.9) -------------------------------------------------------
 * The settings of a voice are read with the macros folded in. The document
 * stays with the instrument, and a moved macro reads them again. */

typedef struct {
    char *text;
    st3d_doc_t *d;
    st3d_inst_t si;
    int *rz;                                 /* zone of each region */
} live_t;

static void live_free(void *p)
{
    live_t *l = p;
    if (!l) return;
    st3d_unload(&l->si);
    st3d_free(l->d);
    free(l->text);
    free(l->rz);
    free(l);
}

static int same_osc(const st3d_zone_t *q, const st3d_zone_t *z)
{
    return q->elem_node == z->elem_node && q->region_node == z->region_node && q->set_node == z->set_node &&
           q->osc_node == z->osc_node && q->osc == z->osc && q->nosc == z->nosc;
}

/* voice of an oscillator that is silent with the macros of the instrument,
 * at the first end of a macro where it is heard; 0: never */
static int hidden_voice(const st3d_doc_t *d, const st3d_zone_t *z, const float mac[8], st3p_voice_t *vo)
{
    st3d_warn_t none = { NULL, NULL };
    float m[8];
    int k, e;
    for (k = 0; k < 8; k++)
        for (e = 0; e < 2; e++) {
            memcpy(m, mac, sizeof m);
            m[k] = (float)e;
            memset(vo, 0, sizeof *vo);
            st3p_voice(d, z, m, vo, &none);
            if (!vo->silent) return 1;
        }
    return 0;
}

static void mute(fmt_region_t *r)
{
    r->muted = 1;
    r->volume = -400.0f;                     /* a voice already playing goes to nothing */
}

static void macros_get(fmt_inst_t *in, const st3d_doc_t *d)
{
    int up = st3d_child(d, st3d_root(d), "UserParameters", -1), p;
    static unsigned count;
    st3p_macros(d, in->mac);
    in->serial = __atomic_add_fetch(&count, 1, __ATOMIC_RELAXED);
    in->nmac = FMT_MACROS;
    if (up < 0) return;
    for (p = -1; (p = st3d_child(d, up, "UserParameter", p)) >= 0; ) {
        double v = st3d_num(d, p, "Id", -1);
        int i = v >= 0 && v < FMT_MACROS ? (int)v : -1;
        if (i < 0) continue;
        st3d_attr(d, p, "Label", in->mac_name[i], sizeof in->mac_name[i]);
        st3d_attr(d, p, "Description", in->mac_desc[i], sizeof in->mac_desc[i]);
    }
}

int fmt_st3_refold(const void *inst, const float mac[FMT_MACROS], fmt_region_t *to)
{
    const fmt_inst_t *in = inst;
    const live_t *l = in->st3;
    const st3d_zone_t *q = NULL;
    const st3d_warn_t none = { NULL, NULL };
    st3p_voice_t vo;
    fmt_region_t base;
    int k;
    if (!l) return -1;
    memset(&vo, 0, sizeof vo);
    for (k = 0; k < in->nrg; k++) {
        const st3d_zone_t *z = &l->si.zones[l->rz[k]];
        if (!q || !same_osc(q, z)) {
            memset(&vo, 0, sizeof vo);
            st3p_voice(l->d, z, mac, &vo, &none);
            if (!vo.silent) voice_region(&vo, &base);
        }
        q = z;
        if (vo.silent) {
            to[k] = in->rg[k];
            mute(&to[k]);
            continue;
        }
        to[k] = base;
        zone_region(z, in->rg[k].sample, &to[k]);
        fmt_region_reader(&to[k], in->reader);
    }
    return 0;
}

static void fx_get(const st3d_doc_t *d, const float mac[8], fmt_fx_t out[FMT_FX_SLOTS], int *nfx, const st3d_warn_t *w)
{
    st3p_fx_t fx[ST3P_FX];
    int k, p;
    memset(fx, 0, sizeof fx);
    st3p_effects(d, mac, fx, w);
    for (k = 0; k < ST3P_FX && k < FMT_FX_SLOTS; k++) {
        if (!fx[k].id) continue;
        out[k].id = fx[k].id;
        out[k].on = fx[k].on;
        out[k].mode = fx[k].mode;
        for (p = 0; p < FMT_FX_KNOBS && p < ST3P_KNOBS; p++) {
            out[k].raw[p] = fx[k].knob[p];
            out[k].mw[p] = fx[k].wheel[p];
        }
        *nfx = FMT_FX_SLOTS;
    }
}

int fmt_st3_fx(const fmt_inst_t *in, const float mac[FMT_MACROS], fmt_fx_t fx[FMT_FX_SLOTS])
{
    const live_t *l = in->st3;
    const st3d_warn_t none = { NULL, NULL };
    int n = 0;
    if (!l) return -1;
    memset(fx, 0, FMT_FX_SLOTS * sizeof *fx);
    fx_get(l->d, mac, fx, &n, &none);
    return 0;
}

int fmt_st3_load(fmt_inst_t *in, const char *path)
{
    st3d_warn_t w;
    st3d_doc_t *d = NULL;
    live_t *lv;
    float mac[8];
    char *text = NULL;
    int *map = NULL, rc, nokey, k, el = -1, hidden = 0;
    fmt_region_t base;
    st3p_voice_t vo;

    fmt_inst_init(in);
    snprintf(in->path, sizeof in->path, "%s", path);
    memset(&vo, 0, sizeof vo);
    w.f = on_warn;
    w.ctx = in;
    if ((rc = fmt_st3_text(path, &text, &nokey)) != FMT_OK) {
        if (nokey) fmt_warn(in, "no key: copy \"SampleTank 3.vpa\" into the SampleTank 3 library folder");
        return rc;
    }
    if ((d = st3d_parse(text)) == NULL || (lv = calloc(1, sizeof *lv)) == NULL) {
        st3d_free(d);
        free(text);
        return FMT_ERR_MEM;
    }
    lv->text = text;
    lv->d = d;
    in->st3 = lv;                            /* freed with the instrument */
    in->st3_free = live_free;
    in->st3_refold = fmt_st3_refold;
#define si lv->si
    rc = FMT_ERR_FORMAT;
    if (st3d_load(&si, d, path, &w) != 0) goto out;
    snprintf(in->name, sizeof in->name, "%s", si.name);
    in->loop_bpm = si.loop_bpm;
    if ((map = malloc(sizeof *map * (size_t)(si.nwaves + 1))) == NULL) { rc = FMT_ERR_MEM; goto out; }
    for (k = 0; k < si.nwaves; k++) map[k] = -2;
    if ((lv->rz = malloc(sizeof *lv->rz * (size_t)(si.nzones + 1))) == NULL) { rc = FMT_ERR_MEM; goto out; }
    macros_get(in, d);
    memcpy(mac, in->mac, sizeof mac);
    for (k = 0; k < si.nzones; k++) {
        const st3d_zone_t *z = &si.zones[k], *q = k ? z - 1 : NULL;
        fmt_region_t *r;
        int smp;
        if (z->elem != el) { el = z->elem; element_get(in, d, z, &w); }
        if (!q || !same_osc(q, z)) {
            memset(&vo, 0, sizeof vo);
            st3p_voice(d, z, mac, &vo, &w);
            hidden = vo.silent && hidden_voice(d, z, mac, &vo);
            if (!vo.silent) voice_region(&vo, &base);
        }
        if (vo.silent || (smp = wave_sample(in, &si, z->wave, map)) < 0) continue;
        if ((r = fmt_add_region(in)) == NULL) { rc = FMT_ERR_MEM; goto out; }
        *r = base;
        zone_region(z, smp, r);
        if (hidden) mute(r);
        lv->rz[in->nrg - 1] = k;
    }
    fx_get(d, mac, in->fx, &in->nfx, &w);
    if (in->nrg) rc = FMT_OK;
out:
    free(map);
#undef si
    return rc;
}
