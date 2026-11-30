/* ui_browse.c - sound browser shared by both editions (ui_browse.h). */
#include "ui_browse.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/* "<prefix>N" or "<prefix>N_on": N, *on = 1 for the second form; 0 when key
 * does not start with prefix. */
static int tsel(const char *key, const char *pfx, int *on)
{
    size_t l = strlen(pfx);
    if (strncmp(key, pfx, l)) return 0;
    *on = strstr(key + l, "_on") != NULL;
    return atoi(key + l);
}

void ui_browse_init(ui_browse_t *b)
{
    memset(b, 0, sizeof *b);
}

void ui_browse_free(ui_browse_t *b)
{
    free(b->egrp);
    free(b->gorder);
    free(b->gpos);
    free(b->evar);
    ui_browse_init(b);
}

/* Component i of a relative path, or NULL. *n = length; *dir = 1 when a
 * separator follows (a folder, not the file name). */
static const char *comp(const char *rel, int i, int *n, int *dir)
{
    const char *s = rel;
    for (;;) {
        size_t l = strcspn(s, "/\\");
        if (!i) {
            *n = (int)l;
            *dir = s[l] != 0;
            return s;
        }
        if (!s[l]) return NULL;
        s += l + 1;
        i--;
    }
}

static const char *relpath(const ui_browse_t *b, const char *path)
{
    size_t n = strlen(b->root);
    if (!strncmp(path, b->root, n)) path += n;
    while (*path == '/' || *path == '\\') path++;
    return path;
}

/* Sub-folder part of a path below its group folder ("Acoustic",
 * "Percussion Loops/Congas", "" at the group root). */
static const char *sub_folder(const ui_browse_t *b, const char *path, int *len)
{
    const char *rel = relpath(b, path), *c, *slash;
    int n, d;
    c = comp(rel, b->gdepth + 1, &n, &d);
    if (!c || !d) {
        *len = 0;
        return "";
    }
    slash = strrchr(c, '/');
    if (!slash || strrchr(c, '\\') > slash) slash = strrchr(c, '\\');
    *len = slash ? (int)(slash - c) : 0;
    return c;
}

/* Last component of the sub-folder of entry k, for display. */
static int sub_name(const ui_browse_t *b, int k, const char **out)
{
    int len, i;
    const char *s = sub_folder(b, b->ent[k].path, &len);
    for (i = len; i > 0; i--)
        if (s[i - 1] == '/' || s[i - 1] == '\\') break;
    *out = s + i;
    return len - i;
}

typedef struct {
    int k, grp, var;
    const char *sub, *base, *name, *path;
    int sublen;
} browse_key_t;

static int seg_cmp(const char *a, int la, const char *b, int lb)
{
    int i, n = la < lb ? la : lb;
    for (i = 0; i < n; i++) {
        int ca = tolower((unsigned char)a[i]), cb = tolower((unsigned char)b[i]);
        if (ca != cb) return ca - cb;
    }
    return la - lb;
}

/* Browse order: group, sub-folder, base sound name, the base sound itself,
 * then its variations (presets of that sound in the same folder) by name. */
static int browse_cmp(const void *pa, const void *pb)
{
    const browse_key_t *a = (const browse_key_t *)pa, *b = (const browse_key_t *)pb;
    int c;
    if (a->grp != b->grp) return a->grp - b->grp;
    if ((c = seg_cmp(a->sub, a->sublen, b->sub, b->sublen)) != 0) return c;
    if ((c = strcasecmp(a->base, b->base)) != 0) return c;
    if (a->var != b->var) return a->var - b->var;
    if ((c = strcasecmp(a->name, b->name)) != 0) return c;
    return strcmp(a->path, b->path);
}

/* index of name in a list of n names, appended when missing; the last one
 * takes the overflow */
static int name_index(char (*list)[UI_NAME], int *n, int max, const char *name)
{
    int i;
    for (i = *n - 1; i >= 0; i--) /* entries come in path order: the last one first */
        if (!strcmp(list[i], name)) return i;
    if (*n >= max) return max - 1;
    snprintf(list[*n], UI_NAME, "%s", name);
    return (*n)++;
}

