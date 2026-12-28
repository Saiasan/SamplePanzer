/* fmt_sfz.c - SFZ reader (see fmt_region.h). Written from the SFZ format
 * reference (sfzformat.com): headers <control> <global> <master> <group>
 * <region>, #define / #include, default_path, note_offset / octave_offset,
 * the v1 opcodes the region engine plays. Unknown opcodes are counted and
 * listed in fmt_inst_t.unknown, then ignored. */
#include "fmt_region.h"
#include "ui_finite.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define SFZ_DEPTH 8
#define SFZ_DEFINES 64

enum { LV_NONE = 0, LV_CONTROL, LV_GLOBAL, LV_MASTER, LV_GROUP, LV_REGION, LV_OTHER };

typedef struct {
    fmt_region_t r;
    char sample[FMT_PATH];
} tpl_t;

typedef struct {
    fmt_inst_t *in;
    char dir[FMT_PATH];           /* folder of the main .sfz */
    char default_path[FMT_PATH];
    int level;
    tpl_t glob, mast, grp, reg;
    struct { char name[32]; char value[128]; } def[SFZ_DEFINES];
    int ndef;
} sfz_t;

static char *read_file(const char *path)
{
    FILE *f = fmt_fopen(path);
    char *b;
    long n;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0 || n > (64L << 20) || (b = malloc((size_t)n + 1)) == NULL) { fclose(f); return NULL; }
    if (fread(b, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(b); return NULL; }
    fclose(f);
    b[n] = 0;
    return b;
}

/* removes // and block comments in place (they become spaces) */
static void strip_comments(char *s)
{
    for (; *s; s++) {
        if (s[0] == '/' && s[1] == '/') {
            while (*s && *s != '\n') *s++ = ' ';
            if (!*s) return;
        } else if (s[0] == '/' && s[1] == '*') {
            while (*s && !(s[0] == '*' && s[1] == '/')) { if (*s != '\n') *s = ' '; s++; }
            if (!*s) return;
            s[0] = s[1] = ' ';
            s++;
        }
    }
}

/* $NAME substitution of #define, into out */
static void expand(const sfz_t *z, const char *v, char *out, size_t n)
{
    size_t o = 0;
    while (*v && o + 1 < n) {
        int k, hit = 0;
        if (*v == '$') {
            for (k = 0; k < z->ndef; k++) {
                size_t l = strlen(z->def[k].name);
                if (!strncmp(v, z->def[k].name, l) && !isalnum((unsigned char)v[l]) && v[l] != '_') {
                    o += (size_t)snprintf(out + o, n - o, "%s", z->def[k].value);
                    if (o >= n) o = n - 1;
                    v += l;
                    hit = 1;
                    break;
                }
            }
        }
        if (!hit) out[o++] = *v++;
    }
    out[o] = 0;
}

static int num(sfz_t *z, const char *name, const char *v, double *d)
{
    char *end;
    *d = strtod(v, &end);
    if (end == v || !ui_finited(*d)) {
        fmt_warn(z->in, "bad value %s=%s", name, v);
        return 0;
    }
    if (*d > 1e15) *d = 1e15;         /* fits the integer fields below */
    if (*d < -1e15) *d = -1e15;
    return 1;
}

static int key(sfz_t *z, const char *name, const char *v, int *k)
{
    if (fmt_note_number(v, k)) {
        fmt_warn(z->in, "bad key %s=%s", name, v);
        return 0;
    }
    return 1;
}

