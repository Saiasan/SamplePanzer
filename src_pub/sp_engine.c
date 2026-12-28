/* sp_engine.c - SamplePanzer, host layer (skeleton).
 *
 * Clean-room rule: every file under src_pub/ is written only from the public
 * specifications (handoff/specs_pub/) and the MIT mpc-vst-plugins framework
 * (wrapper/engine.h). Nothing here may come from, include or link src/.
 * Exception: the SampleTank 3 part (.st3i reader, effects 0x4f3..0x50b) was
 * not made that way; its files say so.
 *
 * State: the engine answers the framework contract, keeps parameter values,
 * saves/restores them as "state", drives the library loader (sp_library.c,
 * lot L1: index, file readers, delta codec), plays the preset with the voice
 * engine (sp_voice.c, lot L3) and runs the insert chain (sp_fx_chain.c, L2).
 *
 * Audio path (sp_render): voices -> float stereo (full scale 1.0) ->
 * sp_fx_chain_process -> int16 with clipping.
 *
 * Preset switch: the preset in use is held by one library reference (cur)
 * as long as the voices may read it. A new preset's insert chain allocates,
 * so it is built off the audio path, in set_param/get_param (control calls,
 * serialized with render by the framework), into a spare chain (next); the
 * render swaps at a block boundary. Without a control call, the setup worker
 * builds it (it looks every SP_PREP_MS ms), under cmx, outside the host's
 * engine lock. The render only swaps pointers; the views it retires and the
 * old chain are freed by the next build. Only without a worker thread does
 * the render build the chain itself after SP_SWAP_WAIT blocks.
 *
 * Browser keys: the shared UI browser (src_ui/ui_browse.c): "sound" (browse position), "sound_prev",
 * "sound_next", "cat", banks / groups / pages and their displays. Here:
 * "sound_display" (entry name, or the loader status while scanning/loading
 * or when a load has a problem), "sound_name", "sound:N" (name at browse
 * position N), "status_display" (full loader status incl. the codec table).
 *
 * SETUP page (lib_* keys): the library folder is chosen with a folder
 * chooser; the chooser block below is file system and UI code. The library
 * has a fixed root, so a new folder opens a new sp_library_t on the control
 * side (no disk I/O there); the old one is retired and closed by the setup
 * worker once nothing plays its presets. The setup worker also lists folders
 * and writes the shared choice file. The library is only read.
 */
#include "engine.h"
#include "sp_fx_chain.h"
#include "sp_library.h"
#include "sp_voice.h"
#include "sp_edit_host.h"
#include "ui_browse.h"
#include "ui_pnz.h"
#include "ui_import.h"
#include "ui_keys.h"
#include "ui_limiter.h"
#include "ui_gain.h"
#include "fmt_engine.h"
#include "fmt_region.h"

#include <dirent.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#ifndef SP_VERSION
#define SP_VERSION "0.3.4"
#endif
#define SP_MAX_PARAMS 1024
#define SP_KEY_LEN 32
#define SP_VAL_LEN 64
#define SP_GP_CACHE 128

typedef struct {
    char key[32];
    char val[64];
    int n;                     /* length of val, -1 = empty */
} sp_gp_ent_t;
#define SP_SWAP_WAIT 16          /* no worker: blocks before the render loads itself */
#define SP_PREP_MS 10            /* worker: period of the chain check */
#define SP_FS 44100.0f
#define SP_RENDER_MAX 1024       /* frames per voice/fx pass */
#define SP_RETIRED 8             /* old libraries waiting to be closed */

#define DSEL_N 8      /* rows of the SETUP folder chooser */
#define MAX_DENT 256  /* sub-folders listed */
#define DENT_LEN 128

typedef struct {
    char key[SP_KEY_LEN];
    char val[SP_VAL_LEN];
} sp_kv_t;

typedef struct {
    char data_dir[512];
    sp_kv_t params[SP_MAX_PARAMS];
    int nparams;
    unsigned rev;
    unsigned gp_tick;          /* atomic: bumped by render and set_param */
    unsigned gp_done;          /* control side: gp_tick of the last refresh */
    sp_library_t *lib;
    int sound;                 /* selected entry index */
    /* playback (L3) */
    sp_voices_t *voices;
    sp_fx_chain_t *chain;      /* chain of cur */
    sp_fx_chain_t *spare;      /* chain being prepared / to be freed */
    sp_preset_t *cur;          /* preset played, one library reference */
    sp_preset_t *next;         /* preset whose chain is ready in spare */
    int spare_dirty;           /* spare holds an old chain to free */
    int wait;                  /* blocks a new preset waited for its chain */
    float bpm;
    float mix[2 * SP_RENDER_MAX];
    float fl[SP_RENDER_MAX], fr[SP_RENDER_MAX];   /* SF2 / SFZ sound, before interleaving */
    ui_lim_t lim;                  /* output peak limiter (int16 output) */
    sp_editor_t ed;            /* preset editor (lot L5, sp_edit_host.h) */
    /* library owners of cur / next (a folder change leaves them on the old one) */
    sp_library_t *cur_lib, *next_lib;
    sp_library_t *retired[SP_RETIRED];  /* control side: old libraries still in use */
    int nretired;
    int reading;               /* control side: a new library is being scanned */
    int want_idx;              /* control side: browse position to fall back on */
    /* browser (control side, ui_browse.c) */
    ui_browse_t bro;
    ui_entry_t *uient;         /* its entries: own copies of path and name */
    int nuient;
    sp_library_t *bro_lib;     /* library the browser was built for */
    /* SETUP page. Under mx unless noted; the setup worker lists, writes the
     * shared choice file and closes old libraries. */
    unsigned setup_rev;        /* atomic, bumped by the chooser */
    pthread_mutex_t mx;
    pthread_mutex_t cmx;       /* control calls and the worker's chain build */
    pthread_cond_t cv;
    pthread_t worker;
    int worker_started, quit;
    int want_open;             /* lib_dir changed: the control side opens it */
    int want_rescan;           /* with want_open: 1 walk the folder, 2 only its user bank; rewrite its list */
    int reading_msg;           /* "Reading library..." until the new scan */
    char want_path[SP_PATH_MAX]; /* entry to find again after the scan */
    sp_library_t *to_close[SP_RETIRED];
    int nclose;
    sp_gp_ent_t gp_cache[SP_GP_CACHE];   /* last value per key, under cmx */
    /* control side scratch, per instance (were static: shared by instances) */
    sp_lib_entry_t ent;
    char state_tail[SP_PATH_MAX + 600];
    char lib_dir[512];           /* library folder (SETUP), under mx; data_dir until chosen */
    char pref_path[600];         /* shared choice file, "" = none */
    /* SETUP folder chooser (under mx); the worker lists bdir */
    int want_list, want_use, lib_new, dtop, dcur, ndent, dlisting, bdir_st;
    long long dtap_ms;           /* last row tap acted on */
    char bdir[512], dfrom[DENT_LEN], use_dir[512];
    char dent[MAX_DENT][DENT_LEN];
    unsigned char dent_st[MAX_DENT]; /* 1 = folder with SampleTank / SoundFont files, 2 = a .sf2 / .sfz file */
    /* IMPORT (src_ui/ui_import.h), under mx: the worker imports imp_src into
     * the user bank of lib_dir, then the control side rescans (imp_done) */
    int want_import, imp_busy, imp_done;
    char imp_src[512], imp_msg[160];
    /* PREVIEW: the worker picks the sound of the highlighted .sf2 / .sfz
     * (pressing again on the same file: next preset), the control side
     * requests it outside the index (prev_ready) */
    int want_preview, prev_step, prev_ready;
    char prev_src[512], prev_path[SP_PATH_MAX], prev_name[64];
    char prev_show[64];          /* control side: name of the sound previewed, "" = none */
    int modw, last_cc, last_ccv; /* mod wheel, last controller (-1: none yet), for mod_info */
    int part_sync;               /* atomic: PART SYNC on (specs_pub/engine_psts.md 10) */
    int fx_gon;                  /* atomic: FX ON global (0.2.0), master bypass of the chain */
    int fx_gon_r;                /* render side: fx_gon seen by the last block */
    int gain[UI_GAIN_N];         /* atomic: level per engine, dB (SETUP, 0.2.6, ui_gain.h) */
    float fe_ui[SP_ED_COUNT];    /* render side: edits last sent to the region engine */
    float fe_bpm;
    const void *fe_cur;
    int syn_eng;                 /* atomic: SYNTH engine, 0 preset, 1 RESAMP, 2 PS/TS, 3 STRETCH
                                    (specs_pub/engine_psts.md 9), applied by the loader */
    float loop_bpm;              /* atomic: loop tempo of cur, written by the audio side */
    ui_save_t sv;                /* SAVE page (src_ui/ui_pnz.h), control side */
    int save_keep;               /* control side: the next select keeps the save message */
} sp_t;

/* PART SYNC factor: host / loop tempo folded into ]0.5, 2[, 1 without tempo. */
static float sync_factor(float host, float loop)
{
    float r;
    /* a tempo out of any use (or infinite) would loop for ever below */
    if (!(host >= 1.0f && host <= 10000.0f && loop >= 1.0f && loop <= 10000.0f)) return 1.0f;
    r = host / loop;
    while (r >= 2.0f) r *= 0.5f;
    while (r <= 0.5f) r += r;
    return r;
}

static void part_sync_from_kv(sp_t *s);
static void fx_gon_from_kv(sp_t *s);
static void vel_curve_from_kv(sp_t *s);
static void gain_from_kv(sp_t *s);
static int syn_eng_from_kv(sp_t *s);
static void syn_eng_reset(sp_t *s);

static sp_kv_t *find(sp_t *s, const char *key, int create)
{
    int i;
    for (i = 0; i < s->nparams; i++)
        if (strcmp(s->params[i].key, key) == 0) return &s->params[i];
    if (!create || s->nparams >= SP_MAX_PARAMS || strlen(key) >= SP_KEY_LEN) return NULL;
    snprintf(s->params[s->nparams].key, SP_KEY_LEN, "%s", key);
    s->params[s->nparams].val[0] = 0;
    return &s->params[s->nparams++];
}

/* ------------------------------------------------ SETUP glue */

static void wake(sp_t *e) { pthread_cond_signal(&e->cv); }               /* mx held */
static void bump(unsigned *r) { __atomic_add_fetch(r, 1, __ATOMIC_SEQ_CST); }
/* the chooser's status line: shown until the new library is scanned (mx held) */
static void set_status(sp_t *e, const char *msg) { (void)msg; e->reading_msg = 1; }
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static int st_ends_with_ci(const char *s, const char *suf)
{
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && !strcasecmp(s + a - b, suf);
}

/* "<pfx>N" or "<pfx>N_on": N, *on. 0 when the key does not match. */
static int tsel(const char *key, const char *pfx, int *on)
{
    size_t l = strlen(pfx);
    if (strncmp(key, pfx, l)) return 0;
    *on = strstr(key + l, "_on") != NULL;
    return atoi(key + l);
}

/* ------------------------------------------------ SETUP: library folder
 *
 * The library folder (lib_dir) is chosen on the SETUP page: a chooser lists
 * the sub-folders of bdir, 8 rows; Q-Link 1 / data wheel moves the
 * highlight, OPEN (or a row tap) opens the row, ".." goes up with the
 * folder we came from highlighted, DRIVES lists the drives, USE makes
 * the highlighted folder (or the browsed one when none is highlighted) the
 * library. The choice is saved in the project (state "lib=") and in
 * "<VST2 Plugins>/samplepanzer-library.txt", read
 * when a new instance starts. The library is only read, never written.
 * The worker does every opendir / file write. */