/* Alphabetical bank order, then group order inside each bank ("~Bonus"
 * sorts last by ASCII). */
static int sort_groups(ui_browse_t *b)
{
    typedef struct {
        int perm[UI_MAX_GRP], inv[UI_MAX_GRP], bperm[UI_MAX_BANK], brank[UI_MAX_BANK], tb[UI_MAX_GRP];
        char tmp[UI_MAX_GRP][UI_NAME];
    } work_t;
    work_t *w = (work_t *)malloc(sizeof *w);
    int i, j, k;
    if (!w) return -1;
    for (i = 0; i < b->nbank; i++) w->bperm[i] = i;
    for (i = 1; i < b->nbank; i++)
        for (j = i; j > 0 && strcasecmp(b->bankname[w->bperm[j - 1]], b->bankname[w->bperm[j]]) > 0; j--) {
            int t = w->bperm[j];
            w->bperm[j] = w->bperm[j - 1];
            w->bperm[j - 1] = t;
        }
    for (i = 0; i < b->nbank; i++) {
        w->brank[w->bperm[i]] = i;
        memcpy(w->tmp[i], b->bankname[w->bperm[i]], sizeof w->tmp[i]);
    }
    memcpy(b->bankname, w->tmp, sizeof w->tmp[0] * (size_t)b->nbank);
    for (i = 0; i < b->ngrp; i++) b->gbank[i] = w->brank[b->gbank[i]];
    for (i = 0; i < b->ngrp; i++) w->perm[i] = i;
    for (i = 1; i < b->ngrp; i++)
        for (j = i; j > 0; j--) {
            int x = w->perm[j - 1], y = w->perm[j], t;
            if (b->gbank[x] < b->gbank[y] ||
                (b->gbank[x] == b->gbank[y] && strcasecmp(b->grpname[x], b->grpname[y]) <= 0))
                break;
            t = w->perm[j];
            w->perm[j] = w->perm[j - 1];
            w->perm[j - 1] = t;
        }
    for (i = 0; i < b->ngrp; i++) {
        w->inv[w->perm[i]] = i;
        memcpy(w->tmp[i], b->grpname[w->perm[i]], sizeof w->tmp[i]);
        w->tb[i] = b->gbank[w->perm[i]];
    }
    memcpy(b->grpname, w->tmp, sizeof w->tmp[0] * (size_t)b->ngrp);
    memcpy(b->gbank, w->tb, sizeof(int) * (size_t)b->ngrp);
    for (k = 0; k < b->n; k++) b->egrp[k] = w->inv[b->egrp[k]];
    for (i = 0; i <= b->nbank; i++) b->bstart[i] = b->ngrp;
    for (i = b->ngrp - 1; i >= 0; i--) b->bstart[b->gbank[i]] = i;
    for (i = b->nbank - 1; i >= 0; i--) /* a bank without group (overflow): empty */
        if (b->bstart[i] > b->bstart[i + 1]) b->bstart[i] = b->bstart[i + 1];
    free(w);
    return 0;
}

/* Banks (libraries) and groups. Levels shared by every entry are skipped
 * first. When the remaining top folders are libraries ("<library>/<group>/
 * <sound>": most of them hold no sound directly), each is a bank and its
 * sub-folders are its groups (a flat library is one group named after it).
 * Otherwise the folder is one library: one bank, its top folders are the
 * groups. */
