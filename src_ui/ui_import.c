/* ui_import.c - import of .sf2 / .sfz into the user bank, see ui_import.h.
 * Design of the port. */
#include "ui_import.h"
#include "ui_pnz.h"
#include "fmt_region.h"

#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>

#ifdef _WIN32
#define realpath(p, r) _fullpath((r), (p), UI_PNZ_PATH)
#endif

#define IMP_PATH UI_PNZ_PATH
#define IMP_DEPTH 8
#define IMP_MAXFILES 4096
#define IMP_SOURCES UI_PNZ_DIR "/Sources"

typedef struct {
    char **v;
    int n, cap;
} strlist_t;

static int list_add(strlist_t *l, const char *s)
{
    char *c;
    int i;
    for (i = 0; i < l->n; i++)
        if (!strcmp(l->v[i], s)) return 0;
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 32;
        char **v = realloc(l->v, (size_t)cap * sizeof *v);
        if (!v) return -1;
        l->v = v;
        l->cap = cap;
    }
    if ((c = malloc(strlen(s) + 1)) == NULL) return -1;
    strcpy(c, s);
    l->v[l->n++] = c;
    return 0;
}

static void list_free(strlist_t *l)
{
    int i;
    for (i = 0; i < l->n; i++) free(l->v[i]);
    free(l->v);
    memset(l, 0, sizeof *l);
}

static int stopped(const ui_import_t *r)
{
    return r->quit && *r->quit;
}

static int has_ext(const char *p, const char *ext)
{
    size_t n = strlen(p), e = strlen(ext);
    return n > e && !strcasecmp(p + n - e, ext);
}

