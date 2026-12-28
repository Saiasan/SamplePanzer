/* st3_params.c - SampleTank 3 instrument settings: voices, elements, effects.
 * Written from the behaviour sheet m2_reglages.md only (section numbers below
 * refer to it). Worker thread; no allocation, no static state modified.
 *
 * Untrusted values: every number of the document goes through num(), which
 * drops NaN and limits the magnitude to BIG. Arithmetic is done in double, so
 * that no product or sum made here can overflow, and flt() bounds the results.
 * All tests on NaN/infinity look at the bits: the code is built with
 * -ffast-math, where isfinite() and x != x are folded away. */
#include "st3_params.h"

#include <math.h>
#include <string.h>

#define COUNT(a) ((int)(sizeof(a) / sizeof *(a)))
#define BIG  1e9                                 /* largest number accepted; fits an int */
#define TINY 1e-30                               /* below: zero, also once stored as float */
#define TEXT 64                                  /* longer than any known word */

/* ---- numbers and words --------------------------------------------------- */

static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

/* bounded value of v; def for NaN */
static double sane(double v, double def)
{
    volatile union { double d; uint64_t u; } b;  /* volatile: keeps the test under -ffast-math */
    uint64_t u, mag;
    b.d = v;
    u = b.u;
    mag = u & UINT64_C(0x7fffffffffffffff);
    if (mag > UINT64_C(0x7ff0000000000000)) return def;
    if (mag == UINT64_C(0x7ff0000000000000)) return u >> 63 ? -BIG : BIG;
    if (v > -TINY && v < TINY) return 0;
    return clampd(v, -BIG, BIG);
}

static float flt(double v) { return (float)clampd(v, -1e30, 1e30); }

static double num(const st3d_doc_t *d, int node, const char *name, double def)
{
    return sane(st3d_num(d, node, name, def), def);
}

/* out = pat with '#' replaced by the digit n */
static void numbered(char out[TEXT], const char *pat, int n)
{
    int i;
    for (i = 0; pat[i] && i < TEXT - 1; i++) out[i] = pat[i] == '#' ? (char)('0' + n) : pat[i];
    out[i] = 0;
}

static int same_numbered(const char *pat, const char *s, int n)
{
    for (; *pat; pat++, s++) if (*s != (*pat == '#' ? (char)('0' + n) : *pat)) return 0;
    return !*s;
}

static double num_n(const st3d_doc_t *d, int node, const char *pat, int n, double def)
{
    char name[TEXT];
    numbered(name, pat, n);
    return num(d, node, name, def);
}

static int attr_n(const st3d_doc_t *d, int node, const char *pat, int n, char out[TEXT])
{
    char name[TEXT];
    numbered(name, pat, n);
    return st3d_attr(d, node, name, out, TEXT);
}

static int attr_is(const st3d_doc_t *d, int node, const char *name, const char *word)
{
    char t[TEXT];
    return st3d_attr(d, node, name, t, sizeof t) && !strcmp(t, word);
}

/* attribute absent, or equal to word */
static int attr_none_or(const st3d_doc_t *d, int node, const char *name, const char *word)
{
    char t[TEXT];
    return !st3d_attr(d, node, name, t, sizeof t) || !strcmp(t, word);
}

typedef struct { const char *name; int v; } word_t;

static int lookup(const word_t *t, int n, const char *s, int def)
{
    int i;
    for (i = 0; i < n; i++) if (!strcmp(t[i].name, s)) return t[i].v;
    return def;
}
#define LOOKUP(tab, s, def) lookup(tab, COUNT(tab), s, def)

/* whole number lo..hi, or -1 */
static int index_attr(const st3d_doc_t *d, int node, const char *name, int lo, int hi)
{
    double v = num(d, node, name, -1);
    int i;
    if (v < lo || v > hi) return -1;
    i = (int)v;
    return (double)i == v ? i : -1;
}

static void warn(const st3d_warn_t *w, const char *msg) { if (w && w->f) w->f(w->ctx, msg); }

/* 1..8 for "Macro1".."Macro8", else 0 */
static int macro_id(const char *s)
{
    return !strncmp(s, "Macro", 5) && s[5] >= '1' && s[5] <= '8' && !s[6] ? s[5] - '0' : 0;
}

/* source value of a macro: 2 m - 1 */
static double macro_value(const float mac[8], int id) { return 2 * clampd(sane(mac[id - 1], 0.5), 0, 1) - 1; }

/* ---- tempo divisions: BPM<N>, BPM<N>t, BPM<N>d ---------------------------- */

typedef struct { int n; char kind; } div_t3;     /* n 0: unreadable; kind 0, 't' or 'd' */

static div_t3 parse_div(const char *s)
{
    div_t3 r = { 0, 0 };
    int n = 0;
    if (strncmp(s, "BPM", 3)) return r;
    for (s += 3; *s >= '0' && *s <= '9'; s++) if ((n = n * 10 + (*s - '0')) > 255) return r;
    if (*s && ((*s != 't' && *s != 'd') || s[1])) return r;
    r.n = n;
    r.kind = *s;
    return r;
}

static double div_cycles(div_t3 v) { return v.n * (v.kind == 't' ? 1.5 : v.kind == 'd' ? 2.0 / 3.0 : 1.0); }
static double div_beats(div_t3 v) { return 4 / div_cycles(v); }                   /* v.n > 0 */
static uint32_t div_mode(div_t3 v)
{
    return (uint32_t)v.n * 256u + (v.kind == 't' ? 65536u : v.kind == 'd' ? 131072u : 0u);
}