/* shared choice: two levels above the data folder (<plugins>/<plugin>/library) */
static void lib_pref_file(sp_t *e)
{
    char d[512];
    int k;
    e->pref_path[0] = 0;
    if (e->data_dir[0] != '/') return;
    snprintf(d, sizeof d, "%s", e->data_dir);
    for (k = 0; k < 2; k++) {
        char *s = strrchr(d, '/');
        if (!s || s == d) return;
        *s = 0;
    }
    snprintf(e->pref_path, sizeof e->pref_path, "%s/samplepanzer-library.txt", d);
}

static int is_dir(const char *p)
{
    struct stat st;
    return p[0] && !stat(p, &st) && S_ISDIR(st.st_mode);
}

static int lib_pref_read(const sp_t *e, char *out, int len)
{
    FILE *f = e->pref_path[0] ? fopen(e->pref_path, "rb") : NULL;
    int ok;
    if (!f) return 0;
    ok = fgets(out, len, f) != NULL;
    fclose(f);
    if (!ok) return 0;
    out[strcspn(out, "\r\n")] = 0;
    return out[0] == '/' && is_dir(out);
}

static void lib_pref_write(const sp_t *e, const char *path)
{
    char cur[512];
    FILE *f;
    if (!e->pref_path[0] || (lib_pref_read(e, cur, sizeof cur) && !strcmp(cur, path))) return;
    f = fopen(e->pref_path, "wb");
    if (f) fprintf(f, "%s\n", path), fclose(f);
}

static int cmp_dent(const void *a, const void *b) { return strcasecmp((const char *)a, (const char *)b); }

static int dsel_maxtop(const sp_t *e) { return e->ndent > DSEL_N ? e->ndent - DSEL_N : 0; }

/* scrolls the list just enough to show row i (mx held) */
static void dsel_show(sp_t *e, int i)
{
    int m;
    if (i < e->dtop) e->dtop = i;
    else if (i >= e->dtop + DSEL_N) e->dtop = i - DSEL_N + 1;
    m = dsel_maxtop(e);
    if (e->dtop > m) e->dtop = m;
    if (e->dtop < 0) e->dtop = 0;
}

/* the folder holds SampleTank files directly (.sth, .stip, the ST2 cache) */
static int has_st(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *de;
    int hit = 0;
    while (d && !hit && (de = readdir(d)))
        hit = st_ends_with_ci(de->d_name, ".sth") || st_ends_with_ci(de->d_name, ".stip") ||
              st_ends_with_ci(de->d_name, ".sf2") || st_ends_with_ci(de->d_name, ".sfz") ||
              !strcasecmp(de->d_name, "ST2InstrCache.dat");
    if (d) closedir(d);
    return hit;
}

static void join_dir(char *out, size_t len, const char *dir, const char *name)
{
    snprintf(out, len, "%s%s%s", dir, strcmp(dir, "/") ? "/" : "", name);
}

/* a listing replaces the chooser's (mx held); the entry we came from is highlighted */
static void list_commit(sp_t *e, char (*ent)[DENT_LEN], const unsigned char *mark, int n, int here)
{
    int i;
    memcpy(e->dent, ent, (size_t)n * DENT_LEN);
    memcpy(e->dent_st, mark, (size_t)n);
    e->ndent = n;
    e->bdir_st = here;
    e->dlisting = 0;
    e->dtop = 0;
    e->dcur = -1;
    for (i = 0; e->dfrom[0] && i < n; i++)
        if (!strcmp(ent[i], e->dfrom)) {
            e->dcur = i;
            dsel_show(e, i);
            break;
        }
    e->dfrom[0] = 0;
}

/* worker: the sub-folders of bdir, sorted, hidden ones left out; row 0 is "..";
 * then its .sf2 / .sfz files (for IMPORT, mark 2)
 * (bdir "" = the drives: internal storage and each /media drive) */
static void list_dir(sp_t *e)
{
    char ent[MAX_DENT][DENT_LEN]; /* 32 KB on the worker stack: one listing per instance */
    unsigned char mark[MAX_DENT];
    char dir[512], sub[700];
    int n = 0, top = 1, nfold, i, here = 0;
    DIR *d;
    struct dirent *de;
    pthread_mutex_lock(&e->mx);
    snprintf(dir, sizeof dir, "%s", e->bdir);
    pthread_mutex_unlock(&e->mx);
    if (!dir[0]) {
        top = 0;
        if (is_dir("/sdcard")) snprintf(ent[n++], DENT_LEN, "/sdcard");
        d = opendir("/media");
        while (d && (de = readdir(d)) && n < MAX_DENT) {
            if (de->d_name[0] == '.' || strlen(de->d_name) >= 100) continue;
            snprintf(sub, sizeof sub, "/media/%s", de->d_name);
            if (is_dir(sub)) memcpy(ent[n++], sub, strlen(sub) + 1); /* < 7 + 100 */
        }
        if (d) closedir(d);
        if (!n) snprintf(ent[n++], DENT_LEN, "/");
    } else {
        snprintf(ent[n++], DENT_LEN, "..");
        d = opendir(dir);
        while (d && (de = readdir(d)) && n < MAX_DENT) {
            if (de->d_name[0] == '.' || strlen(de->d_name) >= DENT_LEN) continue;
            join_dir(sub, sizeof sub, dir, de->d_name);
            if (strlen(sub) >= 512 || !is_dir(sub)) continue;
            memcpy(ent[n++], de->d_name, strlen(de->d_name) + 1); /* < DENT_LEN */
        }
        if (d) closedir(d);
        here = has_st(dir);
    }
    qsort(ent + top, (size_t)(n - top), DENT_LEN, cmp_dent);
    nfold = n;
    if (dir[0]) {
        d = opendir(dir);
        while (d && (de = readdir(d)) && n < MAX_DENT) {
            if (de->d_name[0] == '.' || strlen(de->d_name) >= DENT_LEN) continue;
            if (!st_ends_with_ci(de->d_name, ".sf2") && !st_ends_with_ci(de->d_name, ".sfz")) continue;
            join_dir(sub, sizeof sub, dir, de->d_name);
            if (strlen(sub) >= 512 || is_dir(sub)) continue;
            memcpy(ent[n++], de->d_name, strlen(de->d_name) + 1); /* < DENT_LEN */
        }
        if (d) closedir(d);
        qsort(ent + nfold, (size_t)(n - nfold), DENT_LEN, cmp_dent);
    }
    for (i = 0; i < n; i++) {
        mark[i] = 0;
        if (i >= nfold) mark[i] = 2;
        if (i < top || i >= nfold) continue;
        if (dir[0]) join_dir(sub, sizeof sub, dir, ent[i]);
        else snprintf(sub, sizeof sub, "%s", ent[i]);
        mark[i] = (unsigned char)has_st(sub);
    }
    pthread_mutex_lock(&e->mx);
    if (!strcmp(dir, e->bdir)) list_commit(e, ent, mark, n, here); /* not overtaken by another move */
    pthread_mutex_unlock(&e->mx);
    bump(&e->setup_rev);
}

/* moves the chooser to dir (absolute, or "" for the drives); from: the entry
 * to highlight in the new list, or NULL */
static void browse_to(sp_t *e, const char *dir, const char *from)
{
    size_t l;
    pthread_mutex_lock(&e->mx);
    snprintf(e->bdir, sizeof e->bdir, "%s", dir[0] == '/' || !dir[0] ? dir : "/");
    l = strlen(e->bdir);
    while (l > 1 && e->bdir[l - 1] == '/') e->bdir[--l] = 0;
    snprintf(e->dfrom, sizeof e->dfrom, "%s", from ? from : "");
    e->ndent = 0;
    e->bdir_st = 0;
    e->dtop = 0;
    e->dcur = -1;
    e->dlisting = 1;
    e->want_list = 1;
    if (!e->imp_busy) e->imp_msg[0] = 0;
    wake(e);
    pthread_mutex_unlock(&e->mx);
    bump(&e->setup_rev);
}

/* parent of an absolute folder, "/" at the top */
static void parent_dir(char *d, int len)
{
    char *s = strrchr(d, '/');
    if (s && s > d) *s = 0;
    else snprintf(d, len, "/");
}

static int is_drive(const char *d)
{
    if (!strcmp(d, "/") || !strcmp(d, "/sdcard")) return 1;
    return !strncmp(d, "/media/", 7) && d[7] && !strchr(d + 7, '/');
}

/* row i as the folder it opens (mx held): ".." = the parent, or the drives
 * ("") from a drive; from = the entry to highlight there. 0: empty row */
static int dsel_target(const sp_t *e, int i, char *d, int len, char *from, int flen)
{
    from[0] = 0;
    if (i < 0 || i >= e->ndent) return 0;
    if (!e->bdir[0]) snprintf(d, len, "%s", e->dent[i]);
    else if (!strcmp(e->dent[i], "..")) {
        const char *b;
        if (is_drive(e->bdir)) {
            snprintf(from, flen, "%s", e->bdir);
            d[0] = 0;
            return 1;
        }
        b = strrchr(e->bdir, '/');
        snprintf(from, flen, "%s", b ? b + 1 : "");
        snprintf(d, len, "%s", e->bdir);
        parent_dir(d, len);
    } else
        join_dir(d, (size_t)len, e->bdir, e->dent[i]);
    return 1;
}

/* the folder USE would take (mx held): the highlighted row unless it is
 * "..", else the browsed folder. 0 when none (drives list, nothing lit) */
static int use_target(const sp_t *e, char *d, int len)
{
    char from[DENT_LEN];
    if (e->dcur >= 0 && e->dcur < e->ndent && strcmp(e->dent[e->dcur], "..") && e->dent_st[e->dcur] != 2 &&
        dsel_target(e, e->dcur, d, len, from, sizeof from) && d[0])
        return 1;
    if (!e->bdir[0]) return 0;
    snprintf(d, len, "%s", e->bdir);
    return 1;
}

/* what IMPORT would read (mx held): the highlighted row (a .sf2 / .sfz
 * file or a folder) unless it is "..", else the browsed folder. 2 = a file,
 * 1 = a folder, 0 = none */
static int import_target(const sp_t *e, char *d, int len)
{
    char from[DENT_LEN];
    if (e->dcur >= 0 && e->dcur < e->ndent && strcmp(e->dent[e->dcur], "..") &&
        dsel_target(e, e->dcur, d, len, from, sizeof from) && d[0])
        return e->dent_st[e->dcur] == 2 && e->bdir[0] ? 2 : 1;
    if (!e->bdir[0]) return 0;
    snprintf(d, len, "%s", e->bdir);
    return 1;
}

static long long mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static void dsel_open(sp_t *e, int i)
{
    char d[700] = "", from[DENT_LEN];
    int ok;
    pthread_mutex_lock(&e->mx);
    if (e->bdir[0] && i >= 0 && i < e->ndent && e->dent_st[i] == 2) { /* a file: highlighted, for IMPORT */
        e->dcur = i;
        dsel_show(e, i);
        if (!e->imp_busy) e->imp_msg[0] = 0;
        pthread_mutex_unlock(&e->mx);
        bump(&e->setup_rev);
        return;
    }
    ok = dsel_target(e, i, d, sizeof d, from, sizeof from);
    pthread_mutex_unlock(&e->mx);
    if (ok && strlen(d) < 512) browse_to(e, d, from[0] ? from : NULL);
}

/* the chooser opens on the parent of the library, the library highlighted */
static void browse_library(sp_t *e)
{
    char d[512], from[DENT_LEN];
    const char *b;
    pthread_mutex_lock(&e->mx);
    snprintf(d, sizeof d, "%s", e->lib_dir);
    pthread_mutex_unlock(&e->mx);
    if (d[0] != '/') {
        browse_to(e, "", NULL);
        return;
    }
    b = strrchr(d, '/');
    snprintf(from, sizeof from, "%s", b ? b + 1 : "");
    parent_dir(d, sizeof d);
    browse_to(e, d, from[0] ? from : NULL);
}

