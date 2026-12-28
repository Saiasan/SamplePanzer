/* sp_fx_small_phazer.c - 0x4ff Small Phazer.
 * Phaser with a triangle LFO and two colour modes. The control curve belongs
 * to the user: without it the effect is transparent.
 *
 * The second order sections have poles down to a few hertz and coefficients
 * that move every 4 frames. They are run in observer form: two trapezoidal
 * integrators fed through the coefficients. The transfer function is the
 * bilinear one, the response to moving coefficients is close to that of a
 * transposed direct form II, and single precision is enough. */
/* Clean-room: written from a behaviour sheet and test measurements only, by an
 * author who had access neither to the original program nor to any earlier
 * version of this effect. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "sp_fx.h"
#include "fmt_region.h"

#define CURVE_N 47
#define CURVE_X0 0.501f
#define CURVE_X1 0.7336f
#define G_WET 0.510869563f
#define G_DRY 0.460467219f

typedef struct { float b0, b1, a1; } sec1;     /* first order section */

typedef struct {
    /* mode 0 */
    sec1 s2, s3, s4, s7;                       /* s4 serves stages 4, 5, 6 */
    float z[7];                                /* states of the 7 stages */
    float dn, da, db, bn, ob;                  /* direct path, see run0() */
    float i1, i2;                              /* its two integrators */
    /* mode 1 */
    float t1, t0;                              /* 2 T / k, (T / k)^2 */
    float gq[2], e1[2], dn1[2];                /* sections with +q and -q */
    float bm[2], bp[2];                        /* feedthrough for -T and +T */
    float w[4][2];                             /* integrators: treated +q -q, direct +q -q */
    float hx, hy;                              /* high-pass */
} chan;

typedef struct {
    int ok;
    float curve[CURVE_N], slope[CURVE_N];
    float fs, k, ik, spb, div;
    float x;                                   /* LFO speed knob, 0..1 */
    int mode;
    uint32_t phase, inc;
    int cnt;
    sec1 s1;                                   /* fixed stage 1 of mode 0 */
    float hp_b, hp_a;
    float gwet[2], gdry[2];
    chan c[2];
} phazer;

static const double rate_mul[2] = { 13.4288759, 9.20152664 };
static const double rate_exp[2] = { 4.58942842, 4.53840542 };
static const double rate_ofs[2] = { 0.0711237565, 0.0484731011 };
static const double rate_inv[2] = { 0.217892051, 0.220341712 };

static float clamp01(float x) { return x > 0.0f ? (x < 1.0f ? x : 1.0f) : 0.0f; }

static double rate_hz(int mode, float x)
{
    return (x > 0.0f ? rate_mul[mode] * pow(x, rate_exp[mode]) : 0.0) + rate_ofs[mode];
}

static void update_inc(phazer *s)
{
    s->inc = (uint32_t)(rate_hz(s->mode, s->x) / s->fs * 4294967296.0 + 0.5);
}

static int synced(const phazer *s) { return s->div > 0.0f && s->spb > 0.0f; }

static void sync_x(phazer *s)
{
    const double r = ((double)s->fs / ((double)s->spb * s->div) - rate_ofs[s->mode]) / rate_mul[s->mode];
    s->x = r > 0.0 ? clamp01((float)pow(r, rate_inv[s->mode])) : 0.0f;
}

static void *ph_create(void)
{
    phazer *s = calloc(1, sizeof *s);
    int i;
    if (!s) return NULL;
    s->fs = 44100.0f;
    s->ok = fmt_st3_vpa_f32(0x8d9c50, 0x4826ffaau, s->curve, CURVE_N) == 0;
    for (i = 0; i + 1 < CURVE_N; i++) s->slope[i] = s->curve[i + 1] - s->curve[i];
    for (i = 0; i < 2; i++) {
        const double g = pow(10.0, (i ? 1.6 : 2.5) / 20.0);
        s->gwet[i] = (float)(g * G_WET);
        s->gdry[i] = (float)(g * G_DRY);
    }
    return s;
}
static void ph_destroy(void *st) { free(st); }

