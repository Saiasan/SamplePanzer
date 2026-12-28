/*
 * sp_library.c - library index, loader thread and preset lifetime (lot L1).
 *
 * See sp_library.h for the API and the thread rules. Spec: specs_pub
 * engine_stip.md 6-7 (browser, .stip link), engine_load.md (load order),
 * engine_stw.md 6 (codec table learned from the library).
 *
 * Preset lifetime: each loaded preset lives in a node with an atomic
 * reference count. The loader thread swaps the "current" pointer and moves
 * the previous node to a retired list; it frees a retired node only when
 * its count is 0 and no audio-thread acquire is in flight. The audio thread
 * never frees anything.
 */
#include "sp_library.h"
#include "sp_load_formats.h"
#include "sp_delta.h"
#include "ui_pnz.h"
#include "fmt_engine.h"
#include "fmt_region.h"
#include "ui_walkpct.h"

#include <ctype.h>
#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <limits.h>
#include <unistd.h>

/* SF2 / SFZ sounds (src_fmt): voices, decoded-sample budget above which a
 * sound streams from disk, period of the stream thread */
#ifndef SP_FMT_VOICES
#define SP_FMT_VOICES   64
#endif
#ifndef SP_FMT_RAM_MAX
#define SP_FMT_RAM_MAX  ((size_t)128 << 20)
#endif
#define SP_FMT_PERIOD_MS 2
#define SP_FMT_RATE     44100.0f

/* ---- process-wide delta lock and one-time table preparation ----------- */

static pthread_mutex_t g_delta_mx = PTHREAD_MUTEX_INITIALIZER;
static int g_delta_ready;              /* guarded by g_delta_mx */
static char g_delta_root[PATH_MAX];    /* last root learned from, guarded by g_delta_mx */

void sp_delta_lock(void) { pthread_mutex_lock(&g_delta_mx); }
void sp_delta_unlock(void) { pthread_mutex_unlock(&g_delta_mx); }

/* The codec cache is NEVER written inside a scanned library root: the
 * banks may be the user's only copy. Candidates, first usable wins:
 * the caller's cache_dir, $TMPDIR/samplepanzer, /tmp/samplepanzer. A
 * candidate is rejected when it lies inside root (after realpath) or is
 * not writable; with none, the table is learned without a cache. */
static int path_inside(const char *p, const char *root)
{
    size_t n = strlen(root);
    if (n == 1 && root[0] == '/')
        return 1;
    return strncmp(p, root, n) == 0 && (p[n] == '/' || p[n] == 0);
}

static int cache_usable(const char *dir, const char *root_real, char *out, size_t n)
{
    char real[PATH_MAX];
    struct stat st;
    if (!dir || !dir[0])
        return 0;
    if (stat(dir, &st) != 0) {
        /* create only the last component; never inside the root */
        char parent[PATH_MAX], preal[PATH_MAX];
        char *sl;
        snprintf(parent, sizeof parent, "%s", dir);
        sl = strrchr(parent, '/');
        if (!sl)
            return 0;
        if (sl == parent) sl[1] = 0; else *sl = 0;
        if (!realpath(parent, preal))
            return 0;
        if (root_real[0] && path_inside(preal, root_real))
            return 0;
        if (mkdir(dir, 0755) != 0)
            return 0;
    }
    if (!realpath(dir, real) || stat(real, &st) != 0 || !S_ISDIR(st.st_mode))
        return 0;
    if (root_real[0] && path_inside(real, root_real))
        return 0;
    if (access(real, W_OK) != 0)
        return 0;
    snprintf(out, n, "%s", real);
    return 1;
}

static void delta_prepare(const char *root, const char *cache_dir)
{
    char root_real[PATH_MAX] = "";
    int c, known = 0;
    if (root && !realpath(root, root_real))
        snprintf(root_real, sizeof root_real, "%s", root);
    sp_delta_lock();
    for (c = 0; c < 256; c++) known += sp_delta_known((uint8_t)c) != 0;
    /* first library, or another one while codes are still missing (an
     * instance opened on an empty folder before its saved library) */
    if (!g_delta_ready || (known < 256 && root_real[0] && strcmp(root_real, g_delta_root) != 0)) {
        char cache[PATH_MAX] = "", tmp[PATH_MAX];
        const char *t = getenv("TMPDIR");
        snprintf(tmp, sizeof tmp, "%s/samplepanzer", t && t[0] ? t : "/tmp");
        if (!cache_usable(cache_dir, root_real, cache, sizeof cache) &&
            !cache_usable(tmp, root_real, cache, sizeof cache))
            cache_usable("/tmp/samplepanzer", root_real, cache, sizeof cache);
        sp_delta_init(cache[0] ? cache : NULL, root);  /* root is only read */
        snprintf(g_delta_root, sizeof g_delta_root, "%s", root_real);
        g_delta_ready = 1;
    }
    sp_delta_unlock();
}

/* ---- paths and files -------------------------------------------------- */

static int file_exists(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

int sp_path_resolve(const char *path, char *out, size_t n)
{
    char dir[SP_PATH_MAX];
    const char *base, *slash;
    DIR *d;
    struct dirent *e;
    int found = -1;

    if (!path || !*path || strlen(path) >= SP_PATH_MAX)
        return -1;
    if (file_exists(path)) {
        snprintf(out, n, "%s", path);
        return 0;
    }
    slash = strrchr(path, '/');
    if (slash) {
        size_t dl = (size_t)(slash - path);
        memcpy(dir, path, dl);
        dir[dl] = 0;
        if (!dl)
            snprintf(dir, sizeof dir, "/");
        base = slash + 1;
    } else {
        snprintf(dir, sizeof dir, ".");
        base = path;
    }
    d = opendir(dir);
    if (!d)
        return -1;
    while ((e = readdir(d)) != NULL)
        if (strcasecmp(e->d_name, base) == 0) {
            if (slash)
                snprintf(out, n, "%s/%s", strcmp(dir, "/") ? dir : "", e->d_name);
            else
                snprintf(out, n, "%s", e->d_name);
            found = 0;
            break;
        }
    closedir(d);
    return found;
}

int sp_path_sibling(const char *path, const char *ext, char *out, size_t n)
{
    char tmp[SP_PATH_MAX];
    const char *dot = strrchr(path, '.'), *slash = strrchr(path, '/');
    size_t stem = (dot && (!slash || dot > slash)) ? (size_t)(dot - path) : strlen(path);
    if (stem + strlen(ext) >= sizeof tmp)
        return -1;
    memcpy(tmp, path, stem);
    snprintf(tmp + stem, sizeof tmp - stem, "%s", ext);
    return sp_path_resolve(tmp, out, n);
}

uint8_t *sp_read_file(const char *path, size_t max_bytes, size_t *size)
{
    FILE *f = fopen(path, "rb");
    uint8_t *d;
    long len;
    size_t want;
    *size = 0;
    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) != 0 || (len = ftell(f)) < 0) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    want = (size_t)len;
    if (max_bytes && want > max_bytes)
        want = max_bytes;
    d = malloc(want ? want : 1);
    if (d)
        *size = fread(d, 1, want, f);
    fclose(f);
    return d;
}

