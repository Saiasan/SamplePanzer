/* st3_stretch.h - time stretch / pitch shift readers: interface to implement.
 *
 * Threads: maps and pools are built and freed at load / unload time. The
 * fmt_psts_* calls run on the real time audio thread: no allocation, no lock,
 * no file, bounded work per call.
 */
#ifndef ST3_STRETCH_H
#define ST3_STRETCH_H

#include <stdint.h>

#define FMT_PSTS_SLOTS 16         /* voices that can play at once */

enum { FMT_PMAP_PHRASE = 0, FMT_PMAP_NOTE = 1 };

/* source of one voice: interleaved float frames [0, end), loop [ls, le)
 * followed while 'looping' is set */
typedef struct {
    const float *pcm;
    int     ch;                   /* channels: 1, or more (first two used) */
    int64_t end, ls, le;
    int     looping;
} fmt_psrc_t;

typedef struct fmt_pmap fmt_pmap_t;     /* pitch map of a sample (opaque) */
typedef struct fmt_ppool fmt_ppool_t;   /* pool of readers (opaque) */

/* pitch map; ls < 0: no loop. NULL on bad arguments or allocation failure. */
fmt_pmap_t *fmt_pmap_build(const float *pcm, int ch, int64_t frames, float rate,
                           int64_t ls, int64_t le, int kind);
void fmt_pmap_free(fmt_pmap_t *m);              /* NULL allowed */
int  fmt_pmap_count(const fmt_pmap_t *m);       /* entries, NULL: 0 */
int  fmt_pmap_hop(const fmt_pmap_t *m);         /* frames between entries */
/* period (frames) and clarity of the entry covering source frame pos;
 * mono map: both slots filled with the same values */
void fmt_pmap_get(const fmt_pmap_t *m, int64_t pos, float per[2], float clar[2]);

/* pool of FMT_PSTS_SLOTS readers; maxper = longest grain period in frames */
fmt_ppool_t *fmt_ppool_create(int maxper);
void fmt_ppool_free(fmt_ppool_t *p);            /* NULL allowed */

/* one voice. 'src' and 'mode' are used by the caller: it updates src.looping
 * and may move the structure in memory between two calls (keep no pointer to
 * it). The rest of the structure is yours to define. */
typedef struct {
    int    mode;                  /* 0 stopped, 1 PS/TS, 2 STRETCH */
    fmt_psrc_t src;
    int    slot;                  /* reader of the pool, -1: none */
    void  *rd;                    /* yours */
    float  u[12];                 /* yours */
} fmt_psts_t;

/* takes a free reader (returns its number, -1: none free or bad arguments).
 * mode 1: map NULL. zrate = sample rate of the source, pos = first frame. */
int  fmt_psts_start(fmt_psts_t *ps, fmt_ppool_t *pool, int mode, const fmt_pmap_t *map,
                    const fmt_psrc_t *src, float zrate, float out_rate, int64_t pos);
void fmt_psts_stop(fmt_psts_t *ps, fmt_ppool_t *pool);
/* before each block. pitch = pitch ratio (1 = original), tempo = speed ratio
 * (1 = original), corr = formant correction (1 = full), formant = semitones,
 * freq = PS/TS grain frequency (Hz). pitch or tempo <= 0 count as 1;
 * freq <= 0: grain frequency unchanged. */
void fmt_psts_set(fmt_psts_t *ps, float pitch, float tempo, float corr, float formant, float freq);
/* renders n frames, 1 <= n <= 64 (mono sources: R = L). Returns -1 once the
 * end of an unlooped source has been reached by a grain, else 0. */
int  fmt_psts_render(fmt_psts_t *ps, float *L, float *R, int n);
/* source position of the reader (frames), channel 0 */
double fmt_psts_pos(const fmt_psts_t *ps);

#endif