/* last levels of a path, for a 48-character readout */
static const char *tail_path(const char *p, int levels)
{
    const char *s = p + strlen(p);
    int n = 0;
    while (s > p)
        if (*--s == '/' && ++n == levels) return s + 1;
    return p;
}

/* worker: USE. The new folder becomes the library, the first sound of it is loaded */
static void do_use(sp_t *e, const char *dir)
{
    lib_pref_write(e, dir);
    pthread_mutex_lock(&e->mx);
    snprintf(e->lib_dir, sizeof e->lib_dir, "%s", dir);
    e->want_path[0] = 0;
    e->lib_new = 1;
    e->want_rescan = 1;               /* a chosen folder is walked */
    pthread_mutex_unlock(&e->mx);
}

static int setup_set(sp_t *e, const char *key, float f)
{
    int n, on = 0;
    if (strncmp(key, "lib_", 4)) return 0;
    if (!strcmp(key, "lib_dpage")) {
        int t, m;
        pthread_mutex_lock(&e->mx);
        t = clampi((int)lrintf(f), 0, 255) * DSEL_N;
        m = dsel_maxtop(e);
        if (t > m) t = m;
        if (t != e->dtop) e->dtop = t, bump(&e->setup_rev);
        pthread_mutex_unlock(&e->mx);
    } else if (!strcmp(key, "lib_pgup") || !strcmp(key, "lib_pgdn")) {
        if (f > 0.5f) {
            int dir = key[6] == 'u' ? -1 : 1, m, t;
            pthread_mutex_lock(&e->mx);
            m = dsel_maxtop(e);
            t = e->dtop + dir * DSEL_N;
            e->dtop = t < 0 ? 0 : t > m ? m : t;
            if (e->dcur >= 0) {
                int c = e->dcur + dir * DSEL_N;
                e->dcur = c < 0 ? 0 : c >= e->ndent ? e->ndent - 1 : c;
                dsel_show(e, e->dcur);
            }
            pthread_mutex_unlock(&e->mx);
            bump(&e->setup_rev);
        }
    } else if (!strcmp(key, "lib_dcur")) { /* Q-Link 1 / data wheel: one row per step */
        pthread_mutex_lock(&e->mx);
        if (e->ndent > 0) {
            int c = e->dcur < 0 || e->dcur < e->dtop || e->dcur >= e->dtop + DSEL_N
                        ? e->dtop
                        : clampi((int)lrintf(f), 0, e->ndent - 1);
            if (c != e->dcur) {
                e->dcur = c;
                dsel_show(e, c);
                if (!e->imp_busy) e->imp_msg[0] = 0;
                bump(&e->setup_rev);
            }
        }
        pthread_mutex_unlock(&e->mx);
    } else if (!strcmp(key, "lib_open")) {
        if (f > 0.5f) {
            int i;
            pthread_mutex_lock(&e->mx);
            i = e->dcur;
            pthread_mutex_unlock(&e->mx);
            dsel_open(e, i);
        }
    } else if (!strcmp(key, "lib_drives")) {
        if (f > 0.5f) browse_to(e, "", NULL);
    } else if (!strcmp(key, "lib_home")) {
        if (f > 0.5f) browse_library(e);
    } else if ((n = tsel(key, "lib_dsel_", &on)) && !on) { /* a row: ".." goes up, a folder goes in */
        long long now = mono_ms();
        if (n >= 1 && n <= DSEL_N && now - e->dtap_ms >= 300) { /* a tap arrives twice (down, up) */
            int i;
            e->dtap_ms = now;
            pthread_mutex_lock(&e->mx);
            i = e->dtop + n - 1;
            pthread_mutex_unlock(&e->mx);
            dsel_open(e, i);
        }
    } else if (!strcmp(key, "lib_use")) {
        if (f > 0.5f) {
            char d[700];
            int ok;
            pthread_mutex_lock(&e->mx);
            ok = use_target(e, d, sizeof d) && strlen(d) < 512;
            if (ok) {
                memcpy(e->use_dir, d, strlen(d) + 1); /* < 512 */
                e->want_use = 1;
                set_status(e, "Reading library...");
                wake(e);
            }
            pthread_mutex_unlock(&e->mx);
            bump(&e->setup_rev);
        }
    } else if (!strcmp(key, "lib_import")) {
        if (f > 0.5f) {
            char d[700];
            pthread_mutex_lock(&e->mx);
            if (e->imp_busy || e->want_import)
                ;                                  /* one import at a time */
            else if (!e->worker_started)
                snprintf(e->imp_msg, sizeof e->imp_msg, "import unavailable (no worker thread)");
            else if (import_target(e, d, sizeof d) && strlen(d) < 512) {
                memcpy(e->imp_src, d, strlen(d) + 1); /* < 512 */
                e->want_import = 1;
                e->imp_busy = 1;
                snprintf(e->imp_msg, sizeof e->imp_msg, "IMPORT: starting...");
                wake(e);
            } else
                snprintf(e->imp_msg, sizeof e->imp_msg, "IMPORT: pick a folder or a .sf2 / .sfz");
            pthread_mutex_unlock(&e->mx);
            bump(&e->setup_rev);
        }
    } else if (!strcmp(key, "lib_preview")) {
        if (f > 0.5f) {
            char d[700];
            pthread_mutex_lock(&e->mx);
            if (e->imp_busy || e->want_import)
                ;                                  /* the worker is importing */
            else if (!e->worker_started)
                snprintf(e->imp_msg, sizeof e->imp_msg, "preview unavailable (no worker thread)");
            else if (import_target(e, d, sizeof d) == 2 && strlen(d) < 512) {
                if (!strcmp(d, e->prev_src))
                    e->prev_step++;                /* same file: next preset */
                else {
                    memcpy(e->prev_src, d, strlen(d) + 1); /* < 512 */
                    e->prev_step = 0;
                }
                e->want_preview = 1;
                snprintf(e->imp_msg, sizeof e->imp_msg, "PREVIEW: loading...");
                wake(e);
            } else
                snprintf(e->imp_msg, sizeof e->imp_msg, "PREVIEW: highlight a .sf2 / .sfz file");
            pthread_mutex_unlock(&e->mx);
            bump(&e->setup_rev);
        }
    }
    return 1;
}

static int setup_get(sp_t *e, const char *key, char *buf, int len)
{
    int r, n, on = 0;
    if (strncmp(key, "lib_", 4)) return -1;
    if (!strcmp(key, "lib_pgup") || !strcmp(key, "lib_pgdn") || !strcmp(key, "lib_open") ||
        !strcmp(key, "lib_drives") || !strcmp(key, "lib_use") || !strcmp(key, "lib_home") ||
        !strcmp(key, "lib_import") || !strcmp(key, "lib_preview"))
        return snprintf(buf, len, "0");
    pthread_mutex_lock(&e->mx);
    if (!strcmp(key, "lib_dpage"))
        r = snprintf(buf, len, "%d", e->dtop / DSEL_N);
    else if (!strcmp(key, "lib_dpage_display"))
        r = e->dlisting ? snprintf(buf, len, "...")
            : e->dcur >= 0 ? snprintf(buf, len, "%d / %d", e->dcur + 1, e->ndent)
                           : snprintf(buf, len, "%d", e->ndent);
    else if (!strcmp(key, "lib_dcur"))
        r = snprintf(buf, len, "%d", e->dcur >= 0 ? e->dcur : e->dtop);
    else if (!strcmp(key, "lib_path"))
        r = snprintf(buf, len, "%s", tail_path(e->lib_dir, 3));
    else if (!strcmp(key, "lib_bdir"))
        r = !e->bdir[0] ? snprintf(buf, len, "DRIVES%s", e->dlisting ? "  (reading...)" : "")
                        : snprintf(buf, len, "%s%s%s", tail_path(e->bdir, 3), e->bdir_st ? "  [ST]" : "",
                                   e->dlisting ? "  (reading...)" : "");
    else if (!strcmp(key, "lib_target")) {
        char d[700];
        int t;
        if (e->imp_msg[0])
            r = snprintf(buf, len, "%s", e->imp_msg);
        else if ((t = import_target(e, d, sizeof d)) == 2)
            r = snprintf(buf, len, "PREVIEW / IMPORT -> %s", tail_path(d, 1));
        else
            r = t ? snprintf(buf, len, "USE / IMPORT -> %s", tail_path(d, 2))
                  : snprintf(buf, len, "USE: pick a folder");
    } else if ((n = tsel(key, "lib_dsel_", &on)) > 0) {
        int i = e->dtop + n - 1;
        if (n > DSEL_N || i >= e->ndent)
            r = on ? snprintf(buf, len, "0") : (buf[0] = 0, 0);
        else if (on && e->dcur >= 0)
            r = snprintf(buf, len, "%d", i == e->dcur);
        else if (on) { /* nothing highlighted yet: the library folder */
            char d[700], from[DENT_LEN];
            r = snprintf(buf, len, "%d", dsel_target(e, i, d, sizeof d, from, sizeof from) && !strcmp(d, e->lib_dir));
        } else if (!e->bdir[0]) {
            const char *d = e->dent[i];
            r = snprintf(buf, len, "%s%s", !strcmp(d, "/sdcard") ? "Internal" : !strncmp(d, "/media/", 7) ? d + 7 : d,
                         e->dent_st[i] == 1 ? "  [ST]" : "");
        } else if (!strcmp(e->dent[i], ".."))
            r = snprintf(buf, len, is_drive(e->bdir) ? ".. (drives)" : ".. (parent folder)");
        else
            r = snprintf(buf, len, "%s%s", e->dent[i], e->dent_st[i] == 1 ? "  [ST]" : "");
    } else
        r = -1;
    pthread_mutex_unlock(&e->mx);
    if (r == 0) return 1; /* empty string */
    return r;
}

/* Loader thread: PS-TS bank of a preset, built before it is published so
 * the render never allocates it (sp_voices_prepare). */
static void prepare_voices(void *ctx, sp_preset_t *p)
{
    const sp_t *s = ctx;
    int eng = s ? __atomic_load_n(&s->syn_eng, __ATOMIC_RELAXED) : 0;
    if (eng > 0 && p->fmt) fmt_engine_set_reader(p->fmt, p->fmt_inst, eng);   /* ST3, SF2, SFZ */
    if (eng > 0) {
        /* SYNTH selector (engine_psts.md 9): reader mode fx +0x28/+0x2c on
         * every record (0 RESAMP, 1 PS/TS, 2 STRETCH), channel tempo
         * fx +0x40/+0x44 <= 0 -> 1000; the bank below is built for it. */
        uint32_t i, c;
        for (i = 0; i < p->nfxrec; i++) {
            sp_fx_record_t *r = &p->fxrec[i];
            for (c = 0; c < 2; c++) {
                if (r->w && 10u + c < r->nwords) r->w[10u + c] = (uint32_t)(eng - 1);
                if (r->w && 16u + c < r->nwords && (int32_t)r->w[16u + c] <= 0) r->w[16u + c] = 1000u;
            }
        }
    }
    sp_voices_prepare(p, SP_FS);
}

/* Opens the library rooted at root (index scan, codec table and loads run in
 * the library's own thread: no disk I/O here). The codec cache goes to
 * <plugin>/cache, next to <plugin>/library, never into the scanned library. */