/* ---- low frequency oscillators, common to voices and elements ------------- */

static const word_t LFO_SHAPE[] = {
    { "Triangular", ST3V_TRI }, { "Square", ST3V_SQUARE }, { "Saw", ST3V_SAW }, { "Sawtooth", ST3V_SAW },
    { "Sine", ST3V_SINE }, { "Random", ST3V_RANDOM }
};

static void read_lfo(const st3d_doc_t *d, int node, int n, int *shape, float *hz, float *sync, float *depth,
                     float *phase)
{
    char t[TEXT];
    attr_n(d, node, "LFO#WaveformType", n, t);
    *shape = LOOKUP(LFO_SHAPE, t, ST3V_TRI);
    *hz = flt(num_n(d, node, "LFO#Rate", n, 1));
    *depth = flt(num_n(d, node, "LFO#Depth", n, 0));
    *phase = flt(num_n(d, node, "LFO#Phase", n, 0));
    *sync = 0;
    if (num_n(d, node, "LFO#BPMSynch", n, 0) != 0 && attr_n(d, node, "LFO#BPMType", n, t))
        *sync = flt(div_cycles(parse_div(t)));
}

/* ---- connections (section 1) ---------------------------------------------- */

static const word_t SOURCES[] = {
    { "Velocity", ST3V_S_VEL }, { "NoteNumber", ST3V_S_NOTE }, { "Aftertouch", ST3V_S_PRESS },
    { "PitchWheel", ST3V_S_BEND }, { "ModWheel", ST3V_S_WHEEL }, { "Envelope2", ST3V_S_ENV2 },
    { "LFO1", ST3V_S_LFO1 }, { "RandomNoteNumber", ST3V_S_RAND }, { "LFO2", ST3V_S_LFO2 },
    { "Envelope1", ST3V_S_ENV1 }, { "Expression", ST3V_S_EXPR }
};
static const word_t CURVES[] = {
    { "CompressST2", ST3V_C_COMPRESS }, { "ExpandST2", ST3V_C_EXPAND }, { "RandomST2", ST3V_C_RANDOM },
    { "CompressST4", ST3V_C_LOG }, { "LinearExpandST4", ST3V_C_POW }
};

/* destinations read for one oscillator; '#': its number */
enum { D_BAL = 0, D_VCA, D_LEVEL, D_PAN, D_OPAN, D_PITCH, D_START, D_CUT, D_RES, D_ENV, D_RD = D_ENV + 10, D_N = D_RD + 4 };
static const char *const DEST[D_N] = {
    "OSCBalance", "VCAAmplitude", "OSC#Level", "Pan", "OSC#Pan", "OSC#Frequency", "SampleStartPoint#",
    "VCFFrequency", "VCFResonance",
    "Envelope1Attack", "Envelope1Hold", "Envelope1Decay", "Envelope1Sustain", "Envelope1Release",
    "Envelope2Attack", "Envelope2Hold", "Envelope2Decay", "Envelope2Sustain", "Envelope2Release",
    "OSC#Stretch", "OSC#Grain", "OSC#HarmPres", "OSC#Formant"
};

typedef struct { double fixed[D_N]; st3p_list_t list[D_N]; } mods_t;

typedef struct { int macro, src; } source_t;     /* macro 1..8, or src; src NONE: unknown */

static source_t find_source(const char *s, int elem)
{
    source_t r;
    r.macro = macro_id(s);
    r.src = r.macro ? ST3V_S_NONE : LOOKUP(SOURCES, s, ST3V_S_NONE);
    if (r.src == ST3V_S_LFO2 && (elem < 0 || elem > 63)) r.src = ST3V_S_NONE;
    return r;
}

/* source text and amount of a connection; 0: ignored */
static int conn_open(const st3d_doc_t *d, int node, char src[TEXT], double *amount)
{
    if (attr_is(d, node, "Bypass", "On")) return 0;
    *amount = num(d, node, "SourceAmount", 0);
    return *amount != 0 && st3d_attr(d, node, "SourceID", src, TEXT);
}

