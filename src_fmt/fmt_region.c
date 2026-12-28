/* fmt_region.c - region model helpers (see fmt_region.h) */
#include "fmt_region.h"

#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

void fmt_inst_init(fmt_inst_t *in)
{
    memset(in, 0, sizeof *in);
}

void fmt_inst_free(fmt_inst_t *in)
{
    int k;
    for (k = 0; k < in->nsmp; k++) free(in->smp[k].path);
    free(in->smp);
    free(in->rg);
    if (in->st3 && in->st3_free) in->st3_free(in->st3);
    fmt_inst_init(in);
}

void fmt_region_reader(fmt_region_t *r, int reader)
{
    if (reader < 1 || reader > 3) return;
    if (r->psts != 2) r->psts_map = 1;       /* note by note, as ST3 by default */
    r->psts = reader - 1;
    if (r->rd_base[0] > 0.0f) return;        /* the settings of the instrument */
    r->rd_base[0] = 1000.0f; r->rd_base[1] = 200.0f; r->rd_base[2] = 100.0f; r->rd_base[3] = 0.0f;
}

static void eg_defaults(fmt_eg_t *g, float sustain, float release)
{
    memset(g, 0, sizeof *g);
    g->sustain = sustain;
    g->release = release;
}

/* SFZ v1 defaults (sfzformat.com opcode pages) */
void fmt_region_defaults(fmt_region_t *r)
{
    int k;
    memset(r, 0, sizeof *r);
    r->sample = -1;
    r->lokey = 0; r->hikey = 127;
    r->lovel = 1; r->hivel = 127;
    r->lochan = 1; r->hichan = 16;
    r->lorand = 0.0f; r->hirand = 1.0f;
    r->seq_length = 1; r->seq_position = 1;
    r->rr_grp = -1;
    r->sw_lokey = 0; r->sw_hikey = 127;
    r->sw_last = r->sw_down = r->sw_up = r->sw_previous = r->sw_default = -1;
    r->trigger = FMT_TRIG_ATTACK;
    r->off_mode = FMT_OFF_FAST;
    r->pitch_keycenter = 60;
    r->pitch_keytrack = 100.0f;
    r->fixed_key = r->fixed_vel = -1;
    r->amp_veltrack = 100.0f;
    r->vel_curve = FMT_VEL_SFZ;
    r->amp_keycenter = 60;
    r->end = -1;
    r->loop_mode = FMT_LOOP_DEFAULT;
    r->loop_start = r->loop_end = -1;
    r->fil_type = FMT_FIL_LPF_2P;
    r->fil_keycenter = 60;
    eg_defaults(&r->eg[0], 100.0f, 0.001f);
    eg_defaults(&r->eg[1], 0.0f, 0.0f);
    eg_defaults(&r->eg[2], 0.0f, 0.0f);
    for (k = 0; k < 3; k++) memset(&r->lfo[k], 0, sizeof r->lfo[k]);
}

/* "60", "c4", "C#4", "db4", "e#-1"; c4 = 60 (SFZ convention). */
int fmt_note_number(const char *s, int *key)
{
    static const int base[7] = { 9, 11, 0, 2, 4, 5, 7 }; /* a b c d e f g */
    char *end;
    long v;
    int n, oct, neg = 0;
    while (isspace((unsigned char)*s)) s++;
    if (isdigit((unsigned char)*s) || *s == '-' || *s == '+') {
        v = strtol(s, &end, 10);
        if (end == s) return -1;
        *key = (int)v;
        return 0;
    }
    n = tolower((unsigned char)*s);
    if (n < 'a' || n > 'g') return -1;
    n = base[n - 'a'];
    s++;
    if (*s == '#') { n++; s++; }
    else if (*s == 'b' && (s[1] == '-' || isdigit((unsigned char)s[1]))) { n--; s++; }
    if (*s == '-') { neg = 1; s++; }
    if (!isdigit((unsigned char)*s)) return -1;
    oct = (int)strtol(s, &end, 10);
    if (neg) oct = -oct;
    *key = (oct + 1) * 12 + n;
    return 0;
}

int fmt_add_sample(fmt_inst_t *in, const fmt_sample_t *s)
{
    if (in->nsmp == in->capsmp) {
        int cap = in->capsmp ? in->capsmp * 2 : 64;
        fmt_sample_t *p = realloc(in->smp, (size_t)cap * sizeof *p);
        if (!p) return -1;
        in->smp = p;
        in->capsmp = cap;
    }
    in->smp[in->nsmp] = *s;
    return in->nsmp++;
}

fmt_region_t *fmt_add_region(fmt_inst_t *in)
{
    if (in->nrg == in->caprg) {
        int cap = in->caprg ? in->caprg * 2 : 64;
        fmt_region_t *p = realloc(in->rg, (size_t)cap * sizeof *p);
        if (!p) return NULL;
        in->rg = p;
        in->caprg = cap;
    }
    return &in->rg[in->nrg++];
}

static void lim(float *x, float lo, float hi)
{
    if (*x < lo) *x = lo;
    if (*x > hi) *x = hi;
}

