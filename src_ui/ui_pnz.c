/* ui_pnz.c - user presets (.pnz), see ui_pnz.h. Design of the port. */
#include "ui_pnz.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>

#ifdef _WIN32
#include <direct.h>
#define mkdir_one(p) _mkdir(p)
#else
#define mkdir_one(p) mkdir((p), 0777)
#endif

const char *const ui_pnz_cats[UI_PNZ_NCAT] = {
    "Bass", "Brass", "Drums", "Ethnic", "Guitar", "Loop", "Orchestra", "Organ",
    "Percussion", "Piano", "Strings", "Synth", "Vocals", "Winds", "Other"
};

int ui_pnz_cat_index(const char *name)
{
    static const struct { const char *alias; int cat; } al[] = {
        {"Loops", 5}, {"Vocal", 12}, {"Voices", 12}, {"Voice", 12}, {"Wind", 13},
        {"Woodwinds", 13}, {"Synths", 11}, {"Pianos", 9}, {"Organs", 7},
        {"Guitars", 4}, {"String", 10}, {"Drum", 2}
    };
    int i;
    if (!name || !*name) return UI_PNZ_NCAT - 1;
    for (i = 0; i < UI_PNZ_NCAT; i++)
        if (!strcasecmp(name, ui_pnz_cats[i])) return i;
    for (i = 0; i < (int)(sizeof al / sizeof al[0]); i++)
        if (!strcasecmp(name, al[i].alias)) return al[i].cat;
    return UI_PNZ_NCAT - 1;
}

static int starts(const char *s, const char *p) { return !strncmp(s, p, strlen(p)); }
static int ends(const char *s, const char *p)
{
    size_t a = strlen(s), b = strlen(p);
    return a >= b && !strcmp(s + a - b, p);
}

int ui_pnz_keep_key(const char *k)
{
    static const char *const nav[] = {
        "sound", "cat", "grp", "bpage", "bank", "rescan", "reset_edits", "status",
        "version", "binfo", "ginfo", "bkinfo", "fx_info", "mod_info", "sync_info", "state"
    };
    int i;
    if (!k || !*k) return 0;
    for (i = 0; i < (int)(sizeof nav / sizeof nav[0]); i++)
        if (!strcmp(k, nav[i])) return 0;
    if (starts(k, "lib_") || starts(k, "save_") || starts(k, "kb_") || starts(k, "setup_"))
        return 0;
    if (ends(k, "_prev") || ends(k, "_next") || strstr(k, "_tsel_")) return 0;
    return 1;
}

void ui_pnz_sanitize(const char *in, char *out, size_t n)
{
    size_t i, o = 0;
    if (!n) return;
    while (in && (*in == ' ' || *in == '.')) in++;
    for (i = 0; in && in[i] && o + 1 < n; i++) {
        unsigned char c = (unsigned char)in[i];
        out[o++] = (c < 0x20 || c == 0x7f || strchr("/\\:*?\"<>|", c)) ? '_' : (char)c;
    }
    while (o && (out[o - 1] == ' ' || out[o - 1] == '.')) o--;
    out[o] = 0;
    if (!o) snprintf(out, n, "%s", "User");
}

int ui_pnz_path(const char *root, const char *category, const char *name, char *out, size_t n)
{
    char c[UI_PNZ_NAME], f[UI_PNZ_NAME];
    int w;
    ui_pnz_sanitize(category && *category ? category : "Other", c, sizeof c);
    ui_pnz_sanitize(name, f, sizeof f);
    w = snprintf(out, n, "%s/%s/%s/%s%s", root, UI_PNZ_DIR, c, f, UI_PNZ_EXT);
    return w < 0 || (size_t)w >= n ? -1 : 0;
}

/* mkdir -p of the folder part of path */
static int make_dirs(const char *path)
{
    char t[UI_PNZ_PATH + 64];
    char *p;
    struct stat st;
    if (snprintf(t, sizeof t, "%s", path) >= (int)sizeof t) return -1;
    p = strrchr(t, '/');
    if (!p) return 0;
    *p = 0;
    if (!stat(t, &st)) return S_ISDIR(st.st_mode) ? 0 : -1;
    for (p = t + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        (void)mkdir_one(t);              /* existing or not creatable: checked at the end */
        *p = '/';
    }
    (void)mkdir_one(t);
    return !stat(t, &st) && S_ISDIR(st.st_mode) ? 0 : -1;
}

int ui_pnz_make_dirs(const char *path)
{
    return make_dirs(path);
}

long long ui_pnz_file_size(const char *path)
{
    char t[UI_PNZ_PATH + 64];
    const char *h;
    struct stat st;
    size_t l;
    if (!path) return -1;
    h = strrchr(path, '#');
    l = h ? (size_t)(h - path) : strlen(path);
    if (h && (l < 4 || strncasecmp(h - 4, ".sf2", 4) || strchr(h, '/'))) l = strlen(path);
    if (l >= sizeof t) return -1;
    memcpy(t, path, l);
    t[l] = 0;
    return stat(t, &st) ? -1 : (long long)st.st_size;
}