int ui_browse_build(ui_browse_t *b, const ui_entry_t *ent, int n, const char *root)
{
    int skip = 0, k, g, *cnt, isroot = 0, lastg = -1;
    char one[UI_NAME];
    ui_browse_free(b);
    b->ent = ent;
    b->n = n > 0 ? n : 0;
    snprintf(b->root, sizeof b->root, "%s", root ? root : "");
    n = b->n;
    b->egrp = (int *)calloc(n ? n : 1, sizeof(int));
    b->gorder = (int *)calloc(n ? n : 1, sizeof(int));
    b->gpos = (int *)calloc(n ? n : 1, sizeof(int));
    b->evar = (unsigned char *)calloc(n ? n : 1, 1);
    if (!b->egrp || !b->gorder || !b->gpos || !b->evar) {
        ui_browse_free(b);
        return -1;
    }
    if (!n) return 0;
    for (;; skip++) {
        int n0, d0, same = 1;
        const char *c0 = comp(relpath(b, ent[0].path), skip, &n0, &d0);
        if (!c0 || !d0) break;
        for (k = 1; k < n && same; k++) {
            int n1, d1;
            const char *c1 = comp(relpath(b, ent[k].path), skip, &n1, &d1);
            same = c1 && d1 && n1 == n0 && !strncmp(c0, c1, (size_t)n0);
        }
        if (!same) break;
    }
    b->gskip = skip;
    { /* libraries or groups at the top? */
        int ntop = 0, nflat = 0, t;
        unsigned char flat[UI_MAX_BANK];
        memset(flat, 0, sizeof flat);
        for (k = 0; k < n; k++) {
            int l, d, l2, d2;
            char name[UI_NAME];
            const char *c = comp(relpath(b, ent[k].path), skip, &l, &d);
            if (!c || !d) continue;
            snprintf(name, sizeof name, "%.*s", l < UI_NAME - 1 ? l : UI_NAME - 1, c);
            t = name_index(b->bankname, &ntop, UI_MAX_BANK, name);
            if (comp(relpath(b, ent[k].path), skip + 1, &l2, &d2) && !d2) flat[t] = 1;
        }
        for (t = 0; t < ntop; t++) nflat += flat[t];
        isroot = ntop >= 2 && nflat * 2 < ntop;
    }
    b->gdepth = skip + isroot;
    { /* the one library's name: the last shared folder, else the chosen folder */
        int l, d;
        const char *c = skip ? comp(relpath(b, ent[0].path), skip - 1, &l, &d) : NULL;
        if (c)
            snprintf(one, sizeof one, "%.*s", l < UI_NAME - 1 ? l : UI_NAME - 1, c);
        else {
            const char *t = strrchr(b->root, '/');
            snprintf(one, sizeof one, "%.47s", t && t[1] ? t + 1 : b->root);
        }
    }
    for (k = 0; k < n; k++) {
        int l, d, bk;
        char bname[UI_NAME], name[UI_NAME];
        const char *rel = relpath(b, ent[k].path), *c;
        snprintf(bname, sizeof bname, "%s", one);
        if (isroot) {
            c = comp(rel, skip, &l, &d);
            if (c && d)
                snprintf(bname, sizeof bname, "%.*s", l < UI_NAME - 1 ? l : UI_NAME - 1, c);
            else
                snprintf(bname, sizeof bname, "Misc");
        }
        c = comp(rel, b->gdepth, &l, &d);
        if (c && d)
            snprintf(name, sizeof name, "%.*s", l < UI_NAME - 1 ? l : UI_NAME - 1, c);
        else
            snprintf(name, sizeof name, "%s", isroot && strcmp(bname, "Misc") ? bname : "Misc");
        bk = name_index(b->bankname, &b->nbank, UI_MAX_BANK, bname);
        if (lastg >= 0 && b->gbank[lastg] == bk && !strcmp(b->grpname[lastg], name))
            g = lastg;
        else {
            for (g = 0; g < b->ngrp; g++)
                if (b->gbank[g] == bk && !strcmp(b->grpname[g], name)) break;
            if (g == b->ngrp) {
                if (b->ngrp < UI_MAX_GRP) {
                    snprintf(b->grpname[b->ngrp], sizeof b->grpname[0], "%s", name);
                    b->gbank[b->ngrp++] = bk;
                } else
                    g = UI_MAX_GRP - 1; /* overflow folds into the last group */
            }
        }
        lastg = g;
        b->egrp[k] = g;
    }
    if (sort_groups(b) < 0) {
        ui_browse_free(b);
        return -1;
    }
    cnt = (int *)calloc(UI_MAX_GRP + 1, sizeof(int));
    if (!cnt) {
        ui_browse_free(b);
        return -1;
    }
    for (k = 0; k < n; k++) cnt[b->egrp[k] + 1]++;
    for (g = 0; g < b->ngrp; g++) cnt[g + 1] += cnt[g];
    memcpy(b->gstart, cnt, sizeof(int) * (size_t)(b->ngrp + 1));
    {
        browse_key_t *key = (browse_key_t *)malloc(sizeof *key * (size_t)n);
        if (!key) { /* fallback: library order inside each group */
            for (k = 0; k < n; k++) {
                int p = cnt[b->egrp[k]]++;
                b->gorder[p] = k;
                b->gpos[k] = p;
            }
            free(cnt);
            return 0;
        }
        for (k = 0; k < n; k++) {
            const ui_entry_t *en = &ent[k];
            browse_key_t *q = &key[k];
            int ins = en->instrument;
            q->k = k;
            q->grp = b->egrp[k];
            q->sub = sub_folder(b, en->path, &q->sublen);
            q->name = q->base = en->name;
            q->path = en->path;
            q->var = 0;
            if (en->preset && ins >= 0 && ins < n && ins != k && b->egrp[ins] == q->grp) {
                int l2;
                const char *s2 = sub_folder(b, ent[ins].path, &l2);
                if (!seg_cmp(q->sub, q->sublen, s2, l2)) {
                    q->base = ent[ins].name;
                    q->var = 1;
                }
            }
        }
        qsort(key, (size_t)n, sizeof *key, browse_cmp);
        for (k = 0; k < n; k++) {
            b->gorder[k] = key[k].k;
            b->gpos[key[k].k] = k;
            b->evar[key[k].k] = (unsigned char)key[k].var;
        }
        free(key);
    }
    free(cnt);
    return 0;
}

