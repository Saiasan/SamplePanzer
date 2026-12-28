/* fmt_st3_key.c - access to the files of the user's SampleTank 3 library: the
 * text of a .st3i, the tables of the plugin file and the entries of its
 * application pack. No key is stored here: it is read from the copy of
 * "SampleTank 3.vpa" that the user places in the library (a parent folder of
 * the instrument). */
#include "fmt_region.h"

#include <dirent.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ---- Blowfish ------------------------------------------------------------ */

typedef struct { uint32_t P[18], S[4][256]; } bf_t;

#define BF_F(c, x) ((((c)->S[0][(x) >> 24] + (c)->S[1][((x) >> 16) & 255]) ^ (c)->S[2][((x) >> 8) & 255]) + (c)->S[3][(x) & 255])

static void bf_enc(const bf_t *c, uint32_t *L, uint32_t *R)
{
    uint32_t l = *L, r = *R, t;
    int i;
    for (i = 0; i < 16; i++) { l ^= c->P[i]; r ^= BF_F(c, l); t = l; l = r; r = t; }
    t = l; l = r; r = t;
    *R = r ^ c->P[16]; *L = l ^ c->P[17];
}

static void bf_dec(const bf_t *c, uint32_t *L, uint32_t *R)
{
    uint32_t l = *L, r = *R, t;
    int i;
    for (i = 17; i > 1; i--) { l ^= c->P[i]; r ^= BF_F(c, l); t = l; l = r; r = t; }
    t = l; l = r; r = t;
    *R = r ^ c->P[1]; *L = l ^ c->P[0];
}

/* c holds the initial tables (P then S) on entry */
static void bf_setkey(bf_t *c, const uint8_t *k, int n)
{
    uint32_t l = 0, r = 0, d;
    int i, j, p = 0;
    for (i = 0; i < 18; i++) {
        for (d = 0, j = 0; j < 4; j++) d = d << 8 | k[p++ % n];
        c->P[i] ^= d;
    }
    for (i = 0; i < 18; i += 2) { bf_enc(c, &l, &r); c->P[i] = l; c->P[i + 1] = r; }
    for (j = 0; j < 4; j++)
        for (i = 0; i < 256; i += 2) { bf_enc(c, &l, &r); c->S[j][i] = l; c->S[j][i + 1] = r; }
}

static uint32_t rd_be(const uint8_t *b) { return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3]; }
static uint32_t rd_le(const uint8_t *b) { return (uint32_t)b[3] << 24 | (uint32_t)b[2] << 16 | (uint32_t)b[1] << 8 | b[0]; }
static void wr_be(uint8_t *b, uint32_t v) { b[0] = (uint8_t)(v >> 24); b[1] = (uint8_t)(v >> 16); b[2] = (uint8_t)(v >> 8); b[3] = (uint8_t)v; }

/* CBC decryption of n bytes (multiple of 8) */
static void bf_cbc(const bf_t *c, const uint8_t *iv, const uint8_t *in, uint8_t *out, size_t n)
{
    uint32_t pl = rd_be(iv), pr = rd_be(iv + 4), cl, cr, l, r;
    size_t i;
    for (i = 0; i + 8 <= n; i += 8) {
        cl = rd_be(in + i); cr = rd_be(in + i + 4);
        l = cl; r = cr;
        bf_dec(c, &l, &r);
        wr_be(out + i, l ^ pl); wr_be(out + i + 4, r ^ pr);
        pl = cl; pr = cr;
    }
}

/* ---- key from the .vpa (cached) ------------------------------------------ */

#define VPA_NAME "SampleTank 3.vpa"
/* The key is 16 bytes stored somewhere before the P table: at a distance that
 * changes with the version of the plugin file. The known ones are tried first,
 * then every aligned place of the window. */
static const long KEY_BACK[2] = { 0x580, 0x2e68 };
#define KEY_WIN 0x10000

static pthread_mutex_t key_lock = PTHREAD_MUTEX_INITIALIZER;
static char key_vpa[FMT_PATH];       /* vpa the cached key comes from */
static bf_t key_bf;                  /* key schedule, read only once set */
static int key_ok;

/* where the vpa is looked for and noted (fmt_st3_vpa_hint), under key_lock */
static char hint_dir[FMT_PATH], hint_memo[FMT_PATH];

/* The tables the effects read, for the versions of the plugin file that keep
 * them elsewhere: place in the version first studied, size (floats), checksum
 * of the content. Two tables are cut in rows, which some versions store in
 * another order. Sorted by size: one pass over the file per size. */