static void read_conn(const st3d_doc_t *d, int node, int dest, int elem, const float mac[8], mods_t *m,
                      const st3d_warn_t *w)
{
    char t[TEXT];
    st3v_conn_t c;
    st3p_list_t *l = &m->list[dest];
    source_t s, k;
    double a, ca, ctlamt = 0;
    int tr;

    if (!conn_open(d, node, t, &a)) return;
    s = find_source(t, elem);
    if (!s.macro && s.src == ST3V_S_NONE) return;

    c.src = (unsigned char)s.src;
    c.ctl = ST3V_S_NONE;
    c.ctl_mode = 0;
    tr = st3d_child(d, node, "SourceTransform", -1);
    st3d_attr(d, tr, "TransformType", t, sizeof t);
    c.curve = (unsigned char)LOOKUP(CURVES, t, ST3V_C_LIN);
    c.asym = (unsigned char)(dest == D_VCA ? s.src != ST3V_S_LFO1
                                           : attr_is(d, tr, "TransformDirection", "AsymSymST2"));

    ca = num(d, node, "ControlAmount", 0);
    if (ca != 0 && st3d_attr(d, node, "ControlID", t, sizeof t)) {
        k = find_source(t, elem);
        if (k.macro || k.src != ST3V_S_NONE) {
            int convert;
            st3d_attr(d, st3d_child(d, node, "ControlTransform", -1), "TransformType", t, sizeof t);
            convert = !strcmp(t, "ConvertST3ToST4");
            if (k.macro) {
                double v = macro_value(mac, k.macro), a0 = a, add = convert ? ca * (v - 1) * a : ca * v;
                a += add;
                /* macros are floats: a sum cancelling within their precision is zero */
                if (fabs(a) <= 1e-6 * fabs(a0)) return;
            } else {
                c.ctl = (unsigned char)k.src;
                c.ctl_mode = convert ? ST3V_CTL_MINUS1
                           : k.src == ST3V_S_WHEEL && !strcmp(t, "CompressST4") ? ST3V_CTL_RAW : 0;
                ctlamt = convert ? ca * a : ca;
            }
        }
    }

    if (s.macro) {                               /* constant source: folded */
        double x = clampd(sane(st3v_curve(c.curve, c.asym, (float)macro_value(mac, s.macro), 0), 0), -1e3, 1e3);
        a *= x;
        if (c.ctl == ST3V_S_NONE) { m->fixed[dest] = clampd(m->fixed[dest] + a, -1e24, 1e24); return; }
        ctlamt *= x;
        c.src = ST3V_S_ONE;
        c.curve = ST3V_C_LIN;
        c.asym = 0;
    }
    if (l->n >= ST3P_CONN) { warn(w, "too many connections, some ignored"); return; }
    c.amt = flt(a);
    c.ctlamt = flt(ctlamt);
    l->c[l->n++] = c;
}

/* the only walk through the connections of a region set */
static void read_mods(const st3d_doc_t *d, const st3d_zone_t *z, int n, const float mac[8], mods_t *m,
                      const st3d_warn_t *w)
{
    int mp = st3d_child(d, z->set_node, "ModulationParameters", -1), p, cs, c, i;
    char id[TEXT];

    for (i = 0; i < D_N; i++) { m->fixed[i] = 0; m->list[i].n = 0; }
    if (mp < 0) return;
    for (p = -1; (p = st3d_child(d, mp, "Parameter", p)) >= 0; ) {
        if (!st3d_attr(d, p, "ID", id, sizeof id)) continue;
        for (i = 0; i < D_N && !same_numbered(DEST[i], id, n); i++) ;
        if (i == D_N || (cs = st3d_child(d, p, "Connections", -1)) < 0) continue;
        for (c = -1; (c = st3d_child(d, cs, "Connection", c)) >= 0; ) read_conn(d, c, i, z->elem, mac, m, w);
    }
}

/* o = lists of n destinations one after the other; dst (may be NULL): which one */
static void join(st3p_list_t *o, unsigned char *dst, const st3p_list_t *l, int n, const st3d_warn_t *w)
{
    int k, i;
    o->n = 0;
    for (k = 0; k < n; k++)
        for (i = 0; i < l[k].n; i++) {
            if (o->n >= ST3P_CONN) { warn(w, "too many connections, some ignored"); return; }
            if (dst) dst[o->n] = (unsigned char)k;
            o->c[o->n++] = l[k].c[i];
        }
}

/* ---- filter (section 3) ---------------------------------------------------- */

typedef struct { const char *type; int kind; const char *drive, *bypass; } model_t;
static const model_t MODELS[] = {
    { "MoogFilter", ST3V_LADDER, "MoogFilterDrive", "MoogDriveBypass" },
    { "LadderNotchFilter", ST3V_NOTCH, "LadderNotchDrive", "LadderNotchDriveBypass" },
    { "FormantFilter", ST3V_FORMANT, "FormantFilterDrive", "FormantFilterDriveBypass" },
    { "PhaserFilter", ST3V_PHASER, "PhaserFilterDrive", "PhaserFilterDriveBypass" }
};

typedef struct { const char *name; signed char mix[5]; } preset_t;
static const preset_t PRESETS[] = {              /* the first one is the default */
    { "MoogCustom",       { 0,  1,  0,  0, 0 } },
    { "MoogLadderPeak",   { 1,  0,  0,  0, 0 } },
    { "Moog6dBLowPass",   { 0,  1,  0,  0, 0 } },
    { "Moog12dBLowPass",  { 0,  0,  1,  0, 0 } },
    { "Moog18dBLowPass",  { 0,  0,  0,  1, 0 } },
    { "Moog24dBLowPass",  { 0,  0,  0,  0, 1 } },
    { "Moog6dBBandPass",  { 0, -1,  1,  0, 0 } },
    { "Moog12dBBandPass", { 0,  0, -1,  1, 0 } },
    { "Moog18dBBandPass", { 0,  0,  0, -1, 1 } },
    { "Moog6dBHighPass",  { 1, -1,  0,  0, 0 } }
};
static const char *const MIX_ATTR[5] = { "MoogFilterA", "MoogFilterB", "MoogFilterC", "MoogFilterD", "MoogFilterE" };
static const unsigned char PHASER_STAGES[5] = { 2, 4, 8, 12, 0 };

