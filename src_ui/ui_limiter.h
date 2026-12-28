/* Output peak limiter.
 *
 * The plugin's output is int16: anything past full scale is clipped hard and
 * sounds harsh (a loud chord at velocity 127). A host working in float shows
 * such peaks without distortion; here they are caught just before the int16
 * conversion.
 *
 * Stereo-linked, look-ahead UI_LIM_LA samples (1.45 ms at 44.1 kHz). Below the
 * threshold the gain is exactly 1, so the only effect is the delay. Above it,
 * the gain needed by each frame is held over the look-ahead window and then
 * averaged over the same length. The gain at a frame's output is never above
 * the gain that frame needs, so the output stays under the threshold. The
 * gain then recovers with a 60 ms time constant.
 */
#ifndef UI_LIMITER_H
#define UI_LIMITER_H

#include <math.h>
#include <stdint.h>

#include "ui_finite.h"

#define UI_LIM_LA 64
#define UI_LIM_THR 0.977f          /* -0.2 dBFS */

typedef struct {
    float dl[UI_LIM_LA][2];        /* delay line, interleaved frames */
    float hv[UI_LIM_LA];           /* sliding minimum: values ...    */
    uint32_t ht[UI_LIM_LA];        /* ... and their times            */
    float box[UI_LIM_LA];          /* last held gains (averaging)    */
    double sum;
    float g, rel;
    uint32_t t;
    int pos, qh, qn;
} ui_lim_t;

static inline void ui_lim_init(ui_lim_t *m, float fs)
{
    int i;
    for (i = 0; i < UI_LIM_LA; i++) {
        m->dl[i][0] = m->dl[i][1] = 0.0f;
        m->box[i] = 1.0f;
    }
    m->sum = UI_LIM_LA;
    m->g = 1.0f;
    m->rel = 1.0f - expf(-1.0f / (0.060f * fs));
    m->t = 0;
    m->pos = m->qh = m->qn = 0;
}

/* One stereo frame in place (full scale = 1.0). */
static inline void ui_lim_frame(ui_lim_t *m, float *l, float *r)
{
    float al, ar, pk, need, h, avg;
    int k;
    if (!ui_finite(*l) || !ui_finite(*r)) *l = *r = 0.0f;   /* a NaN would stay in the gain for good */
    al = fabsf(*l);
    ar = fabsf(*r);
    pk = al > ar ? al : ar;
    need = pk > UI_LIM_THR ? UI_LIM_THR / pk : 1.0f;
    /* sliding minimum of the needed gain over the last UI_LIM_LA frames:
     * drop what leaves the window, then what the new value hides */
    while (m->qn > 0 && m->t - m->ht[m->qh] >= UI_LIM_LA) {
        m->qh = (m->qh + 1) % UI_LIM_LA;
        m->qn--;
    }
    while (m->qn > 0) {
        k = (m->qh + m->qn - 1) % UI_LIM_LA;
        if (m->hv[k] < need) break;
        m->qn--;
    }
    k = (m->qh + m->qn) % UI_LIM_LA;
    m->hv[k] = need;
    m->ht[k] = m->t;
    m->qn++;
    h = m->hv[m->qh];
    /* average of the held gains: it reaches h over the look-ahead */
    m->sum += (double)h - (double)m->box[m->pos];
    m->box[m->pos] = h;
    avg = (float)(m->sum * (1.0 / UI_LIM_LA));
    if (avg > 1.0f) avg = 1.0f;
    /* falls with the average, rises slowly */
    if (avg < m->g) m->g = avg;
    else if (avg - m->g < 3e-4f) m->g = avg;   /* float steps stall near 1 */
    else m->g += (avg - m->g) * m->rel;
    /* frame entered UI_LIM_LA - 1 frames ago */
    k = (m->pos + 1) % UI_LIM_LA;
    m->dl[m->pos][0] = *l;
    m->dl[m->pos][1] = *r;
    *l = m->dl[k][0] * m->g;
    *r = m->dl[k][1] * m->g;
    m->pos = k;
    m->t++;
}

#endif