static const struct { uint32_t off, n; uint64_t sum; } VPA_PART[] = {
    {0x8e5930, 11, 0x6bf7b80a353d18b6u}, {0x8d9b10, 17, 0x979e5024806b9c70u},
    {0x8dc100, 46, 0x442d8d36f517a08au}, {0x8d9c50, 47, 0x11f9450efda43c66u},
    {0x8e5280, 67, 0x6feb432e06aa86a0u}, {0x8e5440, 81, 0xfb0023f0f2cab062u},
    {0x8e56c0, 81, 0x8246e4313d8e754bu}, {0x8d9910, 101, 0xe9d57b327c1ecf4cu},
    {0x872890, 144, 0x4270ab6147db27b4u}, {0x8e5e58, 280, 0x4f4749963e11ba58u},
    {0x82c470, 501, 0xaf2e4fa8fa3f23f9u}, {0x892910, 501, 0x6763fbb8d061e0d7u},
    {0x8b31a0, 881, 0xc9aab1b1f2224592u}, {0x850860, 999, 0x5d283ff55cb13fabu},
    {0x84c9c0, 1001, 0xde61c559c3545c6eu}, {0x84d970, 1001, 0x7e9d0b564bc97910u},
    {0x84e920, 1001, 0x8b595e95f692216eu}, {0x84f8c0, 1001, 0xc2285d16c15cb728u},
    {0x8718e0, 1001, 0xb224673f25e77cf3u}, {0x8b68e0, 1001, 0x3901b7319a24a68au},
    {0x8b7890, 1001, 0x47e58344c7599f45u}, {0x8b8840, 1001, 0x41539c51fea3e3d4u},
    {0x8da080, 1001, 0x64d14795b07ab40eu}, {0x8db150, 1001, 0x2447ca0dbfd947a7u},
    {0x8dc2c0, 1001, 0xcd7d2cb9c2596b68u}, {0x8de460, 1001, 0xebe74fdbc9e3ca30u},
    {0x8e35d0, 1001, 0x55e1500d5395fdccu}, {0x813e70, 1024, 0x8df7079f54230228u},
    {0x814f70, 1024, 0xa90c13cd34a20174u}, {0x816060, 1024, 0x1b91b29f44b9d6bcu},
    {0x817140, 1024, 0x97665b4c708da6b4u}, {0x818270, 1024, 0xc03bda309c7b6a4bu},
    {0x8b3f70, 1121, 0x99f108c62bc6f881u}, {0x8b5100, 1121, 0xf5a61a438611321cu},
    {0x82cc50, 1201, 0xe880ca3325f15f0fu}, {0x82df20, 1201, 0x695be30e3692d934u},
    {0x82f1f0, 1201, 0xeb1d176b672df6a5u}, {0x8304c0, 1201, 0x60a3fe205798b9a4u},
    {0x831790, 1201, 0x388b1de9bea72183u}, {0x832a60, 1201, 0x89a01592110ff6c2u},
    {0x833d30, 1201, 0xe489f8a157b84d97u}, {0x835000, 1201, 0xbfae340394ae00feu},
    {0x8362d0, 1201, 0xe09c234f242bcba5u}, {0x8375a0, 1201, 0x305ea7d16a71e5f0u},
    {0x838870, 1201, 0x864f63460da81506u}, {0x839b40, 1201, 0xf84951388393dea5u},
    {0x83ae10, 1201, 0xe05e2a41b898cab2u}, {0x83c0e0, 1201, 0xc2ab3bb78b35c1a7u},
    {0x83d3b0, 1201, 0x91bed47ed0b7261cu}, {0x83e680, 1201, 0xdfc5353212716c26u},
    {0x83f950, 1201, 0x36958c4e26dabf14u}, {0x840c20, 1201, 0xe92ae22744cd9fffu},
    {0x841ef0, 1201, 0xd555046e7d4618fcu}, {0x8431c0, 1201, 0x3c27164bab6cfbd1u},
    {0x844490, 1201, 0x351b6de2e5d5b74fu}, {0x845760, 1201, 0xc512fb92dcc17a04u},
    {0x846a30, 1201, 0x4a477aa10a128240u}, {0x847d00, 1201, 0xc8740635c063191au},
    {0x848fd0, 1201, 0x5c140d160cde575au}, {0x84a2a0, 1201, 0x8fcb110a75a92198u},
    {0x84b570, 1201, 0xc4f7a591a93c8237u}, {0x856740, 1201, 0x1ee7d001a4a3fe48u},
    {0x872d20, 1201, 0xde06978102c214b5u}, {0x873ff0, 1201, 0x4fb99b0a9e785429u},
    {0x8752c0, 1201, 0xa0b88f908c49d6bfu}, {0x876590, 1201, 0xeae9678f6ede8865u},
    {0x877860, 1201, 0xb02df20aaa3e5051u}, {0x878b30, 1201, 0x6350f46f69e20cacu},
    {0x879e00, 1201, 0xe2ce026cd9446959u}, {0x87b0d0, 1201, 0xf7d29338500668ccu},
    {0x87c3a0, 1201, 0x1e79f25f32b60ef1u}, {0x87d670, 1201, 0xdcee64409b29f9d9u},
    {0x87e940, 1201, 0x2e114c20be8ee8cdu}, {0x87fc10, 1201, 0xaa46bc9e6b93af88u},
    {0x880ee0, 1201, 0xde35e8e4b9266766u}, {0x8821b0, 1201, 0xd4e1f374e2b3b50eu},
    {0x883480, 1201, 0xb92e2db30de51e86u}, {0x884750, 1201, 0xd2a1a7e602d58e91u},
    {0x885a20, 1201, 0x155f2ed7907972c7u}, {0x886cf0, 1201, 0x4cab88a622e9b634u},
    {0x887fc0, 1201, 0xcafe9ad0b37e16b0u}, {0x889290, 1201, 0x05350c8ad1a22955u},
    {0x88a560, 1201, 0x1954571e76b78473u}, {0x88b830, 1201, 0x149b3e6c44187c86u},
    {0x88cb00, 1201, 0x8f81618dc8ee6b23u}, {0x88ddd0, 1201, 0x06711c5546dbaaa9u},
    {0x88f0a0, 1201, 0x73db8e8a93d31e6du}, {0x890370, 1201, 0x814fea436b1ed470u},
    {0x891640, 1201, 0x08c87222e311c09fu}, {0x898020, 1201, 0x84db9d9d9955f392u},
    {0x8d35d0, 1201, 0xe2849bdd07a85c96u}, {0x8e6380, 2001, 0xa958748f42b26ed6u},
    {0x8df410, 2201, 0xe839ffef4106974au},
};
#define NPART (int)(sizeof VPA_PART / sizeof VPA_PART[0])
#define ROLL 0x9E3779B97F4A7C15u

