/* sp_dsp.c - shared DSP primitives (see sp_dsp.h). Clean-room: written
 * from handoff/specs_pub/_primitives.md and eqcomp.md only. */
#include "sp_dsp.h"

#include <math.h>
#include <stdlib.h>

/* ---- conversions ----------------------------------------------------- */

float sp_pow10(float x)
{
    return (float)pow(10.0, (double)x);
}

float sp_db_to_lin(float db)
{
    return (float)pow(10.0, (double)db * 0.05);
}

float sp_lin_to_db(float g)
{
    if (!(g > 1e-30f)) return -600.0f;
    return (float)(20.0 * log10((double)g));
}

float sp_prewarp(float fs, float f)
{
    return (float)(2.0 * fs * tan(SP_PI * (double)f / (double)fs));
}

float sp_freq_3dec(float p)
{
    return (float)(20.0 * pow(10.0, 3.0 * (double)p));
}

float sp_samples_per_beat(float fs, float bpm)
{
    if (!(bpm > 0.0f)) bpm = 120.0f;
    return (float)((double)fs * 60.0 / (double)bpm);
}

/* ---- parameter table -------------------------------------------------- */

void sp_param_init(sp_param_t *p, float raw_default, float slew)
{
    p->cur = p->target = raw_default * SP_RAW_SCALE;
    p->step = slew;
    p->changed = 1;
}

void sp_param_set_raw(sp_param_t *p, float raw)
{
    float t;
    /* knob values from files and saved state: NaN and out of range clamped */
    if (!(raw >= 0.0f)) raw = 0.0f;
    else if (raw > 127.5f) raw = 127.5f;
    t = raw * SP_RAW_SCALE;
    if (t != p->target) {
        p->target = t;
        if (p->step <= 0.0f) p->cur = t;
        p->changed = 1;
    }
}

void sp_param_snap(sp_param_t *p)
{
    p->cur = p->target;
    p->changed = 1;
}

int sp_param_tick(sp_param_t *p, int frames)
{
    int moved = p->changed;
    if (p->cur != p->target) {
        if (!(p->step > 0.0f)) {
            p->cur = p->target;
        } else {
            /* the slew is per frame: a block moves frames * slew (0.1.23) */
            double d = (double)p->target - (double)p->cur, st = (double)frames * (double)p->step;
            if (d > st) p->cur = (float)((double)p->cur + st);
            else if (d >= -st) p->cur = p->target;
            else p->cur = (float)((double)p->cur - st);
        }
        moved = 1;
    }
    p->changed = 0;
    return moved;
}

/* ---- smoother -------------------------------------------------------- */

void sp_smooth_set_tau(sp_smooth_t *s, float fs, float tau)
{
    s->c = (tau > 0.0f && fs > 0.0f) ? (float)(1.0 - exp(-1.0 / ((double)tau * fs))) : 1.0f;
}

/* ---- curves ---------------------------------------------------------- */

int sp_curve_init(sp_curve_t *c, const float *x, const float *y, int n, int flavor)
{
    int i;
    if (n < 1 || n > SP_CURVE_MAX) return 0;
    c->n = n;
    c->flavor = flavor;
    for (i = 0; i < n; i++) {
        c->x[i] = x[i];
        c->y[i] = y[i];
        if (flavor == SP_CURVE_GEOMETRIC && !(y[i] > 0.0f)) c->flavor = SP_CURVE_LINEAR;
    }
    return 1;
}

float sp_curve_eval(const sp_curve_t *c, float pf)
{
    double p = pf, t;
    int i;
    if (c->n == 1 || p <= c->x[0]) return (float)c->y[0];
    if (p >= c->x[c->n - 1]) return (float)c->y[c->n - 1];
    for (i = 1; i < c->n - 1 && p > c->x[i]; i++) {}
    t = (c->x[i] > c->x[i - 1]) ? (p - c->x[i - 1]) / (c->x[i] - c->x[i - 1]) : 1.0;
    if (c->flavor == SP_CURVE_GEOMETRIC)
        return (float)exp(log(c->y[i - 1]) + (log(c->y[i]) - log(c->y[i - 1])) * t);
    return (float)(c->y[i - 1] + (c->y[i] - c->y[i - 1]) * t);
}