void sp_preset_free(sp_preset_t *p)
{
    uint32_t i;
    if (!p)
        return;
    if (p->zones)
        for (i = 0; i < p->nzone; i++)
            free(p->zones[i].pcm);
    if (p->fxrec)
        for (i = 0; i < p->nfxrec; i++)
            free(p->fxrec[i].w);
    free(p->zones);
    free(p->fxrec);
    free(p->layers);
    free(p->stip_param);
    if (p->fmt && p->fmt_free)
        p->fmt_free(p->fmt, p->fmt_inst);
    p->fmt = p->fmt_inst = NULL;
    p->fmt_free = NULL;
    free(p->fmt_base);
    p->fmt_base = NULL;
    if (p->voice_data && p->voice_data_free)
        p->voice_data_free(p->voice_data);
    p->voice_data = NULL;
    p->voice_data_free = NULL;
    p->zones = NULL;
    p->fxrec = NULL;
    p->layers = NULL;
    p->stip_param = NULL;
    p->nzone = p->nfxrec = p->nlayer = p->nstip_param = 0;
}

/* ---- library object --------------------------------------------------- */

typedef struct node {
    sp_preset_t  p;                    /* first member: node == preset */
    int          ref;                  /* atomic */
    struct node *next;                 /* retired list (loader thread only) */
} node_t;

struct sp_library {
    char            root[SP_PATH_MAX];
    char            cache_dir[SP_PATH_MAX];
    int             list_mode;         /* sp_library_open_list() list */
    pthread_t       th;
    int             th_ok;
    pthread_mutex_t mx;
    pthread_cond_t  cv;
    int             quit;

    /* index (written by the loader before scan_done is set, then read-only) */
    sp_lib_entry_t *ent;
    int             nent;
    char            cat[SP_LIB_MAX_CATS][SP_NAME_MAX];
    int             ncat;
    int             scan_done;         /* atomic */
    int             scan_pct;          /* share of the folder walk done, 0..99 (atomic, 0.2.5) */
    int             nskipped;          /* .ikmp / .stv seen */

    /* requests (mx) */
    unsigned        req_seq, done_seq;
    int             req_entry;
    char            req_path[SP_PATH_MAX];
    int             cur_entry;
    char            status[128];
    unsigned        rev;               /* atomic */
    int             load_pct;          /* atomic: samples read by load_fmt, 0..100, 0 outside it */

    /* presets */
    node_t         *current;           /* atomic pointer */
    int             acquiring;         /* atomic: audio acquires in flight */
    node_t         *retired;           /* loader thread only */

    /* prepare hook (mx), run in the loader thread before publication */
    void          (*prep)(void *ctx, sp_preset_t *p);
    void           *prep_ctx;

    /* stream thread of the SF2 / SFZ sounds played from disk, started by
     * the loader with the first one. smx guards the retired list against
     * gc while it streams the current and retired nodes. */
    pthread_t       sth;
    int             sth_ok;
    int             squit;             /* atomic */
    pthread_mutex_t smx;
};

static void bump(sp_library_t *l) { __atomic_add_fetch(&l->rev, 1, __ATOMIC_SEQ_CST); }

static void set_status(sp_library_t *l, const char *s)
{
    pthread_mutex_lock(&l->mx);
    snprintf(l->status, sizeof l->status, "%s", s);
    pthread_mutex_unlock(&l->mx);
    bump(l);
}

/* ---- index scan ------------------------------------------------------- */

static int has_ext(const char *name, const char *ext)
{
    size_t a = strlen(name), b = strlen(ext);
    return a > b && strcasecmp(name + a - b, ext) == 0;
}

static void stem_of(const char *name, char *out, size_t n)
{
    const char *dot = strrchr(name, '.');
    size_t k = dot ? (size_t)(dot - name) : strlen(name);
    if (k >= n)
        k = n - 1;
    memcpy(out, name, k);
    out[k] = 0;
}

typedef struct {
    sp_lib_entry_t *v;
    int n, cap;
    char catname[SP_NAME_MAX];
    int *pct;                  /* NULL: no progress */
} scan_t;

static void add_entry(sp_library_t *l, scan_t *s, const char *path, const char *name,
                      int kind)
{
    sp_lib_entry_t *e;
    if (s->n >= SP_LIB_MAX_ENTRIES)
        return;
    if (s->n == s->cap) {
        int nc = s->cap ? s->cap * 2 : 256;
        sp_lib_entry_t *nv = realloc(s->v, (size_t)nc * sizeof *nv);
        if (!nv)
            return;
        s->v = nv;
        s->cap = nc;
    }
    e = &s->v[s->n];
    memset(e, 0, sizeof *e);
    e->kind = kind;
    snprintf(e->path, sizeof e->path, "%s", path);
    stem_of(name, e->name, sizeof e->name);
    /* sth_path holds the parent folder name until build_index() turns it
     * into a category index */
    snprintf(e->sth_path, sizeof e->sth_path, "%s", s->catname);
    if (kind == SP_ENTRY_INSTRUMENT) {
        if (sp_sth_ids(path, e->id) != 0)
            return;                     /* not a readable .sth: skip */
    } else if (kind == SP_ENTRY_USER || kind == SP_ENTRY_FMT) {
        ;                               /* user: source linked in scan_index */
    } else if (sp_stip_ids(path, e->id) != 0) {
        e->missing = 1;                 /* unreadable .stip: shown, not loadable */
    }
    (void)l;
    s->n++;
}

/* a .sfz or .st3i: one sound; a .sf2: one sound per preset ("file.sf2#index") */
static void add_fmt(sp_library_t *l, scan_t *s, const char *path, const char *name)
{
    fmt_sf2_preset_t *pr = NULL;
    char p2[SP_PATH_MAX];
    int n = 0, i;
    if (has_ext(name, ".sfz") || has_ext(name, ".st3i")) {
        add_entry(l, s, path, name, SP_ENTRY_FMT);
        return;
    }
    if (fmt_sf2_presets(path, &pr, &n) != FMT_OK)
        return;
    for (i = 0; i < n && s->n < SP_LIB_MAX_ENTRIES; i++) {
        int k = s->n;
        if ((size_t)snprintf(p2, sizeof p2, "%s#%d", path, pr[i].index) >= sizeof p2)
            continue;
        add_entry(l, s, p2, name, SP_ENTRY_FMT);
        if (s->n == k)
            continue;
        if (pr[i].name[0])
            snprintf(s->v[k].name, sizeof s->v[k].name, "%s", pr[i].name);
        s->v[k].id[0] = (uint32_t)pr[i].bank;
        s->v[k].id[1] = (uint32_t)pr[i].program;
    }
    free(pr);
}