static sp_library_t *open_library(const sp_t *s, const char *root, int rescan)
{
    char cache[600] = "";
    char *sl;
    sp_library_t *l;
    snprintf(cache, sizeof cache, "%s", s->data_dir);
    sl = strrchr(cache, '/');
    if (sl && sl != cache) snprintf(sl, sizeof cache - (size_t)(sl - cache), "/cache");
    else cache[0] = 0;
    {   /* data of the ST3 effects: found also without any ST3 instrument loaded */
        char memo[620] = "";
        if (cache[0]) snprintf(memo, sizeof memo, "%s/st3-vpa.txt", cache);
        fmt_st3_vpa_hint(root && root[0] ? root : s->data_dir, memo);
    }
    /* the preset list is kept in the cache folder: a new instance reads it
     * instead of walking the folder; USE and RESCAN walk and rewrite it
     * (rescan 1), IMPORT and SAVE walk only the user bank (rescan 2) */
    l = sp_library_open_list(root && root[0] ? root : NULL, cache[0] ? cache : NULL, rescan + 1);
    if (l) sp_library_set_prepare(l, prepare_voices, (void *)s);   /* before any request */
    return l;
}

static void prepare_chain(sp_t *s);

/* worker: progress of an import, shown on the SETUP page */
static void import_progress(void *ctx, const char *text)
{
    sp_t *e = ctx;
    pthread_mutex_lock(&e->mx);
    snprintf(e->imp_msg, sizeof e->imp_msg, "%s", text);
    pthread_mutex_unlock(&e->mx);
    bump(&e->setup_rev);
}

/* worker: IMPORT. The user bank of the library gets the sounds of src. */
static void do_import(sp_t *e, const char *src)
{
    ui_import_t r;
    char root[512];
    memset(&r, 0, sizeof r);
    r.quit = &e->quit;
    r.progress = import_progress;
    r.ctx = e;
    pthread_mutex_lock(&e->mx);
    snprintf(root, sizeof root, "%s", e->lib_dir);
    pthread_mutex_unlock(&e->mx);
    ui_import_run(&r, root, src);
    pthread_mutex_lock(&e->mx);
    snprintf(e->imp_msg, sizeof e->imp_msg, "%s", r.msg);
    e->imp_busy = 0;
    if (r.added > 0) e->imp_done = 1;   /* the control side reads the folder again */
    pthread_mutex_unlock(&e->mx);
    bump(&e->setup_rev);
}

/* worker: PREVIEW of src (a .sf2 / .sfz), preset step of a .sf2 (wraps):
 * the path and name for the control side (prev_ready). */
static void do_preview(sp_t *e, const char *src, int step)
{
    char path[SP_PATH_MAX], name[64], msg[160];
    const char *b = strrchr(src, '/');
    int ok = 1;
    b = b ? b + 1 : src;
    if (st_ends_with_ci(src, ".sf2")) {
        fmt_sf2_preset_t *pr = NULL;
        int n = 0, i;
        if (fmt_sf2_presets(src, &pr, &n) != FMT_OK || n <= 0) {
            snprintf(msg, sizeof msg, "PREVIEW: unreadable .sf2: %.100s", b);
            ok = 0;
        } else {
            i = step % n;
            if (snprintf(path, sizeof path, "%s#%d", src, pr[i].index) >= (int)sizeof path) ok = 0;
            snprintf(name, sizeof name, "%s", pr[i].name[0] ? pr[i].name : "?");
            snprintf(msg, sizeof msg, ok ? "PREVIEW %d/%d: %.60s  (PREVIEW again: next)" : "PREVIEW: path too long",
                     i + 1, n, name);
        }
        free(pr);
    } else {
        ok = snprintf(path, sizeof path, "%s", src) < (int)sizeof path;
        snprintf(name, sizeof name, "%.63s", b);
        snprintf(msg, sizeof msg, ok ? "PREVIEW: %.100s" : "PREVIEW: path too long", b);
    }
    pthread_mutex_lock(&e->mx);
    if (ok) {
        memcpy(e->prev_path, path, sizeof path);
        memcpy(e->prev_name, name, sizeof name);
        e->prev_ready = 1;
    }
    if (!e->imp_busy) snprintf(e->imp_msg, sizeof e->imp_msg, "%s", msg);
    pthread_mutex_unlock(&e->mx);
    bump(&e->setup_rev);
}

/* Setup worker: USE (shared choice file), IMPORT, PREVIEW, folder listings,
 * and the closing of old libraries (closing joins their loader thread). */
static void cmx_lock(void *ctx) { pthread_mutex_lock(&((sp_t *)ctx)->cmx); }
static void cmx_unlock(void *ctx) { pthread_mutex_unlock(&((sp_t *)ctx)->cmx); }
static void editor_io(sp_t *s, sp_kvio_t *kv, sp_play_t *pl);
static void macros_io(void *ctx, sp_kvio_t *kv, sp_play_t *pl) { editor_io(ctx, kv, pl); }

static void *setup_main(void *arg)
{
    sp_t *e = arg;
    for (;;) {
        sp_library_t *c[SP_RETIRED];
        char udir[512], isrc[512], psrc[512];
        int use, list, imp, pv, pstep, n, i;
        pthread_mutex_lock(&e->mx);
        if (!e->quit && !e->want_list && !e->want_use && !e->want_import && !e->want_preview && !e->nclose) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += SP_PREP_MS * 1000000L;
            if (ts.tv_nsec >= 1000000000L) ts.tv_sec++, ts.tv_nsec -= 1000000000L;
            pthread_cond_timedwait(&e->cv, &e->mx, &ts);
        }
        if (e->quit) {
            pthread_mutex_unlock(&e->mx);
            break;
        }
        use = e->want_use;
        e->want_use = 0;
        memcpy(udir, e->use_dir, sizeof udir);
        list = e->want_list;
        e->want_list = 0;
        imp = e->want_import;
        e->want_import = 0;
        memcpy(isrc, e->imp_src, sizeof isrc);
        pv = e->want_preview;
        e->want_preview = 0;
        pstep = e->prev_step;
        memcpy(psrc, e->prev_src, sizeof psrc);
        n = e->nclose;
        memcpy(c, e->to_close, (size_t)n * sizeof *c);
        e->nclose = 0;
        pthread_mutex_unlock(&e->mx);
        if (use) {
            do_use(e, udir);
            pthread_mutex_lock(&e->mx);
            e->want_open = 1;            /* the control side opens lib_dir */
            pthread_mutex_unlock(&e->mx);
            bump(&e->setup_rev);
        }
        if (list) list_dir(e);
        for (i = 0; i < n; i++) sp_library_close(c[i]);
        if (imp) do_import(e, isrc);
        if (pv) do_preview(e, psrc, pstep);
        pthread_mutex_lock(&e->cmx);   /* a preset loaded without control call */
        prepare_chain(e);
        pthread_mutex_unlock(&e->cmx);
        sp_editor_make(&e->ed, cmx_lock, cmx_unlock, e);   /* effects chosen on the FX page */
        {   /* ST3 macros: the settings of the sound follow the knobs */
            sp_library_t *l;
            sp_preset_t *p;
            pthread_mutex_lock(&e->cmx);
            l = e->lib;
            p = sp_library_acquire(l);
            pthread_mutex_unlock(&e->cmx);
            if (p) {
                if (sp_editor_macros(&e->ed, p, cmx_lock, cmx_unlock, macros_io, e)) bump(&e->setup_rev);
                sp_library_release(l, p);
            }
        }
    }
    return NULL;
}

static void *sp_create(const char *data_dir)
{
    sp_t *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->fx_gon = s->fx_gon_r = 1;
    ui_gain_defaults(s->gain);
    if (data_dir) snprintf(s->data_dir, sizeof s->data_dir, "%s", data_dir);
    ui_browse_init(&s->bro);
    ui_save_init(&s->sv);
    ui_lim_init(&s->lim, SP_FS);
    lib_pref_file(s);
    if (!lib_pref_read(s, s->lib_dir, sizeof s->lib_dir)) snprintf(s->lib_dir, sizeof s->lib_dir, "%s", s->data_dir);
    s->lib = open_library(s, s->lib_dir, 0);
    s->sound = -1;
    s->want_idx = -1;
    s->modw = s->last_cc = s->last_ccv = -1;
    s->bpm = 120.0f;
    s->voices = malloc(sizeof *s->voices);
    s->chain = malloc(sizeof *s->chain);
    s->spare = malloc(sizeof *s->spare);
    if (!s->lib || !s->voices || !s->chain || !s->spare) {
        sp_library_close(s->lib);
        free(s->voices); free(s->chain); free(s->spare); free(s);
        return NULL;
    }
    sp_voices_init(s->voices, SP_FS);
    sp_fx_chain_init(s->chain, SP_FS);
    sp_fx_chain_init(s->spare, SP_FS);
    sp_editor_init(&s->ed, SP_FS);   /* no scratch chain on failure: FX type edits ignored */
    pthread_mutex_init(&s->mx, NULL);
    pthread_mutex_init(&s->cmx, NULL);
    pthread_cond_init(&s->cv, NULL);
    browse_library(s); /* the SETUP chooser, listed by the worker */
    s->worker_started = pthread_create(&s->worker, NULL, setup_main, s) == 0;
    if (!s->worker_started) { /* no thread: list in place, USE stays inactive */
        s->want_list = 0;
        list_dir(s);
    }
    return s;
}

/* Control side: build the chain of a new preset into the spare chain. */
static void setup_poll(sp_t *s);

/* Under cmx (control call or setup worker). next is published last: the
 * render swaps only a complete chain, and clears next only after its swap. */
static void prepare_chain(sp_t *s)
{
    sp_preset_t *p;
    sp_editor_reap(&s->ed);
    if (__atomic_load_n(&s->next, __ATOMIC_ACQUIRE)) return;   /* not swapped yet */
    if (s->spare_dirty) {
        sp_fx_chain_free(s->spare);
        s->spare_dirty = 0;
    }
    p = sp_library_acquire(s->lib);
    if (!p || p == s->cur) {
        if (p) sp_library_release(s->lib, p);
        return;
    }
    sp_editor_load_next(&s->ed, s->spare, p, s->bpm);   /* chain + edited view */
    s->next_lib = s->lib;
    __atomic_store_n(&s->next, p, __ATOMIC_RELEASE);    /* keeps the reference */
}

static void prepare(sp_t *s)
{
    setup_poll(s);
    prepare_chain(s);
}

/* Render side: put preset p (one reference of library l owned) in play. */
static void swap_in(sp_t *s, sp_preset_t *p, sp_library_t *l)
{
    sp_fx_chain_t *t = s->chain;
    s->chain = s->spare;
    s->spare = t;
    s->spare_dirty = 1;
    sp_editor_swapped(&s->ed, s->voices, p);   /* sets the (edited) preset */
    if (s->cur && s->cur->fmt) fmt_engine_all_off(s->cur->fmt, 1);   /* no longer rendered */
    if (s->cur) sp_library_release(s->cur_lib, s->cur);
    s->cur = p;
    s->cur_lib = l;
    s->next_lib = NULL;
    s->wait = 0;
    __atomic_store_n(&s->next, NULL, __ATOMIC_RELEASE);  /* spare and cur are set */
}

static void free_uient(ui_entry_t *u, int n);

static void sp_destroy(void *inst)
{
    sp_t *s = inst;
    if (!s) return;
    if (s->worker_started) {
        pthread_mutex_lock(&s->mx);
        s->quit = 1;
        wake(s);
        pthread_mutex_unlock(&s->mx);
        pthread_join(s->worker, NULL);
    }
    if (s->cur) sp_library_release(s->cur_lib, s->cur);
    if (s->next) sp_library_release(s->next_lib, s->next);
    sp_fx_chain_free(s->chain);
    sp_fx_chain_free(s->spare);
    sp_library_close(s->lib);
    {
        int i;
        for (i = 0; i < s->nretired; i++) sp_library_close(s->retired[i]);
        for (i = 0; i < s->nclose; i++) sp_library_close(s->to_close[i]);
    }
    sp_voices_free(s->voices);   /* drops the preset; the bank went with it */
    sp_editor_free(&s->ed);
    ui_browse_free(&s->bro);
    free_uient(s->uient, s->nuient);
    free(s->voices);
    free(s->chain);
    free(s->spare);
    pthread_cond_destroy(&s->cv);
    pthread_mutex_destroy(&s->cmx);
    pthread_mutex_destroy(&s->mx);
    free(s);
}