/* ---- biquad ---------------------------------------------------------- */

void sp_biquad_reset(sp_biquad_t *b)
{
    int ch;
    for (ch = 0; ch < 2; ch++) b->x1[ch] = b->x2[ch] = b->y1[ch] = b->y2[ch] = 0.0f;
}

void sp_biquad_init(sp_biquad_t *b, float fs)
{
    b->fs = fs > 0.0f ? fs : 44100.0f;
    b->b0 = 1.0f;
    b->b1 = b->b2 = b->a1 = b->a2 = 0.0f;
    sp_biquad_reset(b);
}

void sp_biquad_set_fs(sp_biquad_t *b, float fs)
{
    if (fs > 0.0f) b->fs = fs;
}

void sp_biquad_set(sp_biquad_t *b, float b0, float b1, float b2, float a1, float a2)
{
    b->b0 = b0;
    b->b1 = b1;
    b->b2 = b2;
    b->a1 = a1;
    b->a2 = a2;
}

void sp_biquad_bilinear(sp_biquad_t *b, float p1, float p2, float p3, float p4, float p5, float p6)
{
    double k = 2.0 * b->fs, k2 = k * k;
    double d = 1.0 / (k * p5 + k2 * p4 + p6);
    b->b0 = (float)((k2 * p1 + k * p2 + p3) * d);
    b->b1 = (float)((p3 - k2 * p1) * d * 2.0);
    b->b2 = (float)((k2 * p1 - k * p2 + p3) * d);
    b->a1 = (float)((p6 - k2 * p4) * d * 2.0);
    b->a2 = (float)((k2 * p4 - k * p5 + p6) * d);
}

void sp_biquad_process_mono(sp_biquad_t *b, float *out, const float *in, int n)
{
    int i;
    for (i = 0; i < n; i++) out[i] = sp_biquad_tick(b, 0, in[i]);
}

void sp_biquad_process_stereo(sp_biquad_t *b, float *out, const float *in, int frames)
{
    int i;
    for (i = 0; i < frames; i++) {
        float l = in[2 * i], r = in[2 * i + 1];
        out[2 * i] = sp_biquad_tick(b, 0, l);
        out[2 * i + 1] = sp_biquad_tick(b, 1, r);
    }
}

/* ---- first order ----------------------------------------------------- */

void sp_onepole_reset(sp_onepole_t *f)
{
    f->x1[0] = f->x1[1] = f->y1[0] = f->y1[1] = 0.0f;
}

void sp_onepole_init(sp_onepole_t *f, float fs)
{
    f->fs = fs > 0.0f ? fs : 44100.0f;
    f->b0 = 1.0f;
    f->b1 = f->a1 = 0.0f;
    sp_onepole_reset(f);
}

void sp_onepole_set_fs(sp_onepole_t *f, float fs)
{
    if (fs > 0.0f) f->fs = fs;
}

void sp_onepole_set(sp_onepole_t *f, float b0, float b1, float a1)
{
    f->b0 = b0;
    f->b1 = b1;
    f->a1 = a1;
}

void sp_onepole_bilinear(sp_onepole_t *f, float a, float w, float q, float p)
{
    double k = 2.0 * f->fs;
    double d = 1.0 / (k * q + p);
    f->b0 = (float)((k * a + w) * d);
    f->b1 = (float)((w - k * a) * d);
    f->a1 = (float)((p - k * q) * d);
}

void sp_onepole_vt6(sp_onepole_t *f, float p0, float p1, float p2, float p3)
{
    float g = p0 / p3;
    f->b0 = f->b1 = g * p2;
    f->a1 = (p2 - p1) * g;
}

void sp_onepole_vt7(sp_onepole_t *f, float p0, float p1, float p2, float p3, float p4)
{
    float g = p2 / (p3 + p1);
    f->b0 = p0 * g;
    f->b1 = p4 - p0 * g;
    f->a1 = (p1 - p0) * g;
}

void sp_onepole_process_mono(sp_onepole_t *f, float *out, const float *in, int n)
{
    int i;
    for (i = 0; i < n; i++) out[i] = sp_onepole_tick(f, 0, in[i]);
}

