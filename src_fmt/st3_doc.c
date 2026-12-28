/* st3_doc.c - SampleTank 3 instrument reader: document, sample packs, zones.
 *
 * Everything read here is untrusted. Conventions used throughout:
 *  - numbers from the document go through get_int(), limited to +/-1e9, and any
 *    arithmetic on them is done on 64 bits;
 *  - no recursion, no work proportional to a number found in a file;
 *  - every growing array goes through grow(), which checks for overflow. */
#include "st3_doc.h"

#include <stdlib.h>
#include <string.h>

#define MAX_WAVE_ID   1000000
#define MAX_CTL       16
#define MAX_VALUES    32          /* values kept per controller type */
#define MAX_ZONES     262144      /* guards against articulation products */
#define MAX_WARNINGS  32
#define INT_LIMIT     1000000000
#define PACK_BLOCK    65536
#define MAX_ENTRY     (2 * ST3D_PATH)

/* ==== small helpers ======================================================= */

/* Makes room for 'need' items. 0 on failure, the old block staying valid. */
static int grow(void **p, size_t *cap, size_t need, size_t item)
{
    size_t c = *cap;
    void *q;
    if (need <= c) return 1;
    c = c < 16 ? 16 : c + c / 2;
    if (c < need) c = need;
    if (c > (size_t)-1 / 2 / item) return 0;
    if ((q = realloc(*p, c * item)) == NULL) return 0;
    *p = q;
    *cap = c;
    return 1;
}