static void clear_audio(chan *c)
{
    memset(c->z, 0, sizeof c->z);
    memset(c->w, 0, sizeof c->w);
    c->i1 = c->i2 = c->hx = c->hy = 0.0f;
}

static void ph_reset(void *st)
{
    phazer *s = st;
    clear_audio(&s->c[0]);
    clear_audio(&s->c[1]);
    s->phase = 0;
    s->cnt = 0;
}

static void ph_setup(void *st, float fs, uint32_t mode)
{
    phazer *s = st;
    const double k = 2.0 * fs, w = 6.283185307179586 * 500.0;
    s->fs = fs;
    s->k = (float)k;
    s->ik = (float)(1.0 / k);
    s->div = sp_fx_div_beats(mode);
    s->s1.b0 = (float)(0.628775861 * k / (278.798267 + k));
    s->s1.b1 = -s->s1.b0;
    s->s1.a1 = (float)((278.798267 - k) / (278.798267 + k));
    s->hp_b = (float)(k / (k + w));
    s->hp_a = (float)((k - w) / (k + w));
    if (synced(s)) sync_x(s);
    update_inc(s);
}

static void ph_set_params(void *st, const float *p, uint32_t changed)
{
    phazer *s = st;
    if (changed & 1u) {
        const int m = floorf(128.0f * p[0] + 0.5f) >= 1.0f;
        if (m != s->mode) {
            s->mode = m;
            s->cnt = 0;                 /* coefficients of the other mode are stale */
            clear_audio(&s->c[0]);
            clear_audio(&s->c[1]);
        }
    }
    /* A mode change alone keeps x, even when synchronised. */
    if (changed & 2u) {
        if (synced(s)) sync_x(s);
        else s->x = clamp01(p[1]);
    }
    if (changed & 3u) update_inc(s);
}

static void ph_set_tempo(void *st, float spb)
{
    phazer *s = st;
    if (spb == s->spb) return;
    s->spb = spb;
    if (synced(s)) { sync_x(s); update_inc(s); }
}

/* Curve value a for LFO phase ph; the triangle is -1 at phase 0. */
static float curve_a(const phazer *s, uint32_t ph)
{
    static const float lo[2] = { 0.56f, 0.547883f }, hi[2] = { 0.67f, 0.713210f };
    const float d = fabsf((float)(int32_t)(ph ^ 0x80000000u)) * (1.0f / 4294967296.0f);
    const float u = 1.0f - 4.0f * d;
    const float w = 0.5f * ((hi[s->mode] + lo[s->mode]) + u * (hi[s->mode] - lo[s->mode]));
    float t = (w - CURVE_X0) * ((CURVE_N - 1) / (CURVE_X1 - CURVE_X0)), a;
    int j;
    if (t < 0.0f) t = 0.0f;
    if (t > CURVE_N - 1) t = CURVE_N - 1;
    j = (int)t;
    a = 0.25f * (s->curve[j] + s->slope[j] * (t - (float)j));
    return a > 1e-9f ? a : 1e-9f;
}

/* (e + d s) / (b + c s), with dk = d k, ck = c k and g = 1 / (b + ck) */
static inline sec1 section(float e, float dk, float b, float ck, float g)
{
    sec1 r;
    r.b0 = (e + dk) * g;
    r.b1 = (e - dk) * g;
    r.a1 = (b - ck) * g;
    return r;
}