static void walk_r(sp_library_t *l, scan_t *s, const char *dir, const char *dname, int depth, float lo, float hi);

static void walk(sp_library_t *l, scan_t *s, const char *dir, const char *dname, int depth)
{
    walk_r(l, s, dir, dname, depth, 0.0f, 1.0f);
}

static void walk_r(sp_library_t *l, scan_t *s, const char *dir, const char *dname, int depth, float lo, float hi)
{
    DIR *d;
    struct dirent *de;
    char path[SP_PATH_MAX], saved[SP_NAME_MAX];
    ui_walkpct_t wp;
    if (depth > SP_LIB_MAX_DEPTH || __atomic_load_n(&l->quit, __ATOMIC_RELAXED))
        return;
    ui_walkpct_begin(&wp, dir, s->pct ? depth : SP_LIB_MAX_DEPTH + 1, lo, hi);
    d = opendir(dir);
    if (!d)
        return;
    memcpy(saved, s->catname, sizeof saved);
    snprintf(s->catname, sizeof s->catname, "%s", dname);
    while ((de = readdir(d)) != NULL && s->n < SP_LIB_MAX_ENTRIES) {
        struct stat st;
        if (de->d_name[0] == '.')
            continue;
        if ((size_t)snprintf(path, sizeof path, "%s/%s", dir, de->d_name) >= sizeof path)
            continue;
        if (stat(path, &st) != 0) {
            ui_walkpct_next(&wp, s->pct);
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            walk_r(l, s, path, de->d_name, depth + 1, wp.n ? ui_walkpct_lo(&wp) : lo, wp.n ? ui_walkpct_hi(&wp) : hi);
            snprintf(s->catname, sizeof s->catname, "%s", dname);
        } else if (S_ISREG(st.st_mode)) {
            if (has_ext(de->d_name, ".sth"))
                add_entry(l, s, path, de->d_name, SP_ENTRY_INSTRUMENT);
            else if (has_ext(de->d_name, ".stip"))
                add_entry(l, s, path, de->d_name, SP_ENTRY_PRESET);
            else if (has_ext(de->d_name, UI_PNZ_EXT))
                add_entry(l, s, path, de->d_name, SP_ENTRY_USER);
            else if (has_ext(de->d_name, ".sfz") || has_ext(de->d_name, ".sf2") ||
                     has_ext(de->d_name, ".st3i"))
                add_fmt(l, s, path, de->d_name);
            else if (has_ext(de->d_name, ".ikmp") || has_ext(de->d_name, ".stv"))
                l->nskipped++;          /* combi / legacy: out of scope */
        }
        ui_walkpct_next(&wp, s->pct);
    }
    closedir(d);
    memcpy(s->catname, saved, sizeof saved);
}

static int cmp_entry(const void *a, const void *b)
{
    const sp_lib_entry_t *x = a, *y = b;
    int c = x->category - y->category;
    if (c)
        return c;
    if (x->kind == SP_ENTRY_FMT && y->kind == SP_ENTRY_FMT) {
        /* presets of one .sf2: bank, then program */
        const char *hx = strrchr(x->path, '#'), *hy = strrchr(y->path, '#');
        if (hx && hy && hx - x->path == hy - y->path && !strncmp(x->path, y->path, (size_t)(hx - x->path))) {
            if (x->id[0] != y->id[0])
                return x->id[0] < y->id[0] ? -1 : 1;
            if (x->id[1] != y->id[1])
                return x->id[1] < y->id[1] ? -1 : 1;
        }
    }
    c = strcasecmp(x->name, y->name);
    if (c)
        return c;
    return x->kind - y->kind;
}

static int cmp_str(const void *a, const void *b)
{
    return strcasecmp(*(const char *const *)a, *(const char *const *)b);
}

/* ---- preset list file ---------------------------------------------- */

#define LIST_MAGIC "SPLIST 2\t"   /* 2: SF2 / SFZ entries (kind 3) */

static int plain(const char *s) { return !strpbrk(s, "\t\r\n"); }

/* list file of the root, in the cache folder (never inside the root) */
static int list_path(const sp_library_t *l, char *out, size_t n)
{
    char root_real[PATH_MAX] = "", dir[PATH_MAX];
    uint32_t h = 2166136261u;          /* FNV-1a of the root as given */
    const unsigned char *c;
    if (!l->list_mode || !l->root[0] || !l->cache_dir[0]) return 0;
    if (!realpath(l->root, root_real)) snprintf(root_real, sizeof root_real, "%s", l->root);
    if (!cache_usable(l->cache_dir, root_real, dir, sizeof dir)) return 0;
    for (c = (const unsigned char *)l->root; *c; c++) h = (h ^ *c) * 16777619u;
    return (size_t)snprintf(out, n, "%s/samplepanzer-list-%08x.txt", dir, (unsigned)h) < n;
}

/* Text, UTF-8 as on disk: "SPLIST 1<TAB>root<TAB>skipped<TAB>ncat", the
 * category names one per line, then one line per entry in index order:
 * kind missing category id0 id1 name path sth_path (TAB-separated). */
static void list_save(const sp_library_t *l, const char *file)
{
    char tmp[PATH_MAX + 8];
    FILE *f;
    int k, ok;
    if (!l->nent || !plain(l->root) || (size_t)snprintf(tmp, sizeof tmp, "%s.tmp", file) >= sizeof tmp) return;
    for (k = 0; k < l->ncat; k++)
        if (!plain(l->cat[k])) return;
    for (k = 0; k < l->nent; k++)
        if (!plain(l->ent[k].name) || !plain(l->ent[k].path) || !plain(l->ent[k].sth_path)) return;
    if (!(f = fopen(tmp, "wb"))) return;
    ok = fprintf(f, LIST_MAGIC "%s\t%d\t%d\n", l->root, l->nskipped, l->ncat) > 0;
    for (k = 0; ok && k < l->ncat; k++) ok = fprintf(f, "%s\n", l->cat[k]) > 0;
    for (k = 0; ok && k < l->nent; k++) {
        const sp_lib_entry_t *e = &l->ent[k];
        ok = fprintf(f, "%d\t%d\t%d\t%u\t%u\t%s\t%s\t%s\n", e->kind, e->missing, e->category,
                     (unsigned)e->id[0], (unsigned)e->id[1], e->name, e->path, e->sth_path) > 0;
    }
    if (fclose(f) != 0) ok = 0;
    if (!ok || rename(tmp, file) != 0) remove(tmp);
}