/* envelope and LFO opcodes: ampeg_ fileg_ pitcheg_ / amplfo_ fillfo_ pitchlfo_ */
static int eg_lfo(sfz_t *z, fmt_region_t *r, const char *name, const char *v)
{
    static const char *egp[3] = { "ampeg_", "fileg_", "pitcheg_" };
    static const char *lfp[3] = { "amplfo_", "fillfo_", "pitchlfo_" };
    double d;
    int k;
    for (k = 0; k < 3; k++) {
        size_t l = strlen(egp[k]);
        if (!strncmp(name, egp[k], l)) {
            fmt_eg_t *g = &r->eg[k];
            const char *f = name + l;
            float *dst = !strcmp(f, "delay") ? &g->delay : !strcmp(f, "start") ? &g->start :
                         !strcmp(f, "attack") ? &g->attack : !strcmp(f, "hold") ? &g->hold :
                         !strcmp(f, "decay") ? &g->decay : !strcmp(f, "sustain") ? &g->sustain :
                         !strcmp(f, "release") ? &g->release :
                         !strcmp(f, "depth") && k == 1 ? &g->to_cutoff :
                         !strcmp(f, "depth") && k == 2 ? &g->to_pitch : NULL;
            if (!dst) return 0;
            if (num(z, name, v, &d)) *dst = (float)d;
            return 1;
        }
        l = strlen(lfp[k]);
        if (!strncmp(name, lfp[k], l)) {
            fmt_lfo_t *o = &r->lfo[k];
            const char *f = name + l;
            float *dst = !strcmp(f, "delay") ? &o->delay : !strcmp(f, "fade") ? &o->fade :
                         !strcmp(f, "freq") ? &o->freq :
                         !strcmp(f, "depth") ? (k == 0 ? &o->to_volume : k == 1 ? &o->to_cutoff : &o->to_pitch) :
                         !strcmp(f, "depthcc1") && k == 2 ? &o->cc1_pitch : NULL;
            if (!dst) return 0;
            if (num(z, name, v, &d)) *dst = (float)d;
            return 1;
        }
    }
    return 0;
}

#define F(nm, field) else if (!strcmp(name, nm)) { if (num(z, name, v, &d)) r->field = (float)d; }
#define I(nm, field) else if (!strcmp(name, nm)) { if (num(z, name, v, &d)) r->field = (int)(d > 2e9 ? 2e9 : d < -2e9 ? -2e9 : d); }
#define L(nm, field) else if (!strcmp(name, nm)) { if (num(z, name, v, &d)) r->field = (int64_t)d; }
#define K(nm, field) else if (!strcmp(name, nm)) { int k_; if (key(z, name, v, &k_)) r->field = k_; }