static void read_filter(const st3d_doc_t *d, int s, const mods_t *m, st3p_voice_t *o, const st3d_warn_t *w)
{
    static const signed char POLE_KIND[5] = { ST3V_LP2, ST3V_LP1, ST3V_LP2, ST3V_LP3, ST3V_LP4 };
    char t[TEXT];
    int given = st3d_attr(d, s, "FilterType", t, sizeof t), i, synth = !given || !strcmp(t, "SynthVCF");
    const model_t *x = NULL;
    const signed char *mix;
    double f;

    /* o is all zero on entry: "no filter" needs nothing more */
    if (!synth) {
        for (i = 0; i < COUNT(MODELS); i++) if (!strcmp(MODELS[i].type, t)) x = &MODELS[i];
        if (!x) {
            if (strcmp(t, "Off")) warn(w, "unknown filter type, filter off");
            return;
        }
    }
    f = num(d, s, "VCFFrequency", 20000);
    o->filter = 1;
    o->cut_add = flt(m->fixed[D_CUT]);
    o->cut = m->list[D_CUT];
    o->res = flt(num(d, s, "VCFResonance", synth ? 0.7071 : 0) + m->fixed[D_RES]);
    o->ress = m->list[D_RES];

    if (synth) {
        double poles = num(d, s, "VCFPoles", 2);
        int np = poles >= 4 ? 4 : poles == 3 ? 3 : poles == 1 ? 1 : 2;
        int band, high;
        st3d_attr(d, s, "VCFMode", t, sizeof t);
        band = !strcmp(t, "BPF");
        high = !strcmp(t, "HPF");
        o->model.kind = np == 1 ? (band ? ST3V_HP1 : ST3V_LP1) : POLE_KIND[np] + (band ? 2 : high);
        o->cutoff = flt(clampd(f, 20, 20000));
        if (o->model.kind == ST3V_LP2 && f >= 19999 && !o->cut.n && m->fixed[D_CUT] == 0 && !o->ress.n) {
            o->filter = 0;                       /* wide open */
            o->cutoff = 0;
        }
        return;
    }
    o->model.kind = x->kind;
    o->cutoff = flt(f < 20 ? 20 : f);
    o->model.drive = flt(num(d, s, x->drive, 0));
    o->model.sat = !(num(d, s, x->bypass, 1) > 0);
    o->model.size = flt(num(d, s, "FormantFilterSize", 0.5));
    o->model.stages = PHASER_STAGES[(int)(clampd(num(d, s, "PhaserFilterStages", 0), 0, 4) + 0.5)];
    st3d_attr(d, s, "MoogFilterPreset", t, sizeof t);
    mix = PRESETS[0].mix;
    for (i = 1; i < COUNT(PRESETS); i++) if (!strcmp(PRESETS[i].name, t)) mix = PRESETS[i].mix;
    for (i = 0; i < 5; i++) o->model.mix[i] = flt(num(d, s, MIX_ATTR[i], mix[i]));
}

/* ---- voice (section 2) ------------------------------------------------------ */

typedef struct { const char *name; float def; } param_t;
static const param_t ENV[10] = {
    { "Env1Attack", 0.001f }, { "Env1Hold", 0 }, { "Env1Decay", 0 }, { "Env1Sustain", 0 }, { "Env1Release", 0.001f },
    { "Env2Attack", 0 }, { "Env2Hold", 0 }, { "Env2Decay", 0 }, { "Env2Sustain", 0 }, { "Env2Release", 0 }
};
static const word_t WS_SHAPE[] = {
    { "NONE", ST3V_WS_NONE }, { "HARDCLIP1", ST3V_WS_CLIP1 }, { "HARDCLIP2", ST3V_WS_CLIP2 },
    { "SOFTSYM", ST3V_WS_SOFTSYM }, { "SOFTASYM", ST3V_WS_SOFTASYM }, { "RECTIFY1", ST3V_WS_RECT1 },
    { "RECTIFY2", ST3V_WS_RECT2 }, { "SQUARE", ST3V_WS_SQUARE }
};
static const word_t WS_ORDER[] = {
    { "AF", ST3P_AF }, { "AFW", ST3P_AFW }, { "AWF", ST3P_AWF }, { "WAF", ST3P_WAF },
    { "FA", ST3P_FA }, { "WFA", ST3P_WFA }, { "FAW", ST3P_FAW }, { "FWA", ST3P_FWA }
};

static double lin2db(double x) { return x <= 1e-6 ? -120 : 20 * log10(x); }

static int reader_kind(const st3d_doc_t *d, int s, int n)
{
    char t[TEXT];
    attr_n(d, s, "Osc#ResampType", n, t);
    if (!strcmp(t, "PS/TS")) return ST3P_PSTS;
    if (strcmp(t, "STRETCH")) return ST3P_RESAMPLE;
    if (!attr_n(d, s, "Osc#StretchType", n, t) || !strcmp(t, "NOTE")) return ST3P_NOTE;
    return !strcmp(t, "PHRASE") ? ST3P_PHRASE : ST3P_RESAMPLE;
}