/* next TAB-separated field of *s into out (n), -1 when absent or too long */
static int field(char **s, char *out, size_t n)
{
    char *t = *s, *end;
    size_t k;
    if (!t) return -1;
    end = strchr(t, '\t');
    k = end ? (size_t)(end - t) : strlen(t);
    if (k >= n) return -1;
    memcpy(out, t, k);
    out[k] = 0;
    *s = end ? end + 1 : NULL;
    return 0;
}

/* 1 when the list of this root was read into l (index ready) */
static int list_load(sp_library_t *l, const char *file)
{
    static char line[3 * SP_PATH_MAX + 128];   /* loader threads: one at a time */
    static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
    char v[5][16], root[SP_PATH_MAX];
    sp_lib_entry_t *ent = NULL;
    int nent = 0, cap = 0, ncat = 0, bad = 0, skipped = 0, k;
    char cat[SP_LIB_MAX_CATS][SP_NAME_MAX];
    FILE *f;
    char *s;
    pthread_mutex_lock(&mx);
    if (!(f = fopen(file, "rb"))) {
        pthread_mutex_unlock(&mx);
        return 0;
    }
    s = line;
    if (!fgets(line, sizeof line, f) || strncmp(line, LIST_MAGIC, strlen(LIST_MAGIC))) bad = 1;
    else {
        line[strcspn(line, "\r\n")] = 0;
        s = line + strlen(LIST_MAGIC);
        bad = field(&s, root, sizeof root) || strcmp(root, l->root) || field(&s, v[0], sizeof v[0]) ||
              field(&s, v[1], sizeof v[1]) || s != NULL;
        if (!bad) {
            skipped = atoi(v[0]);
            ncat = atoi(v[1]);
            bad = ncat < 0 || ncat > SP_LIB_MAX_CATS;
        }
    }
    for (k = 0; !bad && k < ncat; k++) {
        size_t n;
        if (!fgets(line, sizeof line, f) || !line[n = strcspn(line, "\r\n")] || n >= SP_NAME_MAX) { bad = 1; break; }
        line[n] = 0;
        memcpy(cat[k], line, n + 1);
    }
    while (!bad && fgets(line, sizeof line, f)) {
        sp_lib_entry_t e;
        size_t n = strcspn(line, "\r\n");
        int i;
        if (!line[n]) { bad = 1; break; }      /* line too long or truncated file */
        line[n] = 0;
        s = line;
        memset(&e, 0, sizeof e);
        for (i = 0; i < 5 && !bad; i++) bad = field(&s, v[i], sizeof v[i]) != 0;
        if (bad || field(&s, e.name, sizeof e.name) || field(&s, e.path, sizeof e.path) ||
            field(&s, e.sth_path, sizeof e.sth_path) || s) { bad = 1; break; }
        e.kind = atoi(v[0]);
        e.missing = atoi(v[1]) != 0;
        e.category = atoi(v[2]);
        e.id[0] = (uint32_t)strtoul(v[3], NULL, 10);
        e.id[1] = (uint32_t)strtoul(v[4], NULL, 10);
        if ((e.kind != SP_ENTRY_INSTRUMENT && e.kind != SP_ENTRY_PRESET && e.kind != SP_ENTRY_USER &&
             e.kind != SP_ENTRY_FMT) || e.category < 0 ||
            e.category >= ncat || nent >= SP_LIB_MAX_ENTRIES) { bad = 1; break; }
        if (nent == cap) {
            int nc = cap ? cap * 2 : 256;
            sp_lib_entry_t *nv = realloc(ent, (size_t)nc * sizeof *nv);
            if (!nv) { bad = 1; break; }
            ent = nv;
            cap = nc;
        }
        ent[nent++] = e;
    }
    fclose(f);
    pthread_mutex_unlock(&mx);
    if (bad || !nent) {                 /* an empty list is not used */
        free(ent);
        return 0;
    }
    for (k = 0; k < ncat; k++) snprintf(l->cat[k], SP_NAME_MAX, "%s", cat[k]);
    l->ncat = ncat;
    l->nskipped = skipped;
    l->ent = ent;
    l->nent = nent;
    return 1;
}

static void scan_index(sp_library_t *l);
static int user_rescan(sp_library_t *l, const char *file);

static void build_index(sp_library_t *l)
{
    char file[PATH_MAX];
    int lf = list_path(l, file, sizeof file);
    if (lf && l->list_mode == 1 && list_load(l, file)) return;
    if (lf && l->list_mode == 3 && user_rescan(l, file)) {
        if (!__atomic_load_n(&l->quit, __ATOMIC_RELAXED)) list_save(l, file);
        return;
    }
    scan_index(l);
    if (lf && !__atomic_load_n(&l->quit, __ATOMIC_RELAXED)) list_save(l, file);
}

/* A .pnz: its source is src_path under the root, else a sound file of the
 * same name (and size when known) anywhere in the library. */
static void link_user(sp_library_t *l, scan_t *s, int i)
{
    ui_pnz_head_t h;
    char abs[SP_PATH_MAX];
    const char *b;
    int j, k = -1;
    s->v[i].missing = 1;
    if (ui_pnz_read(s->v[i].path, &h, NULL) != 0 || !h.src_path[0])
        return;
    if ((size_t)(h.src_path[0] == '/' ? snprintf(abs, sizeof abs, "%s", h.src_path)
                                      : snprintf(abs, sizeof abs, "%s/%s", l->root, h.src_path)) < sizeof abs)
        for (j = 0; j < s->n && k < 0; j++)
            if (s->v[j].kind != SP_ENTRY_USER && !strcmp(s->v[j].path, abs)) k = j;
    b = strrchr(h.src_path, '/');
    b = b ? b + 1 : h.src_path;
    for (j = 0; j < s->n && k < 0; j++) {
        const char *p = s->v[j].path, *q = strrchr(p, '/');
        q = q ? q + 1 : p;
        if (s->v[j].kind == SP_ENTRY_USER || strcasecmp(q, b)) continue;
        if (h.src_size >= 0 && ui_pnz_file_size(p) != h.src_size) continue;
        k = j;
    }
    if (k < 0)
        return;
    snprintf(s->v[i].sth_path, SP_PATH_MAX, "%s", s->v[k].path);
    s->v[i].missing = 0;
}

static void index_finish(sp_library_t *l, scan_t *sp);

static void scan_index(sp_library_t *l)
{
    scan_t s;
    memset(&s, 0, sizeof s);
    snprintf(s.catname, sizeof s.catname, "%s", "Library");
    s.pct = &l->scan_pct;
    if (l->root[0])
        walk(l, &s, l->root, "Library", 0);
    index_finish(l, &s);
}