void sp_onepole_process_stereo(sp_onepole_t *f, float *out, const float *in, int frames)
{
    int i;
    for (i = 0; i < frames; i++) {
        float l = in[2 * i], r = in[2 * i + 1];
        out[2 * i] = sp_onepole_tick(f, 0, l);
        out[2 * i + 1] = sp_onepole_tick(f, 1, r);
    }
}

/* ---- equalizer designs ----------------------------------------------- */

void sp_eq_shelves(sp_biquad_t *b, float H, float L)
{
    const double tp = 6.28318548f, e9 = 9.99999972e-10f;
    float a, bb, c, d, g, DB, CA, p1, p2, p3, p4, p5, p6;
    double A, B, C, D;
    if (H >= 0.0f) {
        a = (float)(10000.0 / pow(2.0, H / 6.0));
        bb = 10000.0f;
    } else {
        a = 10000.0f;
        bb = (float)(10000.0 / pow(2.0, -H / 6.0));
    }
    g = (float)pow(10.0, L / 20.0);
    if (L >= 0.0f) {
        c = (float)(70.0 * pow(2.0, L / 6.0));
        d = 70.0f;
    } else {
        c = 70.0f;
        d = (float)(70.0 * pow(2.0, -L / 6.0));
    }
    A = tp * a;
    B = tp * bb;
    C = tp * c;
    D = tp * d;
    DB = (float)(D * B * e9);
    CA = (float)(C * A * e9);
    p6 = (float)((double)CA * D * B);
    p5 = (float)((D + B) * CA);
    p4 = CA;
    p3 = (float)((double)DB * C * g * A);
    p2 = (float)((C + A) * DB * g);
    p1 = (float)((double)DB * g);
    sp_biquad_bilinear(b, p1, p2, p3, p4, p5, p6);
}

void sp_eq_bell(sp_biquad_t *b, float M, float F)
{
    const double k = 8.8857658763167322, fp2 = 39.478417604357432;
    float W2 = (float)((double)F * F * fp2);
    float p2 = (float)(pow(10.0, M * 0.05) * F * k);
    float p5 = (float)((double)F * k);
    sp_biquad_bilinear(b, 1.0f, p2, W2, 1.0f, p5, W2);
}

/* ---- clipper --------------------------------------------------------- */

void sp_clip_set(sp_clip_t *c, int mode, float a, float b, float cc, float d)
{
    c->mode = mode;
    if (mode == 0) {
        c->p[0] = a;
        c->p[1] = -a;
    } else if (mode == 1) {
        c->p[0] = a;
        c->p[1] = b;
    } else if (mode == 7) {
        float kp = -0.25f / (a - cc), km = -0.25f / (b - d);
        c->p[0] = cc;
        c->p[1] = d;
        c->p[2] = 2.0f * a - cc;
        c->p[3] = 2.0f * b - d;
        c->p[4] = a;
        c->p[5] = b;
        c->p[6] = km;
        c->p[7] = -2.0f * c->p[3] * km;
        c->p[8] = km * d * d;
        c->p[9] = kp;
        c->p[10] = -2.0f * c->p[2] * kp;
        c->p[11] = kp * cc * cc;
    }
}

float sp_clip_tick(const sp_clip_t *c, float v)
{
    const float *p = c->p;
    switch (c->mode) {
    case 0:
        if (fabsf(v) > p[0]) v = v > 0.0f ? p[0] : p[1];
        return v;
    case 1:
        if (v > p[0]) v = p[0];
        if (v < p[1]) v = p[1];
        return v;
    case 7:
        if (v >= p[2]) return p[4];
        if (v > p[0]) return (float)(((double)p[9] * v + p[10]) * v + p[11]);
        if (v <= p[3]) return p[5];
        if (v < p[1]) return (float)(((double)p[6] * v + p[7]) * v + p[8]);
        return v;
    default:
        return v;
    }
}

void sp_clip_process(const sp_clip_t *c, float *buf, int n)
{
    int i;
    if (c->mode != 0 && c->mode != 1 && c->mode != 7) return;
    for (i = 0; i < n; i++) buf[i] = sp_clip_tick(c, buf[i]);
}

