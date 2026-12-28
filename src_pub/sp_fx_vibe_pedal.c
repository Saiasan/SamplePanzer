/* sp_fx_vibe_pedal.c - 0x4fe Vibe Pedal.
 * Four first order phase shifters driven by a photocell curve, dry/wet sum in
 * chorus mode, fixed peaking filters. The photocell curve belongs to the user:
 * without it the effect is transparent. */
/* Clean-room: written from a behaviour sheet and test measurements only, by an
 * author who had access neither to the original program nor to any earlier
 * version of this effect. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "sp_fx.h"
#include "fmt_region.h"

#define CURVE_N 17
#define CURVE_X0 1.345f
#define CURVE_X1 2.985f
#define SINE_BITS 6
#define SINE_N (1 << SINE_BITS)

typedef struct { float b0, b1, b2, a1, a2; } biq;
typedef struct { double b0, b1, b2, a1, a2; } biqd;

typedef struct {
    float a[4];             /* all-pass coefficients */
    float h[5];             /* previous input and outputs of the four stages */
    float s1700[2], s1100[2];
    double s40[2];
} chan;

typedef struct {
    int ok;                 /* curve available */
    float curve[CURVE_N], slope[CURVE_N];
    float sine[SINE_N + 1];
    float fs, k, spb, div;
    float p_rate, depth, swing;
    int vibrato;
    uint32_t phase, inc;    /* LFO phase, 2^32 = one cycle */
    int cnt;                /* position in the group of 4 frames */
    biq e1700, e1100;
    biqd e40;
    chan c[2];
} vibe;

static const float stage_c[4] = { 1.5e-8f, 2.2e-7f, 4.7e-7f, 4.7e-10f };
static const float stage_e[4] = { 1.0769998e-4f, 1.04895040e-3f, 2.24093943e-3f, 2.24093919e-6f };

static float clamp01(float x) { return x > 0.0f ? (x < 1.0f ? x : 1.0f) : 0.0f; }

static void *vb_create(void)
{
    vibe *s = calloc(1, sizeof *s);
    int i;
    if (!s) return NULL;
    s->fs = 44100.0f;
    s->ok = fmt_st3_vpa_f32(0x8d9b10, 0xa44872cau, s->curve, CURVE_N) == 0;
    for (i = 0; i + 1 < CURVE_N; i++) s->slope[i] = s->curve[i + 1] - s->curve[i];
    for (i = 0; i <= SINE_N; i++) s->sine[i] = (float)sin(6.283185307179586 * i / SINE_N);
    return s;
}
static void vb_destroy(void *st) { free(st); }

static void vb_reset(void *st)
{
    vibe *s = st;
    memset(s->c, 0, sizeof s->c);
    s->phase = 0;
    s->cnt = 0;
}

static void update_rate(vibe *s)
{
    float x = s->p_rate;
    if (s->div > 0.0f && s->spb > 0.0f)
        x = clamp01((s->fs / (s->spb * s->div) - 1.0f) / 7.0f);
    s->inc = (uint32_t)((7.0 * x + 1.0) / s->fs * 4294967296.0 + 0.5);
    s->swing = (0.01f * x + 0.765f) * s->depth;
}

/* RBJ peaking filter. */
static biqd peaking(double fs, double f, double q, double db)
{
    const double g = pow(10.0, db / 40.0), w = 6.283185307179586 * f / fs;
    const double al = sin(w) / (2.0 * q), n = 1.0 / (1.0 + al / g);
    biqd r;
    r.b0 = (1.0 + al * g) * n;
    r.b1 = r.a1 = -2.0 * cos(w) * n;
    r.b2 = (1.0 - al * g) * n;
    r.a2 = (1.0 - al / g) * n;
    return r;
}

static biq to_float(biqd d)
{
    biq r;
    r.b0 = (float)d.b0; r.b1 = (float)d.b1; r.b2 = (float)d.b2;
    r.a1 = (float)d.a1; r.a2 = (float)d.a2;
    return r;
}

static void vb_setup(void *st, float fs, uint32_t mode)
{
    vibe *s = st;
    s->fs = fs;
    s->k = 2.0f * fs;
    s->div = sp_fx_div_beats(mode);
    s->e1700 = to_float(peaking(fs, 1700.0, 0.7, 3.2));
    s->e1100 = to_float(peaking(fs, 1100.0, 0.5, 5.5));
    s->e40 = peaking(fs, 40.0, 0.3, -2.5);   /* double: very low corner */
    update_rate(s);
}

static void vb_set_params(void *st, const float *p, uint32_t changed)
{
    vibe *s = st;
    if (changed & 1u) s->depth = clamp01(p[0]);
    if (changed & 2u) s->p_rate = clamp01(p[1]);
    if (changed & 3u) update_rate(s);
    if (changed & 4u) {
        const int v = floorf(128.0f * p[2] + 0.5f) >= 1.0f;
        if (v != s->vibrato) {              /* the 1100 Hz filter was idle */
            memset(s->c[0].s1100, 0, sizeof s->c[0].s1100);
            memset(s->c[1].s1100, 0, sizeof s->c[1].s1100);
        }
        s->vibrato = v;
    }
}

static void vb_set_tempo(void *st, float spb)
{
    vibe *s = st;
    if (spb == s->spb) return;
    s->spb = spb;
    update_rate(s);
}