/* list mode 3 (after IMPORT or SAVE): the list file gives everything but the
 * user bank "<root>/User", which is walked again; then categories, links and
 * order as after a full walk. 0 when there is no usable list (full walk). */
static int user_rescan(sp_library_t *l, const char *file)
{
    char udir[SP_PATH_MAX], uname[SP_NAME_MAX];
    DIR *d;
    struct dirent *de;
    scan_t s;
    size_t pl;
    int i, m = 0;
    if (!l->root[0] || !list_load(l, file)) return 0;
    memset(&s, 0, sizeof s);
    s.v = l->ent;
    s.n = s.cap = l->nent;
    l->ent = NULL;
    l->nent = 0;
    /* the folder as the full walk names it (FAT/exFAT: any case) */
    snprintf(uname, sizeof uname, "%s", UI_PNZ_DIR);
    if ((d = opendir(l->root)) != NULL) {
        while ((de = readdir(d)) != NULL)
            if (!strcasecmp(de->d_name, UI_PNZ_DIR)) {
                snprintf(uname, sizeof uname, "%s", de->d_name);
                break;
            }
        closedir(d);
    }
    if ((size_t)snprintf(udir, sizeof udir, "%s/%s", l->root, uname) >= sizeof udir) {
        free(s.v);
        return 0;
    }
    pl = strlen(udir);
    for (i = 0; i < s.n; i++) {
        sp_lib_entry_t *e = &s.v[i];
        if (!strncasecmp(e->path, udir, pl) && e->path[pl] == '/') continue;
        /* back to the walk state: sth_path = folder name; an unreadable
         * .stip stays missing, the links are made again */
        snprintf(e->sth_path, sizeof e->sth_path, "%s",
                 e->category >= 0 && e->category < l->ncat ? l->cat[e->category] : "Other");
        if (e->kind != SP_ENTRY_PRESET) e->missing = 0;
        if (m != i) s.v[m] = *e;
        m++;
    }
    s.n = m;
    walk(l, &s, udir, uname, 1);   /* = the walk(root, "Library", 0) step into User */
    index_finish(l, &s);
    return 1;
}

static void index_finish(sp_library_t *l, scan_t *sp)
{
    scan_t s = *sp;
    int i, j, nnames = 0;
    const char **names;

    /* categories = distinct parent folders, sorted; the last one collects
     * the overflow */
    names = calloc((size_t)(s.n ? s.n : 1), sizeof *names);
    for (i = 0; names && i < s.n; i++) {
        for (j = 0; j < nnames; j++)
            if (strcasecmp(names[j], s.v[i].sth_path) == 0)
                break;
        if (j == nnames)
            names[nnames++] = s.v[i].sth_path;
    }
    if (names)
        qsort(names, (size_t)nnames, sizeof *names, cmp_str);
    l->ncat = nnames < SP_LIB_MAX_CATS ? nnames : SP_LIB_MAX_CATS;
    for (j = 0; j < l->ncat; j++)
        snprintf(l->cat[j], SP_NAME_MAX, "%s", names[j]);
    if (nnames > SP_LIB_MAX_CATS)
        snprintf(l->cat[SP_LIB_MAX_CATS - 1], SP_NAME_MAX, "%s", "Other");
    for (i = 0; i < s.n; i++) {
        int c = SP_LIB_MAX_CATS - 1;
        for (j = 0; j < nnames; j++)
            if (strcasecmp(names[j], s.v[i].sth_path) == 0) {
                c = j < SP_LIB_MAX_CATS ? j : SP_LIB_MAX_CATS - 1;
                break;
            }
        s.v[i].category = c;
    }
    free(names);
    for (i = 0; i < s.n; i++)
        s.v[i].sth_path[0] = 0;

    /* link presets to instruments by id pair */
    for (i = 0; i < s.n; i++) {
        if (s.v[i].kind == SP_ENTRY_INSTRUMENT || s.v[i].kind == SP_ENTRY_FMT) {
            snprintf(s.v[i].sth_path, SP_PATH_MAX, "%s", s.v[i].path);
            continue;
        }
        if (s.v[i].kind == SP_ENTRY_USER) {
            link_user(l, &s, i);
            continue;
        }
        if (s.v[i].missing)
            continue;
        s.v[i].missing = 1;
        for (j = 0; j < s.n; j++)
            if (s.v[j].kind == SP_ENTRY_INSTRUMENT && s.v[j].id[0] == s.v[i].id[0] &&
                s.v[j].id[1] == s.v[i].id[1]) {
                snprintf(s.v[i].sth_path, SP_PATH_MAX, "%s", s.v[j].path);
                s.v[i].missing = 0;
                break;
            }
    }
    if (s.n > 1)
        qsort(s.v, (size_t)s.n, sizeof *s.v, cmp_entry);
    l->ent = s.v;
    l->nent = s.n;
}

/* ---- preset loading (loader thread) ----------------------------------- */

static int under_root(const sp_library_t *l, const char *path)
{
    size_t n = strlen(l->root);
    return n && strncmp(path, l->root, n) == 0 && (path[n] == '/' || path[n] == 0);
}

