/* sp_delta.c - learn the differential codec delta table from the user's
 * sample files (see sp_delta.h). Clean-room: written only from
 * specs_pub/engine_stw.md and specs_pub/engine_sti.md.
 *
 * Unknowns. The spec states delta[128] = 0 and delta[128+k] = -delta[128-k]
 * (k = 1..127). The learner uses that symmetry, so there are 128 unknowns:
 *   v[j] = delta[129 + j] for j = 0..126, and v[127] = delta[0].
 * Code c contributes +1 to v[c-129] (c > 128), +1 to v[127] (c == 0),
 * -1 to v[127-c] (1 <= c <= 127), nothing for c == 128. If the files did not
 * follow the symmetry, the residual check below rejects the solution.
 *
 * Equations. For each a == 1 block, each channel and each k = 0..62 with
 * table[k] < table[k+1] <= stored frames:
 *   pair[k+1] - pair[k] = sum of delta[codes in [table[k], table[k+1])]
 * (spec 6.2: the encoder keeps its state inside int16, no wrap). Only the
 * first table[63] frames of a block are read (about 126 ms), so a whole
 * library costs a few tens of MB of reads.
 *
 * Solving. Normal equations N v = b are accumulated in int64 and solved by
 * Gauss-Jordan elimination in long double. A pivot variable is "determined"
 * when no free column touches its row; its value must be an integer within
 * int16. The residual sum of squares must be zero, else nothing is trusted.
 */
#include "sp_delta.h"

#include <dirent.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#define SP_FSEEK _fseeki64
#else
#define SP_FSEEK fseeko
#endif

#define NV 128                    /* unknowns */
#define HDR 516                   /* a == 1 block header (spec 4) */
#define CACHE_NAME "st_delta_cache.bin"
#define CACHE_MAGIC 0x4c445053u   /* "SPDL" */
#define CACHE_VER 1u
#define MAX_DEPTH 10

typedef struct {
    char *key;                    /* path relative to the library root */
    uint64_t size;                /* .stw size when learned */
} seen_t;

static struct {
    int64_t n[NV][NV];            /* normal matrix */
    int64_t b[NV];                /* right-hand side */
    int64_t yy;                   /* sum of y^2 */
    int64_t neq;                  /* equations */
    seen_t *seen;
    int nseen, capseen;
    int dirty;
    char cache_path[1024];
    int16_t table[256];
    uint8_t known[256];
    int nknown;
    char status[96];
} g;

static void sp_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[samplepanzer] ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static int16_t les16(const uint8_t *p)
{
    return (int16_t)(uint16_t)(p[0] | p[1] << 8);
}

/* ---- seen-file list --------------------------------------------------- */

static int seen_find(const char *key, uint64_t size)
{
    int i;
    for (i = 0; i < g.nseen; i++)
        if (g.seen[i].size == size && strcmp(g.seen[i].key, key) == 0) return 1;
    return 0;
}

static int seen_add(const char *key, uint64_t size)
{
    char *k;
    if (g.nseen == g.capseen) {
        int cap = g.capseen ? 2 * g.capseen : 256;
        seen_t *p = realloc(g.seen, (size_t)cap * sizeof *p);
        if (!p) return -1;
        g.seen = p;
        g.capseen = cap;
    }
    k = malloc(strlen(key) + 1);
    if (!k) return -1;
    strcpy(k, key);
    g.seen[g.nseen].key = k;
    g.seen[g.nseen].size = size;
    g.nseen++;
    return 0;
}

/* ---- equations -------------------------------------------------------- */

/* Variable index and sign of a code byte; returns 0 for code 128. */
static int code_var(int c, int *j)
{
    if (c == 128) return 0;
    if (c > 128) { *j = c - 129; return 1; }
    if (c == 0) { *j = 127; return 1; }
    *j = 127 - c;
    return -1;
}

static void add_equation(const uint8_t *codes, int stride, uint32_t t0, uint32_t t1, int y)
{
    int32_t cnt[NV];
    int idx[NV], m = 0, i, k;
    uint32_t t;
    memset(cnt, 0, sizeof cnt);
    for (t = t0; t < t1; t++) {
        int j, s = code_var(codes[(size_t)t * (size_t)stride], &j);
        if (!s) continue;
        if (!cnt[j]) idx[m++] = j;
        cnt[j] += s;
        if (!cnt[j]) {                       /* +1 and -1 cancelled: drop */
            for (i = 0; i < m; i++)
                if (idx[i] == j) { idx[i] = idx[--m]; break; }
        }
    }
    for (i = 0; i < m; i++) {
        int a = idx[i];
        g.b[a] += (int64_t)cnt[a] * y;
        for (k = 0; k < m; k++) g.n[a][idx[k]] += (int64_t)cnt[a] * cnt[idx[k]];
    }
    g.yy += (int64_t)y * y;
    g.neq++;
}

