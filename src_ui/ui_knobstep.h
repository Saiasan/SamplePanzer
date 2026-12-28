/* ui_knobstep.h - knobs that pick one of n choices
 * (0.2.9).
 *
 * A Q-Link or the encoder sends "value read back + a small move" and a choice
 * reads back at its own position, so a slow turn never reached the next one.
 * A small move is a tick here: a few ticks in one direction give the next
 * choice, whatever the number of choices. A larger move (screen, automation,
 * project) picks the choice under it.
 */
#ifndef UI_KNOBSTEP_H
#define UI_KNOBSTEP_H

#include <math.h>
#include <stdint.h>

#define UI_KS_BAND 4          /* largest move, of 127, that is a tick (fast turn) */

typedef struct {
    uint32_t key;             /* slot, knob and effect it follows */
    int n, acc;               /* choices; ticks so far, signed */
    int from, last;           /* position left by the last step, last value ignored; -1 none */
} ui_knobstep_t;

/* Knob position of choice x of n. */
static inline int ui_ks_pos(int x, int n)
{
    return n > 1 ? (int)lrint(x * 127.0 / (n - 1)) : 0;
}

/* v: value received, 0..127; cur: choice in force, 0..n-1. The new choice. */
static inline int ui_knobstep(ui_knobstep_t *s, uint32_t key, int n, int cur, int v)
{
    int c, d, a, x, need;
    if (n < 2) return 0;
    if (cur < 0) cur = 0;
    if (cur > n - 1) cur = n - 1;
    if (s->key != key || s->n != n) s->key = key, s->n = n, s->acc = 0, s->from = s->last = -1;
    c = ui_ks_pos(cur, n);
    d = v - c;
    a = d < 0 ? -d : d;
    if (!d) return cur;
    /* a finger crossing the way of the step just made does not undo it */
    if (s->from >= 0 && v != s->last && (v - s->from) * (v - c) < 0) {
        s->last = v;
        return cur;
    }
    s->last = -1;
    if (a > UI_KS_BAND) {
        x = (int)lrint(v * (double)(n - 1) / 127.0);
        s->acc = 0;
        s->from = -1;
    } else if (n > 32) {      /* choices closer than the band */
        x = (int)lrint(a * (double)(n - 1) / 127.0);
        x = cur + (d < 0 ? -1 : 1) * (x < 1 ? 1 : x);
        s->from = -1;
    } else {
        need = n >= 10 ? 2 : n >= 5 ? 3 : 4;
        if ((d < 0) != (s->acc < 0)) s->acc = 0;
        s->acc += d;
        if (s->acc < need && s->acc > -need) return cur;
        s->acc = 0;
        x = cur + (d < 0 ? -1 : 1);
        s->from = c;
    }
    return x < 0 ? 0 : x > n - 1 ? n - 1 : x;
}

#endif