/* A damaged or hostile file can hold any number: every value is brought back
 * to bounds far beyond real use, so that nothing overflows later. */
void fmt_region_limits(fmt_region_t *r)
{
    int k;
    lim(&r->volume, -144.0f, 48.0f);
    lim(&r->pan, -100.0f, 100.0f);
    lim(&r->amp_veltrack, -200.0f, 200.0f);
    lim(&r->amp_keytrack, -96.0f, 96.0f);
    lim(&r->rt_decay, 0.0f, 1000.0f);
    lim(&r->tune, -14400.0f, 14400.0f);
    lim(&r->pitch_keytrack, -1200.0f, 1200.0f);
    if (r->transpose < -127) r->transpose = -127;
    if (r->transpose > 127) r->transpose = 127;
    if (r->seq_length < 1) r->seq_length = 1;
    if (r->seq_length > 100000) r->seq_length = 100000;
    if (r->seq_position < 1) r->seq_position = 1;
    if (r->seq_position > 100000) r->seq_position = 100000;
    lim(&r->cutoff, 0.0f, 96000.0f);
    lim(&r->resonance, -40.0f, 96.0f);
    lim(&r->fil_keytrack, -1200.0f, 1200.0f);
    lim(&r->fil_veltrack, -14400.0f, 14400.0f);
    for (k = 0; k < 3; k++) {
        fmt_eg_t *g = &r->eg[k];
        fmt_lfo_t *o = &r->lfo[k];
        lim(&g->delay, 0.0f, 1000.0f);
        lim(&g->attack, 0.0f, 1000.0f);
        lim(&g->hold, 0.0f, 1000.0f);
        lim(&g->decay, 0.0f, 1000.0f);
        lim(&g->release, 0.0f, 1000.0f);
        lim(&g->start, 0.0f, 100.0f);
        lim(&g->sustain, 0.0f, 100.0f);
        lim(&g->hold_key, -1200.0f, 1200.0f);
        lim(&g->decay_key, -1200.0f, 1200.0f);
        lim(&g->to_pitch, -14400.0f, 14400.0f);
        lim(&g->to_cutoff, -14400.0f, 14400.0f);
        lim(&o->delay, 0.0f, 1000.0f);
        lim(&o->fade, 0.0f, 1000.0f);
        lim(&o->freq, 0.0f, 200.0f);
        lim(&o->to_pitch, -14400.0f, 14400.0f);
        lim(&o->to_cutoff, -14400.0f, 14400.0f);
        lim(&o->to_volume, -96.0f, 96.0f);
        lim(&o->cc1_pitch, -14400.0f, 14400.0f);
    }
}

void fmt_unknown(fmt_inst_t *in, const char *name)
{
    size_t n = strlen(name), have = strlen(in->unknown);
    const char *p = in->unknown;
    in->nunknown++;
    while ((p = strstr(p, name)) != NULL) {   /* already listed? */
        if ((p == in->unknown || p[-1] == ' ') && (p[n] == ' ' || p[n] == 0)) return;
        p += n;
    }
    if (have + n + 2 < sizeof in->unknown)
        snprintf(in->unknown + have, sizeof in->unknown - have, "%s%s", have ? " " : "", name);
}

void fmt_warn(fmt_inst_t *in, const char *f, ...)
{
    va_list ap;
    if (in->nwarn++) return;
    va_start(ap, f);
    vsnprintf(in->warn, sizeof in->warn, f, ap);
    va_end(ap);
}

/* fopen, then on failure each path component looked up again ignoring case
 * (libraries made on Windows or macOS, played on a case-sensitive disk). */
FILE *fmt_fopen(const char *path)
{
    char buf[FMT_PATH], *p, *slash;
    FILE *f = fopen(path, "rb");
    if (f || strlen(path) >= sizeof buf) return f;
    snprintf(buf, sizeof buf, "%s", path);
    p = buf;
    if (*p == '/') p++;
    for (;;) {
        char dir[FMT_PATH];
        DIR *d;
        struct dirent *de;
        int found = 0;
        slash = strchr(p, '/');
        if (slash) *slash = 0;
        if (p == buf || (p == buf + 1 && buf[0] == '/')) snprintf(dir, sizeof dir, "%s", p == buf ? "." : "/");
        else { snprintf(dir, sizeof dir, "%.*s", (int)(p - buf - 1), buf); if (!dir[0]) snprintf(dir, sizeof dir, "/"); }
        if ((d = opendir(dir)) != NULL) {
            while ((de = readdir(d)) != NULL) {
                const char *a = de->d_name, *b = p;
                while (*a && tolower((unsigned char)*a) == tolower((unsigned char)*b)) a++, b++;
                if (!*a && !*b) { memcpy(p, de->d_name, strlen(de->d_name)); found = 1; break; }
            }
            closedir(d);
        }
        if (!found) return NULL;
        if (!slash) break;
        *slash = '/';
        p = slash + 1;
    }
    return fopen(buf, "rb");
}