/* Places found in the vpa, kept from one session to the next in the file
 * <memo>.pos, so that a vpa is searched only once: no content, only places.
 * What is read there is checked again; a wrong place starts a new search. */
static pthread_mutex_t part_lock = PTHREAD_MUTEX_INITIALIZER;
static char part_vpa[FMT_PATH + 32];     /* the vpa they belong to (all under part_lock) */
static long part_size;
static long part_tab, part_back;         /* cipher tables, key = that many bytes before; 0 unknown */
static int part_have;                    /* part_at is filled */
static long part_at[sizeof VPA_PART / sizeof VPA_PART[0]];   /* -1 absent */

static int pos_file(char *out, size_t n)
{
    int ok;
    pthread_mutex_lock(&key_lock);
    ok = hint_memo[0] != 0;
    snprintf(out, n, "%s.pos", hint_memo);
    pthread_mutex_unlock(&key_lock);
    return ok;
}

/* changes with the table list: places kept by another build are searched again */
static uint32_t part_id(void)
{
    uint64_t h = NPART;
    int k;
    for (k = 0; k < NPART; k++) h = h * ROLL + VPA_PART[k].sum;
    return (uint32_t)(h >> 32);
}

/* the places of this vpa: those in memory, else those of the file, else none */
static void pos_load(const char *vpa, long size)
{
    char name[FMT_PATH + 8], line[FMT_PATH + 64];
    unsigned id;
    long sz, at[sizeof VPA_PART / sizeof VPA_PART[0]];
    int k, have;
    FILE *f;
    if (!strcmp(part_vpa, vpa) && part_size == size) return;
    snprintf(part_vpa, sizeof part_vpa, "%s", vpa);
    part_size = size;
    part_tab = part_back = 0;
    part_have = 0;
    if (!pos_file(name, sizeof name) || (f = fmt_fopen(name)) == NULL) return;
    if (fgets(line, sizeof line, f)) {
        long tab, back;
        line[strcspn(line, "\r\n")] = 0;
        if (!strcmp(line, vpa) && fscanf(f, "%ld %ld %ld %x %d", &sz, &tab, &back, &id, &have) == 5 && sz == size) {
            if (tab > 0 && back >= 16 && back <= KEY_WIN && tab >= back) part_tab = tab, part_back = back;
            for (k = 0; have == 1 && k < NPART; k++)
                if (fscanf(f, "%ld", &at[k]) != 1 || at[k] < -1 || at[k] >= size) have = 0;
            if (have == 1 && id == part_id()) {
                memcpy(part_at, at, sizeof at);
                part_have = 1;
            }
        }
    }
    fclose(f);
}

