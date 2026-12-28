/* ui_pnz.h - user presets (.pnz) of SamplePanzer.
 *
 * Design of the port (no SampleTank format): a .pnz is a UTF-8 text file
 * with LF line ends that names a sound of the library and holds the edited
 * parameters, in the same "key=value" lines as the project "state":
 *
 *   SPNZ 1
 *   name=<name shown>
 *   category=<instrument type, also the folder under User/>
 *   src_path=<sound file, relative to the library root>
 *   src_size=<size of that file in bytes, to find it again if moved>
 *   <key>=<value>          one line per parameter (unknown keys are ignored
 *   ...                    on reading; keys added later keep their value)
 *
 * No sample data is copied. Files live in <library root>/User/<category>/.
 * Nothing here holds a lock or touches the engine: plain file I/O, to be
 * called from the control side.
 */
#ifndef UI_PNZ_H
#define UI_PNZ_H

#include <stddef.h>

#define UI_PNZ_MAGIC "SPNZ 1"
#define UI_PNZ_EXT ".pnz"
#define UI_PNZ_DIR "User"
#define UI_PNZ_NAME 48
#define UI_PNZ_PATH 1024
#define UI_PNZ_NCAT 15

typedef struct {
    char name[UI_PNZ_NAME];
    char category[UI_PNZ_NAME];
    char src_path[UI_PNZ_PATH];   /* relative to the library root */
    long long src_size;           /* -1 = unknown */
} ui_pnz_head_t;

/* Instrument types offered before saving (SampleTank 2 groups + Other). */
extern const char *const ui_pnz_cats[UI_PNZ_NCAT];
/* Index in ui_pnz_cats of a folder / group name (case-insensitive, also
 * "Loops" -> Loop, "Vocal" -> Vocals ...), UI_PNZ_NCAT - 1 (Other) if none. */
int ui_pnz_cat_index(const char *name);

/* 1 = the key is saved in a .pnz (sound parameters); 0 = navigation,
 * library, display or save-page keys. */
int ui_pnz_keep_key(const char *key);

/* File-name-safe copy of a preset name: / \ : * ? " < > | and control
 * characters -> '_', leading/trailing spaces and dots dropped. "" -> "User". */
void ui_pnz_sanitize(const char *in, char *out, size_t n);

/* Path of <root>/User/<category>/<name>.pnz (sanitized). 0 ok, -1 too long. */
int ui_pnz_path(const char *root, const char *category, const char *name, char *out, size_t n);

/* Writes the .pnz of h with the parameter lines of state ("key=value\n"
 * lines; a ";path=..." tail and lines starting with ';' are skipped, and so
 * are keys refused by ui_pnz_keep_key). Folders are created. The file is
 * written to <path>.tmp then renamed. overwrite = 0 and the file exists ->
 * returns 1 and writes nothing. 0 = written (out = its path), -1 = error. */
int ui_pnz_write(const char *root, const ui_pnz_head_t *h, const char *state, int overwrite,
                 char *out, size_t n);

/* mkdir -p of the folder part of path (the part before the last '/').
 * 0 ok, -1 error. */
int ui_pnz_make_dirs(const char *path);

/* Size in bytes of the file of a library path, -1 when missing. A SoundFont
 * preset "dir/file.sf2#n" gives the size of dir/file.sf2. */
long long ui_pnz_file_size(const char *path);

/* Reads the header of a .pnz; body != NULL also returns the parameter
 * lines (malloc'd, NUL-terminated, to free()). 0 ok, -1 not a .pnz. */
int ui_pnz_read(const char *path, ui_pnz_head_t *h, char **body);

/* ---- SAVE page (keys of params.json) ----------
 * save_cat 0..UI_PNZ_NCAT-1   instrument type = folder under User/
 * save_cpos 0..UI_SAVE_LEN-1  cursor;  save_char 0..94: character ' '..'~'
 * save_lower 0/1              letters typed in lower case
 * kb_<A-Z|0-9>, kb_space, kb_left, kb_right, kb_back, kb_clear, kb_minus,
 * kb_dot, kb_plus, kb_under, kb_apos, kb_excl, kb_amp, kb_paren_l,
 * kb_paren_r, kb_hash   keyboard, acted on when pressed
 * save_do                     SAVE; when the file exists a 2nd press replaces it
 * read only: save_name (name with the cursor character in brackets),
 * save_ch_1..24 (its letters; save_ch_N_on = 1 where the cursor is),
 * save_cat_display, save_cpos_display, save_char_display, save_info */
#define UI_SAVE_LEN 24

typedef struct {
    char name[UI_SAVE_LEN + 1];   /* space padded */
    int cpos, cat, lower;
    int armed;                    /* the file exists: next save_do replaces it */
    char msg[160];                /* last result, "" = show the source */
} ui_save_t;

void ui_save_init(ui_save_t *v);
/* New sound selected: name = its name, type = category (a .pnz header) or the
 * first folder of path, from the file up, that names a type. */
void ui_save_prefill(ui_save_t *v, const char *name, const char *category, const char *path);
/* 1 = key of the SAVE page (handled); *do_save = 1 when SAVE was pressed. */
int ui_save_set(ui_save_t *v, const char *key, float f, int *do_save);
/* length written, -1 = not a SAVE page key. src = name of the sound saved. */
int ui_save_get(const ui_save_t *v, const char *key, const char *src, char *buf, int len);
/* Writes <root>/User/<type>/<name>.pnz from state (see ui_pnz_write) and sets
 * the message. src_abs = the sound file played (absolute), "" = none.
 * 0 written (out = path), 1 waits for the replace press, -1 error. */
int ui_save_do(ui_save_t *v, const char *root, const char *src_abs, const char *state, char *out,
               size_t n);

#endif