int ui_browse_entry_at(const ui_browse_t *b, int pos)
{
    return b->n > 0 && b->gorder ? b->gorder[clampi(pos, 0, b->n - 1)] : -1;
}

int ui_browse_pos(const ui_browse_t *b, int k)
{
    return b->gpos && k >= 0 && k < b->n ? b->gpos[k] : 0;
}

int ui_browse_first(const ui_browse_t *b)
{
    return ui_browse_entry_at(b, 0);
}

const char *ui_browse_group_name(const ui_browse_t *b, int k)
{
    return b->egrp && k >= 0 && k < b->n && b->egrp[k] < b->ngrp ? b->grpname[b->egrp[k]] : "-";
}

static int grp_pages(const ui_browse_t *b, int g)
{
    int n = g >= 0 && g < b->ngrp ? b->gstart[g + 1] - b->gstart[g] : 0;
    return n ? (n + UI_BROWSE_N - 1) / UI_BROWSE_N : 1;
}

void ui_browse_follow(ui_browse_t *b, int sound)
{
    if (sound < 0 || sound >= b->n || !b->egrp) return;
    b->grp = b->egrp[sound];
    b->bpage = (b->gpos[sound] - b->gstart[b->grp]) / UI_BROWSE_N;
    b->bank = b->gbank[b->grp];
    b->gpage = (b->grp - b->bstart[b->bank]) / UI_GRP_ROWS;
    b->bkpage = b->bank / UI_GRP_ROWS;
}

/* groups in bank k */
static int bank_ngrp(const ui_browse_t *b, int k)
{
    return k >= 0 && k < b->nbank ? b->bstart[k + 1] - b->bstart[k] : 0;
}