static void pos_save(void)
{
    char name[FMT_PATH + 8], tmp[FMT_PATH + 16];
    int k, ok;
    FILE *f;
    if (!pos_file(name, sizeof name)) return;
    snprintf(tmp, sizeof tmp, "%s.new", name);
    if ((f = fopen(tmp, "wb")) == NULL) return;
    fprintf(f, "%s\n%ld %ld %ld %x %d\n", part_vpa, part_size, part_tab, part_back, (unsigned)part_id(), part_have);
    for (k = 0; part_have && k < NPART; k++) fprintf(f, "%ld\n", part_at[k]);
    ok = !ferror(f);
    if (fclose(f) != 0) ok = 0;
    if (ok && rename(tmp, name) != 0) {      /* some systems do not replace */
        remove(name);
        ok = rename(tmp, name) == 0;
    }
    if (!ok) remove(tmp);
}

/* finds every part in f; under part_lock */
static void vpa_locate(FILE *f, long size)
{
    uint8_t *d, h[40];
    long from = 0, len = size, pe;
    int a, b, k;
    for (k = 0; k < NPART; k++) part_at[k] = -1;
    /* the section of the constants, else the whole file */
    if (fseek(f, 0x3c, SEEK_SET) == 0 && fread(h, 1, 4, f) == 4 && (pe = (long)(rd_le(h) & 0xffffff)) > 0 &&
        fseek(f, pe, SEEK_SET) == 0 && fread(h, 1, 24, f) == 24 && !memcmp(h, "PE\0\0", 4)) {
        int ns = h[6] | h[7] << 8;
        if (fseek(f, pe + 24 + (h[20] | h[21] << 8), SEEK_SET) == 0)
            for (; ns > 0 && fread(h, 1, 40, f) == 40; ns--)
                if (!memcmp(h, ".rdata\0", 8)) {
                    uint32_t n = rd_le(h + 16), o = rd_le(h + 20);
                    if (o < (uint32_t)size && n <= (uint32_t)size - o) from = (long)o, len = (long)n;
                    break;
                }
    }
    if (len < 4 || (d = malloc((size_t)len)) == NULL) return;
    if (fseek(f, from, SEEK_SET) == 0 && fread(d, 1, (size_t)len, f) == (size_t)len) {
        long i, nw = len / 4;
        for (a = 0; a < NPART; a = b) {
            uint32_t n = VPA_PART[a].n, j;
            uint64_t s = 0, out = 1;
            for (b = a; b < NPART && VPA_PART[b].n == n; b++) {}
            for (j = 0; j < n; j++) out *= ROLL;
            for (i = 0; i < nw; i++) {
                s = s * ROLL + rd_le(d + 4 * i);
                if (i >= (long)n) s -= out * rd_le(d + 4 * (i - (long)n));
                if (i + 1 < (long)n) continue;
                for (k = a; k < b; k++)
                    if (s == VPA_PART[k].sum && part_at[k] < 0) part_at[k] = from + 4 * (i + 1 - (long)n);
            }
        }
    }
    free(d);
}

/* the first 8 bytes decrypt to the start of an instrument ("<?xml") or of a
 * WAV file whose size fits, with this key */
static int key_fits(const bf_t *c, const uint8_t *d, size_t n)
{
    uint8_t o[8];
    if (n < 36) return 0;
    bf_cbc(c, d + 20, d + 28, o, 8);
    if (!memcmp(o, "RIFF", 4)) return rd_le(o + 4) <= n && rd_le(o + 4) + 64 >= rd_le(d + 16);
    return !memcmp(o, "<?xml", 5);
}

static int key_try(const bf_t *t, const uint8_t *key, const uint8_t *d, size_t n, bf_t *c)
{
    *c = *t;
    bf_setkey(c, key, 16);
    return key_fits(c, d, n);
}

/* tables at 'pos' of the vpa and the key before them that decrypts d: the
 * distance of the key (0: not found). back != 0: only at that distance. */
