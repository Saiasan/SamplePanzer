/* ui_walkpct.h - share of a folder walk done, for "Reading library NN%" (0.2.5).
 *
 * The walk gives each entry of a folder an equal part of the folder's range;
 * the first levels are counted (one more readdir each), deeper ones pass
 * their range down whole. */
#ifndef UI_WALKPCT_H
#define UI_WALKPCT_H

#include <dirent.h>

#define UI_WALK_COUNT_DEPTH 2     /* folders counted: depth 0..2 */

typedef struct {
    float lo, hi;                 /* range of this folder, 0..1 */
    int   n, i;                   /* entries counted, entries done */
} ui_walkpct_t;

static inline void ui_walkpct_begin(ui_walkpct_t *w, const char *dir, int depth, float lo, float hi)
{
    w->lo = lo; w->hi = hi; w->n = 0; w->i = 0;
    if (depth <= UI_WALK_COUNT_DEPTH) {
        DIR *d = opendir(dir);
        struct dirent *de;
        if (d) {
            while ((de = readdir(d)) != NULL)
                if (de->d_name[0] != '.') w->n++;
            closedir(d);
        }
    }
}

/* range of the entry being visited */
static inline float ui_walkpct_lo(const ui_walkpct_t *w)
{
    return w->n ? w->lo + (w->hi - w->lo) * (float)w->i / (float)w->n : w->lo;
}

static inline float ui_walkpct_hi(const ui_walkpct_t *w)
{
    return w->n ? w->lo + (w->hi - w->lo) * (float)(w->i + 1 > w->n ? w->n : w->i + 1) / (float)w->n : w->lo;
}

/* entry done: *pct (atomic, 0..99) moves forward */
static inline void ui_walkpct_next(ui_walkpct_t *w, int *pct)
{
    int p;
    if (!pct || !w->n) return;
    p = (int)(100.0f * ui_walkpct_hi(w));
    if (p > 99) p = 99;
    if (w->i < w->n) w->i++;
    if (p > __atomic_load_n(pct, __ATOMIC_RELAXED)) __atomic_store_n(pct, p, __ATOMIC_RELAXED);
}

#endif