void st3p_voice(const st3d_doc_t *d, const st3d_zone_t *z, const float mac[8], st3p_voice_t *o, const st3d_warn_t *w)
{
    const int s = z->set_node, n = z->osc == 1 ? 2 : 1;
    char t[TEXT];
    mods_t m;
    double gain = 0, base, add, scale;
    int i;

    memset(o, 0, sizeof *o);
    read_mods(d, z, n, mac, &m, w);

    /* level */
    if (z->nosc == 2) {
        double b = num(d, s, "OscBalance", 0) + m.fixed[D_BAL];
        o->bal = m.list[D_BAL];
        if (!o->bal.n) {
            b = clampd(b, 0, 1);
            gain = n == 1 ? 1 - b : b;
            if (gain <= 0) { o->silent = 1; return; }
            gain = lin2db(gain);
        }
        o->balance = flt(b);
    }
    base = num(d, s, "VCAAmplitude", 0);
    add = m.fixed[D_VCA];
    o->vca_base = flt(base);
    o->vca_add = flt(add);
    o->vca = m.list[D_VCA];
    if (!o->vca.n && add != 0) gain += clampd(base + add, -90, 40) - base;
    gain += lin2db(num(d, z->elem_node, "Level", 1)) + base - 8;
    gain += num_n(d, s, "Osc#Level", n, 0) + m.fixed[D_LEVEL];
    o->gain = flt(gain);
    o->level = m.list[D_LEVEL];
    o->pan = flt(clampd(200 * (num(d, z->elem_node, "Pan", 0.5) - 0.5)
                        + 200 * (num(d, z->region_node, "Pan", 0.5) - 0.5)
                        + 100 * num_n(d, s, "Osc#Pan", n, 0)
                        + 200 * (m.fixed[D_PAN] + m.fixed[D_OPAN]), -100, 100));
    join(&o->pans, NULL, &m.list[D_PAN], 2, w);

    /* pitch */
    scale = 100 * num(d, z->osc_node, "PitchTrack", 1);
    o->pitch = m.list[D_PITCH];
    for (i = 0; i < o->pitch.n; i++) {
        o->pitch.c[i].amt = flt(o->pitch.c[i].amt * scale);
        o->pitch.c[i].ctlamt = flt(o->pitch.c[i].ctlamt * scale);
    }
    o->tune = flt(1200 * num(d, s, "MasterTune", 0) + scale * m.fixed[D_PITCH]
                  + (n == 2 && attr_none_or(d, s, "Osc2DetuneType", "Linear")
                     ? 1200 * num(d, s, "Osc2Detune", 0) : 0));
    o->start = flt(num(d, z->osc_node, "StartPoint", 0) + m.fixed[D_START]);
    o->starts = m.list[D_START];

    /* filter and waveshaper */
    read_filter(d, s, &m, o, w);
    st3d_attr(d, s, "WaveshaperShape", t, sizeof t);
    o->ws = LOOKUP(WS_SHAPE, t, ST3V_WS_SOFTSYM);
    st3d_attr(d, s, "WaveshaperPatching", t, sizeof t);
    o->order = LOOKUP(WS_ORDER, t, ST3P_AF);

    /* modulators */
    for (i = 0; i < 5; i++) {
        o->env1[i] = flt(num(d, s, ENV[i].name, ENV[i].def));
        o->env2[i] = flt(num(d, s, ENV[i + 5].name, ENV[i + 5].def));
    }
    for (i = 0; i < 10; i++) o->env_st[i] = flt(m.fixed[D_ENV + i]);
    join(&o->envs, o->env_dst, &m.list[D_ENV], 10, w);
    read_lfo(d, s, 1, &o->lfo_shape, &o->lfo_hz, &o->lfo_sync, &o->lfo_depth, &o->lfo_phase);
    o->lfo_fade = flt(num(d, s, "LFO1Fade", 0));
    o->lfo_sym = attr_is(d, s, "LFO1Symmetric", "Symmetric");
    o->lfo_invert = attr_is(d, s, "LFO1Invert", "Invert");
    o->lfo_free = attr_is(d, s, "LFO1FreeRun", "FreeRun");

    /* sample reader */
    o->reader = reader_kind(d, s, n);
    if (o->reader != ST3P_RESAMPLE) {
        double rd[4];
        rd[0] = num_n(d, s, "Osc#Stretch", n, 1000);
        if (rd[0] <= 0) rd[0] = 1000;
        rd[1] = num_n(d, s, "Osc#Grain", n, 200);
        if (rd[1] < 20) rd[1] = 20;
        rd[2] = num_n(d, s, "Osc#HarmPres", n, 100);
        rd[3] = num_n(d, s, "Osc#Formant", n, 0);
        for (i = 0; i < 4; i++) o->rd[i] = flt(rd[i] + m.fixed[D_RD + i]);
        join(&o->rds, o->rd_dst, &m.list[D_RD], 4, w);
    }
}

/* ---- elements and macros (section 4) ---------------------------------------- */

void st3p_macros(const st3d_doc_t *d, float mac[8])
{
    int up = st3d_child(d, st3d_root(d), "UserParameters", -1), p, i;
    for (i = 0; i < 8; i++) mac[i] = 0.5f;
    if (up < 0) return;
    for (p = -1; (p = st3d_child(d, up, "UserParameter", p)) >= 0; )
        if ((i = index_attr(d, p, "Id", 0, 7)) >= 0) mac[i] = (float)clampd(num(d, p, "Value", 0.5), 0, 1);
}