/* All-pass coefficients of one channel for LFO phase ph. */
static void control(const vibe *s, chan *c, uint32_t ph)
{
    const int i = (int)(ph >> (32 - SINE_BITS));
    const float fr = (float)(int)(ph & (0xffffffffu >> SINE_BITS)) * (1.0f / (float)(1 << (32 - SINE_BITS)));
    const float u = s->sine[i] + (s->sine[i + 1] - s->sine[i]) * fr;
    float t = (s->swing * u + 2.12f - CURVE_X0) * ((CURVE_N - 1) / (CURVE_X1 - CURVE_X0));
    float r, d0, d1, d2, d3, d01, d23, g, g01, g23;
    int j;
    if (t < 0.0f) t = 0.0f;
    if (t > CURVE_N - 1) t = CURVE_N - 1;
    j = (int)t;
    r = s->curve[j] + s->slope[j] * (t - (float)j);
    /* a = (1 - kT) / (1 + kT) = 2 / (1 + kT) - 1, one division for four */
    d0 = 1.0f + s->k * (r * stage_c[0] + stage_e[0]);
    d1 = 1.0f + s->k * (r * stage_c[1] + stage_e[1]);
    d2 = 1.0f + s->k * (r * stage_c[2] + stage_e[2]);
    d3 = 1.0f + s->k * (r * stage_c[3] + stage_e[3]);
    d01 = d0 * d1; d23 = d2 * d3;
    g = 2.0f / (d01 * d23);
    g01 = g * d23; g23 = g * d01;
    c->a[0] = g01 * d1 - 1.0f;
    c->a[1] = g01 * d0 - 1.0f;
    c->a[2] = g23 * d3 - 1.0f;
    c->a[3] = g23 * d2 - 1.0f;
}

static inline float run_biq(const biq *f, float *z, float x)
{
    const float y = f->b0 * x + z[0];
    z[0] = f->b1 * x - f->a1 * y + z[1];
    z[1] = f->b2 * x - f->a2 * y;
    return y;
}

static void run(const vibe *s, chan *cp, float *io, int n)
{
    chan c = *cp;
    int i;
    for (i = 0; i < n; i++, io += 2) {
        const float x = *io;
        const float y1 = c.a[0] * (x - c.h[1]) + c.h[0];
        const float y2 = c.a[1] * (y1 - c.h[2]) + c.h[1];
        const float y3 = c.a[2] * (y2 - c.h[3]) + c.h[2];
        const float y4 = c.a[3] * (y3 - c.h[4]) + c.h[3];
        float y = s->vibrato ? y4 : 0.707f * (x + y4);
        double o;
        c.h[0] = x; c.h[1] = y1; c.h[2] = y2; c.h[3] = y3; c.h[4] = y4;
        y = run_biq(&s->e1700, c.s1700, y);
        o = s->e40.b0 * y + c.s40[0];
        c.s40[0] = s->e40.b1 * y - s->e40.a1 * o + c.s40[1];
        c.s40[1] = s->e40.b2 * y - s->e40.a2 * o;
        y = (float)o;
        if (!s->vibrato) y = run_biq(&s->e1100, c.s1100, y);
        *io = y;
    }
    *cp = c;
}

static inline float snap(float x) { return fabsf(x) < 1e-20f ? 0.0f : x; }

static void vb_process(void *st, float *lr, int frames)
{
    vibe *s = st;
    int ch, i;
    if (!s->ok) return;
    while (frames > 0) {
        int n = 4 - s->cnt;
        if (s->cnt == 0) {
            const uint32_t last = s->phase + 3u * s->inc;
            control(s, &s->c[0], last);
            control(s, &s->c[1], last + 0x80000000u);
            s->phase += 4u * s->inc;
        }
        if (n > frames) n = frames;
        run(s, &s->c[0], lr, n);
        run(s, &s->c[1], lr + 1, n);
        s->cnt = (s->cnt + n) & 3;
        lr += 2 * n;
        frames -= n;
    }
    for (ch = 0; ch < 2; ch++) {
        chan *c = &s->c[ch];
        for (i = 0; i < 5; i++) c->h[i] = snap(c->h[i]);
        for (i = 0; i < 2; i++) {
            c->s1700[i] = snap(c->s1700[i]);
            c->s1100[i] = snap(c->s1100[i]);
            if (fabs(c->s40[i]) < 1e-20) c->s40[i] = 0.0;
        }
    }
}

static float vb_law(int idx, float p)
{
    if (idx == 0) return 100.0f * clamp01(p);
    if (idx == 1) return 7.0f * clamp01(p) + 1.0f;
    return floorf(128.0f * p + 0.5f) >= 1.0f ? 1.0f : 0.0f;
}

static const float vb_def[3] = { 42.0f, 8.0f, 0.0f };
static const float vb_slew[3] = { -1.0f, -1.0f, -1.0f };
static const char *const vb_names[3] = { "Depth", "Rate", "Mode" };
static const char *const vb_units[3] = { "%", "Hz", "" };

extern const sp_fx_vt sp_fx_vibe_pedal;
const sp_fx_vt sp_fx_vibe_pedal = {
    0x4fe, "Uni-V", 3, vb_def, vb_slew, vb_names, vb_units,
    vb_create, vb_destroy, vb_setup, vb_reset, vb_set_params, vb_set_tempo, vb_process, vb_law
};