static void control0(const phazer *s, chan *c, float a)
{
    const float k = s->k;
    const float b2 = a + 2.1906314597838444e-7f;
    const float c2 = (1.699216454296791e-5f * a + 1.0700178848155956e-8f) * k;
    const float b3 = a + 2.193507399377738e-7f, c3 = 1.07277289e-8f * k;
    const float b4 = a + 2.2008373656777603e-7f, c4 = 1.07635652e-8f * k;
    const float b7 = a + 2.3230299504531054e-7f, c7 = 1.08965157e-8f * k;
    const float d2 = b2 + c2, d3 = b3 + c3, d4 = b4 + c4, d7 = b7 + c7;
    const float d23 = d2 * d3, d47 = d4 * d7, g = 1.0f / (d23 * d47);
    const float g23 = g * d47, g47 = g * d23;
    /* direct path divided by 1e10 */
    const float e0 = (4.101780187e10f * a + 8.985488719e3f) * s->ik * s->ik;
    const float e1 = (1.478205771e8f * a + 4.711271737e2f) * s->ik;
    const float e2 = 2.499948348e3f * a + 1.5742487881f, ge = 1.0f / e2;

    c->s2 = section(1.633893850506897f * a + 3.583958250953152e-7f, 1.75279702e-8f * k, b2, c2, g23 * d3);
    c->s3 = section(8.74567922935269e-11f - 0.9f * a, 1.06041567e-8f * k, b3, c3, g23 * d2);
    c->s4 = section(9.717421365947433e-11f - a, 1.06396794e-8f * k, b4, c4, g47 * d7);
    c->s7 = section(a + 2.2008373657010484e-7f, 1.07635652e-8f * k, b7, c7, g47 * d4);
    c->dn = e2 / (e0 + e1 + e2);
    c->da = e1 * ge;
    c->db = e0 * ge;
    c->ob = (1.51147865e8f * a + 3.315439603e1f) * s->ik * ge;
    c->bn = (1.62147338f * ge + c->ob) * c->dn;
}

static void control1(const phazer *s, chan *c, float a)
{
    const float t = 87151233.1042599f * a - 0.0084688525463803f;
    const float n = a * (a * (a * (5.182034478e26f * a - 2.014240502e17f) + 29359835.54f) - 0.001902012621f);
    const float m = a * (a * (a * (5.757816087e26f * a + 5.064586256e20f) + 1.670556319e14f) + 24490375.88f)
                    + 1.346358589f;
    const float q2 = (0.7417765167f * n + 3.4275004332266544e-14f) / m;
    const float q = q2 > 0.0f ? sqrtf(q2) : 0.0f;
    const float r = t * s->ik, r2 = r * r;
    const float h = 1.0f / ((1.0f + q) * (1.0f - q));
    int i;
    c->t1 = 2.0f * r;
    c->t0 = r2;
    c->gq[0] = h * (1.0f - q);              /* 1 / (1 + q) */
    c->gq[1] = h * (1.0f + q);              /* 1 / (1 - q) */
    c->e1[0] = c->t1 * (1.0f - q) * c->gq[0];
    c->e1[1] = c->t1 * (1.0f + q) * c->gq[1];
    for (i = 0; i < 2; i++) {
        c->dn1[i] = 1.0f / (1.0f + c->e1[i] + r2);
        c->bm[i] = (1.0f - c->t1 + r2) * c->dn1[i];
        c->bp[i] = (1.0f + c->t1 + r2) * c->dn1[i];
    }
}

/* First order section, transposed direct form II. */
static inline float step(const sec1 *f, float *z, float x)
{
    const float y = f->b0 * x + *z;
    *z = f->b1 * x - f->a1 * y;
    return y;
}

static void run0(const phazer *s, chan *cp, float *io, int n)
{
    const float gw = s->gwet[0], gd = s->gdry[0];
    const sec1 s1 = s->s1;
    chan c = *cp;
    int i;
    for (i = 0; i < n; i++, io += 2) {
        const float x = *io;
        float y = step(&s1, &c.z[0], x), d, i2, in1;
        y = step(&c.s2, &c.z[1], y);
        y = step(&c.s3, &c.z[2], y);
        y = step(&c.s4, &c.z[3], y);
        y = step(&c.s4, &c.z[4], y);
        y = step(&c.s4, &c.z[5], y);
        y = step(&c.s7, &c.z[6], y);
        /* direct path: two trapezoidal integrators, well conditioned in
         * single precision although the poles go down to a few hertz */
        d = c.bn * x + c.dn * (c.i1 + c.i2);
        i2 = c.i2 - c.db * d;
        in1 = c.ob * x - c.da * d + i2;
        c.i1 += 2.0f * in1;
        c.i2 = i2 - c.db * d;
        *io = gw * y + gd * d;
    }
    *cp = c;
}