/* ---- delay lines ----------------------------------------------------- */

static uint32_t pow2_above(uint32_t n)
{
    uint32_t c = 1;
    while (c <= n) c <<= 1;
    return c;
}

int sp_delay_alloc(sp_delay_t *d, int max_len)
{
    uint32_t cap = pow2_above(max_len > 0 ? (uint32_t)max_len : 1u);
    d->buf = calloc(cap, sizeof *d->buf);
    d->mask = d->buf ? cap - 1 : 0;
    d->w = 0;
    return d->buf != NULL;
}

void sp_delay_free(sp_delay_t *d)
{
    free(d->buf);
    d->buf = NULL;
    d->mask = 0;
}

void sp_delay_clear(sp_delay_t *d)
{
    if (d->buf) memset(d->buf, 0, (d->mask + 1) * sizeof *d->buf);
    d->w = 0;
}

float sp_delay_read_lin(const sp_delay_t *d, float delay)
{
    uint32_t n;
    float f, a, b;
    if (delay < 1.0f) delay = 1.0f;
    if (delay > (float)d->mask) delay = (float)d->mask;
    n = (uint32_t)delay;
    f = delay - (float)n;
    a = d->buf[(d->w - n) & d->mask];
    b = d->buf[(d->w - n - 1) & d->mask];
    return a + (b - a) * f;
}

void sp_allpass_init(sp_allpass_t *ap, int nch)
{
    memset(ap, 0, sizeof *ap);
    ap->nch = nch >= 2 ? 2 : 1;
}

void sp_allpass_reset(sp_allpass_t *ap)
{
    int ch;
    for (ch = 0; ch < ap->nch; ch++)
        if (ap->buf[ch]) memset(ap->buf[ch], 0, (size_t)ap->cap * sizeof(float));
    ap->wr = ap->cap ? ap->size % ap->cap : 0;
    ap->rd = 0;
}

int sp_allpass_set_size(sp_allpass_t *ap, int n)
{
    int ch;
    if (n < 1) n = 1;
    if (n >= ap->cap) {
        int cap = (int)pow2_above((uint32_t)n);
        for (ch = 0; ch < ap->nch; ch++) {
            free(ap->buf[ch]);
            ap->buf[ch] = calloc((size_t)cap, sizeof(float));
            if (!ap->buf[ch]) {
                ap->cap = 0;
                return 0;
            }
        }
        ap->cap = cap;
    }
    ap->size = n;
    sp_allpass_reset(ap);
    return 1;
}

void sp_allpass_free(sp_allpass_t *ap)
{
    free(ap->buf[0]);
    free(ap->buf[1]);
    ap->buf[0] = ap->buf[1] = NULL;
    ap->cap = 0;
}

void sp_allpass_process(sp_allpass_t *ap, float *out, const float *in, int frames)
{
    int i, ch, nch = ap->nch;
    float a = ap->a;
    if (!ap->cap) {
        if (out != in) memmove(out, in, (size_t)frames * nch * sizeof *out);
        return;
    }
    for (i = 0; i < frames; i++) {
        for (ch = 0; ch < nch; ch++) {
            float x = in[i * nch + ch];
            float r = ap->buf[ch][ap->rd];
            ap->buf[ch][ap->wr] = sp_flush(r * a + x);
            out[i * nch + ch] = r - x * a;
        }
        if (++ap->wr >= ap->cap) ap->wr %= ap->cap;
        if (++ap->rd >= ap->cap) ap->rd %= ap->cap;
    }
}

/* ---- LFO ------------------------------------------------------------- */

void sp_lfo_init(sp_lfo_t *l, int mode, int flags, float inc)
{
    l->mode = mode;
    l->flags = flags;
    l->inc = inc;
    l->phase = 0.0f;
    l->value = -1.0f;
    l->seed = 1u;
}

void sp_lfo_reset(sp_lfo_t *l, float phase0)
{
    l->value = -1.0f;
    l->phase = phase0 - floorf(phase0);
}