static void opcode(sfz_t *z, tpl_t *t, const char *name, const char *v)
{
    fmt_region_t *r = &t->r;
    double d;
    if (!strcmp(name, "sample")) snprintf(t->sample, sizeof t->sample, "%s", v);
    else if (!strcmp(name, "key")) {
        int k;
        if (key(z, name, v, &k)) r->lokey = r->hikey = r->pitch_keycenter = k;
    }
    K("lokey", lokey) K("hikey", hikey)
    else if (!strcmp(name, "pitch_keycenter")) {
        int k;
        if (!strcmp(v, "sample")) r->pitch_keycenter = -2;   /* root key of the file */
        else if (key(z, name, v, &k)) r->pitch_keycenter = k;
    }
    I("lovel", lovel) I("hivel", hivel) I("lochan", lochan) I("hichan", hichan)
    F("lorand", lorand) F("hirand", hirand)
    I("seq_length", seq_length) I("seq_position", seq_position)
    K("sw_lokey", sw_lokey) K("sw_hikey", sw_hikey) K("sw_last", sw_last) K("sw_down", sw_down)
    K("sw_up", sw_up) K("sw_previous", sw_previous) K("sw_default", sw_default)
    else if (!strcmp(name, "trigger")) {
        r->trigger = !strcmp(v, "release") || !strcmp(v, "release_key") ? FMT_TRIG_RELEASE :
                     !strcmp(v, "first") ? FMT_TRIG_FIRST : !strcmp(v, "legato") ? FMT_TRIG_LEGATO : FMT_TRIG_ATTACK;
    }
    F("rt_decay", rt_decay)
    L("group", group) L("off_by", off_by)
    else if (!strcmp(name, "off_mode")) r->off_mode = !strcmp(v, "normal") ? FMT_OFF_NORMAL : FMT_OFF_FAST;
    F("pitch_keytrack", pitch_keytrack) I("transpose", transpose)
    F("tune", tune) F("pitch", tune)
    F("volume", volume) F("gain", volume) F("pan", pan)
    F("amp_veltrack", amp_veltrack) F("amp_keytrack", amp_keytrack) K("amp_keycenter", amp_keycenter)
    L("offset", offset) L("end", end)
    else if (!strcmp(name, "loop_mode") || !strcmp(name, "loopmode")) {
        r->loop_mode = !strcmp(v, "no_loop") ? FMT_LOOP_NONE : !strcmp(v, "one_shot") ? FMT_LOOP_ONE_SHOT :
                       !strcmp(v, "loop_continuous") ? FMT_LOOP_CONTINUOUS :
                       !strcmp(v, "loop_sustain") ? FMT_LOOP_SUSTAIN : FMT_LOOP_DEFAULT;
        if (r->loop_mode == FMT_LOOP_DEFAULT) fmt_warn(z->in, "bad value %s=%s", name, v);
    }
    L("loop_start", loop_start) L("loopstart", loop_start) L("loop_end", loop_end) L("loopend", loop_end)
    else if (!strcmp(name, "fil_type") || !strcmp(name, "filtype")) {
        r->fil_type = !strcmp(v, "lpf_1p") ? FMT_FIL_LPF_1P : !strcmp(v, "hpf_1p") ? FMT_FIL_HPF_1P :
                      !strcmp(v, "hpf_2p") ? FMT_FIL_HPF_2P : !strcmp(v, "bpf_2p") ? FMT_FIL_BPF_2P :
                      !strcmp(v, "brf_2p") ? FMT_FIL_BRF_2P : FMT_FIL_LPF_2P;
        if (r->fil_type == FMT_FIL_LPF_2P && strcmp(v, "lpf_2p")) fmt_unknown(z->in, "fil_type");
    }
    F("cutoff", cutoff) F("resonance", resonance)
    F("fil_keytrack", fil_keytrack) K("fil_keycenter", fil_keycenter) F("fil_veltrack", fil_veltrack)
    else if (!eg_lfo(z, r, name, v)) fmt_unknown(z->in, name);
}

static void control(sfz_t *z, const char *name, const char *v)
{
    double d;
    if (!strcmp(name, "default_path")) snprintf(z->default_path, sizeof z->default_path, "%s", v);
    else if (!strcmp(name, "note_offset") || !strcmp(name, "octave_offset")) {
        /* transpose of the incoming notes: not played yet, reported when set */
        if (num(z, name, v, &d) && d != 0.0) fmt_unknown(z->in, name);
    }
    else if (strncmp(name, "set_cc", 6) && strncmp(name, "label_cc", 8)) fmt_unknown(z->in, name);
}

static void slashes(char *s)
{
    for (; *s; s++) if (*s == '\\') *s = '/';
}

static int sample_index(sfz_t *z, const char *name)
{
    char path[FMT_PATH];
    fmt_sample_t s;
    int k;
    if (name[0] == '/' || (name[0] && name[1] == ':'))
        snprintf(path, sizeof path, "%s", name);
    else
        snprintf(path, sizeof path, "%s%s%s", z->dir, z->default_path, name);
    slashes(path);
    for (k = z->in->nsmp - 1; k >= 0; k--)
        if (!strcmp(z->in->smp[k].path, path)) return k;
    memset(&s, 0, sizeof s);
    s.root = -1;
    s.loop_start = s.loop_end = -1;
    if ((s.path = malloc(strlen(path) + 1)) == NULL) return -1;
    strcpy(s.path, path);
    if (name[0] == '*') s.status = FMT_SMP_BAD;   /* generated waveforms (*sine...) are not played */
    else fmt_sample_open(&s);
    k = fmt_add_sample(z->in, &s);
    if (k < 0) free(s.path);
    return k;
}

