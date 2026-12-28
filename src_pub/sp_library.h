/*
 * sp_library.h - SamplePanzer library index and asynchronous preset loader.
 *
 * OWNER : lot L1. API v1.1 (v1.1: cache_dir argument of sp_library_open).
 *
 * One sp_library_t per plugin instance. sp_library_open() starts a loader
 * thread that
 *   1. indexes the library root (recursive, depth <= 6, <= 100000 entries):
 *      instruments (.sth with sibling .sti/.stw) and edit presets (.stip,
 *      linked to their instrument by the (+0x0a, +0x0e) id pair);
 *      .ikmp and .stv are recognised and skipped;
 *   2. prepares the delta codec table once per process (sp_delta_init);
 *      the cache file st_delta_cache.bin goes to cache_dir, else
 *      $TMPDIR/samplepanzer, else /tmp/samplepanzer, and NEVER inside the
 *      library root (rejected after realpath); if no folder is writable the
 *      table is learned without a cache (no error). The root is only read.
 *   3. serves load requests: reads .sth/.sti/.stw(/.stip), decodes all PCM
 *      into RAM, then publishes the preset as "current".
 * File reading, decoding and freeing happen ONLY in the loader thread.
 *
 * Thread rules
 *   - Control thread (set_param/get_param): open, close, request*, count,
 *     entry, category, status, rev. These take a short internal mutex,
 *     never block on file I/O.
 *   - Audio thread: sp_library_acquire() / sp_library_release() only.
 *     Both are lock-free and never free memory. A preset obtained by
 *     acquire stays valid and immutable until it is released.
 *
 * Entry order: sorted by category (parent folder) then by name.
 * Categories: at most SP_LIB_MAX_CATS; extra folders fall into the last one.
 */
#ifndef SP_LIBRARY_H
#define SP_LIBRARY_H

#include "sp_preset.h"

#include <stddef.h>
#include <stdint.h>

#define SP_LIB_MAX_DEPTH    6
#define SP_LIB_MAX_ENTRIES  100000
#define SP_LIB_MAX_CATS     32

enum {
    SP_ENTRY_INSTRUMENT = 0,   /* .sth                                     */
    SP_ENTRY_PRESET     = 1,   /* .stip                                    */
    SP_ENTRY_USER       = 2,   /* .pnz user preset (src_ui/ui_pnz.h): its
                                  sth_path is the source entry's path     */
    SP_ENTRY_FMT        = 3    /* .sfz, or one preset of a .sf2: path
                                  "file.sf2#<preset index>", id = bank and
                                  program (src_fmt)                       */
};

typedef struct {
    int      kind;                     /* SP_ENTRY_*                         */
    int      missing;                  /* .stip whose instrument is absent   */
    int      category;                 /* index for sp_library_category()    */
    uint32_t id[2];                    /* instrument id pair                 */
    char     name[SP_NAME_MAX];        /* file name without extension        */
    char     path[SP_PATH_MAX];        /* .sth or .stip                      */
    char     sth_path[SP_PATH_MAX];    /* instrument .sth ("" when missing)  */
} sp_lib_entry_t;

typedef struct sp_library sp_library_t;

/* Opens the library rooted at root and starts the loader thread. NULL root
 * = empty library. cache_dir (may be NULL) = folder for the codec cache,
 * created if missing, ignored when inside root. Returns NULL only on OOM. */
sp_library_t *sp_library_open(const char *root, const char *cache_dir);
/* Same, with a preset list file so that a new instance does not walk the
 * library again: "<cache_dir>/samplepanzer-list-<FNV-1a of root>.txt".
 * list = 1: the list is read when it exists for this root, else the root
 * is walked and the list written; list = 2: the root is always walked and
 * the list rewritten (RESCAN, a newly chosen folder); list = 3: the list
 * gives everything but the user bank "<root>/User", which alone is walked
 * again, then the list is rewritten (IMPORT, SAVE; a full walk when there
 * is no list). An empty index is
 * neither written nor used; a name holding a TAB or a line break leaves the
 * list unwritten. Files added or removed outside the plugin show only after
 * a walk. list = 0 is sp_library_open. */
sp_library_t *sp_library_open_list(const char *root, const char *cache_dir, int list);
/* Hook run in the loader thread on every preset that loaded, before it is
 * published: it may allocate and attach data (sp_preset_t.voice_data, freed
 * with the preset). Set it before the first request. fn NULL = none. */
void sp_library_set_prepare(sp_library_t *lib, void (*fn)(void *ctx, sp_preset_t *p), void *ctx);
/* Stops the thread and frees every preset (no reference may remain). */
void sp_library_close(sp_library_t *lib);

/* "file.sf2#n": file part into out, returns n; a .sfz or .st3i: returns -1
 * (out = path); -2 when the path is not an SF2/SFZ/ST3 sound. */
int  sp_library_fmt_file(const char *path, char *out, size_t len);

/* 1 once the index scan and the codec table are ready. */
int  sp_library_scan_done(sp_library_t *lib);
/* share of the folder walk done, 0..99 (0 with a list file) */
int  sp_library_scan_pct(sp_library_t *lib);
int  sp_library_count(sp_library_t *lib);
/* Copies entry i; 0 on success, -1 out of range or scan not done. */
int  sp_library_entry(sp_library_t *lib, int i, sp_lib_entry_t *out);
int  sp_library_ncategories(sp_library_t *lib);
/* Copies the category name; 0 on success. */
int  sp_library_category(sp_library_t *lib, int c, char *buf, size_t n);
/* First entry index of category c, -1 when none. */
int  sp_library_category_first(sp_library_t *lib, int c);

/* Asynchronous load of entry i (queued until the scan is done; a newer
 * request replaces a pending one). Returns a request number > 0. */
unsigned sp_library_request(sp_library_t *lib, int i);
/* Same for a file outside the index (.sth or .stip); its .sti/.stw may
 * teach new delta codes (sp_delta_learn_preset + sp_delta_commit). */
unsigned sp_library_request_path(sp_library_t *lib, const char *path);
/* 1 when the last request has finished (READY or FAILED). */
int  sp_library_ready(sp_library_t *lib);
/* Entry index of the current preset (-1 = none / external file). */
int  sp_library_current_entry(sp_library_t *lib);

/* Audio thread: current preset with one more reference, or NULL. */
sp_preset_t *sp_library_acquire(sp_library_t *lib);
void sp_library_release(sp_library_t *lib, sp_preset_t *p);

/* Short status line: "loading...", "<n> sounds | codec table: ...", or
 * the error of the last load. */
void sp_library_status(sp_library_t *lib, char *buf, size_t n);
/* share of the samples of the SF2 / SFZ / ST3 sound being loaded, 1..100; 0 otherwise */
int sp_library_load_pct(sp_library_t *lib);
/* Changes whenever the index, the current preset or the status change. */
unsigned sp_library_rev(sp_library_t *lib);

#endif /* SP_LIBRARY_H */