/* a header value: one line, no control characters */
static void clean_line(const char *in, char *out, size_t n)
{
    size_t o = 0;
    for (; in && *in && o + 1 < n; in++)
        out[o++] = ((unsigned char)*in < 0x20) ? ' ' : *in;
    out[o] = 0;
}

int ui_pnz_write(const char *root, const ui_pnz_head_t *h, const char *state, int overwrite,
                 char *out, size_t n)
{
    char path[UI_PNZ_PATH + 64], tmp[UI_PNZ_PATH + 72], v[UI_PNZ_PATH];
    struct stat st;
    FILE *f;
    const char *l;
    int ok;
    if (!root || !*root || !h || !state) return -1;
    if (ui_pnz_path(root, h->category, h->name, path, sizeof path)) return -1;
    if (!overwrite && !stat(path, &st)) {
        if (out && n) snprintf(out, n, "%s", path);
        return 1;
    }
    if (make_dirs(path)) return -1;
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    f = fopen(tmp, "wb");
    if (!f) return -1;
    ok = fprintf(f, "%s\n", UI_PNZ_MAGIC) > 0;
    clean_line(h->name, v, sizeof v);
    ok = ok && fprintf(f, "name=%s\n", v) > 0;
    clean_line(h->category, v, sizeof v);
    ok = ok && fprintf(f, "category=%s\n", v) > 0;
    clean_line(h->src_path, v, sizeof v);
    ok = ok && fprintf(f, "src_path=%s\n", v) > 0;
    ok = ok && fprintf(f, "src_size=%lld\n", h->src_size) > 0;
    for (l = state; ok && *l;) {
        const char *nl = strchr(l, '\n'), *eq = strchr(l, '=');
        size_t len = nl ? (size_t)(nl - l) : strlen(l);
        if (*l == ';') break;                      /* ";path=...;lib=..." tail */
        if (eq && eq < l + len && (size_t)(eq - l) < 64) {
            char key[64];
            memcpy(key, l, (size_t)(eq - l));
            key[eq - l] = 0;
            if (ui_pnz_keep_key(key) && strcmp(key, "name") && strcmp(key, "category") &&
                strcmp(key, "src_path") && strcmp(key, "src_size"))
                ok = fwrite(l, 1, len, f) == len && fputc('\n', f) != EOF;
        }
        l += len;
        if (*l == '\n') l++;
    }
    if (fclose(f) != 0) ok = 0;
    if (!ok) {
        remove(tmp);
        return -1;
    }
#ifdef _WIN32
    remove(path);                                  /* host tests only */
#endif
    if (rename(tmp, path) != 0) {
        remove(tmp);
        return -1;
    }
    if (out && n) snprintf(out, n, "%s", path);
    return 0;
}

int ui_pnz_read(const char *path, ui_pnz_head_t *h, char **body)
{
    FILE *f;
    long sz;
    char *t, *l, *b;
    size_t nb = 0;
    if (body) *body = NULL;
    memset(h, 0, sizeof *h);
    h->src_size = -1;
    f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) || (sz = ftell(f)) < (long)strlen(UI_PNZ_MAGIC) || sz > (1L << 20) ||
        fseek(f, 0, SEEK_SET)) {
        fclose(f);
        return -1;
    }
    t = malloc((size_t)sz + 1);
    b = body ? malloc((size_t)sz + 1) : NULL;
    if (!t || (body && !b) || fread(t, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f);
        free(t);
        free(b);
        return -1;
    }
    fclose(f);
    t[sz] = 0;
    if (strncmp(t, UI_PNZ_MAGIC, strlen(UI_PNZ_MAGIC)) ||
        (t[strlen(UI_PNZ_MAGIC)] != '\n' && t[strlen(UI_PNZ_MAGIC)] != '\r')) {
        free(t);
        free(b);
        return -1;
    }
    for (l = strchr(t, '\n'); l && *++l;) {
        char *nl = strchr(l, '\n'), *eq;
        if (nl) *nl = 0;
        if (nl > l && nl[-1] == '\r') nl[-1] = 0;
        eq = strchr(l, '=');
        if (eq) {
            *eq = 0;
            if (!strcmp(l, "name")) snprintf(h->name, sizeof h->name, "%s", eq + 1);
            else if (!strcmp(l, "category")) snprintf(h->category, sizeof h->category, "%s", eq + 1);
            else if (!strcmp(l, "src_path")) snprintf(h->src_path, sizeof h->src_path, "%s", eq + 1);
            else if (!strcmp(l, "src_size")) h->src_size = strtoll(eq + 1, NULL, 10);
            else if (b && ui_pnz_keep_key(l))
                nb += (size_t)sprintf(b + nb, "%s=%s\n", l, eq + 1);
        }
        if (!nl) break;
        l = nl;
    }
    free(t);
    if (b) {
        b[nb] = 0;
        *body = b;
    }
    return 0;
}