/* (T^2 + 2 x s + s^2) / (T^2 + e1 s + s^2), n1 = 2 x / k, u already divided by 1 +- q */
static inline float quad(float *w, float u, float bn, float dn, float n1, float e1, float t0)
{
    const float y = bn * u + dn * (w[0] + w[1]);
    const float d = t0 * (u - y), i2 = w[1] + d;
    w[0] += 2.0f * (n1 * u - e1 * y + i2);
    w[1] = i2 + d;
    return y;
}

static void run1(const phazer *s, chan *cp, float *io, int n)
{
    const float gw = s->gwet[1], gd = s->gdry[1];
    chan c = *cp;
    int i;
    for (i = 0; i < n; i++, io += 2) {
        const float u = *io * c.gq[0];
        float a = quad(c.w[0], u, c.bm[0], c.dn1[0], -c.t1, c.e1[0], c.t0);
        float b = quad(c.w[2], u, c.bp[0], c.dn1[0], c.t1, c.e1[0], c.t0);
        a = quad(c.w[1], a * c.gq[1], c.bm[1], c.dn1[1], -c.t1, c.e1[1], c.t0);
        b = quad(c.w[3], b * c.gq[1], c.bp[1], c.dn1[1], c.t1, c.e1[1], c.t0);
        c.hy = s->hp_b * (a - c.hx) + s->hp_a * c.hy;
        c.hx = a;
        *io = gw * c.hy + gd * b;
    }
    *cp = c;
}

static inline float snap(float x) { return fabsf(x) < 1e-20f ? 0.0f : x; }

static void ph_process(void *st, float *lr, int frames)
{
    phazer *s = st;
    int ch, i;
    if (!s->ok) return;
    while (frames > 0) {
        int n = 4 - s->cnt;
        if (n > frames) n = frames;
        for (ch = 0; ch < 2; ch++) {
            chan *c = &s->c[ch];
            if (s->cnt == 0) {
                const float a = curve_a(s, s->phase + (ch ? 0x80000000u : 0u));
                if (s->mode) control1(s, c, a);
                else control0(s, c, a);
            }
            if (s->mode) run1(s, c, lr + ch, n);
            else run0(s, c, lr + ch, n);
        }
        if (s->cnt == 0) s->phase += 4u * s->inc;
        s->cnt = (s->cnt + n) & 3;
        lr += 2 * n;
        frames -= n;
    }
    for (ch = 0; ch < 2; ch++) {
        chan *c = &s->c[ch];
        for (i = 0; i < 7; i++) c->z[i] = snap(c->z[i]);
        for (i = 0; i < 8; i++) c->w[i >> 1][i & 1] = snap(c->w[i >> 1][i & 1]);
        c->i1 = snap(c->i1); c->i2 = snap(c->i2);
        c->hx = snap(c->hx); c->hy = snap(c->hy);
    }
}

static float ph_law(int idx, float p)
{
    if (idx == 0) return floorf(128.0f * p + 0.5f) >= 1.0f ? 1.0f : 0.0f;
    return (float)rate_hz(0, clamp01(p));
}

static const float ph_def[2] = { 0.0f, 29.0f };
static const float ph_slew[2] = { -1.0f, -1.0f };
static const char *const ph_names[2] = { "Mode", "Rate" };
static const char *const ph_units[2] = { "", "Hz" };

extern const sp_fx_vt sp_fx_small_phazer;
const sp_fx_vt sp_fx_small_phazer = {
    0x4ff, "Small Phazer", 2, ph_def, ph_slew, ph_names, ph_units,
    ph_create, ph_destroy, ph_setup, ph_reset, ph_set_params, ph_set_tempo, ph_process, ph_law
};
