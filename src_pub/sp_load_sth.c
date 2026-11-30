/*
 * sp_load_sth.c - .sth header reader (lot L1).
 *
 * Spec: specs_pub/engine_load.md 3. The file is read up to 0xb8e bytes
 * (0xb6e or 0xb8e on disk); fields are little-endian unless the low nibble
 * of the u16 version at +4 is not 4, in which case they are big-endian.
 */
#include "sp_load_formats.h"

#include <stdio.h>
#include <stdlib.h>

#define STH_MIN      0x10e     /* header + 5 slots, tag table follows */
#define STH_MAX      0xb8e
#define STH_SLOT0    0x6e
#define STH_SLOT_SZ  0x20

static int sth_read(const char *path, uint8_t **d, size_t *n, int *be)
{
    *d = sp_read_file(path, STH_MAX, n);
    if (!*d)
        return SP_ERR_NOFILE;
    if (*n < STH_MIN || memcmp(*d, "STH", 4) != 0) {
        free(*d);
        *d = NULL;
        return SP_ERR_BADMAGIC;
    }
    *be = ((*d)[4] & 0x0f) != 4;  /* version 0x1234 stored "34 12" = LE */
    return SP_ERR_NONE;
}

int sp_sth_ids(const char *path, uint32_t id[2])
{
    uint8_t *d;
    size_t n;
    int be, e = sth_read(path, &d, &n, &be);
    if (e)
        return e;
    id[0] = sp_rd32(d + 0x0a, be);
    id[1] = sp_rd32(d + 0x0e, be);
    free(d);
    return 0;
}

/* PART SYNC loop tempo (specs_pub/engine_psts.md 10). Keyword records at
 * 0x10e (0x20 bytes each, empty ones skipped): a leading 0xff is skipped;
 * an empty keyword ends the search with 0; one made only of digits and '.'
 * gives its value, no range check. Else every run of "0123456789.," in the
 * file name is read, kept when 40 <= r <= 260. */
static float loop_bpm_of(const uint8_t *d, size_t n, const char *path)
{
    const char *s = strrchr(path, '/'), *s2 = strrchr(path, '\\');
    char name[256], kw[0x21], *dot;
    size_t k;
    if (s2 > s) s = s2;
    s = s ? s + 1 : path;
    for (k = 0x10e; k + 0x20 <= n; k += 0x20) {
        const char *t = kw, *q;
        if (!d[k]) continue;
        memcpy(kw, d + k, 0x20);
        kw[0x20] = 0;
        if ((unsigned char)*t == 0xff) t++;
        if (!*t) return 0.0f;
        for (q = t; *q && ((*q >= '0' && *q <= '9') || *q == '.'); q++)
            ;
        if (!*q) {
            double r = atof(t);
            return r != 0.0 ? (float)r : 0.0f;
        }
    }
    snprintf(name, sizeof name, "%s", s);
    if ((dot = strrchr(name, '.')) != NULL) *dot = 0;
    for (s = name; *s;) {
        char num[64];
        size_t m;
        double r;
        s += strcspn(s, "0123456789");
        if (!*s) break;
        m = strspn(s, "0123456789.,");
        snprintf(num, sizeof num, "%.*s", (int)(m < sizeof num - 1 ? m : sizeof num - 1), s);
        r = atof(num);
        if (r >= 40.0 && r <= 260.0) return (float)r;
        s += m;
    }
    return 0.0f;
}

int sp_load_sth(const char *path, sp_preset_t *p)
{
    uint8_t *d;
    size_t n;
    int be, k, j, e = sth_read(path, &d, &n, &be);
    if (e)
        return e;
    p->sound_id[0] = sp_rd32(d + 0x0a, be);
    p->sound_id[1] = sp_rd32(d + 0x0e, be);
    for (k = 0; k < 3; k++)
        p->sth_flags[k] = sp_rd32(d + 0x52 + 4 * k, be);
    /* MACRO A..D initial knob positions, 0..127, -1 = absent */
    for (k = 0; k < SP_MACROS; k++)
        p->macro_init[k] = sp_u2f(sp_rd32(d + 0x5e + 4 * k, be));
    p->loop_bpm = loop_bpm_of(d, n, path);
    /* macro names and descriptions (specs_pub/engine_macro.md 2), long files only */
    for (k = 0; k < SP_MACROS; k++) {
        memset(p->macro_name[k], 0, sizeof p->macro_name[k]);
        memset(p->macro_desc[k], 0, sizeof p->macro_desc[k]);
        if (n >= 0x76e) {
            memcpy(p->macro_name[k], d + 0x6ee + 0x20 * k, 0x20);
            memcpy(p->macro_desc[k], d + 0x5ee + 0x40 * k, 0x40);
        }
    }
    p->nslots = SP_STH_SLOTS;
    for (k = 0; k < SP_STH_SLOTS; k++) {
        const uint8_t *s = d + STH_SLOT0 + STH_SLOT_SZ * k;
        sp_fx_slot_t *o = &p->slots[k];
        memset(o, 0, sizeof *o);
        o->present = sp_rd32(s, be) != 0;
        o->mode = sp_rd32(s + 4, be);
        o->effect_id = sp_rd32(s + 8, be);
        /* absent slots may hold stale bytes from the writer: mark empty */
        if (!o->present && o->effect_id != 0 &&
            (o->effect_id < 0x4b0 || o->effect_id > 0x4ff))
            o->effect_id = 0xffffffffu;
        o->reg_type = -1;
        o->nraw = 5;
        for (j = 0; j < 5; j++) {
            float v = sp_u2f(sp_rd32(s + 0x0c + 4 * j, be));
            /* raw file bits: NaN/inf -> 64 (centre), range 0..127.5 */
            o->raw[j] = !(v == v) || v > 1e30f || v < -1e30f ? 64.0f
                      : v < 0.0f ? 0.0f : v > 127.5f ? 127.5f : v;
        }
        for (; j < SP_SLOT_KNOBS; j++)
            o->raw[j] = 64.0f;
        sp_slot_from_file(o);
        o->source = SP_SLOT_SRC_STH;
    }
    free(d);
    return SP_ERR_NONE;
}