/* the region being read is complete: added when it names a sample */
static void flush_region(sfz_t *z)
{
    fmt_region_t *r;
    int k;
    if (z->level != LV_REGION) return;
    z->level = LV_OTHER;
    if (!z->reg.sample[0]) { fmt_warn(z->in, "region without sample"); return; }
    if ((k = sample_index(z, z->reg.sample)) < 0 || (r = fmt_add_region(z->in)) == NULL) return;
    *r = z->reg.r;
    r->sample = k;
    if (r->pitch_keycenter == -2) {
        int root = z->in->smp[k].root;
        r->pitch_keycenter = root >= 0 ? root : 60;
    }
    fmt_region_limits(r);
}

static void header(sfz_t *z, const char *h)
{
    flush_region(z);
    if (!strcmp(h, "control")) z->level = LV_CONTROL;
    else if (!strcmp(h, "global")) {
        z->level = LV_GLOBAL;
        fmt_region_defaults(&z->glob.r);
        z->glob.sample[0] = 0;
        z->mast = z->grp = z->glob;
    } else if (!strcmp(h, "master")) { z->level = LV_MASTER; z->mast = z->glob; z->grp = z->mast; }
    else if (!strcmp(h, "group")) { z->level = LV_GROUP; z->grp = z->mast; }
    else if (!strcmp(h, "region")) { z->level = LV_REGION; z->reg = z->grp; }
    else { z->level = LV_OTHER; fmt_unknown(z->in, h); }   /* <curve>, <effect>, <midi>... */
}

static int parse(sfz_t *z, char *s, int depth);

static void directive(sfz_t *z, char **ps, int depth)
{
    char *s = *ps, *e, word[16], a[FMT_PATH], b[256];
    size_t n;
    s++;
    for (n = 0; isalpha((unsigned char)*s) && n + 1 < sizeof word; ) word[n++] = *s++;
    word[n] = 0;
    while (*s == ' ' || *s == '\t') s++;
    if (!strcmp(word, "define")) {
        for (n = 0; *s && !isspace((unsigned char)*s) && n + 1 < sizeof a; ) a[n++] = *s++;
        a[n] = 0;
        while (*s == ' ' || *s == '\t') s++;
        for (e = s; *e && *e != '\n' && *e != '\r'; e++) ;
        snprintf(b, sizeof b, "%.*s", (int)(e - s), s);
        while (n && b[0] && isspace((unsigned char)b[strlen(b) - 1])) b[strlen(b) - 1] = 0;
        if (a[0] == '$' && z->ndef < SFZ_DEFINES) {
            int k;
            for (k = 0; k < z->ndef && strcmp(z->def[k].name, a); k++) ;
            if (k == z->ndef) z->ndef++;
            snprintf(z->def[k].name, sizeof z->def[k].name, "%s", a);
            snprintf(z->def[k].value, sizeof z->def[k].value, "%s", b);
        }
        s = e;
    } else if (!strcmp(word, "include")) {
        char path[FMT_PATH], *txt;
        if (*s == '"') s++;
        for (e = s; *e && *e != '"' && *e != '\n'; e++) ;
        snprintf(a, sizeof a, "%.*s", (int)(e - s), s);
        expand(z, a, b, sizeof b);
        slashes(b);
        snprintf(path, sizeof path, "%s%s", b[0] == '/' ? "" : z->dir, b);
        if (*e == '"') e++;
        s = e;
        if (depth >= SFZ_DEPTH || (txt = read_file(path)) == NULL)
            fmt_warn(z->in, "include not read: %s", b);
        else {
            parse(z, txt, depth + 1);
            free(txt);
        }
    } else {
        fmt_unknown(z->in, "#directive");
        while (*s && *s != '\n') s++;
    }
    *ps = s;
}