static const char *base_name(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

static void parent_name(const char *p, char *out, size_t n)
{
    const char *e = strrchr(p, '/'), *b;
    if (!e) {
        snprintf(out, n, "%s", "");
        return;
    }
    b = e;
    while (b > p && b[-1] != '/')
        b--;
    snprintf(out, n, "%.*s", (int)(e - b), b);
}

int sp_library_fmt_file(const char *path, char *out, size_t len)
{
    const char *h = strrchr(path, '#');
    size_t k;
    if (h && h - path > 4 && !strncasecmp(h - 4, ".sf2", 4) && h[1] >= '0' && h[1] <= '9') {
        k = (size_t)(h - path);
        if (k >= len)
            return -2;
        memcpy(out, path, k);
        out[k] = 0;
        return atoi(h + 1);
    }
    if (!has_ext(path, ".sfz") && !has_ext(path, ".sf2") && !has_ext(path, ".st3i"))
        return -2;
    snprintf(out, len, "%s", path);
    return has_ext(path, ".sf2") ? 0 : -1;
}

static void fmt_release(void *fmt, void *inst)
{
    fmt_engine_destroy(fmt);
    if (inst) {
        fmt_inst_free(inst);
        free(inst);
    }
}

/* SF2 / SFZ / ST3 sound: regions read, samples decoded (or streamed above
 * the budget) by the region engine; no zones, no effect records. An ST3
 * instrument also brings its insert effects (those shared with SampleTank 2,
 * already in the knob layout of the chain). */
static node_t *load_fmt(sp_library_t *l, node_t *nd, const char *path)
{
    sp_preset_t *p = &nd->p;
    char file[SP_PATH_MAX], rep[256];
    fmt_inst_t *in;
    fmt_engine_t *fe;
    int idx = sp_library_fmt_file(path, file, sizeof file), rc, i;

    snprintf(p->stip_path, sizeof p->stip_path, "%s", path);
    snprintf(p->sth_path, sizeof p->sth_path, "%s", path);
    for (i = 0; i < l->nent; i++)       /* index name (the .sf2 preset name) */
        if (l->ent[i].kind == SP_ENTRY_FMT && !strcmp(l->ent[i].path, path)) {
            snprintf(p->name, sizeof p->name, "%s", l->ent[i].name);
            break;
        }
    parent_name(file, p->category, sizeof p->category);
    if (!(in = malloc(sizeof *in))) {
        p->error = SP_ERR_NOMEM;
        goto fail;
    }
    fmt_inst_init(in);
    rc = idx >= 0 ? fmt_sf2_load(in, file, idx)
       : has_ext(file, ".st3i") ? fmt_st3_load(in, file) : fmt_sfz_load(in, file);
    fe = rc == FMT_OK ? fmt_engine_create(SP_FMT_RATE, SP_FMT_VOICES) : NULL;
    if (rc == FMT_OK && !fe)
        rc = FMT_ERR_MEM;
    if (rc == FMT_OK) {
        fmt_engine_set_progress(fe, &l->load_pct);
        rc = fmt_engine_load(fe, in, SP_FMT_RAM_MAX, rep, sizeof rep);
        fmt_engine_set_progress(fe, NULL);
        __atomic_store_n(&l->load_pct, 0, __ATOMIC_RELAXED);
    }
    if (rc != FMT_OK) {
        fmt_release(fe, in);
        p->error = rc == FMT_ERR_MEM ? SP_ERR_NOMEM : access(file, R_OK) ? SP_ERR_NOFILE : SP_ERR_BADMAGIC;
        goto fail;
    }
    for (i = 0; i < in->nfx && i < SP_MAX_SLOTS; i++) {
        sp_fx_slot_t *o = &p->slots[i];
        int j;
        memset(o, 0, sizeof *o);
        o->present = in->fx[i].id && in->fx[i].on;
        o->effect_id = in->fx[i].id ? in->fx[i].id : SP_FX_ID_EMPTY;
        o->mode = in->fx[i].mode;
        o->reg_type = -1;
        o->nraw = SP_SLOT_KNOBS;
        for (j = 0; j < SP_SLOT_KNOBS; j++) o->raw[j] = in->fx[i].raw[j];
        o->source = in->fx[i].id ? SP_SLOT_SRC_STH : SP_SLOT_SRC_NONE;
        o->mw_id = o->effect_id;
        for (j = 0; j < SP_SLOT_KNOBS && j < FMT_FX_KNOBS; j++) o->mw[j] = in->fx[i].mw[j];
    }
    if (in->nfx) p->nslots = in->nfx < SP_MAX_SLOTS ? in->nfx : SP_MAX_SLOTS;
    p->loop_bpm = in->loop_bpm;   /* ST3 loop tempo (file name), 0 for SF2 / SFZ */
    p->fmt = fe;
    p->fmt_inst = in;
    p->fmt_free = fmt_release;
    p->fmt_base = malloc(sizeof(fmt_base_t));
    if (p->fmt_base) fmt_engine_base(fe, (fmt_base_t *)p->fmt_base);
    p->error = SP_ERR_NONE;
    p->state = SP_PRESET_READY;
    return nd;
fail:
    sp_preset_free(p);
    p->state = SP_PRESET_FAILED;
    return nd;
}

static node_t *load_one(sp_library_t *l, const char *path, const char *sth_hint)
{
    node_t *nd = calloc(1, sizeof *nd);
    sp_preset_t *p;
    sp_stip_t stip;
    char sth[SP_PATH_MAX], sti[SP_PATH_MAX], stw[SP_PATH_MAX];
    int is_stip = has_ext(path, ".stip"), e;

    memset(&stip, 0, sizeof stip);
    if (!nd)
        return NULL;
    p = &nd->p;
    p->abi = SP_PRESET_ABI;
    p->state = SP_PRESET_LOADING;
    stem_of(base_name(path), p->name, sizeof p->name);
    parent_name(path, p->category, sizeof p->category);
    {
        char f[SP_PATH_MAX];
        if (sp_library_fmt_file(path, f, sizeof f) != -2)
            return load_fmt(l, nd, path);
    }

    if (is_stip) {
        snprintf(p->stip_path, sizeof p->stip_path, "%s", path);
        sp_stip_parse(path, &stip);     /* unreadable: instrument loads alone */
        sth[0] = 0;
        if (sth_hint && sth_hint[0]) {
            snprintf(sth, sizeof sth, "%s", sth_hint);
        } else if (stip.ok) {
            int i;
            for (i = 0; i < l->nent; i++)
                if (l->ent[i].kind == SP_ENTRY_INSTRUMENT && l->ent[i].id[0] == stip.sound_id[0] &&
                    l->ent[i].id[1] == stip.sound_id[1]) {
                    snprintf(sth, sizeof sth, "%s", l->ent[i].path);
                    break;
                }
        }
        if (!sth[0]) {
            p->error = SP_ERR_NOSOUND;
            goto fail;
        }
    } else if (sp_path_resolve(path, sth, sizeof sth) != 0) {
        p->error = SP_ERR_NOFILE;
        goto fail;
    }
    snprintf(p->sth_path, sizeof p->sth_path, "%s", sth);

    if ((e = sp_load_sth(sth, p)) != SP_ERR_NONE) {
        p->error = e;
        goto fail;
    }
    if (sp_path_sibling(sth, ".sti", sti, sizeof sti) != 0) {
        p->error = SP_ERR_NOFILE;
        goto fail;
    }
    if ((e = sp_load_sti(sti, p)) != SP_ERR_NONE) {
        p->error = e;
        goto fail;
    }
    if (sp_path_sibling(sth, ".stw", stw, sizeof stw) != 0)
        snprintf(stw, sizeof stw, "%s", "");
    e = sp_load_stw(stw, p);
    if (e == SP_ERR_NOMEM) {
        p->error = e;
        goto fail;
    }
    /* a file from outside the library may teach the missing codes */
    if (e == SP_ERR_NONE && p->nzone_muted && !under_root(l, sti)) {
        int learned;
        uint32_t i;
        sp_delta_lock();
        learned = sp_delta_learn_preset(sti, sti);
        if (learned)
            sp_delta_commit();
        sp_delta_unlock();
        if (learned) {
            for (i = 0; i < p->nzone; i++) {
                free(p->zones[i].pcm);
                p->zones[i].pcm = NULL;
                p->zones[i].status = SP_ZONE_OK;
            }
            p->nzone_muted = p->nzone_nodata = 0;
            p->pcm_bytes = 0;
            e = sp_load_stw(stw, p);
        }
    }
    p->error = e;                       /* NONE or NOSTW (zones NODATA) */
    if (is_stip)
        sp_stip_apply(&stip, p);
    sp_stip_free(&stip);
    p->state = SP_PRESET_READY;
    return nd;
fail:
    sp_stip_free(&stip);
    sp_preset_free(p);
    p->state = SP_PRESET_FAILED;
    return nd;
}

/* Stream thread: feeds the SF2 / SFZ sounds played from disk (current and
 * retired nodes; retired notes may still ring in the audio thread). */
static void *stream_main(void *arg)
{
    sp_library_t *l = arg;
    while (!__atomic_load_n(&l->squit, __ATOMIC_SEQ_CST)) {
        struct timespec ts = {0, SP_FMT_PERIOD_MS * 1000000L};
        node_t *n;
        pthread_mutex_lock(&l->smx);
        n = __atomic_load_n(&l->current, __ATOMIC_SEQ_CST);
        if (n && n->p.fmt && fmt_engine_streaming(n->p.fmt))
            fmt_engine_stream(n->p.fmt);
        for (n = l->retired; n; n = n->next)
            if (n->p.fmt && fmt_engine_streaming(n->p.fmt))
                fmt_engine_stream(n->p.fmt);
        pthread_mutex_unlock(&l->smx);
        nanosleep(&ts, NULL);
    }
    return NULL;
}

static void gc(sp_library_t *l)
{
    node_t **pp = &l->retired;
    if (__atomic_load_n(&l->acquiring, __ATOMIC_SEQ_CST))
        return;
    pthread_mutex_lock(&l->smx);
    while (*pp) {
        node_t *n = *pp;
        if (__atomic_load_n(&n->ref, __ATOMIC_SEQ_CST) == 0) {
            *pp = n->next;
            sp_preset_free(&n->p);
            free(n);
        } else {
            pp = &n->next;
        }
    }
    pthread_mutex_unlock(&l->smx);
}

static void publish(sp_library_t *l, node_t *nd)
{
    node_t *old;
    if (nd && nd->p.fmt && fmt_engine_streaming(nd->p.fmt) && !l->sth_ok)
        l->sth_ok = pthread_create(&l->sth, NULL, stream_main, l) == 0;
    pthread_mutex_lock(&l->smx);
    old = __atomic_exchange_n(&l->current, nd, __ATOMIC_SEQ_CST);
    if (old) {
        old->next = l->retired;
        l->retired = old;
    }
    pthread_mutex_unlock(&l->smx);
    gc(l);
}

static void base_status(sp_library_t *l, char *buf, size_t n)
{
    const char *ds;
    sp_delta_lock();
    ds = sp_delta_status();
    snprintf(buf, n, "%d sounds | %s", l->nent, ds ? ds : "");
    sp_delta_unlock();
}

static void *loader_main(void *arg)
{
    sp_library_t *l = arg;
    char st[128];

    set_status(l, "scanning library...");
    build_index(l);
    delta_prepare(l->root[0] ? l->root : NULL, l->cache_dir);
    __atomic_store_n(&l->scan_done, 1, __ATOMIC_SEQ_CST);
    base_status(l, st, sizeof st);
    set_status(l, st);

    for (;;) {
        unsigned seq;
        int ent;
        void (*prep)(void *, sp_preset_t *);
        void *prep_ctx;
        char path[SP_PATH_MAX], sth[SP_PATH_MAX];
        node_t *nd;

        pthread_mutex_lock(&l->mx);
        while (!l->quit && l->req_seq == l->done_seq) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec += 1;             /* wake up to collect retired presets */
            pthread_cond_timedwait(&l->cv, &l->mx, &ts);
            if (l->retired) {
                pthread_mutex_unlock(&l->mx);
                gc(l);
                pthread_mutex_lock(&l->mx);
            }
        }
        if (l->quit) {
            pthread_mutex_unlock(&l->mx);
            break;
        }
        seq = l->req_seq;
        ent = l->req_entry;
        snprintf(path, sizeof path, "%s", l->req_path);
        prep = l->prep;
        prep_ctx = l->prep_ctx;
        pthread_mutex_unlock(&l->mx);

        sth[0] = 0;
        if (ent >= 0 && ent < l->nent) {
            snprintf(path, sizeof path, "%s", l->ent[ent].path);
            snprintf(sth, sizeof sth, "%s", l->ent[ent].sth_path);
            if (l->ent[ent].kind == SP_ENTRY_USER) {
                /* a .pnz plays its source sound (sth_path = source path) */
                int j, src = -1;
                for (j = 0; j < l->nent && src < 0; j++)
                    if (l->ent[j].kind != SP_ENTRY_USER && !strcmp(l->ent[j].path, sth)) src = j;
                path[0] = sth[0] = 0;
                if (src >= 0 && !l->ent[ent].missing) {
                    snprintf(path, sizeof path, "%s", l->ent[src].path);
                    snprintf(sth, sizeof sth, "%s", l->ent[src].sth_path);
                }
            }
        } else if (ent >= 0) {
            path[0] = 0;
        }
        nd = path[0] ? load_one(l, path, sth) : NULL;

        if (nd && nd->p.state == SP_PRESET_READY) {
            if (nd->p.fmt && fmt_engine_streaming(nd->p.fmt))
                snprintf(st, sizeof st, "%s: played from disk", nd->p.name);
            else if (nd->p.nzone_muted)
                snprintf(st, sizeof st, "%s: %d zone(s) muted, unknown codes", nd->p.name,
                         nd->p.nzone_muted);
            else if (nd->p.error == SP_ERR_NOSTW)
                snprintf(st, sizeof st, "%s: sample file missing", nd->p.name);
            else
                base_status(l, st, sizeof st);
            if (prep)
                prep(prep_ctx, &nd->p);   /* e.g. PS-TS bank, off the audio thread */
            publish(l, nd);
        } else {
            int err = nd ? nd->p.error : SP_ERR_NOFILE;
            snprintf(st, sizeof st, "%s",
                     err == SP_ERR_NOSOUND ? "sound missing (son absent)" :
                     err == SP_ERR_FOREIGN ? "foreign file format" :
                     err == SP_ERR_BADMAGIC ? "bad file format" :
                     err == SP_ERR_TRUNC ? "file truncated" :
                     err == SP_ERR_NOMEM ? "out of memory" : "file not found");
            free(nd);                   /* failed preset holds no memory */
            nd = NULL;
        }
        pthread_mutex_lock(&l->mx);
        snprintf(l->status, sizeof l->status, "%s", st);
        l->done_seq = seq;              /* a newer request keeps the loop busy */
        if (nd && nd->p.state == SP_PRESET_READY)
            l->cur_entry = ent;
        pthread_mutex_unlock(&l->mx);
        bump(l);
    }
    return NULL;
}