void st3p_elem(const st3d_doc_t *d, int elem_node, st3p_elem_t *o, const st3d_warn_t *w)
{
    static const word_t MODE[] = {               /* bit 8: time per octave */
        { "VoiceAssignMono", ST3V_MONO }, { "VoiceAssignLegato", ST3V_LEGATO },
        { "VoiceAssignLegatoConst", ST3V_LEGATO | 0x100 }
    };
    char t[TEXT];
    int m;
    (void)w;
    memset(o, 0, sizeof *o);
    st3d_attr(d, elem_node, "VoiceModeType", t, sizeof t);
    m = LOOKUP(MODE, t, ST3V_POLY);
    o->mode = m & 0xff;
    o->per_octave = m >> 8;
    o->glide_curve = 1;
    if (o->mode != ST3V_POLY) {
        o->glide_ms = flt(num(d, elem_node, "PortamentoTime", 0));
        o->glide_curve = flt(num(d, elem_node, "PortamentoCurve", 1));
    }
    read_lfo(d, elem_node, 2, &o->lfo_shape, &o->lfo_hz, &o->lfo_sync, &o->lfo_depth, &o->lfo_phase);
}

/* ---- insert effects (section 5) ---------------------------------------------- */

#define FX_PARAMS 18

/* what a knob receives: a rule and a parameter number (low 5 bits) */
enum { R_K = 0,                                  /* K(p) = 128 p, 0..127.5, with mod wheel */
       R_C = 1 << 5,                             /* the value itself */
       R_B = 2 << 5,                             /* 1 if not zero */
       R_KQ = 3 << 5,                            /* K(p), no mod wheel */
       R_SCALED = 4 << 5,                        /* K(0.65765 p) */
       R_INV = 5 << 5,                           /* 1 - p */
       R_C2W = 6 << 5,                           /* the value itself, mod wheel 2 w */
       R_MORE = 7 << 5 };                        /* the rules below, by low bits */
#define C(p)  (R_C | (p))
#define B(p)  (R_B | (p))
#define KQ(p) (R_KQ | (p))
#define SC(p) (R_SCALED | (p))
#define INV(p) (R_INV | (p))
#define C2(p) (R_C2W | (p))
#define ZERO  (R_MORE | 0)
#define NOTES (R_MORE | 1)                       /* 1203: two values packed from p4 */
#define BITS  (R_MORE | 2)                       /* 1275: p1 and p2 as two bits */
#define PLAIN { 0, 1, 2, 3, 4, 5, 6, 7 }

/* tempo rules; DIV: mode receives the division */
enum { T_NONE = 0, T_DIV, T_1204, T_1203, T_1210, T_FLAG };

typedef struct {
    uint16_t id, as;                             /* number in the file, number given back */
    unsigned char mode;                          /* fixed bits of mode */
    unsigned char knob[ST3P_KNOBS];
    struct { unsigned char p, n; } choice[4];    /* parameters with n positions; n 0: end */
    unsigned char tempo, div, div2;              /* rule, parameters of the division */
} fx_t;