int ui_browse_set(ui_browse_t *b, const char *key, float f, int sound, int *pick)
{
    int v = (int)lrintf(f), n = 0, on = 0, k;
    int has = b->egrp && sound >= 0 && sound < b->n;
    *pick = -1;
    if (!strcmp(key, "sound"))
        *pick = ui_browse_entry_at(b, v);
    else if (!strcmp(key, "sound_prev") || !strcmp(key, "sound_next")) {
        if (f > 0.5f) *pick = ui_browse_entry_at(b, ui_browse_pos(b, sound) + (key[6] == 'n' ? 1 : -1));
    } else if (!strcmp(key, "cat")) {
        if (b->ngrp && has) { /* a group of the sound's bank */
            int bk = b->gbank[b->egrp[sound]], g = b->bstart[bk] + clampi(v, 0, bank_ngrp(b, bk) - 1);
            if (g != b->egrp[sound]) *pick = ui_browse_entry_at(b, b->gstart[g]);
        }
    } else if (!strcmp(key, "grp") || ((n = tsel(key, "grp_tsel_", &on)) && !on)) {
        k = key[3] ? b->gpage * UI_GRP_ROWS + n - 1 : v; /* in the bank shown */
        if (key[3] && (n < 1 || n > UI_GRP_ROWS)) k = -1;
        if (k >= 0 && k < bank_ngrp(b, b->bank) && b->bstart[b->bank] + k != b->grp) {
            b->gpage = k / UI_GRP_ROWS;
            k += b->bstart[b->bank];
            b->grp = k;
            b->bpage = has && b->egrp[sound] == k ? (b->gpos[sound] - b->gstart[k]) / UI_BROWSE_N : 0;
        }
    } else if (!strcmp(key, "gpage_prev") || !strcmp(key, "gpage_next")) {
        if (f > 0.5f) {
            k = b->gpage + (key[6] == 'n' ? 1 : -1);
            n = bank_ngrp(b, b->bank);
            b->gpage = clampi(k, 0, n ? (n - 1) / UI_GRP_ROWS : 0);
        }
    } else if (!strcmp(key, "bank") || ((n = tsel(key, "bank_tsel_", &on)) && !on)) {
        k = key[4] ? (n >= 1 && n <= UI_GRP_ROWS ? b->bkpage * UI_GRP_ROWS + n - 1 : -1) : v;
        if (k >= 0 && k < b->nbank && k != b->bank) {
            int sg = has ? b->egrp[sound] : -1;
            b->bank = k;
            b->bkpage = k / UI_GRP_ROWS;
            if (sg >= 0 && b->gbank[sg] == k) { /* back to the sound's bank: its group and page */
                b->grp = sg;
                b->bpage = (b->gpos[sound] - b->gstart[sg]) / UI_BROWSE_N;
            } else {
                b->grp = b->bstart[k];
                b->bpage = 0;
            }
            b->gpage = (b->grp - b->bstart[k]) / UI_GRP_ROWS;
        }
    } else if (!strcmp(key, "bkpage_prev") || !strcmp(key, "bkpage_next")) {
        if (f > 0.5f) {
            k = b->bkpage + (key[7] == 'n' ? 1 : -1);
            b->bkpage = clampi(k, 0, b->nbank ? (b->nbank - 1) / UI_GRP_ROWS : 0);
        }
    } else if (!strcmp(key, "bpage") || !strcmp(key, "bpage_prev") || !strcmp(key, "bpage_next")) {
        if (!key[5] || f > 0.5f) {
            k = !key[5] ? v : b->bpage + (key[6] == 'n' ? 1 : -1);
            b->bpage = clampi(k, 0, grp_pages(b, b->grp) - 1);
        }
    } else if ((n = tsel(key, "bp_tsel_", &on)) && !on) {
        if (n >= 1 && n <= UI_BROWSE_N && b->grp < b->ngrp) {
            int p = b->gstart[b->grp] + b->bpage * UI_BROWSE_N + n - 1;
            if (p < b->gstart[b->grp + 1]) *pick = b->gorder[p];
        }
    } else
        return 0;
    return 1;
}