static void set_value(sp_t *s, const char *key, int v)
{
    sp_kv_t *p = find(s, key, 1);
    if (p) snprintf(p->val, SP_VAL_LEN, "%d", v);
}

/* Editor access to the key/value store and to what is played. */
static const char *kv_get_cb(void *ctx, const char *key)
{
    sp_kv_t *p = find(ctx, key, 0);
    return p ? p->val : NULL;
}

static void kv_set_cb(void *ctx, const char *key, const char *val)
{
    sp_kv_t *p = find(ctx, key, 1);
    if (p) snprintf(p->val, SP_VAL_LEN, "%s", val);
}

/* 1 while a sound asked for is not the one in play (pl->cur read before). A
 * library that ends its load has published the new sound first. */
static int sound_busy(sp_t *s, const sp_play_t *pl)
{
    sp_preset_t *p;
    int r;
    pthread_mutex_lock(&s->mx);
    r = s->want_open || s->want_path[0];
    pthread_mutex_unlock(&s->mx);
    if (r || s->bro_lib != s->lib || pl->next || !sp_library_ready(s->lib)) return 1;
    p = sp_library_acquire(s->lib);
    r = p && p != pl->cur;
    if (p) sp_library_release(s->lib, p);
    return r;
}

static void editor_io(sp_t *s, sp_kvio_t *kv, sp_play_t *pl)
{
    kv->ctx = s;
    kv->get = kv_get_cb;
    kv->set = kv_set_cb;
    pl->voices = s->voices;
    pl->chain = s->chain;
    pl->spare = s->spare;
    pl->cur = s->cur;
    pl->next = __atomic_load_n(&s->next, __ATOMIC_ACQUIRE);
    pl->bpm = s->bpm;
    pthread_mutex_lock(&s->mx);
    pl->worker = s->worker_started && !s->imp_busy;   /* a long import keeps the worker busy */
    pthread_mutex_unlock(&s->mx);
    pl->busy = s->ed.await && sound_busy(s, pl);
}

/* SAVE page: name and type of the sound selected (a .pnz: its header) */
static void save_prefill(sp_t *s, int idx)
{
    sp_lib_entry_t *e = &s->ent;   /* per instance */
    ui_pnz_head_t h;
    char msg[sizeof s->sv.msg];
    if (sp_library_entry(s->lib, idx, e) != 0) return;
    if (e->kind != SP_ENTRY_USER || ui_pnz_read(e->path, &h, NULL) != 0) h.category[0] = 0;
    snprintf(msg, sizeof msg, "%s", s->sv.msg);
    ui_save_prefill(&s->sv, e->name, h.category, e->path);
    if (s->save_keep) snprintf(s->sv.msg, sizeof s->sv.msg, "%s", msg);
    s->save_keep = 0;
}

/* Selects entry idx of s->lib and loads it. store = 1 writes its browse
 * position to the "sound" value; a direct "sound" set keeps the host's text. */
static void select_sound(sp_t *s, int idx, int store)
{
    int n = sp_library_count(s->lib);
    if (n <= 0 || idx < 0 || idx >= n) return;
    s->sound = idx;
    save_prefill(s, idx);
    ui_browse_follow(&s->bro, idx);
    if (store) set_value(s, "sound", ui_browse_pos(&s->bro, idx));
    s->prev_show[0] = 0;                  /* a library sound ends the PREVIEW */
    sp_library_request(s->lib, idx);
    s->rev++;
}

static void free_uient(ui_entry_t *u, int n)
{
    int i;
    for (i = 0; u && i < n; i++) {
        free((char *)u[i].path);
        free((char *)u[i].name);
    }
    free(u);
}

/* qsort context: one sort at a time across ALL instances (control calls are
 * serialized per instance only) */
static const ui_entry_t *path_ent;
static pthread_mutex_t path_mx = PTHREAD_MUTEX_INITIALIZER;
static int path_cmp(const void *a, const void *b)
{
    return strcmp(path_ent[*(const int *)a].path, path_ent[*(const int *)b].path);
}

/* Browser index of the scanned library s->lib (control side). A preset's
 * instrument is the entry whose path is its sth_path. */
static void browse_build(sp_t *s)
{
    sp_lib_entry_t *const e = &s->ent;   /* per instance (several plugins may run) */
    int i, m, n = sp_library_count(s->lib);
    ui_entry_t *u = calloc(n > 0 ? (size_t)n : 1, sizeof *u), *old = s->uient;
    char **sth = calloc(n > 0 ? (size_t)n : 1, sizeof *sth);
    int *ord = calloc(n > 0 ? (size_t)n : 1, sizeof *ord), nold = s->nuient;
    unsigned char *usr = calloc(n > 0 ? (size_t)n : 1, 1);   /* .pnz entries */
    char root[512];
    if (!u || !sth || !ord || !usr) n = 0;
    for (m = 0; m < n; m++) {
        if (sp_library_entry(s->lib, m, e) != 0) break;
        u[m].path = strdup(e->path);
        u[m].name = strdup(e->name);
        if (!u[m].path || !u[m].name) {
            free((char *)u[m].path);
            free((char *)u[m].name);
            break;
        }
        usr[m] = e->kind == SP_ENTRY_USER;   /* plays its source: an instrument or a preset */
        u[m].preset = e->kind == SP_ENTRY_PRESET || usr[m];
        u[m].instrument = u[m].preset ? -1 : m;
        if (e->kind == SP_ENTRY_FMT && strchr(e->path, '#') && e->id[0] < 1024 && e->id[1] < 128)
            u[m].prog = (int)(e->id[0] * 128 + e->id[1]) + 1;   /* SF2 preset: bank / program */
        sth[m] = u[m].preset && !e->missing && e->sth_path[0] ? strdup(e->sth_path) : NULL;
        ord[m] = m;
    }
    if (m > 0) {                          /* presets -> their instrument */
        pthread_mutex_lock(&path_mx);
        path_ent = u;
        qsort(ord, (size_t)m, sizeof *ord, path_cmp);
        pthread_mutex_unlock(&path_mx);
        for (i = 0; i < m; i++) {
            int lo = 0, hi = m - 1;
            if (!sth[i]) continue;
            while (lo <= hi) {
                int mid = (lo + hi) / 2, c = strcmp(u[ord[mid]].path, sth[i]);
                if (!c) {
                    if (!u[ord[mid]].preset || usr[i]) u[i].instrument = ord[mid];
                    break;
                }
                if (c < 0) lo = mid + 1;
                else hi = mid - 1;
            }
        }
    }
    for (i = 0; sth && i < m; i++) free(sth[i]);
    free(sth);
    free(ord);
    free(usr);
    pthread_mutex_lock(&s->mx);
    snprintf(root, sizeof root, "%s", s->lib_dir);
    pthread_mutex_unlock(&s->mx);
    ui_browse_build(&s->bro, u, u ? m : 0, root);
    s->uient = u;
    s->nuient = u ? m : 0;
    s->bro_lib = s->lib;
    free_uient(old, nold);
}

static void load_state(sp_t *s, const char *text);

/* Entry idx is a user preset (.pnz): its parameter lines are written to the
 * values (as a project state does) and the engine follows them. 1 = done. */
static int pnz_apply(sp_t *s, int idx)
{
    sp_lib_entry_t *e = &s->ent;   /* per instance */
    ui_pnz_head_t h;
    char *body = NULL;
    if (sp_library_entry(s->lib, idx, e) != 0 || e->kind != SP_ENTRY_USER) return 0;
    if (ui_pnz_read(e->path, &h, &body) != 0) return 0;
    {   /* FX ON global: on unless the file says otherwise */
        sp_kv_t *g = find(s, "fx_gon", 1);
        if (g) snprintf(g->val, SP_VAL_LEN, "%s", "1");
    }
    load_state(s, body);
    free(body);
    syn_eng_from_kv(s);
    return 1;
}

/* Browser keys. 0 when key is not one. Before the new library is indexed,
 * a "sound" set is kept and resolved once it is. */
static int browse_set(sp_t *s, const char *key, const char *val)
{
    int pick, r;
    float f = (float)atof(val);
    if (s->bro_lib != s->lib) {
        sp_kv_t *p;
        if (strcmp(key, "sound")) return ui_browse_set(&s->bro, key, f, -1, &pick);
        p = find(s, "sound", 1);
        if (p) snprintf(p->val, SP_VAL_LEN, "%s", val);
        s->want_idx = atoi(val);
        return 1;
    }
    r = ui_browse_set(&s->bro, key, f, s->sound, &pick);
    if (!r) return 0;
    if (!strcmp(key, "sound")) {          /* keeps the host's text */
        sp_kv_t *p = find(s, "sound", 1);
        if (p) snprintf(p->val, SP_VAL_LEN, "%s", val);
    }
    if (pick >= 0 && (pick != s->sound || s->prev_show[0])) {   /* the current sound again: ends a PREVIEW */
        sp_kvio_t kv;
        sp_play_t pl;
        syn_eng_reset(s);                 /* a new sound plays with its own engine */
        editor_io(s, &kv, &pl);           /* and with its own settings (edits dropped) */
        sp_editor_set(&s->ed, &pl, &kv, "reset_edits", "1");
        {   /* and its effects: FX ON global back on (0.2.5), a .pnz may say otherwise */
            sp_kv_t *g = find(s, "fx_gon", 1);
            if (g) snprintf(g->val, SP_VAL_LEN, "%s", "1");
            fx_gon_from_kv(s);
        }
        if (pnz_apply(s, pick)) {         /* a .pnz: its saved settings, as a project state */
            select_sound(s, pick, strcmp(key, "sound") != 0);
            pl.busy = sound_busy(s, &pl);
            sp_editor_state(&s->ed, &pl, &kv);
            part_sync_from_kv(s);
            fx_gon_from_kv(s);
            vel_curve_from_kv(s);
        } else
            select_sound(s, pick, strcmp(key, "sound") != 0);
    }
    else
        s->rev++;
    return 1;
}

/* entry index of a library path, -1 when absent (memory only) */
static int find_path(sp_t *s, sp_library_t *l, const char *path)
{
    sp_lib_entry_t *e = &s->ent;   /* per instance */
    int i, n = sp_library_count(l);
    for (i = 0; i < n; i++)
        if (sp_library_entry(l, i, e) == 0 && !strcmp(e->path, path)) return i;
    return -1;
}

/* Control side: a new library folder replaces the played one. The old
 * library stays open while cur / next hold its presets. */
static int lib_switch(sp_t *s, const char *dir, int rescan)
{
    sp_library_t *n;
    if (s->nretired >= SP_RETIRED) return 0;   /* old ones still playing: later */
    n = open_library(s, dir, rescan);
    if (!n) return 0;
    s->retired[s->nretired++] = s->lib;
    s->lib = n;
    s->sound = -1;
    s->reading = 1;
    s->rev++;
    return 1;
}

/* Control side, on every set/get: open a chosen folder, pick the sound once
 * the new library is scanned, hand old libraries to the setup worker. */
