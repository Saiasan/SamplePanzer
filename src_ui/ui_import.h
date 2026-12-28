/* ui_import.h - import of SoundFonts (.sf2) and SFZ instruments into the
 * user bank of SamplePanzer. Design of the port.
 *
 * ui_import_run(r, root, src): src is a .sf2, a .sfz or a folder (searched
 * down to 8 levels, <root>/User/Sources skipped). For each file found:
 *   - a file outside the library is copied once under
 *     <root>/User/Sources/<file name without extension>/ (a .sfz with its
 *     #include files and its samples, kept at the same relative places); a
 *     copy already there with the same size is reused, a different file of
 *     the same name goes to "<name> 2" .. "<name> 9";
 *   - a file inside the library is not copied;
 *   - one .pnz per sound (each preset of a .sf2, "src_path=...sf2#<n>"; one
 *     for a .sfz) is written in <root>/User/<type>/, with no parameter line
 *     (the sound plays with its defaults). A .pnz of the same name that
 *     already names the same source is kept ("existed"); one naming another
 *     source makes the new one "<name> 2" .. "<name> 99".
 * Type: bank 128 -> Drums; a General MIDI set (16 programs or more in bank
 * 0) -> its GM family; else words of the name (piano, gtr, sax ...); else
 * the folders of the file; else Other.
 *
 * Plain file I/O, may take long (copies): call it from a worker thread,
 * never from the audio or control side. */
#ifndef UI_IMPORT_H
#define UI_IMPORT_H

typedef struct {
    /* in */
    const volatile int *quit;                      /* != 0 stops between files / copy blocks */
    void (*progress)(void *ctx, const char *text);  /* NULL = none */
    void *ctx;
    /* out */
    int files;      /* .sf2 / .sfz files found */
    int sounds;     /* sounds found in them */
    int added;      /* .pnz written */
    int existed;    /* .pnz already there for the same source */
    int failed;     /* sounds or files not imported */
    int copied;     /* files copied under User/Sources */
    char msg[160];  /* summary (English) for the status line */
} ui_import_t;

/* 0 = done (see the counts), -1 = nothing done (msg says why). */
int ui_import_run(ui_import_t *r, const char *root, const char *src);

/* Type (index in ui_pnz_cats) of a sound: name, its .sf2 bank / program
 * (bank < 0 = not a SoundFont preset), gm = 1 when the file is a GM set,
 * path = its file (folders are looked at last). Exposed for the tests. */
int ui_import_guess_cat(const char *name, int bank, int program, int gm, const char *path);

#endif