static long vpa_tables(FILE *f, long pos, long back, const uint8_t *d, size_t n, bf_t *c)
{
    uint8_t *tab, *win;
    size_t len = 72 + 4096;
    int i, j;
    uint32_t l = 0, r = 0;
    long w = back ? back : pos < KEY_WIN ? pos & ~7L : KEY_WIN, a, ok = 0;
    bf_t t;
    if (pos < w || (tab = malloc(len + (size_t)w)) == NULL) return 0;
    win = tab + len;                     /* win[w] = byte pos */
    if (fseek(f, pos - w, SEEK_SET) == 0 && fread(win, 1, (size_t)w, f) == (size_t)w && fread(tab, 1, len, f) == len) {
        for (i = 0; i < 18; i++) t.P[i] = rd_le(tab + 4 * i);
        for (j = 0; j < 4; j++)
            for (i = 0; i < 256; i++) t.S[j][i] = rd_le(tab + 72 + j * 1024 + 4 * i);
        if (t.P[0] == 0x243F6A88u && t.S[0][0] == 0xD1310BA6u) {
            bf_t z = t;
            bf_setkey(&z, (const uint8_t *)"\0\0\0\0\0\0\0\0", 8);
            bf_enc(&z, &l, &r);      /* known answer: key 0, block 0 */
            if (l == 0x4EF99745u && r == 0x6198DD78u) {
                if (back && key_try(&t, win, d, n, c)) ok = back;
                for (i = 0; i < 2 && !back && !ok; i++)
                    if (KEY_BACK[i] <= w && key_try(&t, win + w - KEY_BACK[i], d, n, c)) ok = KEY_BACK[i];
                for (a = 16; a <= w && !back && !ok; a += 8)
                    if (key_try(&t, win + w - a, d, n, c)) ok = a;
            }
        }
    }
    free(tab);
    return ok;
}

/* scans the vpa for the Blowfish P table (pattern), keeps the first key
 * that decrypts d */
static int vpa_key(const char *vpa, const uint8_t *d, size_t n, bf_t *out)
{
    static const uint8_t pat[8] = { 0x88, 0x6A, 0x3F, 0x24, 0xD3, 0x08, 0xA3, 0x85 };
    enum { CH = 1 << 20 };
    FILE *f = fmt_fopen(vpa);
    uint8_t *buf;
    long base = 0, size, back;
    size_t have = 0, k;
    int found = -1;
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) <= 0) { fclose(f); return -1; }
    pthread_mutex_lock(&part_lock);
    pos_load(vpa, size);
    if (part_tab && vpa_tables(f, part_tab, part_back, d, n, out)) found = 0;
    pthread_mutex_unlock(&part_lock);
    if (found == 0) { fclose(f); return 0; }
    rewind(f);
    if ((buf = malloc(CH + 8)) == NULL) { fclose(f); return -1; }
    for (;;) {
        size_t got = fread(buf + have, 1, CH, f);
        size_t end = have + got;
        if (end < 8) break;
        for (k = 0; k + 8 <= end && found < 0; k++)
            if (buf[k] == 0x88 && !memcmp(buf + k, pat, 8)) {
                long pos = base + (long)k, here = ftell(f);
                bf_t c;
                if ((back = vpa_tables(f, pos, 0, d, n, &c)) != 0) {
                    *out = c;
                    found = 0;
                    pthread_mutex_lock(&part_lock);
                    pos_load(vpa, size);
                    part_tab = pos;
                    part_back = back;
                    pos_save();
                    pthread_mutex_unlock(&part_lock);
                }
                fseek(f, here, SEEK_SET);
            }
        if (found == 0 || !got) break;
        memmove(buf, buf + end - 7, 7);  /* keep a pattern cut at the end */
        base += (long)(end - 7);
        have = 7;
    }
    free(buf);
    fclose(f);
    return found;
}

/* ---- path helpers --------------------------------------------------------- */

static void slashes(char *s) { for (; *s; s++) if (*s == '\\') *s = '/'; }

static int file_exists(const char *path)
{
    FILE *f = fmt_fopen(path);
    if (!f) return 0;
    fclose(f);
    return 1;
}

/* dir = folder of path, without the trailing slash; 0 when there is none */
static int parent_dir(char *dir)
{
    char *s = strrchr(dir, '/');
    if (!s) return 0;
    if (s == dir) { dir[1] = 0; return dir[0] == '/' && s[1] ? 1 : 0; }
    *s = 0;
    return 1;
}

/* takes the key from this vpa when it decrypts d: 0 */
static int take_key(const char *vpa, const uint8_t *d, size_t n, bf_t *c)
{
    if (vpa_key(vpa, d, n, c) != 0) return -1;
    pthread_mutex_lock(&key_lock);
    key_bf = *c;
    key_ok = 1;
    snprintf(key_vpa, sizeof key_vpa, "%s", vpa);
    pthread_mutex_unlock(&key_lock);
    return 0;
}

/* another version: its tables are found now, on the loader thread, not when
 * the first effect is made */
static void warm_up(void)
{
    float t[11];
    fmt_st3_vpa_f32(0x8e5930, 0xa7de0becu, t, 11);
}

/* the decryption key: from the vpa in a parent folder of the .st3i, else the
 * one fmt_st3_vpa() finds for the library */