static const char *file_part(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

/* file name without its extension */
static void stem_of(const char *p, char *out, size_t n)
{
    const char *f = file_part(p), *d = strrchr(f, '.');
    snprintf(out, n, "%.*s", (int)(d && d > f ? d - f : (int)strlen(f)), f);
}

static int is_dir(const char *p)
{
    struct stat st;
    return !stat(p, &st) && S_ISDIR(st.st_mode);
}

static long long size_of(const char *p)
{
    struct stat st;
    return stat(p, &st) || !S_ISREG(st.st_mode) ? -1 : (long long)st.st_size;
}

/* p inside folder d (both real paths): pointer to the part after "d/" */
static const char *inside(const char *p, const char *d)
{
    size_t n = strlen(d);
    if (n == 1 && d[0] == '/') return p[0] == '/' ? p + 1 : NULL;
    return !strncmp(p, d, n) && p[n] == '/' ? p + n + 1 : NULL;
}

static void say(ui_import_t *r, const char *text)
{
    if (r->progress) r->progress(r->ctx, text);
}

/* ---- type of a sound --------------------------------------------------- */

static const struct {
    const char *word;
    const char *cat;
} cat_words[] = {
    /* winds first: "bassoon" is not a bass, "sax horn" not brass */
    {"flute", "Winds"}, {"sax", "Winds"}, {"clarinet", "Winds"}, {"oboe", "Winds"},
    {"bassoon", "Winds"}, {"piccolo", "Winds"}, {"recorder", "Winds"}, {"pan pipe", "Winds"},
    {"harmonica", "Winds"}, {"wind", "Winds"},
    {"piano", "Piano"}, {"pno", "Piano"}, {"rhodes", "Piano"}, {"wurli", "Piano"},
    {"clav", "Piano"}, {"harpsi", "Piano"},
    {"organ", "Organ"}, {"accordion", "Organ"},
    {"guitar", "Guitar"}, {"gtr", "Guitar"},
    {"bass", "Bass"},
    {"string", "Strings"}, {"violin", "Strings"}, {"viola", "Strings"}, {"cello", "Strings"},
    {"harp", "Strings"}, {"fiddle", "Strings"},
    {"brass", "Brass"}, {"trumpet", "Brass"}, {"trombone", "Brass"}, {"horn", "Brass"},
    {"tuba", "Brass"}, {"cornet", "Brass"},
    {"synth", "Synth"}, {"pad", "Synth"}, {"lead", "Synth"},
    {"drum", "Drums"}, {"kit", "Drums"},
    {"perc", "Percussion"}, {"marimba", "Percussion"}, {"vibra", "Percussion"},
    {"xylo", "Percussion"}, {"bell", "Percussion"}, {"glock", "Percussion"},
    {"timpani", "Percussion"}, {"celesta", "Percussion"},
    {"choir", "Vocals"}, {"vox", "Vocals"}, {"voice", "Vocals"}, {"vocal", "Vocals"},
    {"sitar", "Ethnic"}, {"koto", "Ethnic"}, {"shamisen", "Ethnic"}, {"kalimba", "Ethnic"},
    {"bagpipe", "Ethnic"}, {"shakuhachi", "Ethnic"}, {"banjo", "Ethnic"},
    {"loop", "Loop"},
    {"orch", "Orchestra"},
};

/* GM families (program / 8) */
static const char *const gm_family[16] = {
    "Piano", "Percussion", "Organ", "Guitar", "Bass", "Strings", "Strings", "Brass",
    "Winds", "Winds", "Synth", "Synth", "Synth", "Ethnic", "Percussion", "Other",
};

static int cat_of(const char *name)
{
    int i;
    for (i = 0; i < UI_PNZ_NCAT; i++)
        if (!strcmp(ui_pnz_cats[i], name)) return i;
    return UI_PNZ_NCAT - 1;
}

static int has_word(const char *s, const char *w)
{
    size_t n = strlen(w);
    for (; *s; s++)
        if (!strncasecmp(s, w, n)) return 1;
    return 0;
}

int ui_import_guess_cat(const char *name, int bank, int program, int gm, const char *path)
{
    char t[IMP_PATH];
    size_t i;
    char *s;
    if (bank == 128) return cat_of("Drums");
    if (gm && bank >= 0 && program >= 0 && program < 128) return cat_of(gm_family[program / 8]);
    for (i = 0; name && i < sizeof cat_words / sizeof cat_words[0]; i++)
        if (has_word(name, cat_words[i].word)) return cat_of(cat_words[i].cat);
    /* folders, from the file up */
    snprintf(t, sizeof t, "%s", path ? path : "");
    while ((s = strrchr(t, '/')) != NULL) {
        int c;
        *s = 0;
        c = ui_pnz_cat_index(file_part(t));
        if (c != UI_PNZ_NCAT - 1) return c;
    }
    return UI_PNZ_NCAT - 1;
}

/* ---- copies ------------------------------------------------------------ */

/* copies src to dst through dst.tmp; 0 ok */
static int copy_file(ui_import_t *r, const char *src, const char *dst)
{
    char tmp[IMP_PATH + 8];
    char *buf;
    FILE *in, *out;
    size_t got;
    int ok = 1;
    if (snprintf(tmp, sizeof tmp, "%s.tmp", dst) >= (int)sizeof tmp) return -1;
    if (ui_pnz_make_dirs(dst)) return -1;
    if ((buf = malloc(65536)) == NULL) return -1;
    if ((in = fopen(src, "rb")) == NULL) {
        free(buf);
        return -1;
    }
    if ((out = fopen(tmp, "wb")) == NULL) {
        fclose(in);
        free(buf);
        return -1;
    }
    while (ok && (got = fread(buf, 1, 65536, in)) > 0) {
        if (stopped(r) || fwrite(buf, 1, got, out) != got) ok = 0;
    }
    if (ferror(in)) ok = 0;
    fclose(in);
    free(buf);
    if (fclose(out) != 0) ok = 0;
    if (!ok || rename(tmp, dst) != 0) {
        remove(tmp);
        return -1;
    }
    r->copied++;
    return 0;
}

/* #include files of a .sfz (text scan, paths from the folder of the top
 * file, as fmt_sfz does; names using $defines are not followed) */
static void sfz_includes(const char *file, const char *dir, strlist_t *out, int depth)
{
    FILE *f;
    char line[2048];
    if (depth > 8 || (f = fopen(file, "rb")) == NULL) return;
    while (fgets(line, sizeof line, f)) {
        char *s = strstr(line, "#include"), *e, name[IMP_PATH], path[IMP_PATH], real[PATH_MAX];
        if (!s) continue;
        s += 8;
        while (*s == ' ' || *s == '\t') s++;
        if (*s == '"') s++;
        for (e = s; *e && *e != '"' && *e != '\n' && *e != '\r'; e++) ;
        snprintf(name, sizeof name, "%.*s", (int)(e - s), s);
        if (!name[0] || strchr(name, '$')) continue;
        for (e = name; *e; e++)
            if (*e == '\\') *e = '/';
        snprintf(path, sizeof path, "%s%s", name[0] == '/' ? "" : dir, name);
        if (!realpath(path, real) || size_of(real) < 0) continue;
        {
            int i, had = 0;
            for (i = 0; i < out->n && !had; i++) had = !strcmp(out->v[i], real);
            if (!had && list_add(out, real) == 0) sfz_includes(real, dir, out, depth + 1);
        }
    }
    fclose(f);
}

/* longest folder shared by every path of l */
static void common_dir(const strlist_t *l, char *out, size_t n)
{
    int i;
    char *s;
    snprintf(out, n, "%s", l->v[0]);
    if ((s = strrchr(out, '/')) != NULL) *s = 0;
    for (i = 1; i < l->n; i++)
        while (!inside(l->v[i], out[0] ? out : "/")) {
            if ((s = strrchr(out, '/')) == NULL) {
                out[0] = 0;
                break;
            }
            *s = 0;
        }
    if (!out[0]) snprintf(out, n, "/");
}

/* Copies a file from outside the library to <root>/User/Sources/<stem>[ k]/.
 * rel_out = path of the copy of src relative to root. 0 ok. */
static int copy_source(ui_import_t *r, const char *root, const char *src, char *rel_out, size_t n)
{
    strlist_t files = {0};
    char base[IMP_PATH], raw[UI_PNZ_NAME], stem[UI_PNZ_NAME], dir[UI_PNZ_NAME + 8];
    int i, k, rc = -1;
    if (list_add(&files, src)) return -1;
    if (has_ext(src, ".sfz")) {
        fmt_inst_t in;
        char sdir[IMP_PATH], real[PATH_MAX];
        snprintf(sdir, sizeof sdir, "%.*s", (int)(file_part(src) - src), src);
        sfz_includes(src, sdir, &files, 0);
        fmt_inst_init(&in);
        if (fmt_sfz_load(&in, src) == FMT_OK)
            for (i = 0; i < in.nsmp; i++)
                if (in.smp[i].path && realpath(in.smp[i].path, real) && size_of(real) >= 0)
                    list_add(&files, real);
        fmt_inst_free(&in);
    }
    common_dir(&files, base, sizeof base);
    stem_of(src, raw, sizeof raw);
    ui_pnz_sanitize(raw, stem, sizeof stem);
    for (k = 1; k <= 9 && rc < 0; k++) {
        char dst[IMP_PATH];
        const char *rel = inside(src, base);
        long long sz;
        if (k == 1)
            snprintf(dir, sizeof dir, "%s", stem);
        else
            snprintf(dir, sizeof dir, "%s %c", stem, '0' + k);   /* k <= 9 */
        if (!rel || snprintf(dst, sizeof dst, "%s/%s/%s/%s", root, IMP_SOURCES, dir, rel) >= (int)sizeof dst)
            break;
        sz = size_of(dst);
        if (sz >= 0 && sz != size_of(src)) continue;   /* another file of the same name */
        rc = 0;
        for (i = 0; i < files.n && rc == 0 && !stopped(r); i++) {
            const char *fr = inside(files.v[i], base);
            if (!fr || snprintf(dst, sizeof dst, "%s/%s/%s/%s", root, IMP_SOURCES, dir, fr) >= (int)sizeof dst)
                continue;
            if (size_of(dst) == size_of(files.v[i])) continue;
            if (copy_file(r, files.v[i], dst) && i == 0) rc = -1;   /* a missing sample is not fatal */
        }
        if (stopped(r)) rc = -1;
        if (rc == 0 && snprintf(rel_out, n, "%s/%s/%s", IMP_SOURCES, dir, rel) >= (int)n) rc = -1;
        if (rc) break;
    }
    list_free(&files);
    return rc;
}

/* ---- one sound -> one .pnz --------------------------------------------- */

static void add_pnz(ui_import_t *r, const char *root, const char *name, int cat, const char *src_path,
                    long long size)
{
    ui_pnz_head_t h, o;
    char path[IMP_PATH + 64];
    int k;
    memset(&h, 0, sizeof h);
    snprintf(h.category, sizeof h.category, "%s", ui_pnz_cats[cat]);
    snprintf(h.src_path, sizeof h.src_path, "%s", src_path);
    h.src_size = size;
    for (k = 1; k <= 99; k++) {
        int w;
        if (k == 1)
            snprintf(h.name, sizeof h.name, "%s", name);
        else
            snprintf(h.name, sizeof h.name, "%.40s %u", name, (unsigned)k % 100u);
        w = ui_pnz_write(root, &h, "", 0, path, sizeof path);
        if (w == 0) {
            r->added++;
            return;
        }
        if (w < 0) break;
        if (!ui_pnz_read(path, &o, NULL) && !strcmp(o.src_path, h.src_path)) {
            r->existed++;
            return;
        }
    }
    r->failed++;
}

/* SF2 preset names: 20 characters, may end with spaces or junk */
static void clean_name(const char *in, char *out, size_t n)
{
    size_t o = 0;
    for (; *in && o + 1 < n; in++)
        out[o++] = (unsigned char)*in < 0x20 || (unsigned char)*in > 0x7e ? ' ' : *in;
    while (o && out[o - 1] == ' ') o--;
    out[o] = 0;
}

static void import_file(ui_import_t *r, const char *root, const char *file)
{
    char rel[IMP_PATH], name[UI_PNZ_NAME];
    const char *in_root = inside(file, root);
    long long size = size_of(file);
    if (in_root)
        snprintf(rel, sizeof rel, "%s", in_root);
    else if (copy_source(r, root, file, rel, sizeof rel)) {
        r->failed++;
        return;
    }
    if (has_ext(file, ".sf2")) {
        fmt_sf2_preset_t *pr = NULL;
        int n = 0, i, gm = 0, seen[128] = {0};
        if (fmt_sf2_presets(file, &pr, &n) != FMT_OK || n <= 0) {
            free(pr);
            r->failed++;
            return;
        }
        for (i = 0; i < n; i++)
            if (pr[i].bank == 0 && pr[i].program >= 0 && pr[i].program < 128 && !seen[pr[i].program]) {
                seen[pr[i].program] = 1;
                gm++;
            }
        gm = gm >= 16;
        for (i = 0; i < n && !stopped(r); i++) {
            char sp[IMP_PATH + 16];
            clean_name(pr[i].name, name, sizeof name);
            if (!name[0]) snprintf(name, sizeof name, "Preset %d-%03d", pr[i].bank, pr[i].program + 1);
            snprintf(sp, sizeof sp, "%s#%d", rel, pr[i].index);
            r->sounds++;
            add_pnz(r, root, name,
                    ui_import_guess_cat(name, pr[i].bank, pr[i].program, gm, file), sp, size);
        }
        free(pr);
    } else {
        stem_of(file, name, sizeof name);
        r->sounds++;
        add_pnz(r, root, name, ui_import_guess_cat(name, -1, -1, 0, file), rel, size);
    }
}

/* ---- search ------------------------------------------------------------ */

static void find_files(ui_import_t *r, const char *dir, const char *skip, strlist_t *out, int depth)
{
    DIR *d;
    struct dirent *e;
    if (depth > IMP_DEPTH || out->n >= IMP_MAXFILES || (d = opendir(dir)) == NULL) return;
    while ((e = readdir(d)) != NULL && out->n < IMP_MAXFILES && !stopped(r)) {
        char p[IMP_PATH];
        if (e->d_name[0] == '.') continue;
        if (snprintf(p, sizeof p, "%s/%s", dir, e->d_name) >= (int)sizeof p) continue;
        if (is_dir(p)) {
            if (strcmp(p, skip)) find_files(r, p, skip, out, depth + 1);
        } else if (has_ext(p, ".sf2") || has_ext(p, ".sfz"))
            list_add(out, p);
    }
    closedir(d);
}

static int cmp_str(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

int ui_import_run(ui_import_t *r, const char *root, const char *src)
{
    char rr[PATH_MAX], sr[PATH_MAX], skip[PATH_MAX + 16], text[160];
    strlist_t files = {0};
    int i;
    r->files = r->sounds = r->added = r->existed = r->failed = r->copied = 0;
    r->msg[0] = 0;
    if (!root || !*root || !realpath(root, rr) || !is_dir(rr)) {
        snprintf(r->msg, sizeof r->msg, "import: library folder not found");
        return -1;
    }
    if (!src || !*src || !realpath(src, sr)) {
        snprintf(r->msg, sizeof r->msg, "import: source not found");
        return -1;
    }
    snprintf(skip, sizeof skip, "%s/%s", rr, IMP_SOURCES);
    say(r, "IMPORT: looking for files...");
    if (is_dir(sr))
        find_files(r, sr, skip, &files, 0);
    else if (has_ext(sr, ".sf2") || has_ext(sr, ".sfz"))
        list_add(&files, sr);
    if (files.n == 0) {
        list_free(&files);
        snprintf(r->msg, sizeof r->msg, "import: no .sf2 / .sfz file");
        return -1;
    }
    qsort(files.v, (size_t)files.n, sizeof *files.v, cmp_str);
    r->files = files.n;
    for (i = 0; i < files.n && !stopped(r); i++) {
        char real[PATH_MAX];
        snprintf(text, sizeof text, "IMPORT %d/%d: %.120s", i + 1, files.n, file_part(files.v[i]));
        say(r, text);
        if (!realpath(files.v[i], real)) {
            r->failed++;
            continue;
        }
        import_file(r, rr, real);
    }
    list_free(&files);
    snprintf(r->msg, sizeof r->msg, "import%s: %d sounds added, %d already there, %d failed (%d files, %d copied)",
             stopped(r) ? " stopped" : "", r->added, r->existed, r->failed, r->files, r->copied);
    return 0;
}