/* One a == 1 block: header + codes of the first table[63] frames. */
static void learn_block(FILE *f, uint64_t off, uint32_t ch, uint32_t blk)
{
    uint8_t hdr[HDR];
    uint32_t table[64], avail, need = 0;
    uint8_t *codes;
    int k, c;
    if (blk < HDR || ch < 1 || ch > 2) return;
    if (SP_FSEEK(f, (long long)off, SEEK_SET) != 0 || fread(hdr, 1, HDR, f) != HDR) return;
    for (k = 0; k < 64; k++) table[k] = le32(hdr + 4 * k);
    avail = (blk - HDR) / ch;
    for (k = 0; k < 63; k++)
        if (table[k] < table[k + 1] && table[k + 1] <= avail && table[k + 1] > need) need = table[k + 1];
    if (!need) return;
    codes = malloc((size_t)need * ch);
    if (!codes) return;
    if (fread(codes, 1, (size_t)need * ch, f) == (size_t)need * ch) {
        for (c = 0; c < (int)ch; c++)
            for (k = 0; k < 63; k++) {
                uint32_t t0 = table[k], t1 = table[k + 1];
                /* pair[k] = (int16 left, int16 right) at 0x100 + 4k */
                int y;
                if (!(t0 < t1 && t1 <= need)) continue;
                y = les16(hdr + 0x100 + 4 * (k + 1) + 2 * c) - les16(hdr + 0x100 + 4 * k + 2 * c);
                add_equation(codes + c, (int)ch, t0, t1, y);
            }
    }
    free(codes);
}

static uint8_t *read_all(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    long n;
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    buf = malloc((size_t)n + 1);
    if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) { free(buf); buf = NULL; }
    fclose(f);
    if (buf) *size = (size_t)n;
    return buf;
}

/* .stw next to the .sti: same base name, extension .stw or .STW. */
static FILE *open_stw(const char *sti_path, uint64_t *size)
{
    char p[1024];
    size_t n = strlen(sti_path);
    FILE *f;
    struct stat st;
    if (n < 4 || n >= sizeof p) return NULL;
    memcpy(p, sti_path, n + 1);
    memcpy(p + n - 4, ".stw", 4);
    f = fopen(p, "rb");
    if (!f) {
        memcpy(p + n - 4, ".STW", 4);
        f = fopen(p, "rb");
    }
    if (f && stat(p, &st) == 0) *size = (uint64_t)st.st_size;
    return f;
}

int sp_delta_learn_preset(const char *sti_path, const char *key)
{
    size_t size = 0;
    uint8_t *d;
    uint32_t ver, nsample, body, zstride, i;
    uint64_t zoff, off = 0, stw_size = 0;
    int64_t before = g.neq;
    FILE *f;
    if (!sti_path) return 0;
    if (!key) key = sti_path;
    f = open_stw(sti_path, &stw_size);
    if (!f) return 0;
    if (seen_find(key, stw_size)) { fclose(f); return 0; }
    d = read_all(sti_path, &size);
    /* spec engine_sti 3: magic "ST1I" (bytes 49 31 54 53), version 0x101/0x200 */
    if (!d || size < 0x130 || le32(d) != 0x53543149u) goto done;
    ver = le32(d + 4);
    if (ver == 0x200) zstride = 0x28;
    else if (ver == 0x101) zstride = 0x20;
    else goto done;
    nsample = le32(d + 0x88);
    body = le32(d + 0x98);
    /* spec engine_sti 2: zones are the last section of the body */
    if ((uint64_t)0x130 + body > size || (uint64_t)nsample * zstride > body) goto done;
    zoff = (uint64_t)0x130 + body - (uint64_t)nsample * zstride;
    for (i = 0; i < nsample; i++) {
        const uint8_t *r = d + zoff + (uint64_t)i * zstride;
        uint32_t a = le32(r), ch = le32(r + 4), blk = le32(r + 0x0c);
        if (off + blk > stw_size) break;
        if (a == 1) learn_block(f, off, ch, blk);
        off += blk;                   /* blocks are contiguous (spec engine_stw 2) */
    }
    if (seen_add(key, stw_size) == 0) g.dirty = 1;
done:
    free(d);
    fclose(f);
    return g.neq > before;
}