static void setup_poll(sp_t *s)
{
    char dir[512];
    int open, rescan, i;
    pthread_mutex_lock(&s->mx);
    if (s->imp_done) {                          /* IMPORT added sounds: walk the user bank */
        sp_lib_entry_t e;
        s->imp_done = 0;
        s->want_open = 1;
        if (s->want_rescan != 1) s->want_rescan = 2;
        s->lib_new = 0;
        s->reading_msg = 1;
        if (!s->want_path[0] && sp_library_entry(s->lib, s->sound, &e) == 0)
            snprintf(s->want_path, sizeof s->want_path, "%s", e.path);
    }
    if (s->prev_ready) {                        /* PREVIEW: a sound outside the index */
        char path[SP_PATH_MAX];
        s->prev_ready = 0;
        memcpy(path, s->prev_path, sizeof path);
        memcpy(s->prev_show, s->prev_name, sizeof s->prev_show);
        pthread_mutex_unlock(&s->mx);
        sp_library_request_path(s->lib, path);
        s->rev++;
        pthread_mutex_lock(&s->mx);
    }
    open = s->want_open;
    rescan = s->want_rescan;
    s->want_open = 0;
    snprintf(dir, sizeof dir, "%s", s->lib_dir);
    pthread_mutex_unlock(&s->mx);
    if (open && !lib_switch(s, dir, rescan)) {
        pthread_mutex_lock(&s->mx);
        s->want_open = 1;                       /* retry on a later call */
        pthread_mutex_unlock(&s->mx);
    } else if (open) {
        pthread_mutex_lock(&s->mx);
        if (!s->want_open) s->want_rescan = 0;
        pthread_mutex_unlock(&s->mx);
    }
    if (s->bro_lib != s->lib && sp_library_scan_done(s->lib)) {
        char path[SP_PATH_MAX];
        int first, k = -1;
        browse_build(s);
        pthread_mutex_lock(&s->mx);
        first = s->lib_new;
        s->lib_new = 0;
        snprintf(path, sizeof path, "%s", s->want_path);
        s->want_path[0] = 0;
        s->reading_msg = 0;
        pthread_mutex_unlock(&s->mx);
        s->reading = 0;
        if (first) k = ui_browse_first(&s->bro);  /* a new library: its first sound */
        else if (path[0]) k = find_path(s, s->lib, path);
        if (k < 0 && s->want_idx >= 0)          /* project / host: its position */
            k = ui_browse_entry_at(&s->bro, s->want_idx);
        if (k < 0 && s->sound < 0) k = ui_browse_first(&s->bro);
        s->want_idx = -1;
        if (k >= 0) select_sound(s, k, 1);
        s->rev++;
    }
    for (i = 0; i < s->nretired;) {
        sp_library_t *l = s->retired[i];
        if (l == s->cur_lib || l == s->next_lib) {
            i++;
            continue;
        }
        if (!s->worker_started) {   /* no worker thread: close here */
            s->retired[i] = s->retired[--s->nretired];
            sp_library_close(l);
            continue;
        }
        pthread_mutex_lock(&s->mx);
        if (s->nclose < SP_RETIRED) {
            s->to_close[s->nclose++] = l;
            s->retired[i] = s->retired[--s->nretired];
            wake(s);
        } else
            i++;
        pthread_mutex_unlock(&s->mx);
    }
}

static void sp_midi(void *inst, const uint8_t *msg, int len)
{
    sp_t *s = inst;
    uint8_t tmp[3];
    if (!s) return;
    if (len >= 3 && (msg[0] & 0xf0) == 0xB0) {     /* read by mod_info only */
        if (msg[1] == 1) s->modw = msg[2];
        s->last_cc = msg[1];
        s->last_ccv = msg[2];
    }
    msg = sp_editor_midi(&s->ed, msg, len, tmp);   /* note filter */
    if (!msg) return;
    if (s->cur && s->cur->fmt) {   /* SF2 / SFZ sound: the region engine (audio thread, like cur) */
        fmt_engine_t *fe = s->cur->fmt;
        int st = msg[0] & 0xf0, ch = (msg[0] & 15) + 1;
        if (len < 2) return;
        if (st == 0x90 && len >= 3 && msg[2]) fmt_engine_note_on(fe, ch, msg[1], msg[2]);
        else if ((st == 0x80 || st == 0x90) && len >= 3) fmt_engine_note_off(fe, ch, msg[1]);
        else if (st == 0xB0 && len >= 3) fmt_engine_cc(fe, ch, msg[1], msg[2]);
        else if (st == 0xE0 && len >= 3) fmt_engine_bend(fe, ch, ((msg[2] << 7) | msg[1]) - 8192);
        else if (st == 0xD0) fmt_engine_pressure(fe, ch, msg[1]);
        return;
    }
    sp_voices_midi(s->voices, msg, len);
}

/* "state" restore: lines "key=value\n". */
static void load_state(sp_t *s, const char *text)
{
    sp_kv_t *old = find(s, "macro_h", 0);
    if (old) old->val[0] = 0;   /* tells a state older than 0.2.9 (sp_editor_state) */
    while (*text) {
        const char *eq = strchr(text, '='), *nl = strchr(text, '\n');
        if (!nl) nl = text + strlen(text);
        if (*text != ';' && eq && eq < nl && (size_t)(eq - text) < SP_KEY_LEN) {
            char key[SP_KEY_LEN];
            sp_kv_t *p;
            memcpy(key, text, (size_t)(eq - text));
            key[eq - text] = 0;
            p = find(s, key, 1);
            if (p) {
                size_t n = (size_t)(nl - eq - 1);
                if (n >= SP_VAL_LEN) n = SP_VAL_LEN - 1;
                memcpy(p->val, eq + 1, n);
                p->val[n] = 0;
            }
        }
        text = *nl ? nl + 1 : nl;
    }
}

static int get_param_l(void *inst, const char *key, char *buf, int buf_len);

/* SAVE: the project state of the sound played goes to
 * <library>/User/<type>/<name>.pnz, then the library is read again so the
 * browser shows it (selected). Control side, under cmx. */
static void save_pnz(sp_t *s)
{
    sp_lib_entry_t *e = &s->ent;   /* per instance */
    char src[SP_PATH_MAX], root[512], out[UI_PNZ_PATH + 64];
    const int len = 1 << 16;
    char *st = malloc((size_t)len);
    src[0] = 0;
    if (sp_library_entry(s->lib, s->sound, e) == 0)   /* a .pnz saves its source */
        snprintf(src, sizeof src, "%s", e->kind == SP_ENTRY_USER ? (e->missing ? "" : e->sth_path) : e->path);
    pthread_mutex_lock(&s->mx);
    snprintf(root, sizeof root, "%s", s->lib_dir);
    pthread_mutex_unlock(&s->mx);
    if (!st) {
        snprintf(s->sv.msg, sizeof s->sv.msg, "save failed (out of memory)");
        return;
    }
    get_param_l(s, "state", st, len);
    ui_gain_strip(st);   /* 0.2.6: plugin settings, not saved with a sound */
    if (ui_save_do(&s->sv, root, src, st, out, sizeof out) == 0) {
        pthread_mutex_lock(&s->mx);
        s->want_open = 1;
        if (s->want_rescan != 1) s->want_rescan = 2;   /* the new .pnz: walk the user bank */
        s->lib_new = 0;
        s->reading_msg = 1;
        snprintf(s->want_path, sizeof s->want_path, "%s", out);
        pthread_mutex_unlock(&s->mx);
        s->save_keep = 1;
    }
    free(st);
}

/* The current sound is an ST3 one (its LFO has a fade and no delay). */
static int lfo_is_st3(const sp_t *s)
{
    return s->cur && s->cur->fmt_base && ((const fmt_base_t *)s->cur->fmt_base)->lfo_delay < 0.0f;
}

static void set_param_l(void *inst, const char *key, const char *val)
{
    sp_t *s = inst;
    sp_kv_t *p;
    sp_kvio_t kv;
    sp_play_t pl;
    if (!s || !key || !val) return;
    __atomic_add_fetch(&s->gp_tick, 1, __ATOMIC_RELAXED);
    prepare(s);
    editor_io(s, &kv, &pl);
    if (sp_editor_sync(&s->ed, &pl, &kv)) s->rev++;
    if (setup_set(s, key, (float)atof(val))) return;   /* SETUP page, no disk I/O */
    key = ui_lfo_in_key(key, lfo_is_st3(s));
    if (strcmp(key, "lfo_bpm") == 0) {
        float b = (float)atof(val);
        if (b >= 20.0f && b <= 999.0f) sp_editor_set_bpm(&s->ed, &pl, b);   /* LFO BPM SYNC */
        if (b >= 20.0f && b <= 999.0f && b != s->bpm) {
            s->bpm = b;
            sp_fx_chain_set_bpm(s->chain, b);
            sp_fx_chain_set_bpm(s->spare, b);
        }
        return;
    }
    if (strcmp(key, "state") == 0) {
        const char *lp = strstr(val, ";lib="), *pp = strstr(val, ";path=");
        int relib = 0, eng_changed;
        if (lp && lp[5] == '/') { /* the project's library folder */
            /* lib is the last field: read to the end of the line, so a ';'
             * in a folder name is kept; path ends where ";lib=" starts */
            size_t n = strcspn(lp + 5, "\r\n");
            int changed;
            if (n < sizeof s->lib_dir) {
                pthread_mutex_lock(&s->mx);
                changed = strncmp(s->lib_dir, lp + 5, n) || s->lib_dir[n];
                if (changed) {
                    memcpy(s->lib_dir, lp + 5, n);
                    s->lib_dir[n] = 0;
                    s->want_open = 1;
                    s->lib_new = 0;
                    s->want_path[0] = 0;
                    if (pp) {      /* the sound is found again after the scan */
                        size_t m = pp < lp ? (size_t)(lp - (pp + 6)) : strcspn(pp + 6, "\r\n");
                        if (m < sizeof s->want_path) {
                            memcpy(s->want_path, pp + 6, m);
                            s->want_path[m] = 0;
                        }
                    }
                    relib = 1;
                }
                pthread_mutex_unlock(&s->mx);
                if (changed) browse_library(s);
            }
        }
        {   /* FX ON global (0.2.0): states saved before it have it on */
            sp_kv_t *g = find(s, "fx_gon", 1);
            if (g) snprintf(g->val, SP_VAL_LEN, "%s", "1");
        }
        load_state(s, val);
        eng_changed = syn_eng_from_kv(s);
        p = find(s, "sound", 0);
        if (relib) {
            s->want_idx = p && p->val[0] ? atoi(p->val) : -1;
            setup_poll(s);                      /* opens the folder */
        } else if (s->bro_lib != s->lib) {      /* not indexed yet: after the scan */
            s->want_idx = p && p->val[0] ? atoi(p->val) : -1;
            if (pp) {
                size_t m = strcspn(pp + 6, ";\r\n");
                pthread_mutex_lock(&s->mx);
                if (m < sizeof s->want_path) {
                    memcpy(s->want_path, pp + 6, m);
                    s->want_path[m] = 0;
                }
                pthread_mutex_unlock(&s->mx);
            }
        } else {
            int k = -1;
            if (pp) {
                char path[SP_PATH_MAX];
                size_t m = strcspn(pp + 6, ";\r\n");
                if (m < sizeof path) {
                    memcpy(path, pp + 6, m);
                    path[m] = 0;
                    k = find_path(s, s->lib, path);
                }
            }
            if (k < 0 && p && p->val[0]) k = ui_browse_entry_at(&s->bro, atoi(p->val));
            if (k >= 0 && k != s->sound) select_sound(s, k, 1);
            else if (eng_changed && s->sound >= 0) sp_library_request(s->lib, s->sound);
        }
        editor_io(s, &kv, &pl);
        pl.busy = sound_busy(s, &pl);
        sp_editor_state(&s->ed, &pl, &kv);
        part_sync_from_kv(s);
        fx_gon_from_kv(s);
        vel_curve_from_kv(s);
        gain_from_kv(s);
        s->rev++;
        return;
    }
    {   /* SAVE page */
        int do_save;
        if (ui_save_set(&s->sv, key, (float)atof(val), &do_save)) {
            if (do_save) save_pnz(s);
            s->rev++;
            return;
        }
    }
    if (browse_set(s, key, val)) return;
    if (strcmp(key, "rescan") == 0) {          /* read the same folder again */
        sp_lib_entry_t e;
        if (atof(val) < 0.5) return;
        pthread_mutex_lock(&s->mx);
        s->want_open = 1;
        s->want_rescan = 1;
        s->lib_new = 0;
        s->reading_msg = 1;
        if (sp_library_entry(s->lib, s->sound, &e) == 0) snprintf(s->want_path, sizeof s->want_path, "%s", e.path);
        pthread_mutex_unlock(&s->mx);
        return;
    }
    p = find(s, key, 1);
    if (p) snprintf(p->val, SP_VAL_LEN, "%s", val);
    if (strcmp(key, "part_sync") == 0) {
        part_sync_from_kv(s);
        s->rev++;
        return;
    }
    if (strcmp(key, "fx_gon") == 0) {     /* FX ON global (0.2.0), slot switches kept */
        fx_gon_from_kv(s);
        s->rev++;
        return;
    }
    if (strcmp(key, "vel_curve") == 0) {  /* kept across sounds, next note-on */
        vel_curve_from_kv(s);
        s->rev++;
        return;
    }
    if (ui_gain_index(key) >= 0) {        /* 0.2.6: level per engine, read by the render side */
        gain_from_kv(s);
        s->rev++;
        return;
    }
    if (strcmp(key, "syn_eng") == 0) {    /* the current sound again, edits kept */
        if (syn_eng_from_kv(s) && s->sound >= 0) sp_library_request(s->lib, s->sound);
        s->rev++;
        return;
    }
    if (strcmp(key, "reset_edits") == 0 && atof(val) >= 0.5 &&
        __atomic_load_n(&s->syn_eng, __ATOMIC_RELAXED) != 0) {
        syn_eng_reset(s);                 /* REVERT: back to the preset's engine */
        if (s->sound >= 0) sp_library_request(s->lib, s->sound);
    }
    if (sp_editor_set(&s->ed, &pl, &kv, key, val) > 0) s->rev++;
}