/* ---- public API -------------------------------------------------------- */

sp_library_t *sp_library_open(const char *root, const char *cache_dir)
{
    return sp_library_open_list(root, cache_dir, 0);
}

sp_library_t *sp_library_open_list(const char *root, const char *cache_dir, int list)
{
    sp_library_t *l = calloc(1, sizeof *l);
    if (!l)
        return NULL;
    l->list_mode = list;
    if (cache_dir)
        snprintf(l->cache_dir, sizeof l->cache_dir, "%s", cache_dir);
    if (root && root[0]) {
        snprintf(l->root, sizeof l->root, "%s", root);
        while (strlen(l->root) > 1 && l->root[strlen(l->root) - 1] == '/')
            l->root[strlen(l->root) - 1] = 0;
    }
    l->cur_entry = -1;
    l->req_entry = -1;
    snprintf(l->status, sizeof l->status, "%s", "starting...");
    pthread_mutex_init(&l->mx, NULL);
    pthread_mutex_init(&l->smx, NULL);
    pthread_cond_init(&l->cv, NULL);
    l->th_ok = pthread_create(&l->th, NULL, loader_main, l) == 0;
    if (!l->th_ok)
        snprintf(l->status, sizeof l->status, "%s", "loader thread failed");
    return l;
}

void sp_library_set_prepare(sp_library_t *l, void (*fn)(void *ctx, sp_preset_t *p), void *ctx)
{
    if (!l)
        return;
    pthread_mutex_lock(&l->mx);
    l->prep = fn;
    l->prep_ctx = ctx;
    pthread_mutex_unlock(&l->mx);
}