static int find_key(const char *st3i, const uint8_t *d, size_t n, bf_t *c)
{
    char dir[FMT_PATH], vpa[FMT_PATH + 32];
    int rc = -1;
    pthread_mutex_lock(&key_lock);
    if (key_ok && key_fits(&key_bf, d, n)) { *c = key_bf; rc = 0; }
    pthread_mutex_unlock(&key_lock);
    if (rc == 0) return 0;
    snprintf(dir, sizeof dir, "%s", st3i);
    slashes(dir);
    while (parent_dir(dir)) {
        snprintf(vpa, sizeof vpa, "%s/%s", strcmp(dir, "/") ? dir : "", VPA_NAME);
        if (file_exists(vpa) && take_key(vpa, d, n, c) == 0) {
            warm_up();
            return 0;
        }
        if (!strcmp(dir, "/")) break;
    }
    if (fmt_st3_vpa(vpa, sizeof vpa) != 0 || take_key(vpa, d, n, c) != 0) return -1;
    warm_up();
    return 0;
}

static int sub_done;                     /* sub_vpa was looked for; both under key_lock */
static char sub_vpa[FMT_PATH + 32];

/* the vpa in a folder below dir, at most `depth` levels down: 1 and its path in out */
static int below(const char *dir, int depth, char *out, size_t n)
{
    char p[FMT_PATH + 32];
    struct dirent *e;
    DIR *d = opendir(dir);
    int ok = 0;
    if (!d) return 0;
    while (!ok && (e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
#ifdef DT_DIR
        if (e->d_type != DT_DIR && e->d_type != DT_UNKNOWN && e->d_type != DT_LNK) continue;
#endif
        if ((size_t)snprintf(p, sizeof p, "%s/%s/%s", dir, e->d_name, VPA_NAME) >= sizeof p) continue;
        if (file_exists(p)) { snprintf(out, n, "%s", p); ok = 1; }
        else if (depth > 1) {
            p[strlen(p) - strlen(VPA_NAME) - 1] = 0;
            ok = below(p, depth - 1, out, n);
        }
    }
    closedir(d);
    return ok;
}

/* Path of the vpa: 0 and the path in out. The one the key was read from, else
 * the library folder and those above it, the path of an earlier session, the
 * two levels of folders below the library. Some effects read their tables there. */

void fmt_st3_vpa_hint(const char *dir, const char *memo)
{
    pthread_mutex_lock(&key_lock);
    snprintf(hint_dir, sizeof hint_dir, "%s", dir ? dir : "");
    slashes(hint_dir);
    snprintf(hint_memo, sizeof hint_memo, "%s", memo ? memo : "");
    sub_done = 0;
    pthread_mutex_unlock(&key_lock);
}

int fmt_st3_vpa(char *out, size_t n)
{
    char dir[FMT_PATH], memo[FMT_PATH], old[FMT_PATH + 32] = "", p[FMT_PATH + 32];
    FILE *f;
    int rc;
    pthread_mutex_lock(&key_lock);
    rc = key_ok && key_vpa[0] ? 0 : -1;
    if (rc == 0) snprintf(out, n, "%s", key_vpa);
    memcpy(dir, hint_dir, sizeof dir);
    memcpy(memo, hint_memo, sizeof memo);
    pthread_mutex_unlock(&key_lock);
    if (memo[0] && (f = fmt_fopen(memo)) != NULL) {
        if (!fgets(old, sizeof old, f)) old[0] = 0;
        old[strcspn(old, "\r\n")] = 0;
        fclose(f);
    }
    if (rc == 0) {                       /* kept for a later session without ST3 instrument */
        if (memo[0] && strcmp(old, out) && (f = fopen(memo, "wb")) != NULL) {
            fprintf(f, "%s\n", out);
            fclose(f);
        }
        return 0;
    }
    while (dir[0]) {
        snprintf(p, sizeof p, "%s/%s", strcmp(dir, "/") ? dir : "", VPA_NAME);
        if (file_exists(p)) { snprintf(out, n, "%s", p); return 0; }
        if (!strcmp(dir, "/") || !parent_dir(dir)) break;
    }
    if (old[0] && file_exists(old)) { snprintf(out, n, "%s", old); return 0; }
    pthread_mutex_lock(&key_lock);
    if (!sub_done) {
        sub_vpa[0] = 0;
        if (hint_dir[0] && strcmp(hint_dir, "/")) below(hint_dir, 2, sub_vpa, sizeof sub_vpa);
        sub_done = 1;
    }
    if (sub_vpa[0]) { snprintf(out, n, "%s", sub_vpa); rc = 0; }
    pthread_mutex_unlock(&key_lock);
    return rc;
}

/* table `off` (n floats) put together from its parts: 0 when all are there */
static int vpa_parts(FILE *f, const char *path, long off, float *out, int n)
{
    long size;
    int k, got = 0, miss = 0, fresh = 0;
    if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) <= 0) return -1;
    memset(out, 0, (size_t)n * sizeof *out);   /* between two rows: never read */
    pthread_mutex_lock(&part_lock);
    pos_load(path, size);
    for (k = 0; k < NPART && !miss; k++) {
        long o = (long)VPA_PART[k].off, i = (o - off) / 4;
        size_t len = VPA_PART[k].n, j;
        uint64_t h = 0;
        if (o < off || i + (long)len > n) continue;
        got++;
        if (part_have && part_at[k] < 0) { miss = 1; break; }
        if (part_have && fseek(f, part_at[k], SEEK_SET) == 0 && fread(out + i, 4, len, f) == len)
            for (j = 0; j < len; j++) h = h * ROLL + rd_le((const uint8_t *)(out + i + j));
        if (part_have && h == VPA_PART[k].sum) continue;
        if (fresh) { miss = 1; break; }
        vpa_locate(f, size);                   /* first time, or the file has changed */
        part_have = fresh = 1;
        pos_save();
        k = -1;
        got = 0;
    }
    pthread_mutex_unlock(&part_lock);
    if (off == 0x850860 && n == 1001) {   /* 999 values; the original reads two words past them */
        static const uint32_t past = 0x19930522u;
        memcpy(out + 1000, &past, 4);
    }
    return got && !miss ? 0 : -1;
}