int ui_browse_get(const ui_browse_t *b, const char *key, int sound, char *buf, int len)
{
    int n, on, has = b->egrp && sound >= 0 && sound < b->n;
    if (!strcmp(key, "sound")) return snprintf(buf, len, "%d", ui_browse_pos(b, sound));
    if ((n = tsel(key, "grp_tsel_", &on))) {
        int i = b->gpage * UI_GRP_ROWS + n - 1, ok = n >= 1 && n <= UI_GRP_ROWS && i < bank_ngrp(b, b->bank),
            g = ok ? b->bstart[b->bank] + i : -1;
        if (on) return snprintf(buf, len, "%d", ok && g == b->grp);
        return snprintf(buf, len, "%s", ok ? b->grpname[g] : "");
    }
    if (!strcmp(key, "ginfo")) {
        int ng = bank_ngrp(b, b->bank), np = ng ? (ng - 1) / UI_GRP_ROWS + 1 : 1;
        return np > 1 ? snprintf(buf, len, "%d / %d", b->gpage + 1, np) : snprintf(buf, len, "%s", "");
    }
    if ((n = tsel(key, "bank_tsel_", &on))) {
        int k = b->bkpage * UI_GRP_ROWS + n - 1, ok = n >= 1 && n <= UI_GRP_ROWS && k < b->nbank;
        if (on) return snprintf(buf, len, "%d", ok && k == b->bank);
        return snprintf(buf, len, "%s", ok ? b->bankname[k] : "");
    }
    if (!strcmp(key, "bkinfo")) {
        int np = b->nbank ? (b->nbank - 1) / UI_GRP_ROWS + 1 : 1;
        return np > 1 ? snprintf(buf, len, "%d / %d", b->bkpage + 1, np) : snprintf(buf, len, "%s", "");
    }
    if (!strcmp(key, "bank")) return snprintf(buf, len, "%d", b->bank);
    if (!strcmp(key, "bank_display")) return snprintf(buf, len, "%s", b->bank < b->nbank ? b->bankname[b->bank] : "-");
    if ((n = tsel(key, "bp_tsel_", &on))) {
        int ent = -1;
        if (n >= 1 && n <= UI_BROWSE_N && b->grp < b->ngrp) {
            int p = b->gstart[b->grp] + b->bpage * UI_BROWSE_N + n - 1;
            if (p < b->gstart[b->grp + 1]) ent = b->gorder[p];
        }
        if (on) return snprintf(buf, len, "%d", ent >= 0 && ent == sound);
        if (ent < 0) return snprintf(buf, len, "%s", "");
        return snprintf(buf, len, "%s%s%s", b->evar && b->evar[ent] ? "> " : "", b->ent[ent].name,
                        b->ent[ent].instrument < 0 ? " (absent)" : "");
    }
    if (!strcmp(key, "grp"))
        return snprintf(buf, len, "%d", b->grp < b->ngrp ? b->grp - b->bstart[b->gbank[b->grp]] : 0);
    if (!strcmp(key, "grp_display")) return snprintf(buf, len, "%s", b->grp < b->ngrp ? b->grpname[b->grp] : "-");
    if (!strcmp(key, "cat"))
        return snprintf(buf, len, "%d", has ? b->egrp[sound] - b->bstart[b->gbank[b->egrp[sound]]] : 0);
    if (!strcmp(key, "cat_display")) {
        if (has) {
            const char *sn;
            int sl = sub_name(b, sound, &sn);
            return sl > 0 ? snprintf(buf, len, "%s / %.*s", b->grpname[b->egrp[sound]], sl, sn)
                          : snprintf(buf, len, "%s", b->grpname[b->egrp[sound]]);
        }
        return snprintf(buf, len, "%s", "-");
    }
    if (!strcmp(key, "bpage")) return snprintf(buf, len, "%d", b->bpage);
    if (!strcmp(key, "bpage_display")) return snprintf(buf, len, "PAGE %d / %d", b->bpage + 1, grp_pages(b, b->grp));
    if (!strcmp(key, "binfo")) {
        int cnt = b->grp < b->ngrp ? b->gstart[b->grp + 1] - b->gstart[b->grp] : 0;
        char sub[80] = "";
        if (cnt > 0) {
            int p0 = b->gstart[b->grp] + b->bpage * UI_BROWSE_N, p1 = p0 + UI_BROWSE_N - 1, l0, l1;
            const char *s0, *s1;
            if (p1 >= b->gstart[b->grp + 1]) p1 = b->gstart[b->grp + 1] - 1;
            if (p0 > p1) p0 = p1;
            l0 = sub_name(b, b->gorder[p0], &s0);
            l1 = sub_name(b, b->gorder[p1], &s1);
            if (l0 > 0 && l1 > 0 && seg_cmp(s0, l0, s1, l1))
                snprintf(sub, sizeof sub, "%.*s > %.*s   ", l0, s0, l1, s1);
            else if (l0 > 0 || l1 > 0)
                snprintf(sub, sizeof sub, "%.*s   ", l0 > 0 ? l0 : l1, l0 > 0 ? s0 : s1);
        }
        return snprintf(buf, len, "%s%d SOUNDS   PAGE %d / %d", sub, cnt, b->bpage + 1, grp_pages(b, b->grp));
    }
    return -1;
}
