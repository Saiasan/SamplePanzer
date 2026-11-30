/* ui_env.h - envelope picture of the EDIT page, shared by both editions.
 *
 * Drawn from the five usual stage values: attack, hold, decay, release in
 * seconds and the sustain level (0 = silent, 1 = peak). Our own drawing; the
 * same columns on both editions.
 */
#ifndef UI_ENV_H
#define UI_ENV_H

#include <math.h>
#include <stdint.h>
#include <string.h>

static inline float ui_env_clamp(float x, float a, float b)
{
    return x < a ? a : x > b ? b : x;
}

/* Width of a segment: 0 for a time shown as "0 ms" (vertical edge), growing
 * to 0.12 at 50 ms so short times stay visible, long ones compressed (log
 * scale up to 10 s). */
static inline float ui_env_span(float t)
{
    float n;
    if (!(t >= 0.0005f)) return 0.0f;
    n = (float)(log10(1.0 + t * 100.0) / log10(1.0 + 1000.0));
    return 0.12f * ui_env_clamp(t / 0.05f, 0.0f, 1.0f) + 0.88f * ui_env_clamp(n, 0.0f, 1.0f);
}

/* Columns of the picture: hi / lo = top and bottom of the line in each column
 * (0..127), dot = stage points (2..127, 0 = none; may be NULL). */
static inline void ui_env_columns(float a, float h, float d, float sl, float r, int ncols, uint8_t *hi,
                                  uint8_t *lo, uint8_t *dot)
{
    float px[7], py[7], total, x = 0.0f;
    int c, n = 0;
    sl = ui_env_clamp(sl, 0.0f, 1.0f);
    px[n] = x, py[n++] = 0.0f;
    x += ui_env_span(a), px[n] = x, py[n++] = 1.0f;
    if (h > 0.0f) x += ui_env_span(h), px[n] = x, py[n++] = 1.0f;
    x += ui_env_span(d), px[n] = x, py[n++] = sl;
    x += 0.6f, px[n] = x, py[n++] = sl;
    x += ui_env_span(r), px[n] = x, py[n++] = 0.0f;
    total = x;
    if (dot) {
        /* one point per stage end (start, peak, hold, decay, sustain end, release end) */
        memset(dot, 0, (size_t)ncols);
        for (c = 0; c < n; c++) {
            int col = (int)(px[c] / total * ncols), v = 2 + (int)lrintf(ui_env_clamp(py[c], 0.0f, 1.0f) * 125.0f);
            if (col >= ncols) col = ncols - 1;
            if (v > dot[col]) dot[col] = (uint8_t)v;
        }
    }
    for (c = 0; c < ncols; c++) {
        float x0 = total * c / ncols, x1 = total * (c + 1) / ncols, mn = 2.0f, mx = -1.0f;
        int s, i;
        for (s = 0; s <= 8; s++) {
            float xs = x0 + (x1 - x0) * s / 8.0f, y = 0.0f;
            for (i = 1; i < n; i++)
                if (xs <= px[i] || i == n - 1) {
                    float dx = px[i] - px[i - 1];
                    float t = dx > 0.0f ? ui_env_clamp((xs - px[i - 1]) / dx, 0.0f, 1.0f) : 1.0f;
                    y = py[i - 1] + (py[i] - py[i - 1]) * t;
                    break;
                }
            if (y < mn) mn = y;
            if (y > mx) mx = y;
        }
        /* include the vertices inside the column (vertical edges) */
        for (i = 0; i < n; i++)
            if (px[i] >= x0 && px[i] <= x1) {
                if (py[i] < mn) mn = py[i];
                if (py[i] > mx) mx = py[i];
            }
        hi[c] = (uint8_t)lrintf(ui_env_clamp(mx, 0.0f, 1.0f) * 127.0f);
        lo[c] = (uint8_t)lrintf(ui_env_clamp(mn, 0.0f, 1.0f) * 127.0f);
    }
}

#endif