/* ---- SAVE page -------------------------------------------------------- */

void ui_save_init(ui_save_t *v)
{
    memset(v, 0, sizeof *v);
    memset(v->name, ' ', UI_SAVE_LEN);
    v->cat = UI_PNZ_NCAT - 1;
}

static void set_name(ui_save_t *v, const char *name)
{
    size_t i;
    memset(v->name, ' ', UI_SAVE_LEN);
    v->name[UI_SAVE_LEN] = 0;
    for (i = 0; name && name[i] && i < UI_SAVE_LEN; i++)
        v->name[i] = ((unsigned char)name[i] < 0x20 || (unsigned char)name[i] > 0x7e) ? '_' : name[i];
}

void ui_save_prefill(ui_save_t *v, const char *name, const char *category, const char *path)
{
    char t[UI_PNZ_PATH];
    char *e;
    set_name(v, name);
    v->cpos = 0;
    v->armed = 0;
    v->msg[0] = 0;
    v->cat = UI_PNZ_NCAT - 1;
    if (category && *category) {
        v->cat = ui_pnz_cat_index(category);
        return;
    }
    snprintf(t, sizeof t, "%s", path ? path : "");
    while ((e = strrchr(t, '/')) != NULL) {       /* folders from the file up */
        int c;
        *e = 0;
        e = strrchr(t, '/');
        c = ui_pnz_cat_index(e ? e + 1 : t);
        if (c != UI_PNZ_NCAT - 1) {
            v->cat = c;
            return;
        }
    }
}

static void save_type(ui_save_t *v, char c)
{
    int p = v->cpos;
    memmove(v->name + p + 1, v->name + p, (size_t)(UI_SAVE_LEN - 1 - p));
    v->name[p] = c;
    if (p < UI_SAVE_LEN - 1) v->cpos = p + 1;
}

static const struct { const char *k; char c; } kb_punct[] = {
    {"minus", '-'}, {"dot", '.'}, {"plus", '+'}, {"under", '_'}, {"apos", '\''}, {"excl", '!'},
    {"amp", '&'}, {"paren_l", '('}, {"paren_r", ')'}, {"hash", '#'}
};

int ui_save_set(ui_save_t *v, const char *key, float f, int *do_save)
{
    int r = (int)(f + (f < 0 ? -0.5f : 0.5f));
    *do_save = 0;
    if (!strncmp(key, "kb_", 3)) {
        const char *k = key + 3;
        size_t i;
        if (f <= 0.5f) return 1;
        if (k[0] && !k[1] && ((k[0] >= 'A' && k[0] <= 'Z') || (k[0] >= '0' && k[0] <= '9')))
            save_type(v, v->lower && k[0] >= 'A' ? (char)(k[0] + 32) : k[0]);
        else if (!strcmp(k, "space")) save_type(v, ' ');
        else if (!strcmp(k, "left")) { if (v->cpos > 0) v->cpos--; }
        else if (!strcmp(k, "right")) { if (v->cpos < UI_SAVE_LEN - 1) v->cpos++; }
        else if (!strcmp(k, "back")) {
            int p = v->cpos;
            if (p > 0) {
                memmove(v->name + p - 1, v->name + p, (size_t)(UI_SAVE_LEN - p));
                v->name[UI_SAVE_LEN - 1] = ' ';
                v->cpos = p - 1;
            }
        } else if (!strcmp(k, "clear")) {
            set_name(v, "");
            v->cpos = 0;
        } else {
            for (i = 0; i < sizeof kb_punct / sizeof kb_punct[0]; i++)
                if (!strcmp(k, kb_punct[i].k)) { save_type(v, kb_punct[i].c); break; }
        }
    } else if (!strcmp(key, "save_cat")) {
        v->cat = r < 0 ? 0 : r >= UI_PNZ_NCAT ? UI_PNZ_NCAT - 1 : r;
    } else if (!strcmp(key, "save_cpos")) {
        v->cpos = r < 0 ? 0 : r >= UI_SAVE_LEN ? UI_SAVE_LEN - 1 : r;
        return 1;                                   /* moving the cursor keeps a pending replace */
    } else if (!strncmp(key, "save_ch_", 8)) {
        return 1;                                   /* letters shown one by one: read only */
    } else if (!strcmp(key, "save_char")) {
        v->name[v->cpos] = (char)(32 + (r < 0 ? 0 : r > 94 ? 94 : r));
    } else if (!strcmp(key, "save_lower")) {
        v->lower = f > 0.5f;
        return 1;
    } else if (!strcmp(key, "save_do")) {
        if (f > 0.5f) *do_save = 1;
        return 1;
    } else
        return 0;
    v->armed = 0;                                   /* name or type changed */
    v->msg[0] = 0;
    return 1;
}

