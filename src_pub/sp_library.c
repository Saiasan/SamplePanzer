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
    int             nskipped;          /* .ikmp / .stv seen */

    /* requests (mx) */
    unsigned        req_seq, done_seq;
    int             req_entry;
    char            req_path[SP_PATH_MAX];
    int             cur_entry;
    char            status[128];
    unsigned        rev;               /* atomic */

    /* presets */
    node_t         *current;           /* atomic pointer */
    int             acquiring;         /* atomic: audio acquires in flight */
    node_t         *retired;           /* loader thread only */

    /* prepare hook (mx), run in the loader thread before publication */
    void          (*prep)(void *ctx, sp_preset_t *p);
    void           *prep_ctx;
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
    } else if (sp_stip_ids(path, e->id) != 0) {
        e->missing = 1;                 /* unreadable .stip: shown, not loadable */
    }
    (void)l;
    s->n++;
}

static void walk(sp_library_t *l, scan_t *s, const char *dir, const char *dname, int depth)
{
    DIR *d;
    struct dirent *de;
    char path[SP_PATH_MAX], saved[SP_NAME_MAX];
    if (depth > SP_LIB_MAX_DEPTH || __atomic_load_n(&l->quit, __ATOMIC_RELAXED))
        return;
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
        if (stat(path, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode)) {
            walk(l, s, path, de->d_name, depth + 1);
            snprintf(s->catname, sizeof s->catname, "%s", dname);
        } else if (S_ISREG(st.st_mode)) {
            if (has_ext(de->d_name, ".sth"))
                add_entry(l, s, path, de->d_name, SP_ENTRY_INSTRUMENT);
            else if (has_ext(de->d_name, ".stip"))
                add_entry(l, s, path, de->d_name, SP_ENTRY_PRESET);
            else if (has_ext(de->d_name, ".ikmp") || has_ext(de->d_name, ".stv"))
                l->nskipped++;          /* combi / legacy: out of scope */
        }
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

#define LIST_MAGIC "SPLIST 1\t"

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
        if ((e.kind != SP_ENTRY_INSTRUMENT && e.kind != SP_ENTRY_PRESET) || e.category < 0 ||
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

static void build_index(sp_library_t *l)
{
    char file[PATH_MAX];
    int lf = list_path(l, file, sizeof file);
    if (lf && l->list_mode == 1 && list_load(l, file)) return;
    scan_index(l);
    if (lf && !__atomic_load_n(&l->quit, __ATOMIC_RELAXED)) list_save(l, file);
}

static void scan_index(sp_library_t *l)
{
    scan_t s;
    int i, j, nnames = 0;
    const char **names;

    memset(&s, 0, sizeof s);
    snprintf(s.catname, sizeof s.catname, "%s", "Library");
    if (l->root[0])
        walk(l, &s, l->root, "Library", 0);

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
        if (s.v[i].kind == SP_ENTRY_INSTRUMENT) {
            snprintf(s.v[i].sth_path, SP_PATH_MAX, "%s", s.v[i].path);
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

static void gc(sp_library_t *l)
{
    node_t **pp = &l->retired;
    if (__atomic_load_n(&l->acquiring, __ATOMIC_SEQ_CST))
        return;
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
}

static void publish(sp_library_t *l, node_t *nd)
{
    node_t *old = __atomic_exchange_n(&l->current, nd, __ATOMIC_SEQ_CST);
    if (old) {
        old->next = l->retired;
        l->retired = old;
    }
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
        } else if (ent >= 0) {
            path[0] = 0;
        }
        nd = path[0] ? load_one(l, path, sth) : NULL;

        if (nd && nd->p.state == SP_PRESET_READY) {
            if (nd->p.nzone_muted)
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
    l->quit = 1;
    pthread_cond_signal(&l->cv);
    pthread_mutex_unlock(&l->mx);
    if (l->th_ok)
        pthread_join(l->th, NULL);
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
    pthread_mutex_destroy(&l->mx);
    free(l);
}

int sp_library_scan_done(sp_library_t *l)
{
    return l && __atomic_load_n(&l->scan_done, __ATOMIC_SEQ_CST);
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

unsigned sp_library_rev(sp_library_t *l)
{
    return l ? __atomic_load_n(&l->rev, __ATOMIC_SEQ_CST) : 0;
}
