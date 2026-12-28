/* sp_fx_lid.c - 0x4f5 "Lid": piano lid, a low-pass (RBJ)
 * followed by a first-order high shelf. Always on, channels independent.
 *
 * Direct form I: the memories are plain past samples, so they stay valid when
 * the coefficients change. The shelf input history is the low-pass output
 * history, hence only five memories per channel. A knob change is spread over
 * RAMP frames by linear interpolation of the coefficients. The stability
 * region of both sections is convex and the DC gain stays exactly 1 on the
 * way, so the ramp is always safe. It is counted in frames, not in blocks.
 */
/* Clean-room: written from a behaviour sheet and test measurements only, by an
 * author who had access neither to the original program nor to any earlier
 * version of this effect. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "sp_fx.h"

#define RAMP 64
#define PI_F 3.14159265358979f

enum { LB, LA1, LA2, SB0, SB1, SA1, NCOEF };

typedef struct {
    float x1, x2;       /* input history */
    float y1, y2;       /* low-pass output history */
    float z1;           /* shelf output history */
} lid_ch;

typedef struct {
    float fs;
    float c[NCOEF];     /* coefficients in use */
    float target[NCOEF];
    float step[NCOEF];
    int ramp;           /* frames left in the ramp */
    int snap;           /* nothing played since reset: apply at once */
    lid_ch ch[2];
} lid_t;

static float knob(float p)
{
    if (p >= 0.99609375f) return 1.0f;
    return p > 0.0f ? p : 0.0f;
}

static float cutoff_hz(float p)
{
    return 4100.0f * powf(20000.0f / 4100.0f, knob(p));
}

static void calc_lowpass(lid_t *s, float p)
{
    float f = cutoff_hz(p), w, cw, alpha, ia0;

    if (f > 0.45f * s->fs) f = 0.45f * s->fs;
    w = 2.0f * PI_F * f / s->fs;
    cw = cosf(w);
    alpha = sinf(w) / (2.0f * 0.71f);
    ia0 = 1.0f / (1.0f + alpha);
    s->target[LB] = 0.5f * (1.0f - cw) * ia0;   /* b0 = b2 = b1 / 2 */
    s->target[LA1] = -2.0f * cw * ia0;
    s->target[LA2] = (1.0f - alpha) * ia0;
}

static void calc_shelf(lid_t *s, float p)
{
    const float g = 30.0f * knob(p) - 15.0f;
    const float w = 2.0f * PI_F * 10000.0f, k = 2.0f * s->fs;
    const float wr = w * exp2f(-fabsf(g) / 6.0f);
    const float wz = g >= 0.0f ? wr : w, wp = g >= 0.0f ? w : wr;
    const float i = 1.0f / (k + wp), h = wp / wz * i;

    s->target[SB0] = h * (k + wz);
    s->target[SB1] = h * (wz - k);
    s->target[SA1] = (wp - k) * i;
}

static void *lid_create(void)
{
    return calloc(1, sizeof(lid_t));
}

static void lid_reset(void *st)
{
    lid_t *s = st;

    memset(s->ch, 0, sizeof s->ch);
    memcpy(s->c, s->target, sizeof s->c);
    s->ramp = 0;
    s->snap = 1;
}

static void lid_setup(void *st, float fs, uint32_t mode)
{
    lid_t *s = st;

    (void)mode;
    s->fs = fs;
    calc_lowpass(s, 1.0f);
    calc_shelf(s, 0.5f);
    lid_reset(s);
}

static void lid_set_params(void *st, const float *p, uint32_t changed)
{
    lid_t *s = st;
    int i;

    if (!(changed & 3u)) return;
    if (changed & 1u) calc_lowpass(s, p[0]);
    if (changed & 2u) calc_shelf(s, p[1]);
    if (s->snap) {
        memcpy(s->c, s->target, sizeof s->c);
        return;
    }
    for (i = 0; i < NCOEF; i++)
        s->step[i] = (s->target[i] - s->c[i]) * (1.0f / RAMP);
    s->ramp = RAMP;
}

/* One frame of one channel; the coefficients are locals of the caller. */
#define TICK(m, io) do {                                                     \
        const float x_ = (io);                                               \
        const float y_ = lb * (x_ + 2.0f * (m).x1 + (m).x2)                  \
                       - la1 * (m).y1 - la2 * (m).y2;                        \
        const float z_ = sb0 * y_ + sb1 * (m).y1 - sa1 * (m).z1;             \
        (m).x2 = (m).x1; (m).x1 = x_;                                        \
        (m).y2 = (m).y1; (m).y1 = y_;                                        \
        (m).z1 = z_;                                                         \
        (io) = z_;                                                           \
    } while (0)

/* Forget inaudible tails before they become denormal. */
static void flush_tail(lid_ch *m)
{
    const float e = 1e-18f;

    if (fabsf(m->x1) < e && fabsf(m->x2) < e && fabsf(m->y1) < e &&
        fabsf(m->y2) < e && fabsf(m->z1) < e)
        memset(m, 0, sizeof *m);
}

static void lid_process(void *st, float *lr, int frames)
{
    lid_t *s = st;
    lid_ch l = s->ch[0], r = s->ch[1];
    float lb = s->c[LB], la1 = s->c[LA1], la2 = s->c[LA2];
    float sb0 = s->c[SB0], sb1 = s->c[SB1], sa1 = s->c[SA1];

    s->snap = 0;
    if (s->ramp > 0) {
        const float *d = s->step;
        int n = s->ramp < frames ? s->ramp : frames;

        s->ramp -= n;
        frames -= n;
        for (; n > 0; n--, lr += 2) {
            lb += d[LB]; la1 += d[LA1]; la2 += d[LA2];
            sb0 += d[SB0]; sb1 += d[SB1]; sa1 += d[SA1];
            TICK(l, lr[0]);
            TICK(r, lr[1]);
        }
        if (s->ramp == 0) {     /* land exactly on the target */
            memcpy(s->c, s->target, sizeof s->c);
            lb = s->c[LB]; la1 = s->c[LA1]; la2 = s->c[LA2];
            sb0 = s->c[SB0]; sb1 = s->c[SB1]; sa1 = s->c[SA1];
        } else {
            s->c[LB] = lb; s->c[LA1] = la1; s->c[LA2] = la2;
            s->c[SB0] = sb0; s->c[SB1] = sb1; s->c[SA1] = sa1;
        }
    }
    for (; frames > 0; frames--, lr += 2) {
        TICK(l, lr[0]);
        TICK(r, lr[1]);
    }
    flush_tail(&l);
    flush_tail(&r);
    s->ch[0] = l;
    s->ch[1] = r;
}

static float lid_law(int idx, float p)
{
    if (idx == 0) {
        const float f = cutoff_hz(p);
        return f < 19845.0f ? f : 19845.0f;
    }
    return 30.0f * knob(p) - 15.0f;
}

static const float lid_def[2] = { 128.0f, 64.0f };
static const float lid_slew[2] = { 0.0002f, 0.0002f };
static const char *const lid_pname[2] = { "Lid", "Brightness" };
static const char *const lid_units[2] = { "Hz", "dB" };

extern const sp_fx_vt sp_fx_lid;
const sp_fx_vt sp_fx_lid = {
    0x4f5, "Piano Lid", 2, lid_def, lid_slew, lid_pname, lid_units,
    lid_create, free, lid_setup, lid_reset, lid_set_params, NULL,
    lid_process, lid_law
};