float sp_lfo_next(sp_lfo_t *l)
{
    float v, ph = l->phase, np;
    switch (l->mode) {
    case SP_LFO_TRI: v = fabsf(ph - 0.5f) * 2.0f - 1.0f; break;
    case SP_LFO_SQUARE: v = l->value; break;
    case SP_LFO_SAW: v = ph - 1.0f; break;
    case SP_LFO_SINE: v = (float)((sin(2.0 * SP_PI * ph) - 1.0) * 0.5); break;
    case SP_LFO_RANDOM: v = (float)(sp_lcg(&l->seed) >> 2) * (1.0f / 1073741824.0f) - 1.0f; break;
    default: v = 0.0f; break;
    }
    np = ph + l->inc;
    if (l->mode == SP_LFO_SQUARE) {
        /* toggle once per half turn crossed */
        int halves = (int)floorf(np * 2.0f) - (int)floorf(ph * 2.0f);
        if (halves & 1) l->value = -1.0f - l->value;
    }
    /* [INFERE] the phase is wrapped in every mode (the original does not wrap
     * mode 3; sin is periodic, wrapping only avoids float precision loss). */
    l->phase = np - floorf(np);
    if (l->flags & SP_LFO_BIPOLAR) v = 2.0f * v + 1.0f;
    return v;
}

float sp_noise(uint32_t *seed)
{
    return (float)(sp_lcg(seed) >> 1) * (1.0f / 1073741824.0f) - 1.0f;
}

/* ---- modulated delay voice ------------------------------------------- */

void sp_modvoice_setup(sp_modvoice_t *v, float fs)
{
    v->fs = fs > 0.0f ? fs : 44100.0f;
    v->inv_fs = 1.0f / v->fs;
    v->feedback = 0.0f;
    v->depth_amp = 0.0f;
    v->cur = 0;
    v->read = 0;
    sp_lfo_init(&v->lfo, SP_LFO_SINE, 0, 0.0f);
    sp_modvoice_set_base(v, 0.02f);
}

void sp_modvoice_set_base(sp_modvoice_t *v, float seconds)
{
    v->base = (int)(seconds * v->fs);
    if (v->base < 0) v->base = 0;
    if (v->base > SP_MODV_LEN - 2) v->base = SP_MODV_LEN - 2;
    v->write = (v->read + (uint32_t)v->base) & SP_MODV_MASK;
}

void sp_modvoice_set_mod(sp_modvoice_t *v, int mode, float rate, float depth)
{
    v->lfo.mode = mode;
    v->lfo.flags = 0;
    v->lfo.inc = 128.0f * v->inv_fs * rate;
    v->depth_amp = depth * -65536.0f;
}

void sp_modvoice_reset(sp_modvoice_t *v, float phase0)
{
    memset(v->buf, 0, sizeof v->buf);
    v->read = 0;
    v->write = (uint32_t)v->base & SP_MODV_MASK;
    sp_lfo_reset(&v->lfo, phase0);
    v->cur = (int32_t)lrintf(sp_lfo_next(&v->lfo) * v->depth_amp);
}

void sp_modvoice_process(sp_modvoice_t *v, float *out, const float *in, int n)
{
    int i;
    int32_t target, step;
    if (n <= 0) return;
    target = (int32_t)lrintf(sp_lfo_next(&v->lfo) * v->depth_amp);
    step = (target - v->cur) / n;
    for (i = 0; i < n; i++) {
        uint32_t d = (uint32_t)v->cur;
        float frac = (float)(d & 0xffffu) * (1.0f / 65536.0f);
        uint32_t rd = (v->read - (uint16_t)(d >> 16)) & SP_MODV_MASK;
        float a = v->buf[rd], b = v->buf[(rd - 1) & SP_MODV_MASK];
        float x = in[i], wet, y;
        v->read++;
        v->cur = (int32_t)(d + (uint32_t)step);
        wet = (b - a) * frac + a;
        out[i] = wet;
        y = wet * v->feedback + x;
        v->buf[v->write] = sp_flush_tiny(y);
        v->write = (v->write + 1) & SP_MODV_MASK;
    }
    v->read &= SP_MODV_MASK;
}

/* ---- crossfade ------------------------------------------------------- */

void sp_crossfade(float *dst, const float *src, int count, float k)
{
    int i;
    for (i = 0; i < count; i++) dst[i] = dst[i] + (src[i] - dst[i]) * k;
}