#define SIMPLE(id) { id, id, 0, PLAIN, { { 0, 0 } }, T_NONE, 0, 0 }
#define SYNCED(id, p) { id, id, 0, PLAIN, { { 0, 0 } }, T_DIV, p, p }
static const fx_t FX[] = {
    SIMPLE(1201), SYNCED(1206, 1), SIMPLE(1207), SIMPLE(1209), SYNCED(1211, 1), SIMPLE(1224),
    SIMPLE(1226), SIMPLE(1227), SYNCED(1250, 0), SIMPLE(1251), SIMPLE(1254), SIMPLE(1257), SIMPLE(1259),
    SIMPLE(1260), SYNCED(1261, 0), SIMPLE(1262), SIMPLE(1269), SIMPLE(1271), SIMPLE(1272), SIMPLE(1273),
    SYNCED(1277, 0), SIMPLE(1281), SIMPLE(1287), SIMPLE(1288),
    /* 1223: Low, Mid, Mid Freq, High in the file, the effect has High first;
     * 1225: Size before the mix. The labels of the preset macros say so. */
    { 1223, 1223, 0, { 3, 1, 2, 0, 4, 5, 6, 7 }, { { 0, 0 } }, T_NONE, 0, 0 },
    { 1225, 1225, 0, { 0, 1, 2, 4, 3, 5, 6, 7 }, { { 0, 0 } }, T_NONE, 0, 0 },
    { 1210, 1210, 0, PLAIN, { { 0, 0 } }, T_1210, 0, 0 },
    { 1202, 1202, 0, { 0, C(1), 2, 3, 4, 5, 6, 7 }, { { 1, 5 } }, T_NONE, 0, 0 },
    { 1203, 1203, 0, { 0, 1, 2, 3, NOTES, 5, 6, 7 }, { { 4, 9 } }, T_1203, 3, 3 },
    { 1268, 1203, 4, { 0, 1, 2, 3, NOTES, 5, 6, 7 }, { { 4, 9 } }, T_1203, 3, 3 },
    { 1204, 1204, 0, { C(0), 1, 2, 4, 3, 5, 6, 7 }, { { 0, 4 } }, T_1204, 2, 2 },
    { 1205, 1205, 0, { 0, SC(1), 2, 3, 4, 5, 6, 7 }, { { 0, 0 } }, T_DIV, 1, 1 },
    { 1208, 1208, 0, PLAIN, { { 0, 50 }, { 5, 64 } }, T_DIV, 4, 4 },
    { 1212, 1212, 0, PLAIN, { { 2, 128 }, { 3, 2 } }, T_NONE, 0, 0 },
    { 1213, 1213, 0, PLAIN, { { 2, 128 }, { 3, 2 } }, T_NONE, 0, 0 },
    { 1220, 1220, 0, { 0, 1, 2, 4, C(3), 5, 6, 7 }, { { 3, 2 } }, T_NONE, 0, 0 },
    { 1221, 1221, 0, { 0, 1, 2, 4, C(3), 5, 6, 7 }, { { 3, 2 } }, T_NONE, 0, 0 },
    { 1252, 1252, 0, { C(0), 1, 2, 3, 4, 5, 6, 7 }, { { 0, 5 } }, T_NONE, 0, 0 },
    { 1253, 1253, 0, { C(0), C(1), C(2), INV(3), 4, 5, 6, 7 }, { { 0, 9 }, { 1, 2 }, { 2, 2 }, { 3, 2 } }, T_NONE, 0, 0 },
    { 1255, 1255, 0, { 0, 3, 1, 4, 2, 5, ZERO, ZERO }, { { 0, 0 } }, T_NONE, 0, 0 },
    { 1256, 1256, 0, { C(0), 1, 2, 3, 4, 5, 6, 7 }, { { 0, 7 } }, T_NONE, 0, 0 },
    { 1267, 1267, 0, { C(0), 1, 2, 3, 4, 5, 6, C(7) }, { { 0, 5 }, { 7, 5 } }, T_NONE, 0, 0 },
    { 1270, 1270, 0, { 0, 1, 2, C2(3), 4, 5, 6, 7 }, { { 3, 3 } }, T_NONE, 0, 0 },
    { 1274, 1274, 0, { 0, 1, 2, 3, 4, 5, 6, C(7) }, { { 7, 3 } }, T_NONE, 0, 0 },
    { 1275, 1275, 0, { 0, BITS, 3, 4, C(5), 6, 7, 9 }, { { 1, 2 }, { 2, 2 }, { 5, 5 } }, T_NONE, 0, 0 },
    { 1276, 1276, 0, { B(0), 1, 2, 3, B(4), 5, 6, 7 }, { { 0, 2 }, { 4, 2 } }, T_DIV, 1, 3 },
    { 1278, 1278, 0, { 0, 1, B(2), 3, 4, 5, 6, 7 }, { { 2, 2 } }, T_DIV, 1, 1 },
    { 1279, 1279, 0, { B(0), 1, 2, 3, 4, 5, 6, 7 }, { { 0, 2 } }, T_DIV, 1, 1 },
    { 1280, 1280, 0, PLAIN, { { 2, 2 } }, T_DIV, 0, 0 },
    { 1282, 1282, 0, { 0, C(1), 2, 3, 4, ZERO, 6, 7 }, { { 1, 5 } }, T_NONE, 0, 0 },
    { 1283, 1283, 0, { 0, 1, C(2), ZERO, KQ(4), KQ(5), KQ(6), KQ(7) }, { { 2, 2 } }, T_NONE, 0, 0 },
    { 1284, 1284, 0, { C(0), 1, 2, 3, ZERO, 5, 6, 7 }, { { 0, 7 } }, T_NONE, 0, 0 },
    { 1285, 1285, 0, { 0, C(1), 2, 3, C(4), 5, C(6), 7 }, { { 1, 4 }, { 4, 7 }, { 6, 3 } }, T_NONE, 0, 0 },
    { 1286, 1286, 0, { 0, 1, 2, 3, 4, 5, 6, C(9) }, { { 9, 2 } }, T_FLAG, 0, 0 },
    { 1289, 1289, 0, { C(0), 1, 2, 3, 4, 5, 6, 7 }, { { 0, 18 } }, T_NONE, 0, 0 },
    { 1290, 1290, 0, { C(0), 1, 2, 3, 4, C(5), 6, 7 }, { { 0, 10 }, { 5, 2 } }, T_NONE, 0, 0 },
    { 1291, 1291, 0, { 0, C(1), 2, 3, 4, 5, 6, 7 }, { { 1, 2 } }, T_NONE, 0, 0 }
};

static double knob128(double p) { return clampd(128 * p, 0, 127.5); }

/* sums of the macros and of the mod wheel for p0..p17, then EffectBypass */
typedef struct { double sum[FX_PARAMS + 1], wheel[FX_PARAMS + 1]; unsigned char macro[FX_PARAMS + 1]; } fxmod_t;

/* 0..17, FX_PARAMS for EffectBypass, -1: unknown */
static int fx_dest(const char *s)
{
    int n;
    if (!strcmp(s, "EffectBypass")) return FX_PARAMS;
    if (strncmp(s, "EffectParameter", 15) || s[15] < '1' || s[15] > '9') return -1;
    n = s[15] - '0';
    if (s[16]) {
        if (s[16] < '0' || s[16] > '9' || s[17]) return -1;
        n = n * 10 + (s[16] - '0');
    }
    return n <= FX_PARAMS ? n - 1 : -1;
}

static void read_fxmod(const st3d_doc_t *d, int fx, const float mac[8], fxmod_t *m)
{
    int mp = st3d_child(d, fx, "ModulationParameters", -1), p, cs, c, k, id;
    char t[TEXT];
    double a;

    memset(m, 0, sizeof *m);
    if (mp < 0) return;
    for (p = -1; (p = st3d_child(d, mp, "Parameter", p)) >= 0; ) {
        if (!st3d_attr(d, p, "ID", t, sizeof t) || (k = fx_dest(t)) < 0) continue;
        if ((cs = st3d_child(d, p, "Connections", -1)) < 0) continue;
        for (c = -1; (c = st3d_child(d, cs, "Connection", c)) >= 0; ) {
            if (!conn_open(d, c, t, &a)) continue;
            if ((id = macro_id(t)) != 0) {
                m->sum[k] += a * macro_value(mac, id);
                m->macro[k] = 1;
            } else if (!strcmp(t, "ModWheel")) {
                int tr = st3d_child(d, c, "SourceTransform", -1);
                if (attr_none_or(d, tr, "TransformType", "LinearST2")
                    && attr_none_or(d, tr, "TransformDirection", "Normal")) m->wheel[k] += a;
            }
        }
    }
}