static void trimmed(const ui_save_t *v, char *out, size_t n)
{
    size_t k = UI_SAVE_LEN;
    while (k && v->name[k - 1] == ' ') k--;
    if (k >= n) k = n - 1;
    memcpy(out, v->name, k);
    out[k] = 0;
}

int ui_save_get(const ui_save_t *v, const char *key, const char *src, char *buf, int len)
{
    int c = v->cpos;
    if (len <= 0) return -1;
    if (!strncmp(key, "kb_", 3) || !strcmp(key, "save_do")) return snprintf(buf, (size_t)len, "0");
    if (!strcmp(key, "save_cat")) return snprintf(buf, (size_t)len, "%d", v->cat);
    if (!strcmp(key, "save_cat_display")) return snprintf(buf, (size_t)len, "%s", ui_pnz_cats[v->cat]);
    if (!strcmp(key, "save_cpos")) return snprintf(buf, (size_t)len, "%d", c);
    if (!strcmp(key, "save_cpos_display")) return snprintf(buf, (size_t)len, "%d / %d", c + 1, UI_SAVE_LEN);
    if (!strcmp(key, "save_char")) return snprintf(buf, (size_t)len, "%d", (unsigned char)v->name[c] - 32);
    if (!strcmp(key, "save_char_display"))
        return v->name[c] == ' ' ? snprintf(buf, (size_t)len, "space") : snprintf(buf, (size_t)len, "%c", v->name[c]);
    if (!strcmp(key, "save_lower")) return snprintf(buf, (size_t)len, "%d", v->lower);
    if (!strncmp(key, "save_ch_", 8)) {             /* letter N of the name; "_on": the cursor is there */
        int i = atoi(key + 8) - 1;
        if (strstr(key + 8, "_on")) return snprintf(buf, (size_t)len, "%d", i == c);
        if (i < 0 || i >= UI_SAVE_LEN || v->name[i] == ' ') { buf[0] = 0; return 0; }
        return snprintf(buf, (size_t)len, "%c", v->name[i]);
    }
    if (!strcmp(key, "save_name"))
        return snprintf(buf, (size_t)len, "%.*s[%c]%s", c, v->name, v->name[c], v->name + c + 1);
    if (!strcmp(key, "save_info")) {
        char nm[UI_SAVE_LEN + 1], f[UI_PNZ_NAME];
        if (v->msg[0]) return snprintf(buf, (size_t)len, "%s", v->msg);
        if (!src || !*src) return snprintf(buf, (size_t)len, "no sound to save");
        trimmed(v, nm, sizeof nm);
        ui_pnz_sanitize(nm, f, sizeof f);
        return snprintf(buf, (size_t)len, "%s  ->  %s/%s/%s%s", src, UI_PNZ_DIR, ui_pnz_cats[v->cat], f,
                        UI_PNZ_EXT);
    }
    return -1;
}

int ui_save_do(ui_save_t *v, const char *root, const char *src_abs, const char *state, char *out,
               size_t n)
{
    ui_pnz_head_t h;
    size_t rl = root ? strlen(root) : 0;
    int r;
    if (!src_abs || !*src_abs) {
        snprintf(v->msg, sizeof v->msg, "no sound to save");
        return -1;
    }
    memset(&h, 0, sizeof h);
    trimmed(v, h.name, sizeof h.name);
    if (!h.name[0]) snprintf(h.name, sizeof h.name, "%s", "User");
    snprintf(h.category, sizeof h.category, "%s", ui_pnz_cats[v->cat]);
    /* relative to the root when inside it, else the absolute path */
    if (rl && !strncmp(src_abs, root, rl) && src_abs[rl] == '/')
        snprintf(h.src_path, sizeof h.src_path, "%s", src_abs + rl + 1);
    else
        snprintf(h.src_path, sizeof h.src_path, "%s", src_abs);
    h.src_size = ui_pnz_file_size(src_abs);
    r = ui_pnz_write(root, &h, state, v->armed, out, n);
    v->armed = 0;
    if (r == 1) {
        v->armed = 1;
        snprintf(v->msg, sizeof v->msg, "%s/%s/%s exists: SAVE again to replace", UI_PNZ_DIR,
                 h.category, h.name);
    } else if (r == 0)
        snprintf(v->msg, sizeof v->msg, "saved: %s/%s/%s%s", UI_PNZ_DIR, h.category, h.name, UI_PNZ_EXT);
    else
        snprintf(v->msg, sizeof v->msg, "save failed (read-only folder?)");
    return r;
}
