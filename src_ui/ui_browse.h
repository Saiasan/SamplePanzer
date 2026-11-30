/* ui_browse.h - sound browser of the SamplePanzer UI, shared by both editions.
 *
 * Design of the port (not taken from the original program): banks
 * (libraries), groups (folders of a bank), and the sounds of a group in
 * browse order (sub-folder, base sound, then its variations), shown by
 * pages of UI_BROWSE_N sounds; group and bank lists by pages of
 * UI_GRP_ROWS rows.
 *
 * The engine gives the library entries (ui_browse_build) and keeps them
 * valid and unchanged until the next build or ui_browse_free. It calls
 * ui_browse_set / ui_browse_get from its control side with its own lock
 * held; nothing here blocks, allocates outside build, or touches files.
 *
 * Keys handled
 *   sound              browse position of the selected sound (get / set)
 *   sound_prev/next    previous / next position (momentary, set > 0.5)
 *   cat, cat_display   group of the sound inside its bank / "group / sub"
 *   bank, bank_display, bank_tsel_N(_on), bkpage_prev/next, bkinfo
 *   grp, grp_display, grp_tsel_N(_on), gpage_prev/next, ginfo
 *   bpage, bpage_display, bpage_prev/next, bp_tsel_N(_on), binfo
 */
#ifndef UI_BROWSE_H
#define UI_BROWSE_H

#define UI_BROWSE_N 32   /* sounds per browser page (2 columns x 16) */
#define UI_MAX_GRP 512
#define UI_MAX_BANK 64
#define UI_GRP_ROWS 16
#define UI_NAME 48

typedef struct {
    const char *path;   /* full path of the file */
    const char *name;   /* name shown (file name without extension) */
    int preset;         /* 1 = edit preset of an instrument (variation candidate) */
    int instrument;     /* entry index of its instrument, -1 = instrument missing */
} ui_entry_t;

typedef struct {
    const ui_entry_t *ent;
    int n;
    char root[512];
    int ngrp, nbank;
    char grpname[UI_MAX_GRP][UI_NAME];
    char bankname[UI_MAX_BANK][UI_NAME];
    int gbank[UI_MAX_GRP];        /* group -> bank; groups sorted by bank, then name */
    int bstart[UI_MAX_BANK + 1];  /* first group of each bank */
    int gstart[UI_MAX_GRP + 1];   /* first browse position of each group */
    int bank, bkpage;             /* bank shown, page of the bank list */
    int grp, bpage, gpage;        /* group shown, its page, page of the group list */
    int gdepth;                   /* path component of the group folder */
    int gskip;                    /* path components shared by every entry */
    int *egrp, *gorder, *gpos;    /* entry -> group, browse order, entry -> position */
    unsigned char *evar;          /* entry -> 1 when listed as a variation */
} ui_browse_t;

void ui_browse_init(ui_browse_t *b);
void ui_browse_free(ui_browse_t *b);

/* Indexes n entries found under the folder root. Returns 0, -1 on OOM
 * (the browser is then empty). */
int ui_browse_build(ui_browse_t *b, const ui_entry_t *ent, int n, const char *root);

/* Entry at browse position pos (clamped), -1 when empty. */
int ui_browse_entry_at(const ui_browse_t *b, int pos);
/* Browse position of entry k (0 when unknown). */
int ui_browse_pos(const ui_browse_t *b, int k);
/* First entry in browse order, -1 when empty. */
int ui_browse_first(const ui_browse_t *b);
/* Group name of entry k, "-" when unknown. */
const char *ui_browse_group_name(const ui_browse_t *b, int k);

/* Shows the page of entry sound (after a selection or a restore). */
void ui_browse_follow(ui_browse_t *b, int sound);

/* Browser key set. sound = selected entry (-1 none). Returns 0 when key is
 * not a browser key, 1 when handled. *pick = entry the user chose, -1 none:
 * the engine selects and loads it, then calls ui_browse_follow. */
int ui_browse_set(ui_browse_t *b, const char *key, float f, int sound, int *pick);

/* Browser key get. Returns the text length (0 = empty text), -1 when key is
 * not a browser key. */
int ui_browse_get(const ui_browse_t *b, const char *key, int sound, char *buf, int len);

#endif