/* ---- library walk ----------------------------------------------------- */

static int ends_with_sti(const char *name)
{
    size_t n = strlen(name);
    return n > 4 && name[n - 4] == '.' && (name[n - 3] | 32) == 's' && (name[n - 2] | 32) == 't' &&
           (name[n - 1] | 32) == 'i';
}

static void walk(const char *root, const char *rel, int depth, int *added)
{
    char dir[1024], path[1024], key[1024];
    DIR *dp;
    struct dirent *e;
    if (depth > MAX_DEPTH) return;
    if (snprintf(dir, sizeof dir, "%s%s%s", root, *rel ? "/" : "", rel) >= (int)sizeof dir) return;
    dp = opendir(dir);
    if (!dp) return;
    while ((e = readdir(dp)) != NULL) {
        struct stat st;
        if (e->d_name[0] == '.') continue;
        if (snprintf(path, sizeof path, "%s/%s", dir, e->d_name) >= (int)sizeof path) continue;
        if (snprintf(key, sizeof key, "%s%s%s", rel, *rel ? "/" : "", e->d_name) >= (int)sizeof key) continue;
        if (stat(path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) walk(root, key, depth + 1, added);
        else if (ends_with_sti(e->d_name)) *added += sp_delta_learn_preset(path, key);
    }
    closedir(dp);
}

/* ---- cache ------------------------------------------------------------ */

static void cache_load(void)
{
    FILE *f = fopen(g.cache_path, "rb");
    uint32_t h[4];
    int i;
    if (!f) return;
    if (fread(h, 4, 4, f) != 4 || h[0] != CACHE_MAGIC || h[1] != CACHE_VER || h[2] != NV ||
        fread(&g.neq, 8, 1, f) != 1 || fread(&g.yy, 8, 1, f) != 1 ||
        fread(g.n, sizeof g.n, 1, f) != 1 || fread(g.b, sizeof g.b, 1, f) != 1)
        goto bad;
    for (i = 0; i < (int)h[3]; i++) {
        uint32_t len;
        uint64_t size;
        char key[1024];
        if (fread(&len, 4, 1, f) != 1 || len >= sizeof key || fread(key, 1, len, f) != len ||
            fread(&size, 8, 1, f) != 1)
            goto bad;
        key[len] = 0;
        if (seen_add(key, size) != 0) goto bad;
    }
    fclose(f);
    return;
bad:
    fclose(f);
    sp_log("codec cache unreadable, relearning: %s", g.cache_path);
    memset(g.n, 0, sizeof g.n);
    memset(g.b, 0, sizeof g.b);
    g.yy = g.neq = 0;
    for (i = 0; i < g.nseen; i++) free(g.seen[i].key);
    g.nseen = 0;
}

static void cache_save(void)
{
    char tmp[1100];
    FILE *f;
    uint32_t h[4];
    int i, ok;
    if (!g.dirty || !g.cache_path[0]) return;
    snprintf(tmp, sizeof tmp, "%s.tmp", g.cache_path);
    f = fopen(tmp, "wb");
    if (!f) { sp_log("cannot write %s", tmp); return; }
    h[0] = CACHE_MAGIC; h[1] = CACHE_VER; h[2] = NV; h[3] = (uint32_t)g.nseen;
    ok = fwrite(h, 4, 4, f) == 4 && fwrite(&g.neq, 8, 1, f) == 1 && fwrite(&g.yy, 8, 1, f) == 1 &&
         fwrite(g.n, sizeof g.n, 1, f) == 1 && fwrite(g.b, sizeof g.b, 1, f) == 1;
    for (i = 0; ok && i < g.nseen; i++) {
        uint32_t len = (uint32_t)strlen(g.seen[i].key);
        ok = fwrite(&len, 4, 1, f) == 1 && fwrite(g.seen[i].key, 1, len, f) == len &&
             fwrite(&g.seen[i].size, 8, 1, f) == 1;
    }
    if (fclose(f) != 0) ok = 0;
    remove(g.cache_path);             /* rename does not replace on Windows */
    if (!ok || rename(tmp, g.cache_path) != 0) { sp_log("cannot save %s", g.cache_path); return; }
    g.dirty = 0;
}

/* ---- solver ----------------------------------------------------------- */

static int solve(void)
{
    static long double m[NV][NV + 1];
    int piv[NV], isfree[NV], nrow = 0, r, c, i;
    long double maxd = 0, tol, rss;
    memset(g.known, 0, sizeof g.known);
    memset(g.table, 0, sizeof g.table);
    g.known[128] = 1;                 /* delta[128] = 0 (spec 6.3) */
    g.nknown = 1;
    for (r = 0; r < NV; r++) {
        for (c = 0; c < NV; c++) m[r][c] = (long double)g.n[r][c];
        m[r][NV] = (long double)g.b[r];
        if (m[r][r] > maxd) maxd = m[r][r];
    }
    if (maxd == 0) return g.nknown;
    tol = maxd * 1e-12L;
    for (c = 0; c < NV; c++) {
        int best = -1;
        long double bv = tol;
        isfree[c] = 1;
        for (r = nrow; r < NV; r++)
            if (fabsl(m[r][c]) > bv) { bv = fabsl(m[r][c]); best = r; }
        if (best < 0) continue;
        if (best != nrow)
            for (i = 0; i <= NV; i++) { long double t = m[best][i]; m[best][i] = m[nrow][i]; m[nrow][i] = t; }
        for (i = NV; i >= c; i--) m[nrow][i] /= m[nrow][c];
        for (r = 0; r < NV; r++) {
            long double f = m[r][c];
            if (r == nrow || f == 0) continue;
            for (i = c; i <= NV; i++) m[r][i] -= f * m[nrow][i];
        }
        piv[nrow++] = c;
        isfree[c] = 0;
    }
    /* Residual of the solution with free variables at 0: yy - v.b */
    rss = (long double)g.yy;
    for (r = 0; r < nrow; r++) rss -= m[r][NV] * (long double)g.b[piv[r]];
    if (fabsl(rss) > 0.5L + 1e-12L * (long double)g.yy) {
        sp_log("codec equations inconsistent (residual %.3Lg): table not trusted", rss);
        return g.nknown;
    }
    for (r = 0; r < nrow; r++) {
        int j = piv[r], ok = 1, code;
        long double v = m[r][NV], q = roundl(v);
        for (c = 0; c < NV; c++)
            if (isfree[c] && fabsl(m[r][c]) > 1e-9L) { ok = 0; break; }
        if (!ok || fabsl(v - q) > 1e-3L || q > 32767 || q < -32767) continue;
        code = j == 127 ? 0 : 129 + j;
        g.table[code] = (int16_t)q;
        g.known[code] = 1;
        g.nknown++;
        if (code != 0) {              /* mirror code 256 - code */
            g.table[256 - code] = (int16_t)-q;
            g.known[256 - code] = 1;
            g.nknown++;
        }
    }
    return g.nknown;
}

static void set_status(void)
{
    snprintf(g.status, sizeof g.status, "codec table: %d/256 codes (%d files)", g.nknown, g.nseen);
}

/* ---- public API ------------------------------------------------------- */

int sp_delta_init(const char *data_dir, const char *library_dir)
{
    sp_delta_shutdown();
    if (data_dir) snprintf(g.cache_path, sizeof g.cache_path, "%s/%s", data_dir, CACHE_NAME);
    if (g.cache_path[0]) cache_load();
    solve();
    if (g.nknown < 256 && library_dir) {
        int added = 0;
        walk(library_dir, "", 0, &added);
        if (g.dirty) {
            cache_save();
            solve();
        }
    }
    set_status();
    if (g.nknown < 256)
        sp_log("%s: blocks using an unknown code will be silent", g.status);
    return g.nknown;
}

int sp_delta_commit(void)
{
    if (g.dirty) {
        cache_save();
        solve();
        set_status();
    }
    return g.nknown;
}

const int16_t *sp_delta_table(void)
{
    return g.nknown > 1 ? g.table : NULL;
}

int sp_delta_known(uint8_t code)
{
    return g.known[code];
}

int sp_delta_codes_ok(const uint8_t *codes, size_t n)
{
    size_t i;
    if (g.nknown == 256) return 1;
    for (i = 0; i < n; i++)
        if (!g.known[codes[i]]) return 0;
    return 1;
}

const char *sp_delta_status(void)
{
    return g.status;
}

void sp_delta_shutdown(void)
{
    int i;
    for (i = 0; i < g.nseen; i++) free(g.seen[i].key);
    free(g.seen);
    memset(&g, 0, sizeof g);
}