void sp_library_close(sp_library_t *l)
{
    node_t *n;
    if (!l)
        return;
    pthread_mutex_lock(&l->mx);
    __atomic_store_n(&l->quit, 1, __ATOMIC_RELAXED);
    pthread_cond_signal(&l->cv);
    pthread_mutex_unlock(&l->mx);
    if (l->th_ok)
        pthread_join(l->th, NULL);
    __atomic_store_n(&l->squit, 1, __ATOMIC_SEQ_CST);
    if (l->sth_ok)
        pthread_join(l->sth, NULL);
    n = l->current;
    if (n) {
        n->next = l->retired;
        l->retired = n;
    }
    while ((n = l->retired) != NULL) {
        l->retired = n->next;
        sp_preset_free(&n->p);
        free(n);
    }
    free(l->ent);
    pthread_cond_destroy(&l->cv);
    pthread_mutex_destroy(&l->smx);
    pthread_mutex_destroy(&l->mx);
    free(l);
}

int sp_library_scan_done(sp_library_t *l)
{
    return l && __atomic_load_n(&l->scan_done, __ATOMIC_SEQ_CST);
}

int sp_library_scan_pct(sp_library_t *l)
{
    return l ? __atomic_load_n(&l->scan_pct, __ATOMIC_RELAXED) : 0;
}

int sp_library_count(sp_library_t *l)
{
    return sp_library_scan_done(l) ? l->nent : 0;
}

int sp_library_entry(sp_library_t *l, int i, sp_lib_entry_t *out)
{
    if (!sp_library_scan_done(l) || i < 0 || i >= l->nent || !out)
        return -1;
    *out = l->ent[i];
    return 0;
}

int sp_library_ncategories(sp_library_t *l)
{
    return sp_library_scan_done(l) ? l->ncat : 0;
}

int sp_library_category(sp_library_t *l, int c, char *buf, size_t n)
{
    if (!sp_library_scan_done(l) || c < 0 || c >= l->ncat || !buf || !n)
        return -1;
    snprintf(buf, n, "%s", l->cat[c]);
    return 0;
}

int sp_library_category_first(sp_library_t *l, int c)
{
    int i;
    if (!sp_library_scan_done(l))
        return -1;
    for (i = 0; i < l->nent; i++)
        if (l->ent[i].category == c)
            return i;
    return -1;
}

static unsigned request(sp_library_t *l, int ent, const char *path)
{
    unsigned s;
    if (!l)
        return 0;
    pthread_mutex_lock(&l->mx);
    l->req_entry = ent;
    snprintf(l->req_path, sizeof l->req_path, "%s", path ? path : "");
    s = ++l->req_seq;
    snprintf(l->status, sizeof l->status, "%s", "loading...");
    pthread_cond_signal(&l->cv);
    pthread_mutex_unlock(&l->mx);
    bump(l);
    return s;
}

unsigned sp_library_request(sp_library_t *l, int i)
{
    return request(l, i < 0 ? 0 : i, NULL);
}

unsigned sp_library_request_path(sp_library_t *l, const char *path)
{
    return request(l, -1, path);
}

int sp_library_ready(sp_library_t *l)
{
    int r;
    if (!l)
        return 0;
    pthread_mutex_lock(&l->mx);
    r = l->req_seq == l->done_seq;
    pthread_mutex_unlock(&l->mx);
    return r;
}

int sp_library_current_entry(sp_library_t *l)
{
    int r;
    if (!l)
        return -1;
    pthread_mutex_lock(&l->mx);
    r = l->cur_entry;
    pthread_mutex_unlock(&l->mx);
    return r;
}

sp_preset_t *sp_library_acquire(sp_library_t *l)
{
    node_t *n;
    if (!l)
        return NULL;
    __atomic_add_fetch(&l->acquiring, 1, __ATOMIC_SEQ_CST);
    n = __atomic_load_n(&l->current, __ATOMIC_SEQ_CST);
    if (n)
        __atomic_add_fetch(&n->ref, 1, __ATOMIC_SEQ_CST);
    __atomic_sub_fetch(&l->acquiring, 1, __ATOMIC_SEQ_CST);
    return n ? &n->p : NULL;
}

void sp_library_release(sp_library_t *l, sp_preset_t *p)
{
    (void)l;
    if (p)
        __atomic_sub_fetch(&((node_t *)p)->ref, 1, __ATOMIC_SEQ_CST);
}

void sp_library_status(sp_library_t *l, char *buf, size_t n)
{
    if (!buf || !n)
        return;
    if (!l) {
        snprintf(buf, n, "%s", "no library");
        return;
    }
    pthread_mutex_lock(&l->mx);
    snprintf(buf, n, "%s", l->status);
    pthread_mutex_unlock(&l->mx);
}

int sp_library_load_pct(sp_library_t *l)
{
    return l ? __atomic_load_n(&l->load_pct, __ATOMIC_RELAXED) : 0;
}

unsigned sp_library_rev(sp_library_t *l)
{
    return l ? __atomic_load_n(&l->rev, __ATOMIC_SEQ_CST) : 0;
}