/* 1 when the SYNTH engine changed. */
static int syn_eng_from_kv(sp_t *s)
{
    sp_kv_t *p = find(s, "syn_eng", 0);
    int v = p ? (int)lrint(atof(p->val)) : 0, old = __atomic_load_n(&s->syn_eng, __ATOMIC_RELAXED);
    v = v < 0 ? 0 : v > 3 ? 3 : v;
    __atomic_store_n(&s->syn_eng, v, __ATOMIC_RELAXED);
    return v != old;
}

static void syn_eng_reset(sp_t *s)
{
    sp_kv_t *p = find(s, "syn_eng", 1);
    if (p) snprintf(p->val, SP_VAL_LEN, "%s", "0");
    __atomic_store_n(&s->syn_eng, 0, __ATOMIC_RELAXED);
}

static void part_sync_from_kv(sp_t *s)
{
    sp_kv_t *p = find(s, "part_sync", 0);
    __atomic_store_n(&s->part_sync, p && atof(p->val) >= 0.5 ? 1 : 0, __ATOMIC_RELAXED);
}

static void fx_gon_from_kv(sp_t *s)
{
    sp_kv_t *p = find(s, "fx_gon", 0);
    __atomic_store_n(&s->fx_gon, !p || !p->val[0] || atof(p->val) >= 0.5 ? 1 : 0, __ATOMIC_RELAXED);
}

static void vel_curve_from_kv(sp_t *s)
{
    sp_kv_t *p = find(s, "vel_curve", 0);
    int v = p ? (int)lrint(atof(p->val)) : UI_VCURVE_NORMAL;
    v = v < 0 ? 0 : v > UI_VCURVE_N - 1 ? UI_VCURVE_N - 1 : v;
    __atomic_store_n(&s->ed.vcurve, v, __ATOMIC_RELAXED);
}

/* level per engine (0.2.6): the values set, defaults for the others */
static void gain_from_kv(sp_t *s)
{
    int i;
    for (i = 0; i < UI_GAIN_N; i++) {
        sp_kv_t *p = find(s, UI_GAIN_KEYS[i], 0);
        int v = p && p->val[0] ? ui_gain_clamp((int)lrint(atof(p->val))) : UI_GAIN_DEF[i];
        __atomic_store_n(&s->gain[i], v, __ATOMIC_RELAXED);
    }
}

static int put(char *buf, int buf_len, const char *text)
{
    snprintf(buf, (size_t)buf_len, "%s", text);
    return (int)strlen(buf);
}

/* loader status, "Reading library..." while a chosen folder is scanned */
static void lib_status(sp_t *s, char *st, size_t n)
{
    int rd;
    pthread_mutex_lock(&s->mx);
    rd = s->reading_msg;
    pthread_mutex_unlock(&s->mx);
    if (rd || s->reading) {
        int pct = s->reading ? sp_library_scan_pct(s->lib) : 0;
        if (pct > 0) snprintf(st, n, "Reading library %d%%", pct);
        else snprintf(st, n, "Reading library...");
    }
    else sp_library_status(s->lib, st, n);
}

static int get_param_l(void *inst, const char *key, char *buf, int buf_len)
{
    sp_t *s = inst;
    sp_kv_t *p;
    sp_kvio_t kv;
    sp_play_t pl;
    int r;
    if (!s || !key || !buf || buf_len <= 0) return 0;
    /* The host reads every parameter in a row after each display change, on
     * the audio thread: the refresh runs once per render block or edit, not
     * once per key, or a knob turn costs a dropout (clicks). */
    {
        unsigned t = __atomic_load_n(&s->gp_tick, __ATOMIC_RELAXED);
        editor_io(s, &kv, &pl);
        if (t != s->gp_done || strcmp(key, "display_rev") == 0) {
            s->gp_done = t;
            prepare(s);
            editor_io(s, &kv, &pl);
            if (sp_editor_sync(&s->ed, &pl, &kv)) s->rev++;
        }
    }
    key = ui_lfo_in_key(key, lfo_is_st3(s));
    r = setup_get(s, key, buf, buf_len);          /* SETUP page */
    if (r >= 0) return r;
    if (strcmp(key, "display_rev") == 0) {
        char rev[16];
        snprintf(rev, sizeof rev, "%u",
                 s->rev + sp_library_rev(s->lib) + __atomic_load_n(&s->setup_rev, __ATOMIC_SEQ_CST));
        return put(buf, buf_len, rev);
    }
    if (strcmp(key, "status_display") == 0) {
        char st[128];
        lib_status(s, st, sizeof st);
        return put(buf, buf_len, st);
    }
    if (strcmp(key, "sound_display") == 0) {
        char st[128];
        sp_lib_entry_t e;
        lib_status(s, st, sizeof st);
        /* the status wins while scanning/loading or when something is wrong;
         * the normal status line ("<n> sounds | codec table: ...") gives way
         * to the entry name */
        if (s->prev_show[0] && sp_library_ready(s->lib) && sp_library_current_entry(s->lib) < 0 &&
            strstr(st, " sounds | "))
            return put(buf, buf_len, s->prev_show);   /* PREVIEW of a file outside the index */
        if (sp_library_ready(s->lib) && sp_library_entry(s->lib, s->sound, &e) == 0 &&
            sp_library_current_entry(s->lib) == s->sound && strstr(st, " sounds | "))
            return put(buf, buf_len, ui_browse_shown(e.name));
        return put(buf, buf_len, st);
    }
    if (strcmp(key, "status") == 0) {          /* PLAY page: what the sound is doing */
        char st[128];
        sp_lib_entry_t e;
        lib_status(s, st, sizeof st);
        if (strstr(st, "Reading")) return put(buf, buf_len, st);
        if (s->prev_show[0] && sp_library_ready(s->lib) && sp_library_current_entry(s->lib) < 0)
            return put(buf, buf_len, strstr(st, " sounds | ") ? s->prev_show : st);
        if (!sp_library_ready(s->lib) || sp_library_current_entry(s->lib) != s->sound) {
            int pct = sp_library_load_pct(s->lib);
            /* the library says "loading..." while it reads a sound (0.2.5: the share was never shown) */
            int ld = strstr(st, " sounds | ") || !strcmp(st, "loading...");
            if (pct > 0 && ld) {
                snprintf(st, sizeof st, "Loading %d%%", pct);
                return put(buf, buf_len, st);
            }
            return put(buf, buf_len, ld ? "Loading..." : st);
        }
        if (sp_library_entry(s->lib, s->sound, &e) == 0 && strstr(st, " sounds | ")) return put(buf, buf_len, ui_browse_shown(e.name));
        return put(buf, buf_len, st);
    }
    if (strcmp(key, "version") == 0) return ui_version(buf, buf_len, "", SP_VERSION);
    if (ui_momentary(key)) return put(buf, buf_len, "0");
    if (strcmp(key, "part_sync") == 0) return put(buf, buf_len, __atomic_load_n(&s->part_sync, __ATOMIC_RELAXED) ? "1" : "0");
    if (strcmp(key, "fx_gon") == 0) return put(buf, buf_len, __atomic_load_n(&s->fx_gon, __ATOMIC_RELAXED) ? "1" : "0");
    if (!strncmp(key, "gain_", 5)) {      /* 0.2.6: level per engine and its text */
        size_t n = strstr(key, "_display") ? (size_t)(strstr(key, "_display") - key) : strlen(key);
        int i = ui_gain_index_n(key, n);
        if (i >= 0) {
            int v = __atomic_load_n(&s->gain[i], __ATOMIC_RELAXED);
            char t[16];
            if (key[n]) ui_gain_text(t, sizeof t, v);
            else snprintf(t, sizeof t, "%d", v);
            return put(buf, buf_len, t);
        }
    }
    if (strcmp(key, "vel_curve") == 0 || strcmp(key, "vel_curve_display") == 0) {
        int v = __atomic_load_n(&s->ed.vcurve, __ATOMIC_RELAXED);
        char t[8];
        if (key[9]) return put(buf, buf_len, UI_VCURVE_NAMES[v < 0 || v >= UI_VCURVE_N ? UI_VCURVE_NORMAL : v]);
        snprintf(t, sizeof t, "%d", v);
        return put(buf, buf_len, t);
    }
    if (strcmp(key, "syn_eng") == 0) {
        char t[8];
        snprintf(t, sizeof t, "%d", __atomic_load_n(&s->syn_eng, __ATOMIC_RELAXED));
        return put(buf, buf_len, t);
    }
    if (strcmp(key, "sync_info") == 0) {
        float lb;
        __atomic_load(&s->loop_bpm, &lb, __ATOMIC_RELAXED);
        return ui_sync_info(buf, buf_len, lb);
    }
    if (strcmp(key, "mod_info") == 0) return ui_mod_info(buf, buf_len, s->modw, s->last_cc, s->last_ccv);
    if (strcmp(key, "sound_name") == 0 || strncmp(key, "sound:", 6) == 0) {
        int k = key[5] == ':' ? (s->bro.nvis ? ui_browse_entry_at(&s->bro, atoi(key + 6)) : -1) : s->sound;
        if (key[5] == ':' && atoi(key + 6) >= s->bro.nvis) k = -1;
        if (k < 0 || k >= s->nuient) return put(buf, buf_len, "-");
        snprintf(buf, (size_t)buf_len, "%s%s", ui_browse_shown(s->uient[k].name), s->uient[k].instrument < 0 ? " (absent)" : "");
        return (int)strlen(buf);
    }
    if (!strncmp(key, "save_", 5) || !strncmp(key, "kb_", 3)) {
        sp_lib_entry_t e;
        const char *src = sp_library_entry(s->lib, s->sound, &e) == 0 ? e.name : "";
        r = ui_save_get(&s->sv, key, src, buf, buf_len);
        if (r >= 0) return r < buf_len ? r : buf_len - 1;
    }
    if (s->bro_lib == s->lib) {
        r = ui_browse_get(&s->bro, key, s->sound, buf, buf_len);
        if (r >= 0) return r < buf_len ? r : buf_len - 1;
    }
    if (strcmp(key, "state") == 0) {
        /* key=value lines, then ";path=<sound file>;lib=<library folder>" LAST.
         * The host must pass buf_len >= nparams * (32 + SP_VAL_LEN + 2) +
         * sizeof state_tail (about 25 KB with today's params). With a smaller
         * buffer the tail is kept and the last param lines are dropped: on
         * restore those params keep their preset values (no error). */
        char *tail = s->state_tail;            /* per instance */
        sp_lib_entry_t *e = &s->ent;
        int i, n = 0, t;
        buf[0] = 0;
        pthread_mutex_lock(&s->mx);
        /* want_path: a restored sound, its library not read yet (0.2.9.3) */
        t = snprintf(tail, sizeof s->state_tail, ";path=%s;lib=%s",
                     s->want_path[0] ? s->want_path : sp_library_entry(s->lib, s->sound, e) == 0 ? e->path : "", s->lib_dir);
        pthread_mutex_unlock(&s->mx);
        if (t < 0 || t >= (int)sizeof s->state_tail || t >= buf_len) t = 0;
        for (i = 0; i < s->nparams; i++) {
            int w = snprintf(buf + n, (size_t)(buf_len - t - n), "%s=%s\n", s->params[i].key, s->params[i].val);
            if (w < 0 || w >= buf_len - t - n) break;
            n += w;
        }
        if (t) {
            memcpy(buf + n, tail, (size_t)t + 1);
            n += t;
        }
        buf[n] = 0;
        return n > 0 ? n : 0;
    }
    r = sp_editor_get(&s->ed, &pl, &kv, key, buf, buf_len);
    if (r >= 0) return r;
    p = find(s, key, 0);
    if (!p || !p->val[0]) return 0;
    return put(buf, buf_len, p->val);
}