static int vpa_state;

int fmt_st3_vpa_state(void) { return __atomic_load_n(&vpa_state, __ATOMIC_RELAXED); }

int fmt_st3_vpa_f32(long off, unsigned hash, float *out, int n)
{
    char path[FMT_PATH + 32];
    const unsigned char *b = (const unsigned char *)out;
    unsigned h = 2166136261u;
    size_t i, len = (size_t)n * sizeof *out;
    FILE *f;
    int rc = -1;
    if (fmt_st3_vpa(path, sizeof path) != 0 || (f = fmt_fopen(path)) == NULL) {
        __atomic_store_n(&vpa_state, 1, __ATOMIC_RELAXED);
        return -1;
    }
    __atomic_store_n(&vpa_state, 0, __ATOMIC_RELAXED);
    if (fseek(f, off, SEEK_SET) == 0 && fread(out, 1, len, f) == len) {
        for (i = 0; i < len; i++) h = (h ^ b[i]) * 16777619u;
        if (h == hash) rc = 0;
    }
    if (rc) rc = vpa_parts(f, path, off, out, n);   /* another version */
    fclose(f);
    return rc;
}

/* ---- .pak directory -------------------------------------------------------- */

typedef struct { char *name; uint32_t off, size; } pak_ent_t;

typedef struct {
    char path[FMT_PATH];           /* "" = not found */
    pak_ent_t *e;
    int n;
} pak_t;

static void pak_free(pak_t *p)
{
    int k;
    for (k = 0; k < p->n; k++) free(p->e[k].name);
    free(p->e);
    p->e = NULL;
    p->n = 0;
}

static int pak_read(pak_t *p, const char *path)
{
    FILE *f = fmt_fopen(path);
    uint8_t h[14], b[8];
    uint32_t n, k;
    char name[FMT_PATH];
    memset(p, 0, sizeof *p);
    if (!f) return -1;
    snprintf(p->path, sizeof p->path, "%s", path);
    if (fread(h, 1, 14, f) != 14 || memcmp(h, "IKMPAK", 6)) { fclose(f); return -2; }
    n = rd_le(h + 10);
    if (n > 100000 || (p->e = calloc(n ? n : 1, sizeof *p->e)) == NULL) { fclose(f); return -2; }
    for (k = 0; k < n; k++) {
        int c, l = 0;
        while ((c = fgetc(f)) > 0)
            if (l + 1 < (int)sizeof name) name[l++] = (char)c;
        name[l] = 0;
        if (c < 0 || fread(b, 1, 8, f) != 8) break;
        if ((p->e[k].name = malloc((size_t)l + 1)) == NULL) break;
        memcpy(p->e[k].name, name, (size_t)l + 1);
        p->e[k].off = rd_le(b);
        p->e[k].size = rd_le(b + 4);
        p->n = (int)k + 1;
    }
    fclose(f);
    return p->n == (int)n ? 0 : -2;
}

/* Entry `name` of the "SampleTank 3.app.pak" (or "SampleTank 3.pak") next to
 * the vpa the key came from, stored as name + ".cry" ("IKCRYPTO", u32 plain length, 8 byte IV,
 * Blowfish-CBC with the instrument key). When no instrument gave the key yet,
 * it is looked for with this entry. 0 and a malloc'd buffer (*len bytes), -1
 * without vpa or entry. Worker thread only. */
static int app_state;