static int is_space(int c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static int is_digit(int c)
{
    return c >= '0' && c <= '9';
}

/* Case and separator folding for names and paths (ASCII only, no locale). */
static int fold(int c)
{
    if (c >= 'A' && c <= 'Z') return c + 32;
    return c == '\\' ? '/' : c;
}

static int clampi(long long v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : (int)v;
}

typedef struct { const st3d_warn_t *w; int count; } warner_t;

/* "what: detail"; silent after MAX_WARNINGS messages */
static void warn(warner_t *w, const char *what, const char *detail)
{
    char msg[256];
    if (!w->w || !w->w->f || w->count > MAX_WARNINGS) return;
    if (w->count++ == MAX_WARNINGS) {
        w->w->f(w->w->ctx, "more warnings not shown");
        return;
    }
    if (detail) snprintf(msg, sizeof msg, "%s: %.180s", what, detail);
    else snprintf(msg, sizeof msg, "%s", what);
    w->w->f(w->w->ctx, msg);
}

/* ==== document ============================================================ */

typedef struct {
    uint32_t name, name_len;      /* in the text */
    uint32_t attr, attr_end;      /* attribute part of the tag */
    int32_t parent, child, next;  /* first child, next sibling */
} node_t;

struct st3d_doc {
    const char *text;
    node_t *nodes;
    int count;
    int root;
};

static int name_end(int c)
{
    return c == 0 || is_space(c) || c == '/' || c == '>' || c == '<' ||
           c == '=' || c == '"' || c == '\'';
}

static int name_is(const st3d_doc_t *d, int node, const char *name, size_t len)
{
    const node_t *n = &d->nodes[node];
    return n->name_len == len && memcmp(d->text + n->name, name, len) == 0;
}

/* Just after the next 'mark', NULL if there is none.
 * Not strstr: some versions measure the whole text on each call. */
static const char *after_mark(const char *p, const char *mark)
{
    size_t n = strlen(mark);
    for (; *p; p++) if (*p == *mark && strncmp(p, mark, n) == 0) return p + n;
    return NULL;
}

/* Skips "<!..." and "<?..."; p is at '<'. NULL when it does not end. */
static const char *skip_markup(const char *p)
{
    int depth = 0, quote = 0;
    if (strncmp(p, "<!--", 4) == 0)
        return after_mark(p + 4, "-->");
    if (strncmp(p, "<![CDATA[", 9) == 0)
        return after_mark(p + 9, "]]>");
    if (p[1] == '?')
        return after_mark(p + 2, "?>");
    for (p += 2; *p; p++) {                      /* <!DOCTYPE x [ ... ]> */
        if (quote) { if (*p == quote) quote = 0; }
        else if (*p == '"' || *p == '\'') quote = *p;
        else if (*p == '[') depth++;
        else if (*p == ']') depth--;
        else if (*p == '>' && depth <= 0) return p + 1;
    }
    return NULL;
}

static int find_root(const st3d_doc_t *d)
{
    int i, k;
    for (i = d->count ? 0 : -1; i >= 0; i = d->nodes[i].next) {
        if (name_is(d, i, "GlobalParameters", 16)) return i;
        if (name_is(d, i, "EditorFormatInfo", 16) &&
            (k = st3d_child(d, i, "GlobalParameters", -1)) >= 0) return k;
    }
    return -1;
}

st3d_doc_t *st3d_parse(const char *text)
{
    st3d_doc_t *d;
    const char *p = text;
    size_t cap = 0;
    int cur = -1, prev = -1;      /* open element, its last child so far */

    if (!text || strlen(text) > 0x7fffffff) return NULL;
    if ((d = calloc(1, sizeof *d)) == NULL) return NULL;
    d->text = text;

    /* Any construct that does not end stops the reading: the document is cut. */
    while ((p = strchr(p, '<')) != NULL) {
        const char *name = p + 1, *q;
        node_t *n;
        int quote = 0, empty;

        if (*name == '!' || *name == '?') {
            if ((p = skip_markup(p)) == NULL) break;
            continue;
        }
        if (*name == '/') {                      /* closes whatever is open */
            if ((p = strchr(name, '>')) == NULL) break;
            p++;
            if (cur >= 0) { prev = cur; cur = d->nodes[cur].parent; }
            continue;
        }
        if (name_end((unsigned char)*name)) { p++; continue; }   /* stray '<' */

        for (q = name; !name_end((unsigned char)*q); q++) { }
        for (p = q; *p && (quote || *p != '>'); p++) {
            if (quote) { if (*p == quote) quote = 0; }
            else if (*p == '"' || *p == '\'') quote = *p;
        }
        if (!*p) break;
        empty = p[-1] == '/';

        if (d->count == 0x7fffffff ||
            !grow((void **)&d->nodes, &cap, (size_t)d->count + 1, sizeof *d->nodes)) {
            st3d_free(d);
            return NULL;
        }
        n = &d->nodes[d->count];
        n->name = (uint32_t)(name - text);
        n->name_len = (uint32_t)(q - name);
        n->attr = (uint32_t)(q - text);
        n->attr_end = (uint32_t)(p - empty - text);
        n->parent = cur;
        n->child = n->next = -1;
        if (prev >= 0) d->nodes[prev].next = d->count;
        else if (cur >= 0) d->nodes[cur].child = d->count;
        if (empty) prev = d->count;
        else { cur = d->count; prev = -1; }
        d->count++;
        p++;
    }
    d->root = find_root(d);
    return d;
}

void st3d_free(st3d_doc_t *d)
{
    if (!d) return;
    free(d->nodes);
    free(d);
}

int st3d_root(const st3d_doc_t *d)
{
    return d ? d->root : -1;
}

int st3d_child(const st3d_doc_t *d, int parent, const char *name, int after)
{
    size_t len;
    int i;
    if (!d || !name || parent < 0 || parent >= d->count || after >= d->count) return -1;
    if (after < 0) i = d->nodes[parent].child;
    else if (d->nodes[after].parent == parent) i = d->nodes[after].next;
    else return -1;
    len = strlen(name);
    while (i >= 0 && !name_is(d, i, name, len)) i = d->nodes[i].next;
    return i;
}

/* Raw value of an attribute: 1 and its limits when found. */
static int find_attr(const st3d_doc_t *d, int node, const char *name,
                     const char **from, const char **to)
{
    const char *p, *end;
    size_t len;
    if (!d || !name || node < 0 || node >= d->count) return 0;
    p = d->text + d->nodes[node].attr;
    end = d->text + d->nodes[node].attr_end;
    len = strlen(name);
    while (p < end) {
        const char *a = p, *a_end, *v;
        int quote;
        while (p < end && !name_end((unsigned char)*p)) p++;
        a_end = p;
        while (p < end && is_space((unsigned char)*p)) p++;
        if (a_end == a) {                        /* no name here: move on */
            if (p == a) {
                quote = *p++;
                if (quote == '"' || quote == '\'') {       /* value without a name */
                    while (p < end && *p != quote) p++;
                    if (p < end) p++;
                }
            }
            continue;
        }
        if (p >= end || *p != '=') continue;
        for (p++; p < end && is_space((unsigned char)*p); p++) { }
        if (p >= end || (*p != '"' && *p != '\'')) continue;
        quote = *p++;
        for (v = p; p < end && *p != quote; p++) { }
        if (p >= end) return 0;
        if ((size_t)(a_end - a) == len && memcmp(a, name, len) == 0) {
            *from = v;
            *to = p;
            return 1;
        }
        p++;
    }
    return 0;
}

/* Decodes the entity at p ('&'); returns its length, 0 if it is not one. */
static int entity(const char *p, const char *end, char *out)
{
    static const struct { const char *s; int len; char c; } known[] = {
        { "&amp;", 5, '&' }, { "&lt;", 4, '<' }, { "&gt;", 4, '>' },
        { "&quot;", 6, '"' }, { "&apos;", 6, '\'' }
    };
    const char *q = p + 2;
    unsigned code = 0, base = 10;
    int i, digits = 0;
    for (i = 0; i < 5; i++)
        if (end - p >= known[i].len && memcmp(p, known[i].s, (size_t)known[i].len) == 0) {
            *out = known[i].c;
            return known[i].len;
        }
    if (end - p < 4 || p[1] != '#') return 0;
    if (*q == 'x' || *q == 'X') { base = 16; q++; }
    for (; q < end && q - p < 32; q++, digits++) {
        int c = fold((unsigned char)*q), v;
        if (is_digit(c)) v = c - '0';
        else if (base == 16 && c >= 'a' && c <= 'f') v = c - 'a' + 10;
        else break;
        if (code < 0x1000000) code = code * base + (unsigned)v;
    }
    if (!digits || q >= end || *q != ';') return 0;
    *out = code > 0 && code < 128 ? (char)code : '?';
    return (int)(q - p) + 1;
}

/* st3d_attr, but returns 2 when the text had to be cut */
static int get_text(const st3d_doc_t *d, int node, const char *name, char *out, size_t len)
{
    const char *p, *end;
    size_t n = 0;
    if (!out) len = 0;
    if (len) out[0] = 0;
    if (!find_attr(d, node, name, &p, &end)) return 0;
    while (p < end) {
        char c = *p;
        int used = c == '&' ? entity(p, end, &c) : 1;
        if (n + 1 >= len) break;
        out[n++] = c;
        p += used ? used : 1;
    }
    if (len) out[n] = 0;
    return p < end ? 2 : 1;
}

int st3d_attr(const st3d_doc_t *d, int node, const char *name, char *out, size_t len)
{
    return get_text(d, node, name, out, len) != 0;
}

/* Own decimal parser: strtod depends on the locale of the host, and accepts
 * nan and inf, which must not exist under -ffast-math. The whole text has to
 * be a number. */
static int parse_number(const char *s, double *out)
{
    uint64_t mant = 0;
    double v;
    int exp10 = 0, digits = 0, neg = 0, point = 0;
    while (is_space((unsigned char)*s)) s++;
    if (*s == '-' || *s == '+') neg = *s++ == '-';
    for (;; s++) {
        if (*s == '.' && !point) { point = 1; continue; }
        if (!is_digit((unsigned char)*s)) break;
        digits++;
        if (mant < 1000000000000000000ULL) {
            mant = mant * 10 + (unsigned)(*s - '0');
            exp10 -= point;
        } else {
            exp10 += !point;
        }
    }
    if (!digits) return 0;
    if (*s == 'e' || *s == 'E') {
        int e = 0, eneg = 0;
        s++;
        if (*s == '-' || *s == '+') eneg = *s++ == '-';
        if (!is_digit((unsigned char)*s)) return 0;
        for (; is_digit((unsigned char)*s); s++) if (e < 100000) e = e * 10 + (*s - '0');
        exp10 += eneg ? -e : e;
    }
    while (is_space((unsigned char)*s)) s++;
    if (*s) return 0;
    if (mant == 0 || exp10 < -300) v = 0.0;
    else if (exp10 > 280) return 0;              /* too large for a double */
    else {
        double scale = 1.0, b = 10.0;            /* exact up to 1e22 */
        int e = exp10 < 0 ? -exp10 : exp10;
        for (; e; e >>= 1) {
            if (e & 1) scale *= b;
            if (e > 1) b *= b;
        }
        v = exp10 < 0 ? (double)mant / scale : (double)mant * scale;
    }
    *out = neg ? -v : v;
    return 1;
}

double st3d_num(const st3d_doc_t *d, int node, const char *name, double def)
{
    char s[512];
    double v;
    if (get_text(d, node, name, s, sizeof s) != 1 || !parse_number(s, &v)) return def;
    return v;
}

static int get_int(const st3d_doc_t *d, int node, const char *name, int def)
{
    double v = st3d_num(d, node, name, def);
    return v > INT_LIMIT ? INT_LIMIT : v < -INT_LIMIT ? -INT_LIMIT : (int)v;
}

static float get_float(const st3d_doc_t *d, int node, const char *name)
{
    double v = st3d_num(d, node, name, 0.0);
    return (float)(v > 1e30 ? 1e30 : v < -1e30 ? -1e30 : v);
}

/* ==== waveforms and sample packs ========================================== */

/* All strings live in one buffer, addressed by offset while it grows; it ends
 * up behind the waves[] array, in the same block. */
typedef struct { char *s; size_t len, cap; } strings_t;

typedef struct {
    int id, node, next, status;
    int cut;                      /* name too long to be looked up */
    size_t name;
    uint32_t base, size;
} wtmp_t;

typedef struct {                  /* one distinct pack */
    size_t rel;                   /* path under Samples/ */
    size_t pack;                  /* full path */
    int bad;                      /* unusable path */
    int first, last, count;       /* its waveforms, in wtmp_t */
} pack_t;

typedef struct {
    const st3d_doc_t *d;
    warner_t *w;
    strings_t str;
    wtmp_t *wave; size_t nwave, wave_cap;
    pack_t *pack; size_t npack, pack_cap;
} loader_t;

static int add_string(strings_t *st, const char *s, size_t *off)
{
    size_t n = strlen(s) + 1;
    if (!grow((void **)&st->s, &st->cap, st->len + n, 1)) return 0;
    memcpy(st->s + st->len, s, n);
    *off = st->len;
    st->len += n;
    return 1;
}

static uint32_t hash_fold(const char *s, size_t n, uint32_t h)
{
    size_t i;
    for (i = 0; i < n; i++) h = (h ^ (uint32_t)fold((unsigned char)s[i])) * 16777619u;
    h ^= h >> 15;
    h *= 0x85ebca6bu;
    return h ^ h >> 13;
}

static int same_fold(const char *a, const char *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (fold((unsigned char)a[i]) != fold((unsigned char)b[i])) return 0;
    return 1;
}

static size_t stem_length(const char *s, size_t n)
{
    size_t i = n;
    while (i > 0 && s[i - 1] != '/' && s[i - 1] != '\\')
        if (s[--i] == '.') return i;
    return n;
}

/* Appends src to the clean relative path in out: '/' separators, no empty or
 * "." component. ".." is refused: a pack is always under Samples/. */
static int append_path(char *out, size_t size, const char *src)
{
    size_t n = strlen(out);
    while (*src) {
        size_t k = 0;
        while (src[k] && src[k] != '/' && src[k] != '\\') k++;
        if (k == 2 && src[0] == '.' && src[1] == '.') return 0;
        if (k > 0 && !(k == 1 && src[0] == '.')) {
            if (n + k + 2 > size) return 0;
            if (n) out[n++] = '/';
            memcpy(out + n, src, k);
            n += k;
            out[n] = 0;
        }
        src += k;
        if (*src) src++;
    }
    return 1;
}

/* Length of the parent of a folder prefix (kept with its separator), -1: none */
static int parent_prefix(const char *path, int n)
{
    int had = n;
    while (n > 0 && (path[n - 1] == '/' || path[n - 1] == '\\')) n--;
    if (n == 0) return -1;                       /* "/" or the current folder */
    if (n == 2 && path[1] == ':' && had > 2) return -1;              /* "C:\" */
    while (n > 0 && path[n - 1] != '/' && path[n - 1] != '\\') n--;
    return n;
}

static FILE *open_under(const char *path, int prefix, const char *rel, char *full)
{
    int n = snprintf(full, ST3D_PATH, "%.*sSamples/%s", prefix, path, rel);
    return n > 0 && n < ST3D_PATH ? st3d_fopen(full) : NULL;
}

/* --- names looked for in a pack --- */

typedef struct {
    size_t name, len;             /* in the strings; compared with fold() */
    int stem;                     /* 1: name without its extension */
    int found;
    uint32_t base, size;
} wkey_t;

typedef struct { wkey_t *key; int *slot; uint32_t mask; int nkey, left; const char *s; } index_t;

/* Slot of a key, or the free slot where it belongs. */
static uint32_t find_slot(const index_t *ix, const char *s, size_t len, int stem)
{
    uint32_t h = hash_fold(s, len, stem ? 0x1234567u : 2166136261u) & ix->mask;
    for (; ix->slot[h] >= 0; h = (h + 1) & ix->mask) {
        const wkey_t *k = &ix->key[ix->slot[h]];
        if (k->stem == stem && k->len == len && same_fold(ix->s + k->name, s, len)) break;
    }
    return h;
}

static int add_key(index_t *ix, size_t name, size_t len, int stem)
{
    uint32_t h = find_slot(ix, ix->s + name, len, stem);
    if (ix->slot[h] < 0) {
        wkey_t *k = &ix->key[ix->nkey];
        k->name = name;
        k->len = len;
        k->stem = stem;
        k->found = 0;
        k->base = k->size = 0;
        if (!stem) ix->left++;
        ix->slot[h] = ix->nkey++;
    }
    return ix->slot[h];
}

/* The first entry with a given name wins. */
static void match_entry(index_t *ix, const char *s, size_t len, uint32_t base, uint32_t size)
{
    int stem;
    for (stem = 0; stem < 2; stem++) {
        int k = ix->slot[find_slot(ix, s, stem ? stem_length(s, len) : len, stem)];
        if (k >= 0 && !ix->key[k].found) {
            ix->key[k].found = 1;
            ix->key[k].base = base;
            ix->key[k].size = size;
            if (!stem) ix->left--;
        }
    }
}

typedef struct { FILE *f; unsigned char *buf; size_t pos, len; } reader_t;

static int next_byte(reader_t *r)
{
    if (r->pos == r->len) {
        r->pos = 0;
        r->len = fread(r->buf, 1, PACK_BLOCK, r->f);
        if (r->len == 0) return -1;
    }
    return r->buf[r->pos++];
}

static int next_u32(reader_t *r, uint32_t *v)
{
    int i, c;
    *v = 0;
    for (i = 0; i < 4; i++) {
        if ((c = next_byte(r)) < 0) return 0;
        *v |= (uint32_t)c << (8 * i);
    }
    return 1;
}

/* Reads the table of a pack; stops as soon as all exact names are found. */
static void scan_pack(reader_t *r, index_t *ix, warner_t *w, const char *path)
{
    char name[MAX_ENTRY];
    uint32_t skipped, count, base, size;
    int i, c;
    for (i = 0; i < 6; i++)
        if (next_byte(r) != "IKMPAK"[i]) { warn(w, "not a sample pack", path); return; }
    if (!next_u32(r, &skipped) || !next_u32(r, &count)) {
        warn(w, "truncated sample pack", path);
        return;
    }
    for (; count && ix->left; count--) {
        size_t n = 0;
        while ((c = next_byte(r)) > 0) {
            if (n < sizeof name) name[n] = (char)c;
            if (n <= sizeof name) n++;           /* longer: kept as "too long" */
        }
        if (c < 0 || !next_u32(r, &base) || !next_u32(r, &size)) {
            warn(w, "truncated sample pack", path);
            return;
        }
        if (n <= sizeof name) match_entry(ix, name, n, base, size);
    }
}

/* Looks up the waveforms of one pack. 0 when out of memory. */
static int resolve_pack(loader_t *L, const pack_t *pk, FILE *f)
{
    index_t ix;
    reader_t r;
    uint32_t size = 16;
    size_t i;
    int k;

    memset(&ix, 0, sizeof ix);
    memset(&r, 0, sizeof r);
    while (size < 4u * (uint32_t)pk->count) size *= 2;   /* below 2^30: 11 bytes of text each */
    ix.mask = size - 1;
    ix.s = L->str.s;
    ix.key = malloc(2 * (size_t)pk->count * sizeof *ix.key);
    ix.slot = malloc(size * sizeof *ix.slot);
    r.buf = malloc(PACK_BLOCK);
    r.f = f;
    if (!ix.key || !ix.slot || !r.buf) {
        free(ix.key); free(ix.slot); free(r.buf);
        return 0;
    }
    for (i = 0; i < size; i++) ix.slot[i] = -1;
    for (k = pk->first; k >= 0; k = L->wave[k].next) {
        size_t len = strlen(ix.s + L->wave[k].name);
        add_key(&ix, L->wave[k].name, len, 0);
        add_key(&ix, L->wave[k].name, stem_length(ix.s + L->wave[k].name, len), 1);
    }
    scan_pack(&r, &ix, L->w, ix.s + pk->pack);
    for (k = pk->first; k >= 0; k = L->wave[k].next) {
        wtmp_t *wv = &L->wave[k];
        const char *s = ix.s + wv->name;
        size_t len = strlen(s);
        const wkey_t *key;
        key = &ix.key[ix.slot[find_slot(&ix, s, len, 0)]];
        if (!key->found) key = &ix.key[ix.slot[find_slot(&ix, s, stem_length(s, len), 1)]];
        if (*s && !wv->cut && key->found) {
            wv->status = ST3D_OK;
            wv->base = key->base;
            wv->size = key->size;
        } else {
            warn(L->w, "sample not in its pack", s);
        }
    }
    free(ix.key); free(ix.slot); free(r.buf);
    return 1;
}

/* Finds and reads every pack. 0 when out of memory. */
static int resolve_packs(loader_t *L, const char *path)
{
    char full[ST3D_PATH];
    size_t i;
    int own, found = -1, n = (int)strlen(path);

    while (n > 0 && path[n - 1] != '/' && path[n - 1] != '\\') n--;
    own = n;                                     /* folder of the instrument */
    for (i = 0; i < L->npack; i++) {
        pack_t *pk = &L->pack[i];
        const char *rel = L->str.s + pk->rel;
        FILE *f = NULL;
        int ok = 1;
        if (!pk->bad) {
            if (found >= 0) f = open_under(path, found, rel, full);
            for (n = own; !f && n >= 0; n = parent_prefix(path, n))
                if (n != found && (f = open_under(path, n, rel, full)) != NULL) found = n;
        }
        if (!f) {
            warn(L->w, "sample pack not found", rel);
            pk->pack = pk->rel;                  /* for messages only */
            continue;
        }
        ok = add_string(&L->str, full, &pk->pack) && resolve_pack(L, pk, f);
        fclose(f);
        if (!ok) return 0;
    }
    return 1;
}

/* Pack of a Tank: tanks with the same path share it. -1 when out of memory. */
static int tank_pack(loader_t *L, int tank, int *table, uint32_t mask)
{
    char a[ST3D_PATH], b[ST3D_PATH], rel[ST3D_PATH];
    pack_t *pk;
    uint32_t h = 0;
    int bad;
    b[0] = rel[0] = 0;
    bad = get_text(L->d, tank, "Path", a, sizeof a) == 2 ||
          get_text(L->d, tank, "Filename", b, sizeof b) == 2 || !b[0] ||
          !append_path(rel, sizeof rel, a) || !append_path(rel, sizeof rel, b);
    if (!bad) {
        size_t n = strlen(rel);
        for (h = hash_fold(rel, n, 2166136261u) & mask; table[h] >= 0; h = (h + 1) & mask)
            if (strcmp(L->str.s + L->pack[table[h]].rel, rel) == 0) return table[h];
    }
    if (!grow((void **)&L->pack, &L->pack_cap, L->npack + 1, sizeof *L->pack)) return -1;
    pk = &L->pack[L->npack];
    memset(pk, 0, sizeof *pk);
    pk->first = pk->last = -1;
    pk->bad = bad;
    if (!add_string(&L->str, bad ? b : rel, &pk->rel)) return -1;
    if (!bad) table[h] = (int)L->npack;
    return (int)L->npack++;
}

static int add_wave(loader_t *L, int node, int id, int pack)
{
    char name[2 * ST3D_PATH], file[ST3D_PATH];
    pack_t *pk = &L->pack[pack];
    wtmp_t *wv;
    size_t n;
    int cut, k = (int)L->nwave;
    if (!grow((void **)&L->wave, &L->wave_cap, L->nwave + 1, sizeof *L->wave)) return 0;
    cut = get_text(L->d, node, "Path", name, ST3D_PATH) == 2;
    if (get_text(L->d, node, "Filename", file, sizeof file) == 2) cut = 1;
    n = strlen(name);
    if (n && name[n - 1] != '/' && name[n - 1] != '\\') name[n++] = '/';
    memcpy(name + n, file, strlen(file) + 1);
    for (n = 0; name[n]; n++) if (name[n] == '\\') name[n] = '/';
    wv = &L->wave[k];
    memset(wv, 0, sizeof *wv);
    wv->id = id;
    wv->node = node;
    wv->next = -1;
    wv->status = ST3D_MISSING;
    wv->cut = cut;
    if (!add_string(&L->str, name, &wv->name)) return 0;
    if (pk->last >= 0) L->wave[pk->last].next = k;
    else pk->first = k;
    pk->last = k;
    pk->count++;
    L->nwave++;
    return 1;
}

/* Fills in->waves. 0 on failure; the caller frees L. */
static int load_waves(st3d_inst_t *in, loader_t *L, const char *path)
{
    const st3d_doc_t *d = L->d;
    int tanks = st3d_child(d, d->root, "Tanks", -1);
    int t, v, max_id = -1, ok = 1, *table;
    uint32_t size = 16, ntank = 0;
    size_t i, bytes;

    for (t = -1; (t = st3d_child(d, tanks, "Tank", t)) >= 0; ) ntank++;
    while (size < 2 * ntank) size *= 2;
    if ((table = malloc(size * sizeof *table)) == NULL) return 0;
    for (i = 0; i < size; i++) table[i] = -1;
    for (t = -1; ok && (t = st3d_child(d, tanks, "Tank", t)) >= 0; ) {
        int pack = -1;
        for (v = -1; ok && (v = st3d_child(d, t, "Waveform", v)) >= 0; ) {
            int id = get_int(d, v, "Id", 0);
            if (id > MAX_WAVE_ID) { warn(L->w, "waveform number too large", NULL); ok = 0; break; }
            if (id < 0) { warn(L->w, "negative waveform number", NULL); continue; }
            if (pack < 0) pack = tank_pack(L, t, table, size - 1);
            ok = pack >= 0 && add_wave(L, v, id, pack);
            if (id > max_id) max_id = id;
        }
    }
    free(table);
    if (!ok || !resolve_packs(L, path)) return 0;
    if (max_id < 0) return 1;

    bytes = (size_t)(max_id + 1) * sizeof *in->waves;    /* at most 40 MB */
    if (L->str.len > (size_t)-1 / 2 - bytes) return 0;
    if ((in->waves = malloc(bytes + L->str.len)) == NULL) return 0;
    in->nwaves = max_id + 1;
    memcpy((char *)in->waves + bytes, L->str.s, L->str.len);
    for (v = 0; v < in->nwaves; v++) {
        st3d_wave_t *o = &in->waves[v];
        o->node = -1;
        o->status = ST3D_MISSING;
        o->pack = o->name = NULL;
        o->base = o->size = 0;
    }
    for (i = 0; i < L->npack; i++) {
        for (v = L->pack[i].first; v >= 0; v = L->wave[v].next) {
            const wtmp_t *wv = &L->wave[v];
            st3d_wave_t *o = &in->waves[wv->id];
            if (o->node >= 0 && o->node < wv->node) continue;    /* first one wins */
            o->node = wv->node;
            o->status = wv->status;
            o->pack = (char *)in->waves + bytes + L->pack[i].pack;
            o->name = (char *)in->waves + bytes + wv->name;
            o->base = wv->base;
            o->size = wv->size;
        }
    }
    return 1;
}

/* ==== articulations ======================================================= */

enum { T_KEYSWITCH = 0, T_VELOCITY, T_LEGATO, T_ROBIN, T_CC, T_COUNT };

typedef struct { int type, id, lo, hi, start, range, random, cc; } ctl_t;
typedef struct { int lo, hi; } range_t;

typedef struct {
    unsigned ctls;                /* controllers it speaks to, one bit each */
    int linear;
    int fade_lo, fade_hi;
    int nrange;                   /* as written, repeats included */
    int first, kept;              /* distinct ranges, MAX_VALUES at most */
} rule_t;

typedef struct {
    ctl_t ctl[MAX_CTL]; int nctl;
    rule_t *rule; size_t nrule, rule_cap;
    range_t *range; size_t nrange, range_cap;
    int *start;                   /* rules of element e: list[start[e]..start[e+1]] */
    int *list;
} artic_t;

/* What an element does with its controllers. */
typedef struct {
    int mute, trigger;
    int sw_lo, sw_hi, nkey, key[MAX_VALUES];             /* key -1: no switch */
    int nvel; range_t vel[MAX_VALUES];
    int seq_n, seq_random, nseq, seq[MAX_VALUES];
    int nweight; st3d_weight_t weight[ST3D_WEIGHTS];
} play_t;

static void free_artic(artic_t *A)
{
    free(A->rule);
    free(A->range);
    free(A->start);
    free(A->list);
}

/* Adds r unless present: 1 done or already there, 0 no room */
static int add_range(range_t *list, int *n, range_t r)
{
    int i;
    for (i = 0; i < *n; i++) if (list[i].lo == r.lo && list[i].hi == r.hi) return 1;
    if (*n >= MAX_VALUES) return 0;
    list[(*n)++] = r;
    return 1;
}

static int read_rule(const st3d_doc_t *d, artic_t *A, int node, warner_t *w)
{
    static const char *const types[T_COUNT] = { "MIDIKeySwitch", "MIDINoteOnVelocity",
        "MIDILegato", "CalculatedRoundRobin", "MIDIControlChange" };
    char s[64];
    range_t keep[MAX_VALUES];
    rule_t r;
    int i, b, block, typed, id = get_int(d, node, "RuleControllerId", 0);

    memset(&r, 0, sizeof r);
    typed = st3d_attr(d, node, "RuleControllerType", s, sizeof s);
    for (i = 0; i < A->nctl; i++)
        if (A->ctl[i].id == id && A->ctl[i].type >= 0 &&
            (!typed || strcmp(s, types[A->ctl[i].type]) == 0)) r.ctls |= 1u << i;
    r.linear = !st3d_attr(d, node, "RuleCurveType", s, sizeof s) || strcmp(s, "Linear") == 0;
    r.fade_lo = get_int(d, node, "RuleFadeRangeLow", 0);
    r.fade_hi = get_int(d, node, "RuleFadeRangeHigh", 0);

    block = st3d_child(d, node, "ArticulationRuleBounds", -1);
    b = st3d_child(d, block, "ArticulationRuleBound", -1);
    while (block < 0 || b >= 0) {
        range_t g;
        g.lo = get_int(d, block < 0 ? node : b, block < 0 ? "RuleLowBound" : "BoundLowValue", 0);
        g.hi = get_int(d, block < 0 ? node : b, block < 0 ? "RuleHighBound" : "BoundHighValue", 0);
        if (g.hi < g.lo) g.hi = g.lo;
        r.nrange++;
        if (!add_range(keep, &r.kept, g)) { warn(w, "too many ranges in a rule", NULL); break; }
        if (block < 0) break;
        b = st3d_child(d, block, "ArticulationRuleBound", b);
    }
    r.first = (int)A->nrange;
    if (!grow((void **)&A->range, &A->range_cap, A->nrange + MAX_VALUES, sizeof *A->range) ||
        !grow((void **)&A->rule, &A->rule_cap, A->nrule + 1, sizeof *A->rule)) return 0;
    if (r.kept) memcpy(A->range + A->nrange, keep, (size_t)r.kept * sizeof *keep);
    A->nrange += (size_t)r.kept;
    A->rule[A->nrule++] = r;
    return 1;
}

/* Reads controllers and rules, then lists the rules of each element.
 * 0 when out of memory; the caller frees A. */
static int load_artic(const st3d_doc_t *d, artic_t *A, int nelem, warner_t *w)
{
    int top, n, e, c, pass, r;
    char s[64];

    top = st3d_child(d, d->root, "ArticulationControllers", -1);
    for (n = -1; (n = st3d_child(d, top, "ArticulationController", n)) >= 0; ) {
        ctl_t *k = &A->ctl[A->nctl];
        if (A->nctl == MAX_CTL) { warn(w, "too many articulation controllers", NULL); break; }
        st3d_attr(d, n, "ControllerType", s, sizeof s);
        k->type = strcmp(s, "MIDIKeySwitch") == 0 ? T_KEYSWITCH :
                  strcmp(s, "MIDINoteOnVelocity") == 0 ? T_VELOCITY :
                  strcmp(s, "MIDILegato") == 0 ? T_LEGATO :
                  strcmp(s, "CalculatedRoundRobin") == 0 ? T_ROBIN :
                  strcmp(s, "MIDIControlChange") == 0 ? T_CC : -1;
        if (k->type < 0) warn(w, "unknown articulation controller", s);
        k->id = get_int(d, n, "ControllerId", 0);
        k->lo = get_int(d, n, "ControllerLowBound", 0);
        k->hi = get_int(d, n, "ControllerHighBound", 0);
        k->start = get_int(d, n, "ControllerStartNote", 0);
        k->range = get_int(d, n, "ControllerNoteRange", 1);
        k->random = get_int(d, n, "ControllerRoundRobinRandom", 0) != 0;
        k->cc = get_int(d, n, "ControllerControlChange", 0);
        A->nctl++;
    }

    if ((A->start = calloc((size_t)nelem + 2, sizeof *A->start)) == NULL) return 0;
    top = st3d_child(d, d->root, "ArticulationRules", -1);
    for (n = -1; (n = st3d_child(d, top, "ArticulationRule", n)) >= 0; )
        if (!read_rule(d, A, n, w)) return 0;

    /* counting sort by element: first the counts, then the lists */
    for (pass = 0; pass < 2; pass++) {
        for (r = 0, n = -1; (n = st3d_child(d, top, "ArticulationRule", n)) >= 0; r++) {
            int list = st3d_child(d, n, "ArticulationRuleElements", -1);
            for (c = -1; (c = st3d_child(d, list, "ArticulationRuleElement", c)) >= 0; ) {
                e = get_int(d, c, "RuleElement", 0);
                if (e < 0 || e >= nelem) continue;
                if (pass) A->list[A->start[e + 1]++] = r;
                else A->start[e + 2]++;
            }
        }
        if (pass) break;
        for (e = 0; e < nelem; e++) A->start[e + 2] += A->start[e + 1];
        A->list = malloc(((size_t)A->start[nelem + 1] + 1) * sizeof *A->list);
        if (!A->list) return 0;
    }
    return 1;
}

/* Rules of element e for controller c, in order. *pos starts at -1. */
static const rule_t *next_rule(const artic_t *A, int e, int c, int *pos)
{
    int i = *pos < 0 ? A->start[e] : *pos + 1;
    for (; i < A->start[e + 1]; i++) {
        if (i > A->start[e] && A->list[i] == A->list[i - 1]) continue;   /* cited twice */
        if (A->rule[A->list[i]].ctls >> c & 1) { *pos = i; return &A->rule[A->list[i]]; }
    }
    return NULL;
}

/* Values b of the rules with 0 <= b + shift < limit, as b + shift. */
static int collect_values(const artic_t *A, int e, int c, long long shift, int limit,
                          int *out, warner_t *w)
{
    const rule_t *r;
    int n = 0, i, k, pos = -1;
    while ((r = next_rule(A, e, c, &pos)) != NULL)
        for (i = 0; i < r->kept; i++) {
            long long v = A->range[r->first + i].lo + shift;
            long long end = A->range[r->first + i].hi + shift;
            if (v < 0) v = 0;
            if (end >= limit) end = limit - 1;
            for (; v <= end; v++) {              /* at most MAX_VALUES repeats */
                for (k = 0; k < n && out[k] != v; k++) { }
                if (k < n) continue;
                if (n == MAX_VALUES) { warn(w, "too many articulation values", NULL); return n; }
                out[n++] = (int)v;
            }
        }
    return n;
}

static void apply_velocity(const artic_t *A, int e, int c, play_t *P, warner_t *w)
{
    const rule_t *r, *first = NULL;
    range_t own[MAX_VALUES], both[MAX_VALUES], g;
    int n = 0, nboth = 0, total = 0, full = 0, i, k, pos = -1;

    while ((r = next_rule(A, e, c, &pos)) != NULL) {
        if (!first) first = r;
        total = total + r->nrange > 1 ? 2 : total + r->nrange;
        for (i = 0; i < r->kept; i++) {
            g = A->range[r->first + i];
            if (g.lo < 1) g.lo = 1;
            if (g.hi > 127) g.hi = 127;
            if (g.lo <= g.hi && !add_range(own, &n, g)) full = 1;
        }
    }
    if (total == 1 && first->kept == 1 && (first->fade_lo > 0 || first->fade_hi > 0)) {
        int fl = first->fade_lo > 0 ? first->fade_lo : 0;
        int fh = first->fade_hi > 0 ? first->fade_hi : 0;
        g = A->range[first->first];
        if (P->nweight < ST3D_WEIGHTS) {
            st3d_weight_t *q = &P->weight[P->nweight++];
            q->cc = -1;
            q->lo = clampi(g.lo, 1, 127);
            q->hi = clampi(g.hi, 1, 127);
            q->fade_lo = fl;
            q->fade_hi = fh;
        } else warn(w, "too many fades on an element", NULL);
        n = 0;
        own[0].lo = clampi((long long)g.lo - fl, 1, 128);
        own[0].hi = clampi((long long)g.hi + fh, 0, 127);
        if (own[0].lo <= own[0].hi) n = 1;
    }
    for (i = 0; i < P->nvel; i++)
        for (k = 0; k < n; k++) {
            g.lo = P->vel[i].lo > own[k].lo ? P->vel[i].lo : own[k].lo;
            g.hi = P->vel[i].hi < own[k].hi ? P->vel[i].hi : own[k].hi;
            if (g.lo <= g.hi && !add_range(both, &nboth, g)) full = 1;
        }
    if (full) warn(w, "too many velocity ranges on an element", NULL);
    if (nboth) memcpy(P->vel, both, (size_t)nboth * sizeof *both);
    P->nvel = nboth;
    if (!nboth) P->mute = 1;
}

static void apply_cc(const artic_t *A, int e, int c, play_t *P, warner_t *w)
{
    const rule_t *r;
    int pos = -1;
    while ((r = next_rule(A, e, c, &pos)) != NULL) {
        st3d_weight_t *q = &P->weight[P->nweight];
        if (!r->linear) { warn(w, "unknown fade curve, element silent", NULL); P->mute = 1; return; }
        if (!r->kept) { P->mute = 1; return; }
        if (A->ctl[c].cc < 0 || A->ctl[c].cc > 127) {      /* -1 would mean velocity */
            warn(w, "bad control change number", NULL);
            return;
        }
        if (P->nweight == ST3D_WEIGHTS) { warn(w, "too many fades on an element", NULL); continue; }
        q->cc = A->ctl[c].cc;
        q->lo = A->range[r->first].lo;
        q->hi = A->range[r->first].hi;
        q->fade_lo = r->fade_lo > 0 ? r->fade_lo : 0;
        q->fade_hi = r->fade_hi > 0 ? r->fade_hi : 0;
        P->nweight++;
    }
}

static void combine(const artic_t *A, int e, int release, play_t *P, warner_t *w)
{
    int c, pos, i, seen[T_COUNT] = { 0 }, cc = -1;

    memset(P, 0, sizeof *P);
    P->trigger = release ? ST3D_RELEASE : ST3D_ATTACK;
    P->nkey = 1; P->key[0] = -1;
    P->sw_lo = P->sw_hi = -1;
    P->nvel = 1; P->vel[0].lo = 1; P->vel[0].hi = 127;
    P->seq_n = 1; P->nseq = 1;

    for (c = 0; c < A->nctl && !P->mute; c++) {
        const ctl_t *k = &A->ctl[c];
        const rule_t *r;
        pos = -1;
        if (k->type < 0 || !next_rule(A, e, c, &pos)) continue;
        if (seen[k->type]++ && k->type != T_VELOCITY) {
            warn(w, "controller type used twice, first one kept", NULL);
            continue;
        }
        switch (k->type) {
        case T_KEYSWITCH:
            P->sw_lo = k->start;
            P->sw_hi = (int)((long long)k->start + k->range - 1);    /* within +/-2e9 */
            P->nkey = collect_values(A, e, c, k->start, 128, P->key, w);
            if (!P->nkey) P->mute = 1;
            break;
        case T_VELOCITY:
            apply_velocity(A, e, c, P, w);
            break;
        case T_LEGATO: {
            int v = 0;
            for (pos = -1; (r = next_rule(A, e, c, &pos)) != NULL; )
                for (i = 0; i < r->kept; i++) {
                    const range_t *g = &A->range[r->first + i];
                    if (g->lo <= 0 && g->hi >= 0) v |= 1;
                    if (g->lo <= 1 && g->hi >= 1) v |= 2;
                }
            if (release) break;
            if (!v) P->mute = 1;
            P->trigger = v == 1 ? ST3D_FIRST : v == 2 ? ST3D_LEGATO : ST3D_ATTACK;
            break;
        }
        case T_ROBIN:
            P->seq_n = clampi((long long)k->hi - k->lo, 1, INT_LIMIT);
            P->seq_random = k->random && P->seq_n > 2;
            P->nseq = collect_values(A, e, c, -(long long)k->lo, P->seq_n, P->seq, w);
            if (!P->nseq) P->mute = 1;
            break;
        default:
            cc = c;                              /* after the velocity weights */
        }
    }
    if (cc >= 0 && !P->mute) apply_cc(A, e, cc, P, w);
}

/* ==== elements, regions, oscillators ====================================== */

typedef struct { int lovel, hivel, wave, idx, root; float gain, tune, start; int grid; } take_t;

typedef struct { int node, keytrack, rr_n, rr_random, group; size_t first, count; } osc_t;

typedef struct { int node, set, mute, nosc; osc_t osc[2]; } region_t;

typedef struct { int id, node; } ident_t;

typedef struct {
    const st3d_doc_t *d;
    st3d_inst_t *in;
    warner_t *w;
    take_t *take; size_t ntake, take_cap;        /* of the current element */
    ident_t *id; size_t id_cap;
    size_t zone_cap;
    int ngroup, full;
} builder_t;

/* "C3" = 60, '#' and 'b' accepted; 60 when unreadable */
static int root_note(const char *s)
{
    static const signed char semis[7] = { 9, 11, 0, 2, 4, 5, 7 };    /* A..G */
    int c, note, oct = 0, neg = 0;
    while (is_space((unsigned char)*s)) s++;
    c = fold((unsigned char)*s);
    if (c < 'a' || c > 'g') return 60;
    note = semis[c - 'a'];
    s++;
    if (*s == '#') { note++; s++; }
    else if (*s == 'b') { note--; s++; }
    if (*s == '-') { neg = 1; s++; }
    if (!is_digit((unsigned char)*s)) return 60;
    for (; is_digit((unsigned char)*s); s++) if (oct < 1000) oct = oct * 10 + (*s - '0');
    while (is_space((unsigned char)*s)) s++;
    if (*s) return 60;
    return clampi(note + 12 * ((neg ? -oct : oct) + 2), 0, 127);
}

/* Reads the layers of an oscillator into B->take. 0 when out of memory. */
static int read_osc(builder_t *B, int node, osc_t *o)
{
    const st3d_doc_t *d = B->d;
    int nlayer = get_int(d, node, "NumLayers", 1);
    int layers = st3d_child(d, node, "Layers", -1);
    int layer = -1, lo = 1;
    char s[32];

    o->keytrack = get_int(d, node, "PitchTrack", 1) != 0;
    o->rr_n = get_int(d, node, "NumRoundRobins", 1);
    o->rr_random = get_int(d, node, "RoundRobinRandom", 0) != 0;
    o->first = B->ntake;
    o->count = 0;
    while (nlayer-- > 0 && (layer = st3d_child(d, layers, "Layer", layer)) >= 0) {
        int hi = get_int(d, layer, "Velocity", 127);
        int takes = st3d_child(d, layer, "RoundRobins", -1), t = -1, i;
        if (hi > 127) hi = 127;
        if (hi < lo) continue;                   /* empty: does not move the limit */
        for (i = 0; i < o->rr_n && (t = st3d_child(d, takes, "RoundRobin", t)) >= 0; i++) {
            int wave = get_int(d, t, "WaveformIndex", 0), wn;
            take_t *k;
            if (wave < 0 || wave >= B->in->nwaves || B->in->waves[wave].node < 0) {
                warn(B->w, "unknown waveform in a region", NULL);
                continue;
            }
            if (!grow((void **)&B->take, &B->take_cap, B->ntake + 1, sizeof *B->take)) return 0;
            wn = B->in->waves[wave].node;
            k = &B->take[B->ntake++];
            k->lovel = lo;
            k->hivel = hi;
            k->wave = wave;
            k->idx = i;
            k->root = get_text(d, t, "RootNote", s, sizeof s) == 1 ? root_note(s) : 60;
            k->gain = get_float(d, t, "WaveformAmp");
            k->tune = get_float(d, wn, "PitchTuning");
            k->start = get_float(d, wn, "StartPoint");
            k->grid = st3d_attr(d, wn, "Compression", s, sizeof s) && strcmp(s, "Off") != 0;
            o->count++;
        }
        lo = hi + 1;
    }
    return 1;
}

static int read_region(builder_t *B, int node, int set, region_t *r)
{
    const st3d_doc_t *d = B->d;
    int want = get_int(d, node, "NumOscillators", 1);
    int list = st3d_child(d, node, "Oscillators", -1), o = -1;

    memset(r, 0, sizeof *r);
    r->node = node;
    r->set = set;
    r->mute = get_int(d, node, "MuteGroup", -1);
    if (r->mute < 0) r->mute = -1;
    if (want > 2) { warn(B->w, "more than two oscillators in a region", NULL); want = 2; }
    while (r->nosc < want && (o = st3d_child(d, list, "Oscillator", o)) >= 0) {
        osc_t *q = &r->osc[r->nosc];
        if (r->nosc == 1 && get_int(d, o, "NumLayers", 1) == 0) *q = r->osc[0];
        else if (!read_osc(B, o, q)) return 0;
        q->node = o;
        q->group = q->rr_n > 1 ? B->ngroup++ : -1;
        r->nosc++;
    }
    return 1;
}

/* All the zones of a region over one key range. 0 when out of memory. */
static int emit(builder_t *B, const play_t *P, int elem, int elem_node,
                const region_t *r, int lokey, int hikey)
{
    st3d_inst_t *in = B->in;
    int o, k, v, q, nvel = 0;
    size_t t;
    for (o = 0; o < r->nosc; o++) {
        const osc_t *os = &r->osc[o];
        for (t = 0; t < os->count; t++) {
            const take_t *tk = &B->take[os->first + t];
            range_t vel[MAX_VALUES];
            for (nvel = v = 0; v < P->nvel; v++) {
                range_t g = P->vel[v];
                if (g.lo < tk->lovel) g.lo = tk->lovel;
                if (g.hi > tk->hivel) g.hi = tk->hivel;
                if (g.lo <= g.hi) vel[nvel++] = g;
            }
            if (!nvel) continue;
            for (k = 0; k < P->nkey; k++)
            for (v = 0; v < nvel; v++)
            for (q = 0; q < P->nseq; q++) {
                st3d_zone_t *z;
                if (in->nzones >= MAX_ZONES) {
                    if (!B->full) warn(B->w, "too many zones, instrument cut", NULL);
                    B->full = 1;
                    return 1;
                }
                if (!grow((void **)&in->zones, &B->zone_cap, (size_t)in->nzones + 1,
                          sizeof *in->zones)) return 0;
                z = &in->zones[in->nzones++];
                memset(z, 0, sizeof *z);
                z->elem = elem;
                z->elem_node = elem_node;
                z->region_node = r->node;
                z->set_node = r->set;
                z->osc_node = os->node;
                z->osc = o;
                z->nosc = r->nosc;
                z->wave = tk->wave;
                z->lokey = lokey;
                z->hikey = hikey;
                z->lovel = vel[v].lo;
                z->hivel = vel[v].hi;
                z->root = tk->root;
                z->keytrack = os->keytrack;
                z->trigger = P->trigger;
                z->sw_lo = P->sw_lo;
                z->sw_hi = P->sw_hi;
                z->sw_key = P->key[k];
                z->rr_n = os->rr_n;
                z->rr_idx = tk->idx;
                z->rr_random = os->rr_random;
                z->rr_group = os->group;
                z->seq_n = P->seq_n;
                z->seq_idx = P->seq[q];
                z->seq_random = P->seq_random;
                z->nweight = P->nweight;
                memcpy(z->weight, P->weight, sizeof z->weight);
                z->mute = r->mute;
                z->tune = tk->tune;
                z->gain = tk->gain;
                z->start = tk->start;
                z->grid = tk->grid;
            }
        }
    }
    return 1;
}

/* Appends (Id, node) of the children 'name' of parent. 0 when out of memory. */
static int read_ids(builder_t *B, int parent, const char *name, size_t *n)
{
    int c = -1;
    while ((c = st3d_child(B->d, parent, name, c)) >= 0) {
        if (!grow((void **)&B->id, &B->id_cap, *n + 1, sizeof *B->id)) return 0;
        B->id[*n].id = get_int(B->d, c, "Id", 0);
        B->id[*n].node = c;
        ++*n;
    }
    return 1;
}

static int find_id(const ident_t *t, size_t n, int id)
{
    size_t i;
    for (i = 0; i < n; i++) if (t[i].id == id) return t[i].node;
    return -1;
}

/* One element. An element has at most 128 key ranges, hence 128 lookups. */
static int build_element(builder_t *B, const play_t *P, int elem, int node)
{
    const st3d_doc_t *d = B->d;
    int sets = st3d_child(d, node, "RegionSets", -1);
    int map = st3d_child(d, sets, "NoteToRegionMap", -1);
    int region_of[128], has[128] = { 0 }, n = -1, key, end, nreg = 0, i;
    region_t *reg;
    size_t nregion = 0, nid;

    while ((n = st3d_child(d, map, "RegionNote", n)) >= 0) {
        key = get_int(d, n, "Id", 0);
        if (key < 0 || key > 127 || has[key]) continue;
        has[key] = 1;
        region_of[key] = get_int(d, n, "Region", 0);
    }
    if (!read_ids(B, st3d_child(d, node, "Regions", -1), "Region", &nregion)) return 0;
    nid = nregion;
    if (!read_ids(B, sets, "RegionSet", &nid)) return 0;
    if ((reg = malloc(128 * sizeof *reg)) == NULL) return 0;

    B->ntake = 0;
    for (key = 0; key < 128 && !B->full; key = end) {
        int rn, set;
        end = key + 1;
        if (!has[key]) continue;
        while (end < 128 && has[end] && region_of[end] == region_of[key]) end++;
        if ((rn = find_id(B->id, nregion, region_of[key])) < 0) {
            warn(B->w, "unknown region in the key map", NULL);
            continue;
        }
        for (i = 0; i < nreg && reg[i].node != rn; i++) { }
        if (i == nreg) {                         /* first use of this region */
            set = find_id(B->id + nregion, nid - nregion, get_int(d, rn, "RegionSet", 0));
            if (set < 0) warn(B->w, "unknown region set", NULL);
            if (set < 0) { memset(&reg[i], 0, sizeof reg[i]); reg[i].node = rn; }
            else if (!read_region(B, rn, set, &reg[i])) { free(reg); return 0; }
            nreg++;
        }
        if (!emit(B, P, elem, node, &reg[i], key, end - 1)) { free(reg); return 0; }
    }
    free(reg);
    return 1;
}

static int load_zones(st3d_inst_t *in, const st3d_doc_t *d, warner_t *w)
{
    int top = st3d_child(d, d->root, "Elements", -1);
    int n, e, nelem = 0, ok;
    char s[32];
    artic_t A;
    builder_t B;
    play_t P;

    memset(&A, 0, sizeof A);
    memset(&B, 0, sizeof B);
    B.d = d;
    B.in = in;
    B.w = w;
    for (n = -1; (n = st3d_child(d, top, "Element", n)) >= 0; ) nelem++;
    ok = load_artic(d, &A, nelem, w);
    for (e = 0, n = -1; ok && !B.full && (n = st3d_child(d, top, "Element", n)) >= 0; e++) {
        int release;
        if (get_int(d, n, "Mute", 0) != 0) continue;
        if (st3d_attr(d, n, "ElementType", s, sizeof s) && strcmp(s, "ElementSampled") != 0) {
            warn(w, "element type not supported", s);
            continue;
        }
        release = st3d_attr(d, n, "TriggerModeType", s, sizeof s) && strcmp(s, "TriggerNoteOff") == 0;
        combine(&A, e, release, &P, w);
        if (!P.mute) ok = build_element(&B, &P, e, n);
    }
    free_artic(&A);
    free(B.take);
    free(B.id);
    return ok;
}

/* ==== instrument ========================================================== */

/* Last whole number followed by "bpm" (spaces and '_' between them). */
static float path_bpm(const char *p)
{
    float bpm = 0.0f;
    while (*p) {
        float v = 0.0f;
        if (!is_digit((unsigned char)*p)) { p++; continue; }
        for (; is_digit((unsigned char)*p); p++) if (v < 1e6f) v = v * 10.0f + (float)(*p - '0');
        while (*p == ' ' || *p == '_') p++;
        if (fold((unsigned char)p[0]) == 'b' && fold((unsigned char)p[1]) == 'p' &&
            fold((unsigned char)p[2]) == 'm') bpm = v;
    }
    return bpm;
}

int st3d_load(st3d_inst_t *in, const st3d_doc_t *d, const char *path, const st3d_warn_t *w)
{
    loader_t L;
    warner_t wr;
    int ok;

    if (!in) return -1;
    memset(in, 0, sizeof *in);
    if (!d || d->root < 0) return -1;
    if (!path) path = "";
    wr.w = w;
    wr.count = 0;
    st3d_attr(d, d->root, "Name", in->name, sizeof in->name);
    in->loop_bpm = path_bpm(path);

    memset(&L, 0, sizeof L);
    L.d = d;
    L.w = &wr;
    ok = strlen(path) < 0x7fffffff && load_waves(in, &L, path);
    free(L.str.s);
    free(L.wave);
    free(L.pack);
    if (ok) ok = load_zones(in, d, &wr);
    if (!ok) st3d_unload(in);
    return ok ? 0 : -1;
}

void st3d_unload(st3d_inst_t *in)
{
    if (!in) return;
    free(in->waves);                             /* its strings are in the same block */
    free(in->zones);
    memset(in, 0, sizeof *in);
}