static void fx_knob(int rule, const double *p, const double *w, double *knob, double *wheel)
{
    const int i = rule & 31;                     /* below FX_PARAMS in every entry of FX */
    *wheel = 0;
    switch (rule & ~31) {
    case R_K:      *knob = knob128(p[i]); *wheel = 128 * w[i]; break;
    case R_KQ:     *knob = knob128(p[i]); break;
    case R_SCALED: *knob = knob128(0.65765 * p[i]); *wheel = 128 * 0.65765 * w[i]; break;
    case R_C:      *knob = p[i]; break;
    case R_C2W:    *knob = p[i]; *wheel = 2 * w[i]; break;
    case R_B:      *knob = p[i] != 0; break;
    case R_INV:    *knob = 1 - p[i]; break;
    default:
        if (rule == NOTES) {
            int v = (int)(clampd(p[4], 0, 8) + 0.5);
            *knob = (1 << (v / 3)) + 8 * (v % 3);
        } else if (rule == BITS) *knob = (p[1] != 0) + 2 * (p[2] != 0);
        else *knob = 0;
    }
}

static void read_effect(const st3d_doc_t *d, int node, const fx_t *x, const float mac[8], st3p_fx_t *o)
{
    double p[FX_PARAMS] = { 0 }, knob[ST3P_KNOBS], wheel[ST3P_KNOBS];
    div_t3 div[FX_PARAMS], v;
    fxmod_t m;
    char t[TEXT];
    int ps = st3d_child(d, node, "Parameters", -1), c, i, k;

    memset(div, 0, sizeof div);
    if (ps >= 0)
        for (c = -1; (c = st3d_child(d, ps, "Parameter", c)) >= 0; ) {
            if ((i = index_attr(d, c, "Id", 0, FX_PARAMS - 1)) < 0) continue;
            p[i] = num(d, c, "Value", 0);
            st3d_attr(d, c, "BPMDivision", t, sizeof t);
            div[i] = parse_div(t);
        }

    read_fxmod(d, node, mac, &m);
    for (i = 0; i < FX_PARAMS; i++) {
        int last = 0;                            /* last position of a choice */
        if (!m.macro[i]) continue;
        for (k = 0; k < COUNT(x->choice) && x->choice[k].n; k++) if (x->choice[k].p == i) last = x->choice[k].n - 1;
        p[i] = clampd((last ? p[i] / last : p[i]) + m.sum[i], 0, 1);
        /* half goes up, also when rounding noise leaves it just below */
        if (last) p[i] = floor(p[i] * last + 0.5 + 1e-6);
    }

    o->id = x->as;
    o->mode = x->mode;
    o->on = (attr_is(d, node, "Bypass", "On") ? 0 : 1) + m.sum[FX_PARAMS] > 0;
    for (k = 0; k < ST3P_KNOBS; k++) fx_knob(x->knob[k], p, m.wheel, &knob[k], &wheel[k]);

    if (x->tempo != T_NONE && num(d, node, "BPMSynched", 0) != 0) {
        v = div[x->div].n ? div[x->div] : div[x->div2];
        if (x->tempo == T_FLAG) o->mode |= 1;
        else if (v.n) {
            o->mode |= 1;
            switch (x->tempo) {
            case T_DIV:  o->mode |= div_mode(v); break;
            case T_1204: knob[2] = clampd(30 * div_beats(v), 0, 127.5); break;
            case T_1203: knob[3] = clampd(128 * sqrt(1 / (2 * div_beats(v))), 0, 127.5); break;
            case T_1210: knob[0] = clampd(128 * log10(40 / div_beats(v)) / 2, 0, 127.5); break;
            default: break;
            }
        }
    }
    for (k = 0; k < ST3P_KNOBS; k++) { o->knob[k] = flt(knob[k]); o->wheel[k] = flt(wheel[k]); }
}

void st3p_effects(const st3d_doc_t *d, const float mac[8], st3p_fx_t fx[ST3P_FX], const st3d_warn_t *w)
{
    int es = st3d_child(d, st3d_root(d), "Effects", -1), node[ST3P_FX], e, i, k;

    memset(fx, 0, ST3P_FX * sizeof *fx);
    for (i = 0; i < ST3P_FX; i++) node[i] = -1;
    if (es < 0) return;
    for (e = -1; (e = st3d_child(d, es, "Effect", e)) >= 0; )
        if ((i = index_attr(d, e, "Id", 0, ST3P_FX - 1)) >= 0) node[i] = e;       /* the last one wins */
    for (i = 0; i < ST3P_FX; i++) {
        double id;
        if (node[i] < 0) continue;
        id = num(d, node[i], "EffectId", 0);
        for (k = 0; k < COUNT(FX) && (double)FX[k].id != id; k++) ;
        if (k < COUNT(FX)) read_effect(d, node[i], &FX[k], mac, &fx[i]);
        else if (id != 0) warn(w, "unknown effect, slot left empty");
    }
}