/* fx_pick (0.2.4): the FX page's effect list, the same value as fx_type under
 * a second key (the list needs an option list, fx_type stays a plain number). */
static const char *fx_alias(const char *key)
{
    if (key[0] != 'f' || strncmp(key, "fx_pick", 7) != 0) return key;
    if (!key[7]) return "fx_type";
    if (!strcmp(key + 7, "_display")) return "fx_type_display";
    return key;
}

/* Control calls hold cmx: the setup worker may build a chain meanwhile. */
static void sp_set_param(void *inst, const char *key, const char *val)
{
    sp_t *s = inst;
    if (!s || !key) return;
    key = fx_alias(key);
    pthread_mutex_lock(&s->cmx);
    set_param_l(inst, key, val);
    pthread_mutex_unlock(&s->cmx);
}

/* The host reads parameters on the audio thread. When the setup worker holds
 * cmx (chain build), the last value read for the key is returned instead of
 * waiting; only a key never read yet, or "state", waits for the lock. */
static unsigned gp_hash(const char *k)
{
    unsigned h = 2166136261u;
    while (*k) h = (h ^ (unsigned char)*k++) * 16777619u;
    return h % SP_GP_CACHE;
}

static int sp_get_param(void *inst, const char *key, char *buf, int buf_len)
{
    sp_t *s = inst;
    sp_gp_ent_t *c;
    int r;
    if (!s || !key || !buf || buf_len <= 0) return 0;
    key = fx_alias(key);
    c = &s->gp_cache[gp_hash(key)];
    if (pthread_mutex_trylock(&s->cmx) != 0) {
        if (strcmp(key, "state") != 0 && c->n >= 0 && c->n < buf_len && !strcmp(c->key, key)) {
            memcpy(buf, c->val, (size_t)c->n + 1);
            return c->n;
        }
        pthread_mutex_lock(&s->cmx);
    }
    r = get_param_l(inst, key, buf, buf_len);
    if (r >= 0 && r < (int)sizeof c->val && strlen(key) < sizeof c->key) {
        snprintf(c->key, sizeof c->key, "%s", key);
        memcpy(c->val, buf, (size_t)r);
        c->val[r] = 0;
        c->n = r;
    }
    pthread_mutex_unlock(&s->cmx);
    return r;
}

static int16_t to16(float x)
{
    float v = x * 32768.0f;
    if (!ui_finite(v)) return 0;
    if (v >= 32767.0f) return 32767;
    if (v <= -32768.0f) return -32768;
    return (int16_t)lrintf(v);
}

static void sp_render(void *inst, int16_t *out_lr, int frames)
{
    sp_t *s = inst;
    int done = 0, i;
    if (!s) {
        memset(out_lr, 0, (size_t)frames * 2 * sizeof *out_lr);
        return;
    }
    __atomic_add_fetch(&s->gp_tick, 1, __ATOMIC_RELAXED);
    {
        sp_preset_t *nx = __atomic_load_n(&s->next, __ATOMIC_ACQUIRE);
        if (nx) swap_in(s, nx, s->next_lib);
    }
    sp_editor_adopt(&s->ed, s->chain);
    if (!s->worker_started && !s->next) {
        sp_preset_t *p = sp_library_acquire(s->lib);
        if (p && p != s->cur) {
            if (++s->wait > SP_SWAP_WAIT) {      /* no control call: load here */
                if (s->spare_dirty) {
                    sp_fx_chain_free(s->spare);
                    s->spare_dirty = 0;
                }
                sp_editor_load_next(&s->ed, s->spare, p, s->bpm);
                swap_in(s, p, s->lib);
                p = NULL;                        /* reference kept as cur */
            }
        }
        if (p) sp_library_release(s->lib, p);
    }
    {   /* PART SYNC: the factor is frozen per voice at note-on */
        float lb = s->cur ? s->cur->loop_bpm : 0.0f;
        __atomic_store(&s->loop_bpm, &lb, __ATOMIC_RELAXED);
        s->voices->sync = __atomic_load_n(&s->part_sync, __ATOMIC_RELAXED) ? sync_factor(s->bpm, lb) : 1.0f;
        if (s->cur && s->cur->fmt) { fmt_engine_set_tempo(s->cur->fmt, s->voices->sync); fmt_engine_set_bpm(s->cur->fmt, s->bpm); }
    }
    if (s->cur && s->cur->fmt) {   /* region engine: SYNTH page edits (0.2.5) */
        const float *v = s->ed.edit.v;
        int sy = v[SP_ED_LFO_SYNC] != 0.0f || v[SP_ED_LFO2_SYNC] != 0.0f;
        if ((const void *)s->cur != s->fe_cur || memcmp(v, s->fe_ui, sizeof s->fe_ui) || (sy && s->bpm != s->fe_bpm)) {
            float u[FMT_UI_N];
            fmt_edit_t x;
            sp_edit_fmt_ui(&s->ed.edit, s->bpm,
                           s->cur->fmt_base ? ((const fmt_base_t *)s->cur->fmt_base)->cutoff : 0.0f, u);
            fmt_edit_from_ui(&x, u);
            fmt_engine_set_edit(s->cur->fmt, &x);
            memcpy(s->fe_ui, v, sizeof s->fe_ui);
            s->fe_bpm = s->bpm;
            s->fe_cur = s->cur;
        }
    }
    /* SYNTH voice mode and glide (engine_edit.md 4): read at each note */
    s->voices->vmode = (int)s->ed.edit.v[SP_ED_VMODE];
    s->voices->ptime = (int)s->ed.edit.v[SP_ED_PTIME];
    s->voices->pcurve = (int)s->ed.edit.v[SP_ED_PCURVE];
    {   /* LFO 2 edits (engine_edit.md 4): the channel LFO restarts on a change */
        const float *v = s->ed.edit.v;
        sp_voices_t *vo = s->voices;
        int sh = (int)v[SP_ED_LFO2_SHAPE], rt = (int)v[SP_ED_LFO2_RATE], dp = (int)v[SP_ED_LFO2_DEPTH];
        int any = sh || rt || dp || v[SP_ED_LFO2_LEVEL] != 0.0f || v[SP_ED_LFO2_PITCH] != 0.0f ||
                  v[SP_ED_LFO2_FILTER] != 0.0f || v[SP_ED_LFO2_PAN] != 0.0f;
        float hz = v[SP_ED_LFO2_SYNC] != 0.0f && s->bpm > 0.0f ? ui_lfo_sync_hz(rt, s->bpm) : 0.0f;
        if (sh != vo->l2shape || rt != vo->l2rate || dp != vo->l2depth || any != vo->l2any || hz != vo->l2sync_hz) {
            vo->l2shape = sh, vo->l2rate = rt, vo->l2depth = dp, vo->l2any = any, vo->l2sync_hz = hz;
            sp_voices_clfo_edit(vo);
        }
    }
    {   /* FX ON global (0.2.0): the chain restarts clean when it comes back, as a slot switched on */
        int g = __atomic_load_n(&s->fx_gon, __ATOMIC_RELAXED);
        if (g && !s->fx_gon_r && s->chain) sp_fx_chain_reset(s->chain);
        s->fx_gon_r = g;
    }
    while (done < frames) {
        int n = frames - done;
        if (n > SP_RENDER_MAX) n = SP_RENDER_MAX;
        if (s->cur && s->cur->fmt) {   /* SF2 / SFZ: part bus -> inserts -> level / pan -> limiter */
            memset(s->fl, 0, (size_t)n * sizeof *s->fl);
            memset(s->fr, 0, (size_t)n * sizeof *s->fr);
            /* 0.2.6: level of the format (SETUP) */
            fmt_engine_set_gain(s->cur->fmt, FMT_KIND_ST3, (float)__atomic_load_n(&s->gain[UI_GAIN_ST3], __ATOMIC_RELAXED));
            fmt_engine_set_gain(s->cur->fmt, FMT_KIND_SF2, (float)__atomic_load_n(&s->gain[UI_GAIN_SF2], __ATOMIC_RELAXED));
            fmt_engine_set_gain(s->cur->fmt, FMT_KIND_SFZ, (float)__atomic_load_n(&s->gain[UI_GAIN_SFZ], __ATOMIC_RELAXED));
            fmt_engine_render(s->cur->fmt, s->fl, s->fr, n);
            for (i = 0; i < n; i++) s->mix[2 * i] = s->fl[i], s->mix[2 * i + 1] = s->fr[i];
        } else {
            int g2 = __atomic_load_n(&s->gain[UI_GAIN_ST2], __ATOMIC_RELAXED);
            sp_voices_render(s->voices, s->mix, n);
            if (g2) {                     /* 0.2.6: ST2 level (SETUP), before the inserts */
                float a = powf(10.0f, (float)g2 / 20.0f);
                for (i = 0; i < 2 * n; i++) s->mix[i] *= a;
            }
        }
        if (s->cur && s->fx_gon_r) {
            sp_fx_chain_set_wheel(s->chain, s->modw);   /* ST3 mod wheel -> effect knobs */
            sp_fx_chain_process(s->chain, s->mix, n);
        }
        sp_editor_output(&s->ed, s->mix, n);    /* part level / pan */
        for (i = 0; i < n; i++) ui_lim_frame(&s->lim, &s->mix[2 * i], &s->mix[2 * i + 1]);
        for (i = 0; i < 2 * n; i++) out_lr[2 * done + i] = to16(s->mix[i]);
        done += n;
    }
    sp_editor_rendered(&s->ed);
}

static const mpc_engine_t k_engine = {sp_create, sp_destroy, sp_midi, sp_set_param, sp_get_param, sp_render, NULL, NULL};

const mpc_engine_t *mpc_engine(void)
{
    return &k_engine;
}