static int is_name_char(int c) { return isalnum(c) || c == '_' || c == '$'; }

/* at s: "name=" ? returns the length of the name, 0 if not an opcode */
static size_t opcode_at(const char *s)
{
    size_t n = 0;
    while (is_name_char((unsigned char)s[n])) n++;
    return n && s[n] == '=' ? n : 0;
}

static int parse(sfz_t *z, char *s, int depth)
{
    strip_comments(s);
    while (*s) {
        char name[64], raw[FMT_PATH], val[FMT_PATH];
        const char *e;
        size_t n;
        if (isspace((unsigned char)*s)) { s++; continue; }
        if (*s == '<') {
            char h[32];
            for (n = 0, s++; *s && *s != '>' && n + 1 < sizeof h; ) h[n++] = *s++;
            h[n] = 0;
            if (*s == '>') s++;
            header(z, h);
            continue;
        }
        if (*s == '#') { directive(z, &s, depth); continue; }
        if ((n = opcode_at(s)) == 0) {   /* stray text: skipped up to the next blank */
            fmt_warn(z->in, "unexpected text near '%.20s'", s);
            while (*s && !isspace((unsigned char)*s)) s++;
            continue;
        }
        snprintf(raw, sizeof raw, "%.*s", (int)n, s);
        expand(z, raw, name, sizeof name);
        s += n + 1;
        /* a value ends at the end of the line, at the next header or at the
         * next "opcode="; values without blanks end at the first blank, but
         * file names may contain blanks */
        for (e = s; *e && *e != '\n' && *e != '\r' && *e != '<'; e++) {
            if (isspace((unsigned char)*e)) {
                const char *q = e;
                while (*q == ' ' || *q == '\t') q++;
                if (opcode_at(q) || *q == '<' || *q == '\n' || *q == '\r' || !*q) break;
                if (strcmp(name, "sample") && strcmp(name, "default_path") && strncmp(name, "label", 5)) break;
            }
        }
        snprintf(raw, sizeof raw, "%.*s", (int)(e - s), s);
        s = (char *)e;
        expand(z, raw, val, sizeof val);
        n = strlen(val);
        while (n && isspace((unsigned char)val[n - 1])) val[--n] = 0;
        switch (z->level) {
        case LV_CONTROL: control(z, name, val); break;
        case LV_GLOBAL:  opcode(z, &z->glob, name, val); z->mast = z->grp = z->glob; break;
        case LV_MASTER:  opcode(z, &z->mast, name, val); z->grp = z->mast; break;
        case LV_GROUP:   opcode(z, &z->grp, name, val); break;
        case LV_REGION:  opcode(z, &z->reg, name, val); break;
        default:         break;   /* opcodes of unsupported headers, or before any header */
        }
    }
    return 0;
}

int fmt_sfz_load(fmt_inst_t *in, const char *path)
{
    sfz_t *z;
    char *txt, *p;
    const char *b;
    fmt_inst_init(in);
    snprintf(in->path, sizeof in->path, "%s", path);
    b = strrchr(path, '/');
    if (!b || strrchr(path, '\\') > b) b = strrchr(path, '\\');
    snprintf(in->name, sizeof in->name, "%s", b ? b + 1 : path);
    if ((p = strrchr(in->name, '.')) != NULL) *p = 0;
    if ((txt = read_file(path)) == NULL) return FMT_ERR_OPEN;
    if ((z = calloc(1, sizeof *z)) == NULL) { free(txt); return FMT_ERR_MEM; }
    z->in = in;
    snprintf(z->dir, sizeof z->dir, "%.*s", b ? (int)(b - path + 1) : 0, path);
    slashes(z->dir);
    fmt_region_defaults(&z->glob.r);
    z->mast = z->grp = z->reg = z->glob;
    parse(z, txt, 0);
    flush_region(z);
    free(txt);
    free(z);
    return in->nrg ? FMT_OK : FMT_ERR_FORMAT;
}