int fmt_st3_app_state(void) { return __atomic_load_n(&app_state, __ATOMIC_RELAXED); }

static int app_read(const char *name, uint8_t **out, size_t *len);

int fmt_st3_app_file(const char *name, uint8_t **out, size_t *len)
{
    int rc = app_read(name, out, len);
    __atomic_store_n(&app_state, !rc ? 0 : rc == -2 ? 1 : rc == -3 ? 3 : 2, __ATOMIC_RELAXED);
    return rc ? -1 : 0;
}

/* 0, -1 no pack, -2 no vpa or key, -3 the pack has no such entry (older version) */
static int app_read(const char *name, uint8_t **out, size_t *len)
{
    char vpa[FMT_PATH + 32], dir[FMT_PATH + 32], path[FMT_PATH + 64], ent[FMT_PATH];
    pak_t p;
    bf_t c;
    FILE *f = NULL;
    uint8_t *d = NULL, *o = NULL;
    uint32_t n = 0, m;
    int k, rc = -1, ok;
    *out = NULL;
    *len = 0;
    pthread_mutex_lock(&key_lock);
    ok = key_ok && key_vpa[0];
    if (ok) { c = key_bf; snprintf(vpa, sizeof vpa, "%s", key_vpa); }
    pthread_mutex_unlock(&key_lock);
    if (!ok && fmt_st3_vpa(vpa, sizeof vpa) != 0) return -2;
    snprintf(dir, sizeof dir, "%s", vpa);
    slashes(dir);
    if (!parent_dir(dir)) return -1;
    /* installed as "SampleTank 3.app.pak"; copies may drop the ".app" */
    snprintf(path, sizeof path, "%s/SampleTank 3.app.pak", dir);
    if (!file_exists(path)) snprintf(path, sizeof path, "%s/SampleTank 3.pak", dir);
    snprintf(ent, sizeof ent, "%s.cry", name);
    if (pak_read(&p, path) != 0) { pak_free(&p); return -1; }
    for (k = 0; k < p.n; k++)
        if (!strcasecmp(p.e[k].name, ent)) break;
    if (k == p.n && k) rc = -3;
    if (k < p.n && p.e[k].size >= 28 && (d = calloc(1, (size_t)p.e[k].size + 8)) != NULL &&
        (f = fmt_fopen(path)) != NULL && fseek(f, (long)p.e[k].off, SEEK_SET) == 0 &&
        fread(d + 8, 1, p.e[k].size, f) == p.e[k].size && !memcmp(d + 8, "IKCRYPTO", 8) &&
        (ok || (rc = take_key(vpa, d, (size_t)p.e[k].size + 8, &c) ? -2 : -1) == -1)) {   /* laid out as a .st3i */
        n = rd_le(d + 16);
        m = (n + 7u) & ~7u;
        if (m >= n && (size_t)m + 20 <= p.e[k].size && (o = malloc(m ? m : 8)) != NULL) {
            bf_cbc(&c, d + 20, d + 28, o, m);
            *out = o;
            *len = n;
            rc = 0;
        }
    }
    if (f) fclose(f);
    free(d);
    pak_free(&p);
    return rc;
}

/* Text of an instrument file (malloc'd, NUL terminated, free() it). FMT_OK,
 * or an error; *nokey = 1 when the vpa is missing. */
int fmt_st3_text(const char *path, char **out, int *nokey)
{
    FILE *f;
    uint8_t *d = NULL, *o = NULL;
    long n;
    uint32_t len;
    bf_t c;
    int rc = FMT_ERR_FORMAT;
    *out = NULL;
    *nokey = 0;
    if ((f = fmt_fopen(path)) == NULL) return FMT_ERR_OPEN;
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 36 || n > (64L << 20) || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return FMT_ERR_FORMAT;
    }
    d = malloc((size_t)n);
    o = malloc((size_t)n + 1);
    if (!d || !o) rc = FMT_ERR_MEM;
    else if (fread(d, 1, (size_t)n, f) == (size_t)n && !memcmp(d + 8, "IKCRYPTO", 8)) {
        if (find_key(path, d, (size_t)n, &c) != 0) *nokey = 1;
        else {
            len = rd_le(d + 16);
            if (len > (uint32_t)(n - 28)) len = (uint32_t)(n - 28);
            len = len < ((uint32_t)(n - 28) & ~7u) ? len : ((uint32_t)(n - 28) & ~7u);
            bf_cbc(&c, d + 20, d + 28, o, (size_t)(n - 28) & ~(size_t)7);
            o[len] = 0;
            *out = (char *)o;
            o = NULL;
            rc = FMT_OK;
        }
    }
    fclose(f);
    free(d);
    free(o);
    return rc;
}
