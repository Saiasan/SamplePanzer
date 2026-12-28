/* sp_voice.c - SamplePanzer, voice engine (see sp_voice.h).
 *
 * Clean-room: handoff/specs_pub only. Section numbers below refer to
 * engine_voice.md unless another file is named.
 */
#include "sp_voice.h"

#include "ui_fmt.h"
#include <math.h>
#include <string.h>

#define NO_GROUP 0xffffffffu
#define ENV_INF  99999999
#define STEP_MAX 0x60000
#define RATIO_MAX 12.0f
/* Source 5 = raw output of the cutoff envelope (dB/96, -0.666 at the attack
 * start); the 2r+1 map of source 4 is not applied [INFERE, measured]. */
#ifndef CUT_SRC
#define CUT_SRC(r) ((float)(r))
#endif

/* Fallback envelope [INFERE], used only for a layer without a record: a
 * sampler-like gate (2 ms attack, no delay, no decay, sustain 0 dB, 1 s
 * release). Layers with a record take their envelope from it (5.0b). */
#define ENV_ATTACK_S  0.002f
#define ENV_DELAY_S   0.0f
#define ENV_DECAY_S   0.0f
#define ENV_SUSTAIN   0.0f
#define ENV_RELEASE_S 1.0f

/* ---- laws --------------------------------------------------------------- */

float sp_s1869(float x)
{
    union { uint32_t u; float f; } c;
    int32_t k;
    if (!(x > -9.0f)) x = -9.0f;                  /* guard: the exponent field must not overflow */
    if (x > 9.0f) x = 9.0f;
    k = (int32_t)(x * 27866352.0f);               /* truncation (fistp, chop) [INFERE] */
    c.u = (uint32_t)((int32_t)0x3F7A1440 + k);
    return c.f;
}

void sp_pan_pair(int idx, float *L, float *R)
{
    float l, r;
    if (idx < 0) idx = 0;
    if (idx > 127) idx = 127;
    if (idx <= 64) {
        r = (float)idx / 64.0f;
        l = sqrtf(2.0f - r * r);
    } else {
        l = (float)(127 - idx) / 64.0f;
        r = sqrtf(2.0f - l * l);
    }
    *L = l;
    *R = r;
}

static int16_t clamp16(double v)
{
    if (v > 32767.0) return 32767;
    if (v < -32768.0) return -32768;
    return (int16_t)v;
}

void sp_keys_weights(int e, int16_t w[4])
{
    double f = (double)(e & 8191) / 8192.0, g = 1.0 - f;
    w[0] = clamp16((int)(-f * g * g * 0.5 * 32768.0));
    w[1] = clamp16((int)((1.0 - 2.5 * f * f + 1.5 * f * f * f) * 32768.0));
    w[2] = clamp16((int)((0.5 * f + 2.0 * f * f - 1.5 * f * f * f) * 32768.0));
    w[3] = clamp16((int)(-g * f * f * 0.5 * 32768.0));
}

int sp_kernel_for_step(int step)
{
    if (step < 28835) return 0;      /* cubic by table */
    if (step < 41615) return 1;      /* linear */
    if (step < 65536) return 2;      /* 4 taps, A = 6675 */
    return 3;                        /* 4 taps, A = 8077 */
}

/* Keys table regenerated once (4.4: "table regeneree"). */
static int16_t g_keys[8192][4];
static int g_keys_ready;

static void keys_build(void)
{
    int e;
    if (g_keys_ready) return;
    for (e = 0; e < 8192; e++) sp_keys_weights(e, g_keys[e]);
    g_keys_ready = 1;
}

static inline int32_t etg(int32_t y) { return y >> 15; }

/* x[1] is the sample at the integer position; the result carries the
 * position x[1] + frac/32768 (4.4: output at n+1+f). */
int32_t sp_kernel_tap(int k, const int16_t x[4], int frac)
{
    int32_t A, B, K, a, kk;
    frac &= 0x7fff;
    switch (k) {
    case 0: {
        const int16_t *w;
        if (!g_keys_ready) keys_build();
        w = g_keys[frac >> 2];
        return (w[0] * x[0] + w[1] * x[1] + w[2] * x[2] + w[3] * x[3]) >> 15;
    }
    case 1:
        return (x[1] * (32768 - frac) + x[2] * frac) >> 15;
    case 2:
        A = 6675; B = 19418; K = 12742;
        break;
    default:
        A = 8077; B = 16613; K = 8536;
        break;
    }
    a = etg(A * frac);
    kk = etg(K * frac);
    /* 4.4 names the B term w1 on x[n+2]; the measured barycentre (1.0 at
     * pos 0, 1.5 at pos 16384, 2.0 at pos 32767) and the continuous form
     * [h0, 1-2h0, h0] put the B term on x[n+1] and the A+K term on x[n+2]:
     * that order is used here [INFERE]. */
    return ((A - a) * x[0] + (B - kk) * x[1] + (A + kk) * x[2] + a * x[3]) >> 15;
}

/* ---- envelope (5.0) ------------------------------------------------------ */

static int blocks_of(float sec, float fs)
{
    return (int)lrintf(sec * (1.0f / 64.0f) * fs);   /* S517: round half to even */
}

/* Output in dB/96: 0 = 0 dB, -1 = -96 dB = end of voice (5.0). */
void sp_env_init(sp_env_t *m, float fs, float attack_s, float delay_s, float decay_s,
                 float sustain, float release_s)
{
    memset(m, 0, sizeof *m);
    m->attack = blocks_of(attack_s, fs);
    m->delay = blocks_of(delay_s, fs);
    m->decay = blocks_of(decay_s, fs);
    m->sustain = sustain > 0.0f ? 0.0f : (sustain < -1.0f ? -1.0f : sustain);
    m->release = blocks_of(release_s, fs);
    /* note-on trigger */
    if (m->attack > 0) {
        m->out = -0.666f; m->state = 0; m->step = (float)pow(10.0, -3.0 / m->attack); m->count = m->attack;
    } else if (m->delay > 0) {
        m->out = 0.0f; m->state = 1; m->step = 0.0f; m->count = m->delay;
    } else if (m->decay > 0) {
        m->out = 0.0f; m->state = 2; m->step = m->sustain / (float)m->decay; m->count = m->decay;
    } else {
        m->out = m->sustain; m->state = 3; m->step = 0.0f; m->count = 100000000;
    }
}

static void env_after_delay(sp_env_t *m)
{
    if (m->decay > 0) {
        m->out = 0.0f; m->step = m->sustain / (float)m->decay; m->count = m->decay; m->state = 2;
    } else {
        m->out = m->sustain; m->step = 0.0f; m->count = ENV_INF; m->state = 3;
    }
}

double sp_env_tick(sp_env_t *m)
{
    double r;
    int c = m->count;
    m->count = c - 1;
    if (c <= 0) {
        switch (m->state) {
        case 0:
            if (m->delay > 0) {
                m->out = 0.0f; m->step = 0.0f; m->count = m->delay; m->state = 1;
            } else {
                env_after_delay(m);
            }
            break;
        case 1:
            env_after_delay(m);
            break;
        case 2:
            m->step = 0.0f; m->out = m->sustain; m->count = ENV_INF; m->state = 3;
            break;
        case 4:
            m->step = 0.0f; m->count = ENV_INF; m->out = -1.0f;
            break;
        default:             /* 3: sustain, nothing to do */
            break;
        }
    }
    r = m->state == 0 ? (double)m->out * m->step : (double)m->out + m->step;
    m->out = (float)r;
    return r;                /* not rounded (extended precision) */
}

void sp_env_release(sp_env_t *m)
{
    if (m->state == 4) return;
    m->step = m->release > 0 ? (-1.0f - m->out) / (float)m->release : 0.0f;
    m->count = m->release;
    m->state = 4;
}

/* ---- random table (11.4, source 14) ------------------------------------- */

float sp_rand_value(int n)
{
    uint32_t s = 1;
    int i;
    double r;
    for (i = 0; i <= (n & 127); i++) s = s * 214013u + 2531011u;
    r = (double)((s >> 16) & 0x7fff) / 16384.0 - 1.0;
    return (float)(floor(r * 1e6 + 0.5) / 1e6);
}

/* ---- LFO machine (engine_voice.md 7.1, 16.4-16.5) ---------------------- */

/* Shared generator: s = s*0x41c64e6d + 0x3039, 30 low bits / 2^30, in [0, 1). */
static float lcg_unit(uint32_t *s)
{
    *s = *s * 0x41c64e6du + 0x3039u;
    return (float)((double)(*s & 0x3fffffffu) * (1.0 / 1073741824.0));
}

/* One tick: shape at the current phase, then phase += step, then the 2x+1
 * map (flag bit 1), then the geometric depth fade while its counter runs. */
static float vlfo_tick(sp_vlfo_t *m, uint32_t *lcg)
{
    float p = m->phase, o = m->out;
    switch (m->shape) {
    case 0:                                   /* triangle */
        if (p >= 1.0f) p -= 1.0f;             /* wrap [INFERE] */
        o = 2.0f * fabsf(p - 0.5f) - 1.0f;
        break;
    case 1:                                   /* square: toggles each half period */
        if (p >= 0.5f) { p -= 0.5f; o = -1.0f - o; }
        break;
    case 2:                                   /* saw */
        if (p >= 1.0f) p -= 1.0f;
        o = (m->flags & 4) ? -p : p - 1.0f;
        break;
    case 3:                                   /* sine */
        if (p >= 1.0f) p -= 1.0f;             /* wrap [INFERE], same value */
        o = (sinf(6.283f * p) - 1.0f) * 0.5f;
        break;
    case 4:                                   /* sample and hold */
        if (p >= 1.0f) { p -= 1.0f; o = lcg_unit(lcg) - 1.0f; }   /* p -= 1 [INFERE] */
        break;
    default:
        break;
    }
    m->out = o;                               /* stored before the map [INFERE] */
    m->phase = p + m->step;
    if (m->flags & 2) o = 2.0f * o + 1.0f;
    if (m->count > 0) {
        m->acc *= m->fac;
        m->count--;
        o *= m->acc;
    }
    return o;
}

/* Start: phase r - round(r) (r drawn if flag bit 0), +0.5 for an inverse
 * non-saw shape, output -1, fade over nfade ticks from 0.01, one tick dropped. */
static void vlfo_start(sp_vlfo_t *m, int shape, int flags, float step, int nfade, uint32_t *lcg)
{
    float r = (flags & 1) ? lcg_unit(lcg) : 0.0f;
    memset(m, 0, sizeof *m);
    m->shape = shape;
    m->flags = flags;
    m->step = step;
    m->phase = r - rintf(r);
    if ((flags & 4) && shape != 2) m->phase += 0.5f;
    m->out = -1.0f;
    m->count = nfade > 0 ? nfade : 0;
    m->fac = nfade > 0 ? (float)pow(10.0, 2.0 / nfade) : 1.0f;
    m->acc = 0.01f;
    (void)vlfo_tick(m, lcg);
}

/* Velocity -> dB, 128 values (engine_vel_db.json, engine_voice.md 16.3) [PROUVE]. */
static const float k_vel_db[128] = {
    -60.0f, -42.4987755f, -42.4502716f, -42.383728f, -42.3495102f, -42.3097572f, -42.2905159f, -42.2701836f,
    -41.8453255f, -41.4198036f, -40.9995232f, -40.5800514f, -40.1303902f, -39.6802368f, -39.2850037f, -38.8901405f,
    -38.5800438f, -38.2699547f, -37.9348755f, -37.5997162f, -37.3650627f, -37.1297112f, -36.8152771f, -36.500206f,
    -36.1547852f, -35.8102379f, -35.324852f, -34.8401947f, -34.3797874f, -33.920105f, -33.5098228f, -33.0999794f,
    -32.7650681f, -32.429863f, -32.120079f, -31.8101292f, -31.4948616f, -31.1799316f, -30.9000568f, -30.6200657f,
    -30.3048935f, -29.9900551f, -29.4998817f, -29.0098801f, -28.5500031f, -28.0900764f, -27.6799469f, -27.2700405f,
    -26.9399986f, -26.6099434f, -26.2900028f, -25.9700222f, -25.6349487f, -25.3000031f, -25.0150166f, -24.7299423f,
    -24.4200535f, -24.1099606f, -23.6250591f, -23.1399555f, -22.7000523f, -22.2600384f, -21.8450012f, -21.4300346f,
    -21.0399609f, -20.6499767f, -20.3649845f, -20.0800171f, -19.7349949f, -19.3900299f, -19.1350346f, -18.8799801f,
    -18.8850193f, -18.8899879f, -18.5249729f, -18.1599827f, -17.7199974f, -17.2799911f, -16.3950157f, -15.5100117f,
    -15.1250057f, -14.7400208f, -14.450016f, -14.1600199f, -13.7999916f, -13.4399958f, -13.1700039f, -12.9000158f,
    -12.6250048f, -12.3500061f, -11.8600054f, -11.3699903f, -10.9650078f, -10.5600042f, -10.0750008f, -9.58998871f,
    -9.1649971f, -8.739995f, -8.46000385f, -8.18000031f, -7.88500214f, -7.58999205f, -7.27000093f, -6.95000601f,
    -6.62000704f, -6.29000187f, -5.91499901f, -5.54000378f, -5.06999397f, -4.59999514f, -4.18499613f, -3.77000093f,
    -3.38999701f, -3.0100019f, -2.67000008f, -2.32999611f, -2.02500296f, -1.71999502f, -1.405002f, -1.08999801f,
    -0.765002012f, -0.439998001f, -0.340003014f, -0.240002006f, -0.140000999f, -0.0400030017f, -0.0200009998f, 0.0f,
};

/* Source 1 = 2*(T_vel[vel]/60) + 1 (engine_voice.md 16.3) [PROUVE]. */
static float vel_src(int vel)
{
    return 2.0f * (k_vel_db[vel & 127] / 60.0f) + 1.0f;
}

/* ---- channel sources (11.2-11.4) --------------------------------------- */

enum {
    SRC_KEY = 0, SRC_VEL = 1, SRC_LFO = 2, SRC_CLFO = 3, SRC_ENV = 4, SRC_CUT = 5,
    SRC_BEND = 6, SRC_CC1 = 7, SRC_AT = 8, SRC_CC11 = 9, SRC_CC12 = 10,
    SRC_RND = 14, SRC_CC1_RAW = 22, SRC_CC11_RAW = 24, SRC_CC12_RAW = 25
};

static const int k_smooth[6][2] = {{25, 10}, {26, 11}, {27, 12}, {28, 13}, {22, 7}, {24, 9}};

static void chan_reset(sp_voices_t *e)
{
    memset(e->chan, 0, sizeof e->chan);
    e->chan[SRC_CC1_RAW] = -1.0f;
}

static void chan_smooth(sp_voices_t *e)
{
    int i;
    for (i = 0; i < 6; i++) {
        float x = e->chan[k_smooth[i][0]];
        float *y = &e->chan[k_smooth[i][1]];
        *y += (x - *y) * 0.04f;
        if (fabsf(*y) < 1e-4f) *y = 0.0f;
    }
}

/* Bipolar sources are folded by f = (t-1)/2 (engine_sti.md 6). */
static int is_bipolar(int s)
{
    return s == 1 || s == 3 || s == 4 || s == 5 || (s >= 8 && s <= 13) || s == 15 || s == 16;
}

/* ---- modulation curves (engine_sti.md 6) -------------------------------- */

static float curve_a(const sp_voices_t *e, float in, float amt, int mode, float acc)
{
    switch (mode) {
    case 1: return acc - in * in * amt;
    case 2: return (in + 2.0f) * in * amt + acc;
    case 3: return amt * e->rnd[(int)(in * 127.0f) & 0x7f] + acc;
    default: return acc + amt * in;
    }
}

static float curve_b(const sp_voices_t *e, float in, float amt, int mode, float acc)
{
    switch (mode) {
    case 0: return acc + amt * in;
    case 1: return in >= 0.0f ? acc + in * in * amt : acc - in * in * amt;   /* signed square */
    case 2: return in >= 0.0f ? acc + sqrtf(in) * amt : acc - sqrtf(-in) * amt;  /* signed root */
    case 3: return amt * e->rnd[(int)(in * 127.0f) & 0x7f] + acc;
    default: return acc + amt * in;
    }
}

static const sp_fx_record_t *layer_rec(const sp_preset_t *p, const sp_layer_t *l)
{
    if (!p->fxrec || l->fx_index >= p->nfxrec) return NULL;
    return &p->fxrec[l->fx_index];
}

static float tbl(const sp_voice_t *v, int32_t i)
{
    return (i >= 0 && i < SP_SRC_COUNT) ? v->src[i] : 0.0f;   /* -1 -> 0 */
}

static float wf(const sp_fx_record_t *r, uint32_t w)
{
    return sp_fxr_f(r, w);
}

/* Destinations of one quantum (engine_voice.md 16.6). Port decisions [INFERE]:
 *   d0 = pitch, octaves; d3 = volume dB (the standard entry (4,3,96) adds
 *   96*r, r = envelope in dB/96, 0 at full level, 5.0); d4 = cutoff, octaves below 20 kHz; d5 = resonance;
 *   d8 = layer pan; d12/d13 = pan of reader 0/1; d14/d15 = dB of reader 0/1. */
/* One modulation entry j added into d[]. Returns 0 past the end of the record.
 * render = 0: note-on, raw source for every curve (16.2). render = 1: the
 * bipolar fold (t-1)/2 applies to destination 3 only, and a source-2 entry
 * has its amount scaled by f2 (16.5). */
static int apply_one(const sp_voices_t *e, const sp_voice_t *v, const sp_fx_record_t *r, uint32_t j,
                     float *d, int render, float f2)
{
    uint32_t b = SP_FXR_HDR_WORDS + SP_FXR_ENT_WORDS * j;
    uint32_t s, dst;
    int32_t idx;
    int mode;
    float amt, t, in;
    if (b + SP_FXR_ENT_WORDS > r->nwords) return 0;
    s = r->w[b];
    if ((s & 0xffff) == 0xffff) return 1;                /* dead line */
    dst = r->w[b + 1];
    if (dst >= SP_DST_COUNT) return 1;
    idx = (int32_t)r->w[b + 3];
    mode = (int)(r->w[b + 5] & 0xf);
    amt = tbl(v, idx) * wf(r, b + 4) + wf(r, b + 2);
    if (render && s == SRC_LFO) amt *= f2;
    t = tbl(v, (int32_t)s);
    in = (render && dst == 3 && is_bipolar((int)s)) ? (t - 1.0f) * 0.5f : t;
    if (dst == 3) d[3] = curve_a(e, in, amt, mode, d[3]);
    else if (mode == 0) d[dst] += amt * t;
    else if (s == 7) d[dst] = curve_a(e, in, amt, mode, d[dst]);
    else d[dst] = curve_b(e, in, amt, mode, d[dst]);
    return 1;
}

/* Rows applied by the render: [0, FIRST) (standard rows included) and
 * [END, nent) (trailing row and editor additions); [FIRST, END) is note-on. */
static void apply_entries(const sp_voices_t *e, sp_voice_t *v, const sp_layer_t *l, const sp_fx_record_t *r)
{
    float *d = v->dst;
    float f2;
    uint32_t j, first, end;
    if (!r || !r->w || r->nent == 0 || r->nwords < SP_FXR_HDR_WORDS) {
        float x = (v->src[SRC_ENV] - 1.0f) * 0.5f;   /* default: standard entry only */
        memset(d, 0, sizeof v->dst);
        d[3] = 96.0f * x + (v->nreader == 1 ? v->split_db[0] : 0.0f);
        d[8] = l->pan;
        return;
    }
    /* source-2 factor from the previous quantum's dest 7, read before its reset */
    f2 = wf(r, 0x94 / 4) * sp_s1869(d[7]);
    d[0] = d[1] = d[4] = d[6] = d[7] = 0.0f;
    d[2] = wf(r, 0x08 / 4);
    d[3] = wf(r, 0x48 / 4) + (v->nreader == 1 ? v->split_db[0] : 0.0f);
    d[5] = wf(r, 0x50 / 4);
    d[8] = l->pan;
    d[12] = wf(r, 0x18 / 4) / 127.0f;
    d[13] = wf(r, 0x1c / 4) / 127.0f;
    d[14] = wf(r, 0x20 / 4);
    d[15] = wf(r, 0x24 / 4);
    first = r->w[SP_FXR_FIRST_W];
    end = r->w[SP_FXR_END_W];
    if (first > r->nent) first = r->nent;
    if (end > r->nent) end = r->nent;
    if (end < first) end = first;
    for (j = 0; j < first; j++)
        if (!apply_one(e, v, r, j, d, 1, f2)) break;
    for (j = end; j < r->nent; j++)
        if (!apply_one(e, v, r, j, d, 1, f2)) break;
    if (d[2] < 0.0f) d[2] = 0.0f;
    if (d[2] > 1.0f) d[2] = 1.0f;
}

/* lin(x) = bitcast_float(round(x * 27866352 + 1064965184)) = 0.9768715 * 10^x,
 * applied to the destination directly, no division by 20 (5.0b) [PROUVE]. */
static float env_lin(float x)
{
    union { int32_t i; float f; } u;
    u.i = (int32_t)lrint((double)x * 27866352.0 + 1064965184.0);
    return u.f;
}

/* Note-on (engine_voice.md 5.0b, 16.2, 16.5) [PROUVE]: destinations 16..28
 * cleared, note-on entries [R+0xa8, R+0xac) added from the last to the first
 * with raw sources, then p[i] = lin(d[i]) * float R[0x60 + 4*(i-16)]:
 * amplitude A/H/D/S/R (16..20, 0x60..0x70), cutoff envelope A/H/D/S/R
 * (21..25, 0x74..0x84), voice LFO fade lin(d26) * R[0x90]. Sources of the
 * note-on block: envelope 1.0, cutoff envelope 0, voice LFO 0 [INFERE]. */
/* on27 receives the note-on dests 27/28 (reader start offsets, 18.2). */
static void env_from_record(sp_voices_t *e, sp_voice_t *v, const sp_fx_record_t *r, float on27[2])
{
    float d[SP_DST_COUNT], p[10], fade, step;
    uint32_t first, end, j;
    int i, nfade;
    v->lfo_on = 0;
    on27[0] = on27[1] = 0.0f;
    if (!r || !r->w || r->nwords < SP_FXR_HDR_WORDS) {
        /* no layer record: sampler-like gate of the port [INFERE] */
        sp_env_init(&v->amp, e->fs, ENV_ATTACK_S, ENV_DELAY_S, ENV_DECAY_S, ENV_SUSTAIN, ENV_RELEASE_S);
        sp_env_init(&v->cut, e->fs, ENV_ATTACK_S, ENV_DELAY_S, ENV_DECAY_S, ENV_SUSTAIN, ENV_RELEASE_S);
        return;
    }
    memset(d, 0, sizeof d);
    memcpy(v->src, e->chan, sizeof v->src);
    v->src[SRC_KEY] = (float)(v->note - 60) / 12.0f;
    v->src[SRC_VEL] = vel_src(v->vel);
    v->src[SRC_LFO] = 0.0f;
    v->src[SRC_ENV] = 1.0f;
    v->src[SRC_CUT] = 0.0f;
    v->src[SRC_RND] = e->rnd[v->note & 127];
    first = r->w[SP_FXR_FIRST_W];
    end = r->w[SP_FXR_END_W];
    if (end > r->nent) end = r->nent;
    if (first > end) first = end;
    for (j = end; j > first; j--) {
        float t[SP_DST_COUNT];
        memcpy(t, d, sizeof t);
        if (!apply_one(e, v, r, j - 1, t, 0, 1.0f)) continue;
        for (i = 16; i <= 28; i++) d[i] = t[i];          /* only 16..28 are note-on */
    }
    on27[0] = d[27];
    on27[1] = d[28];
    for (i = 0; i < 10; i++) p[i] = env_lin(d[16 + i]) * wf(r, 0x60 / 4 + (uint32_t)i);
    sp_env_init(&v->amp, e->fs, p[0], p[1], p[2], p[3], p[4]);
    sp_env_init(&v->cut, e->fs, p[5], p[6], p[7], p[8], p[9]);
    /* voice LFO (16.5): runs only if an applied row reads source 2 */
    for (j = 0; j < first; j++) {
        uint32_t b = SP_FXR_HDR_WORDS + SP_FXR_ENT_WORDS * j;
        if (b + SP_FXR_ENT_WORDS > r->nwords) break;
        if ((r->w[b] & 0xffff) == SRC_LFO) { v->lfo_on = 1; break; }
    }
    v->lfo_hz = wf(r, 0x8c / 4);
    fade = env_lin(d[26]) * wf(r, 0x90 / 4);
    nfade = (int)lrintf(e->fs * fade / 64.0f);
    step = v->lfo_hz * 64.0f / e->fs;
    if (!(step == step)) step = 0.0f;
    vlfo_start(&v->lfo, (int)r->w[0x88 / 4], (int)r->w[SP_FXR_FLAGS_W], step, nfade, &e->lcg);
}

/* ---- readers (4.1-4.4) -------------------------------------------------- */

static inline int16_t zs(const sp_zone_t *z, int64_t i, int c)
{
    uint32_t nf = z->frames;
    if (i < 0) return 0;
    if ((uint64_t)i >= nf) {
        if (z->loop_start == SP_NO_LOOP || z->loop_start >= nf) return 0;
        i = (int64_t)z->loop_start + (i - (int64_t)z->loop_start) % (int64_t)(nf - z->loop_start);
    }
    if (z->ch == 2) return z->pcm[2 * i + c];
    return z->pcm[i];
}

static void reader_set_pitch(sp_reader_t *rd, float d0)
{
    float ratio = exp2f(rd->expo0 + d0) * rd->rate_ratio;
    float x = ratio * 32768.0f;
    long st;
    /* step out of int32 range (or NaN): the original rounding yields a
     * negative integer, clamped to 0 -> the reader holds its position until
     * the pitch comes back (e.g. a bend of tens of octaves). */
    if (!(x >= -2147483648.0f && x < 2147483648.0f)) {
        rd->step = 0;
        rd->kernel = sp_kernel_for_step(0);
        return;
    }
    if (ratio > RATIO_MAX) ratio = RATIO_MAX;
    st = lrintf(ratio * 32768.0f);
    if (st > STEP_MAX) st = STEP_MAX;
    if (st < 1) st = 1;
    rd->step = (int)st;
    rd->kernel = sp_kernel_for_step(rd->step);
}


/* ---- voice filter (engine_voice.md 17) --------------------------------- */

/* 0.977 * 2^x by bit packing, kept as is (17.3) */
static float filt_pack(float x)
{
    union { int32_t i; float f; } u;
    if (!(x > -30.0f)) x = -30.0f;
    if (x > 30.0f) x = 30.0f;
    u.i = (int32_t)0x3F7A1440 + (int32_t)lrintf(x * 8388608.0f);
    return u.f;
}

/* a zero or denormal f32 is forced to 0 (17.5) */
static float filt_ftz(float x)
{
    union { float f; uint32_t u; } c;
    c.f = x;
    return (c.u & 0x7f800000u) ? x : 0.0f;
}

static void filt_biquad_coef(float *b, float *a, int type, float K, float w, float iq)
{
    float kwq = (K * w) * iq;
    float s = K * K + w * w;
    float inv = 1.0f / (kwq + s);
    a[1] = (s - kwq) * inv;
    if (type == 0) {                                    /* low-pass */
        b[0] = b[2] = (inv * w) * w;
        b[1] = 2.0f * b[0];
        a[0] = 2.0f * (b[0] - (inv * K) * K);
    } else if (type == 1) {                             /* band-pass */
        b[0] = inv * kwq;
        b[1] = 0.0f;
        b[2] = -b[0];
        a[0] = 2.0f * (w * w - K * K) * inv;
    } else {                                            /* high-pass */
        b[0] = b[2] = (inv * K) * K;
        b[1] = -2.0f * b[0];
        a[0] = 2.0f * ((inv * w) * w - b[0]);
    }
}

static void filt_coef(sp_vfilt_t *f, float cut, float q, float fs)
{
    float K = 2.0f * fs, w, iq;
    if (cut < 40.0f) cut = 40.0f;
    if (cut > 40000.0f) cut = 40000.0f;
    if (q < 0.3f) q = 0.3f;
    if (q > 30.0f) q = 30.0f;
    w = cut * 6.283f;
    iq = 1.0f / q;
    if (f->topo == 1) {
        float inv = 1.0f / (K + w);
        if (f->type == 2) {
            f->b[0][0] = inv * K;
            f->b[0][1] = -f->b[0][0];
        } else {
            f->b[0][0] = f->b[0][1] = inv * w;
        }
        f->a[0][0] = (w - K) * inv;
        return;
    }
    filt_biquad_coef(f->b[0], f->a[0], f->type, K, w, iq);
    if (f->topo == 4) {
        if (f->type == 0)
            filt_biquad_coef(f->b[1], f->a[1], 0, K, 0.9f * w, 1.35f * iq);
        else
            filt_biquad_coef(f->b[1], f->a[1], f->type, K, w, 1.35f * iq);
    }
}

/* Note-on: activation and bypass (17.2). */
static void filt_start(sp_vfilt_t *f, const sp_fx_record_t *r)
{
    float base;
    uint32_t j;
    int act;
    memset(f, 0, sizeof *f);
    if (!r || !r->w || r->nwords < SP_FXR_HDR_WORDS) return;
    base = wf(r, 0x4c / 4);
    f->type = (int)r->w[0x58 / 4];
    f->topo = (int)r->w[0x5c / 4];
    f->place = (int)r->w[0xa0 / 4];
    act = !(base >= 60000.0f) || f->type != 0 || f->topo != 1;
    /* a stored entry aims at dest 4; the standard rows count too, and the
     * first one is (5, 4), so a record always arms the filter (18.3) */
    for (j = 0; !act && j < r->nent; j++) {
        uint32_t b = SP_FXR_HDR_WORDS + SP_FXR_ENT_WORDS * j;
        if (b + SP_FXR_ENT_WORDS > r->nwords) break;
        if (r->w[b + 1] == 4) act = 1;
    }
    if (!act) return;
    f->on = (r->w[0x54 / 4] == 1 || (f->topo != 1 && f->topo != 2 && f->topo != 4)
             || f->type < 0 || f->type > 2) ? 2 : 1;
    f->cut_mem = -100000.0f;
    f->q_mem = -20.0f;
}

/* Per quantum, after the modulation entries (17.3). */
static void filt_control(sp_vfilt_t *f, const sp_fx_record_t *r, float d4, float d5, float fs)
{
    float cut, q;
    if (f->on != 1) return;
    cut = filt_pack(d4) * wf(r, 0x4c / 4);
    q = d5;
    if (fabsf(cut - f->cut_mem) > 0.1f || fabsf(q - f->q_mem) > 0.01f) {
        filt_coef(f, cut, q, fs);
        f->cut_mem = cut;
        f->q_mem = q;
    }
}

static float filt_biquad_tick(sp_vfilt_t *f, int s, int c, float x)
{
    const float *b = f->b[s], *a = f->a[s];
    float y = (float)((((double)f->x2[s][c] * b[2] + (double)f->x1[s][c] * b[1]) + (double)x * b[0])
                      - (double)f->y2[s][c] * a[1] - (double)f->y1[s][c] * a[0]);
    y = filt_ftz(y);
    f->x2[s][c] = f->x1[s][c];
    f->x1[s][c] = x;
    f->y2[s][c] = f->y1[s][c];
    f->y1[s][c] = y;
    return y;
}

/* Filter the voice pair lr[2*n] in place (17.5). */
static void filt_run(sp_vfilt_t *f, float *lr, int n)
{
    int k, c;
    if (f->on != 1) return;
    for (c = 0; c < 2; c++) {
        if (f->topo == 1) {
            const float b0 = f->b[0][0], b1 = f->b[0][1], a1 = f->a[0][0];
            double y1 = f->p1[c];
            float x1 = f->x1[0][c];
            for (k = 0; k < n; k++) {
                float x = lr[2 * k + c];
                double yd = ((double)x1 * b1 - y1 * a1) + (double)x * b0;
                float y = filt_ftz((float)yd);
                y1 = y == 0.0f ? 0.0 : yd;
                x1 = x;
                lr[2 * k + c] = y;
            }
            f->p1[c] = (double)filt_ftz((float)y1);     /* rounded at block end */
            f->x1[0][c] = x1;
        } else {
            for (k = 0; k < n; k++) {
                float y = filt_biquad_tick(f, 0, c, lr[2 * k + c]);
                if (f->topo == 4) y = filt_biquad_tick(f, 1, c, y);
                lr[2 * k + c] = y;
            }
        }
    }
}

/* ---- voice stream (engine_voice.md 18.5) -------------------------------- */

/* Note-on: armed when record +0xa0 != 0, type from record +0x9c. */
static void strm_start(sp_vstream_t *s, const sp_fx_record_t *r, float fs)
{
    double fs2;
    memset(s, 0, sizeof *s);
    if (!r || !r->w || r->nwords < SP_FXR_HDR_WORDS || r->w[0xa0 / 4] == 0) return;
    if (r->w[0x9c / 4] < 1 || r->w[0x9c / 4] > 7) return;
    s->type = (int)r->w[0x9c / 4];
    fs2 = 2.0 * (double)lrintf(fs);
    s->c8 = fs2 / (fs2 + 150.0);                 /* bilinear high-pass, 150 rad/s */
    s->cc = (150.0 - fs2) / (fs2 + 150.0);
}

/* Quadratic knee: linear up to c, a parabola to the ceiling a at 2a-c. */
static inline float strm_knee(float x, float a, float c, float b, float d)
{
    if (x > c) {
        float p = -0.25f / (a - c), e = 2.0f * a - c;
        return x >= e ? a : (p * x + -2.0f * p * e) * x + p * c * c;
    }
    if (x < d) {
        float p = -0.25f / (b - d), e = 2.0f * b - d;
        return x <= e ? b : (p * x + -2.0f * p * e) * x + p * d * d;
    }
    return x;
}

static void strm_run(sp_vstream_t *s, float *lr, int n)
{
    int k, c;
    if (!s->type) return;
    for (k = 0; k < n; k++)
        for (c = 0; c < 2; c++) {
            float x = lr[2 * k + c];
            switch (s->type) {
            case 1: x = x > 0.5f ? 0.5f : x < -0.5f ? -0.5f : x; break;
            case 2: x = x > 1.0f ? 1.0f : x < -1.0f ? -1.0f : x; break;
            case 3: x = strm_knee(x, 1.0f, 0.3f, -1.0f, -0.3f); break;
            case 4: x = strm_knee(x, 0.7f, 0.2f, -2.5f, -1.5f); break;
            default:
                x = s->type == 5 ? (x > 0.0f ? x : 0.0f) : s->type == 6 ? fabsf(x) : x * x;
                s->y[c] = (float)(((double)x - (double)s->xp[c]) * s->c8 - (double)s->y[c] * s->cc);
                s->xp[c] = x;
                x = s->y[c];
                break;
            }
            lr[2 * k + c] = x;
        }
}

/* Interpolate n frames into yl/yr (float, full scale 1.0). */
static void reader_run(sp_reader_t *rd, float *yl, float *yr, int n)
{
    const sp_zone_t *z = rd->z;
    int k, c, nc, kt;
    if (!z || rd->ended) {
        memset(yl, 0, (size_t)n * sizeof *yl);
        memset(yr, 0, (size_t)n * sizeof *yr);
        return;
    }
    nc = z->ch == 2 ? 2 : 1;
    for (k = 0; k < n; k++) {
        int64_t i = rd->pos >> 15;
        int frac = (int)(rd->pos & 0x7fff);
        float y[2];
        if (rd->ended) {
            yl[k] = yr[k] = 0.0f;
            continue;
        }
        /* The selector bands follow engine_voice 4.3 [PROUVE]. The reference
         * output in the 0.88..1.27 band matches the cubic table, not the
         * linear tap (905-sound bench, 48 kHz drums at step 35666) [INFERE],
         * so band 1 plays the cubic table. */
        kt = rd->kernel == 1 ? 0 : rd->kernel;
        for (c = 0; c < nc; c++) {
            int16_t x[4];
            x[0] = zs(z, i - 1, c);
            x[1] = zs(z, i, c);
            x[2] = zs(z, i + 1, c);
            x[3] = zs(z, i + 2, c);
            y[c] = (float)sp_kernel_tap(kt, x, frac) * (1.0f / 32768.0f);
        }
        if (nc == 1) y[1] = y[0];                        /* mono copy L -> R */
        yl[k] = y[0];
        yr[k] = y[1];
        rd->pos += rd->step;
        if ((rd->pos >> 15) >= (int64_t)z->frames) {
            if (z->loop_start != SP_NO_LOOP && z->loop_start < z->frames)
                rd->pos -= (int64_t)(z->frames - z->loop_start) << 15;
            else
                rd->ended = 1;
        }
    }
}

/* ---- voices ------------------------------------------------------------- */

void sp_voices_init(sp_voices_t *e, float fs)
{
    int i;
    memset(e, 0, sizeof *e);
    e->fs = fs > 0.0f ? fs : 44100.0f;
    e->sync = 1.0f;
    for (i = 0; i < 128; i++) e->rnd[i] = sp_rand_value(i);
    /* Shared generator: seeded with 1 at engine load, then 516 draws fill
     * the anti-denormal noise table (1e-20 amplitude, not rendered here:
     * no audible or RMS effect). The LFOs start from the state left by
     * those draws (181545277). [PROUVE] */
    e->lcg = 1u;
    for (i = 0; i < 516; i++) e->lcg = e->lcg * 0x41c64e6du + 0x3039u;
    chan_reset(e);
    keys_build();
}

static void cc(sp_voices_t *e, int num, int val);

void sp_voices_free(sp_voices_t *e)
{
    int k;
    if (!e) return;
    for (k = 0; k < SP_VOICE_MAX; k++) e->v[k].active = 0;
    e->npend = 0;
    e->nheld = 0;
    e->psts = NULL;                 /* the bank belongs to the preset */
    e->p = NULL;
}

static void bank_free_cb(void *data)
{
    sp_psts_bank_free((sp_psts_bank_t *)data);
}

int sp_voices_prepare(sp_preset_t *p, float fs)
{
    if (!p) return 0;
    sp_voices_unprepare(p);
    p->voice_data = sp_psts_bank_create(p, SP_VOICE_MAX, fs);
    p->voice_data_free = p->voice_data ? bank_free_cb : NULL;
    return p->voice_data != NULL;
}

void sp_voices_unprepare(sp_preset_t *p)
{
    if (!p) return;
    if (p->voice_data && p->voice_data_free) p->voice_data_free(p->voice_data);
    p->voice_data = NULL;
    p->voice_data_free = NULL;
}

void sp_voices_set_preset(sp_voices_t *e, const sp_preset_t *p)
{
    int k;
    for (k = 0; k < SP_VOICE_MAX; k++) e->v[k].active = 0;
    e->npend = 0;
    e->nheld = 0;
    e->sustain = 0;
    e->p = p;
    chan_reset(e);
    /* lot L4: PS-TS bank of the new preset, built beforehand by
     * sp_voices_prepare in the loader thread (NULL: every layer in PCM).
     * An edited view is a shallow copy and carries the same bank. */
    e->psts = (p && p->voice_data_free == bank_free_cb) ? (sp_psts_bank_t *)p->voice_data : NULL;
    if (!p) return;
    /* no macro init (16.4) */
    sp_voices_clfo_edit(e);
}

/* Channel LFO, source 3: shape +0x11c, Hz +0x120, fade 0, flags 0, phase 0
 * (16.4) [PROUVE], with the LFO 2 edits of engine_edit.md 4. */
void sp_voices_clfo_edit(sp_voices_t *e)
{
    const sp_preset_t *p = e->p;
    float hz, st, d;
    int shape;
    if (!p) return;
    shape = e->l2shape >= 1 && e->l2shape <= 5 ? e->l2shape - 1 : (int)p->clfo_shape;
    hz = p->clfo_hz;
    if (!(hz == hz)) hz = 0.0f;
    if (!(hz > 0.0f) && e->l2any) hz = 1.0f;     /* port choice: a preset without LFO 2 */
    if (e->l2sync_hz > 0.0f) hz = e->l2sync_hz;
    else if (e->l2rate) hz *= exp2f((float)e->l2rate / 8.0f);
    if (hz > 50.0f) hz = 50.0f;
    d = ui_depth2(p->clfo_depth, (float)e->l2depth * 0.01f);
    if (!(d > 0.0f)) d = 0.0f;
    if (d > 1.0f) d = 1.0f;
    e->clfo_depth = d;
    st = hz * 64.0f / e->fs;
    vlfo_start(&e->clfo, shape, 0, st, 0, &e->lcg);
}

int sp_voices_active(const sp_voices_t *e)
{
    int k, n = 0;
    for (k = 0; k < SP_VOICE_MAX; k++) n += e->v[k].active != 0;
    return n;
}

/* engine_edit.md 4: UI vmode -> instrument bits (1 MONO, 3 LEGATO 1,
 * 7 LEGATO 2, 0 POLY), channel mode = bits & 3 with 3 -> POLY for a preset
 * value; ptime = preset time (>= 10 ms once edited) * 2^(v/8); pcurve
 * exponent (100 + v) / 100. */
int sp_voices_mode(const sp_voices_t *e, int *prop, float *ms, float *curve)
{
    static const int ui_bits[5] = {-1, 1, 3, 7, 0};
    uint32_t bits;
    int vm = e->vmode < 0 || e->vmode > 4 ? 0 : e->vmode, mode;
    float t = e->p ? e->p->glide_ms : 0.0f;
    bits = vm ? (uint32_t)ui_bits[vm] : (e->p ? e->p->vmode_bits : 0u);
    mode = (int)(bits & 3u);
    if (mode == 3) mode = vm ? 2 : 0;    /* setter: LEGATO 1 = mode 2; preset 3 = POLY */
    if (e->ptime) t = (t < 10.0f ? 10.0f : t) * exp2f((float)e->ptime / 8.0f);
    if (prop) *prop = (bits & 4u) != 0;
    if (ms) *ms = t;
    if (curve) *curve = (float)(100 + e->pcurve) * 0.01f;
    return mode;
}

static void held_add(sp_voices_t *e, int note)
{
    int i, j;
    for (i = 0; i < e->nheld; i++)
        if (e->held[i] == note) return;          /* no duplicate (S2149..S2150) */
    for (i = 0; i < e->nheld && e->held[i] < note; i++) {}
    for (j = e->nheld; j > i; j--) e->held[j] = e->held[j - 1];
    e->held[i] = (uint8_t)note;
    e->nheld++;
}

static void held_del(sp_voices_t *e, int note)
{
    int i, j;
    for (i = 0; i < e->nheld; i++)
        if (e->held[i] == note) {
            for (j = i; j + 1 < e->nheld; j++) e->held[j] = e->held[j + 1];
            e->nheld--;
            return;
        }
}

/* Glide start (engine_voice.md 2, S2139..S2145): dest = new key - start
 * key, dest0 = current offset, cum = 0, fin = frames rounded up on the
 * 64-frame grid. Proportional: frames = |dest - current| * ms * fs / 1000.
 * Otherwise one glide time per glide [INFERE port decision: the raw read
 * multiplies by the offset from the start key, which is 0 or negative when
 * returning toward it]. */
static void glide_to(const sp_voices_t *e, sp_voice_t *v, int note, int vel)
{
    int prop, q;
    float ms, curve, dest = (float)(note - v->note), delta;
    sp_voices_mode(e, &prop, &ms, &curve);
    delta = prop ? fabsf(dest - v->g_cur) : 1.0f;
    q = (int)(delta * ms * e->fs * 0.001f);
    v->g_dest0 = v->g_cur;
    v->g_dest = dest;
    v->g_curve = curve;
    v->g_cum = 0;
    v->g_fin = (((q + (q & 0x3f)) >> 6) + 1) << 6;
    v->gnote = note;
    v->vel = vel;                                /* source 1 recomputed (16.3) */
}

static void glide_tick(sp_voice_t *v, int n)
{
    if (!v->g_fin) return;
    if (v->g_cum < v->g_fin)
        v->g_cur = powf((float)(v->g_cum + n) / (float)v->g_fin, v->g_curve) * (v->g_dest - v->g_dest0) + v->g_dest0;
    else
        v->g_cur = v->g_dest;
    v->g_cum += n;
}

/* voice[0] of the channel list = the oldest voice still playing */
static sp_voice_t *oldest_live(sp_voices_t *e)
{
    sp_voice_t *b = NULL;
    int k;
    for (k = 0; k < SP_VOICE_MAX; k++) {
        sp_voice_t *v = &e->v[k];
        if (v->active && !v->fade && !v->released && (!b || v->age < b->age)) b = v;
    }
    return b;
}

static void cut_all(sp_voices_t *e)
{
    int k;
    for (k = 0; k < SP_VOICE_MAX; k++)
        if (e->v[k].active) e->v[k].fade = 1;    /* 64-frame fade (S2146..S2147) */
    e->npend = 0;
}

static void release_voice(sp_voice_t *v)
{
    if (v->released) return;
    v->released = 1;
    v->held = 0;
    sp_env_release(&v->amp);
    sp_env_release(&v->cut);
}

static int start_voice(sp_voices_t *e, sp_voice_t *v, int note, int vel)
{
    const sp_preset_t *p = e->p;
    const sp_layer_t *l;
    const sp_fx_record_t *r;
    int li, c, any = 0;
    float on27[2];
    li = p->keymap[note & 127];
    if (li < 0 || (uint32_t)li >= p->nlayer || !p->layers) return 0;
    l = &p->layers[li];
    r = layer_rec(p, l);
    memset(v, 0, sizeof *v);
    v->note = note;
    v->gnote = note;
    v->vel = vel;
    v->layer = li;
    v->group = l->w0;
    v->nreader = l->nch > SP_LAYER_CH ? SP_LAYER_CH : (int)l->nch;
    for (c = 0; c < v->nreader && c < SP_LAYER_CH; c++) {
        sp_reader_t *rd = &v->rd[c];
        unsigned split = sp_layer_split(l, (unsigned)c, (unsigned)vel);
        const sp_zone_t *z = sp_layer_zone(p, l, (unsigned)c, split);
        /* channel 0: fx +0x00; channel 1: fx +0x00 + fx +0x04 (engine_voice 4.1) */
        float tune = c ? wf(r, 0u) + wf(r, 1u) : wf(r, 0u);
        rd->snap = 1;
        if (!z || !z->pcm || z->frames == 0 || (z->ch != 1 && z->ch != 2)) continue;
        rd->z = z;
        rd->expo0 = l->keytrack[c] == 0.0f ? tune
                    : ((float)note - (float)l->root[c][split]) / 12.0f + tune + z->tune;
        rd->rate_ratio = wf(r, 10u + (uint32_t)c) == 0.0f   /* fx +0x28 / +0x2c */
                         ? (float)z->rate / e->fs : 1.0f;
        /* lot L4: reader mode 1/2 -> PS-TS (engine_psts.md 1-7). Without a
         * bank or a pitch map the zone plays in PCM at its own rate [INFERE]. */
        if (sp_psts_mode(r, c)) {
            sp_psts_prm_t prm;
            sp_psts_params(r, c, &prm);
            prm.sync = e->sync;
            if (!sp_psts_start(e->psts, &rd->ps, (int)(v - e->v), c, z, &prm, e->fs))
                rd->rate_ratio = (float)z->rate / e->fs;
        }
        /* PART SYNC, frozen at note-on: mode 0 plays faster or slower (speed
         * and pitch, engine_psts.md 3); PS-TS readers keep their pitch */
        if (!rd->ps.mode && e->sync > 0.0f && e->sync != 1.0f) rd->rate_ratio *= e->sync;
        /* the split gain goes to dest 3 (one channel) or to the channel
         * weight (two channels), 16.6. The reader has no gain of its own:
         * it plays at 1/32768 (18.1). */
        v->split_db[c] = l->split_gain_db[c][split];
        any = 1;
    }
    if (!any) return 0;
    env_from_record(e, v, r, on27);
    /* 18.2: layer +0x14c/+0x150 and zone +0x1c are start offsets in seconds
     * (-60, the usual value, starts at 0 s). The PS-TS reader keeps its own
     * start (lot L4). */
    for (c = 0; c < v->nreader && c < SP_LAYER_CH; c++) {
        sp_reader_t *rd = &v->rd[c];
        double x, st;
        if (!rd->z || rd->ps.mode) continue;
        x = (double)(l->layer_gain[c] + (on27[c] + rd->z->goff));   /* f32 sums */
        st = trunc((double)rd->z->rate * x);
        if (!(st > 0.0)) st = 0.0;
        if (st >= (double)rd->z->frames) { rd->ended = 1; continue; }
        rd->pos = (int64_t)st << 15;
    }
    filt_start(&v->filt, r);
    strm_start(&v->strm, r, e->fs);
    v->age = ++e->age;
    v->active = 1;
    return 1;
}

static void note_on(sp_voices_t *e, int note, int vel)
{
    const sp_preset_t *p = e->p;
    int li, k, best = -1;
    unsigned best_age = 0;
    if (!p || !p->layers) return;
    li = p->keymap[note & 127];
    if (li < 0 || (uint32_t)li >= p->nlayer) return;           /* no voice for this key */
    /* channel mode (engine_voice.md 3, note-on order) */
    switch (sp_voices_mode(e, NULL, NULL, NULL)) {
    case 2: {                                   /* legato: glide voice[0], no new voice */
        int had = e->nheld;
        sp_voice_t *v0 = oldest_live(e);
        held_add(e, note);
        if (had && v0) {
            glide_to(e, v0, note, vel);
            return;
        }
        cut_all(e);
        break;
    }
    case 1:                                     /* mono: cut every voice */
        cut_all(e);
        held_add(e, note);
        break;
    default:
        break;
    }
    /* exclusive group: cut voices of the same group from another layer [INFERE] */
    if (p->layers[li].w0 != NO_GROUP) {
        for (k = 0; k < SP_VOICE_MAX; k++) {
            sp_voice_t *v = &e->v[k];
            if (v->active && !v->fade && v->group == p->layers[li].w0 && v->layer != li)
                v->fade = 1;
        }
    }
    for (k = 0; k < SP_VOICE_MAX; k++)
        if (!e->v[k].active) {
            start_voice(e, &e->v[k], note, vel);
            return;
        }
    /* steal the oldest voice: one block linear fade, then the note starts */
    for (k = 0; k < SP_VOICE_MAX; k++) {
        sp_voice_t *v = &e->v[k];
        if (v->fade) continue;
        if (best < 0 || v->age < best_age) {
            best = k;
            best_age = v->age;
        }
    }
    if (best >= 0) e->v[best].fade = 1;
    if (e->npend < SP_VOICE_MAX) {
        e->pend[e->npend].note = note;
        e->pend[e->npend].vel = vel;
        e->npend++;
    }
}

static void note_off(sp_voices_t *e, int note)
{
    int k, mode = sp_voices_mode(e, NULL, NULL, NULL);
    if (mode) {
        held_del(e, note);
        /* legato: back to the highest key still held, without retrigger
         * [INFERE: engine_voice.md 3 "retour sur la touche la plus haute";
         * the note-off loop itself is not read] */
        if (mode == 2 && e->nheld) {
            for (k = 0; k < SP_VOICE_MAX; k++) {
                sp_voice_t *v = &e->v[k];
                if (v->active && !v->fade && !v->released && v->gnote == note)
                    glide_to(e, v, e->held[e->nheld - 1], v->vel);
            }
            return;
        }
    }
    for (k = 0; k < SP_VOICE_MAX; k++) {
        sp_voice_t *v = &e->v[k];
        if (!v->active || v->gnote != note || v->released) continue;
        if (e->sustain) v->held = 1;
        else release_voice(v);
    }
}

void sp_voices_all_off(sp_voices_t *e)
{
    int k;
    for (k = 0; k < SP_VOICE_MAX; k++)
        if (e->v[k].active) release_voice(&e->v[k]);
    e->npend = 0;
    e->nheld = 0;
}

static void cc(sp_voices_t *e, int num, int val)
{
    int k;
    switch (num) {
    case 1:  e->chan[SRC_CC1_RAW] = (float)(val - 127) / 127.0f; break;
    case 11: e->chan[SRC_CC11_RAW] = (float)(val - 64) / 64.0f; break;
    case 12: case 13: case 14: case 15:
        e->chan[SRC_CC12_RAW + num - 12] = (float)(val - 64) / 64.0f;
        break;
    case 64:
        e->sustain = val >= 64;
        if (!e->sustain)
            for (k = 0; k < SP_VOICE_MAX; k++)
                if (e->v[k].active && e->v[k].held) release_voice(&e->v[k]);
        break;
    case 120:                                   /* all sound off: cut */
        for (k = 0; k < SP_VOICE_MAX; k++)
            if (e->v[k].active) e->v[k].fade = 1;
        e->npend = 0;
        e->nheld = 0;
        break;
    case 123:
        sp_voices_all_off(e);
        break;
    default:
        break;
    }
}

void sp_voices_midi(sp_voices_t *e, const uint8_t *msg, int len)
{
    int st, d1, d2;
    if (!e || !msg || len < 1) return;
    st = msg[0];
    d1 = len > 1 ? msg[1] & 0x7f : 0;
    d2 = len > 2 ? msg[2] & 0x7f : 0;
    if (st == 0xE1) {                            /* 11.3: handled as a controller */
        if (len >= 3) cc(e, d1, d2);
        return;
    }
    switch (st & 0xf0) {
    case 0x90:
        if (len < 3) return;
        if (d2 > 0) note_on(e, d1, d2);
        else note_off(e, d1);
        break;
    case 0x80:
        if (len >= 2) note_off(e, d1);
        break;
    case 0xB0:
        if (len >= 3) cc(e, d1, d2);
        break;
    case 0xE0:
        if (len >= 3) e->chan[SRC_BEND] = (float)(((d2 << 7) | d1) - 8192) / 8192.0f;
        break;
    case 0xD0:
        if (len >= 2) e->chan[SRC_AT] = (float)(d1 - 64) / 64.0f;
        break;
    default:
        break;
    }
}

/* One quantum of one voice, added into mix (n frames). */
static void voice_block(sp_voices_t *e, sp_voice_t *v, float *mix, int n)
{
    const sp_preset_t *p = e->p;
    const sp_layer_t *l = &p->layers[v->layer];
    const sp_fx_record_t *r = layer_rec(p, l);
    float yl[SP_VOICE_BLOCK], yr[SP_VOICE_BLOCK];
    float vb[2 * SP_VOICE_BLOCK];                       /* voice L/R before the filter */
    int c, k;

    /* 1. sources */
    memcpy(v->src, e->chan, sizeof v->src);
    v->src[SRC_KEY] = (float)(v->note - 60) / 12.0f;
    v->src[SRC_VEL] = vel_src(v->vel);
    if (v->lfo_on) {
        /* step from the previous quantum's dest 6 (16.5) */
        float st = v->lfo_hz * (v->dst[6] != 0.0f ? sp_s1869(v->dst[6]) : 1.0f) * 64.0f / e->fs;
        if (st == st) v->lfo.step = st;
        v->src[SRC_LFO] = vlfo_tick(&v->lfo, &e->lcg);
    } else {
        v->src[SRC_LFO] = 0.0f;
    }
    v->src[SRC_ENV] = (float)(2.0 * sp_env_tick(&v->amp) + 1.0);   /* 5.0: r in dB/96 */
    v->src[SRC_CUT] = CUT_SRC(sp_env_tick(&v->cut));
    v->src[SRC_RND] = e->rnd[v->note & 127];
    /* 2. death test */
    if (v->src[SRC_ENV] == -1.0f) {
        v->active = 0;
        return;
    }
    /* 3-4. destinations */
    apply_entries(e, v, l, r);
    filt_control(&v->filt, r, v->dst[4], v->dst[5], e->fs);
    memset(vb, 0, (size_t)n * 2 * sizeof *vb);

    for (c = 0; c < v->nreader; c++) {
        sp_reader_t *rd = &v->rd[c];
        float g, pl, pr, tl, tr, dl, dr, gl, gr, f, df, kd;
        int idx, s;
        if (!rd->z) continue;
        /* pitch of channel c = kf_c * voice destination c (dest 0 / dest 1,
         * engine_voice 9.1 and 4.2: exponent kf * dest, kf = layer key
         * follow; kf = 0 (fixed pitch) cancels every pitch modulation).
         * The glide stays outside the kf product. */
        kd = l->keytrack[c] * v->dst[c];
        reader_set_pitch(rd, kd + v->g_cur / 12.0f);   /* glide ratio 2^(t/12) */
        /* 5-6. pan and gain. Two channels (18.1): A = reader 1 with dests
         * 14/12 and w170 * dest2, B = reader 0 with dests 15/13 and
         * (1 - dest2) * w174; w170/w174 = split gains of channels 0/1. */
        s = v->nreader == 2 ? 1 - c : c;
        idx = (int)lrintf((v->dst[12 + s] + v->dst[8]) * 127.0f);
        sp_pan_pair(idx, &pl, &pr);
        g = sp_s1869((v->dst[14 + s] + v->dst[3]) * 0.05f);
        if (v->nreader == 2) {
            if (c == 1) {
                float t = sp_s1869(v->split_db[0] / 20.0f) * v->dst[2];
                tl = pl * t * g;
                tr = pr * t * g;
            } else {
                float t2 = (1.0f - v->dst[2]) * sp_s1869(v->split_db[1] / 20.0f) * g;
                tl = pl * t2;
                tr = pr * t2;
            }
        } else {
            tl = g * pl;
            tr = g * pr;
        }
        if (rd->snap) {
            rd->gL = tl;
            rd->gR = tr;
            rd->snap = 0;
        }
        if (rd->ps.mode) {
            /* lot L4: PS-TS reader; pitch ratio without zone_rate/out_rate
             * (engine_psts.md 3) */
            if (sp_psts_render(e->psts, &rd->ps, exp2f(rd->expo0 + kd + v->g_cur / 12.0f), yl, yr, n) < 0)
                rd->ended = 1;
        } else {
            reader_run(rd, yl, yr, n);
        }
        gl = rd->gL;
        gr = rd->gR;
        dl = (tl - gl) / (float)n;
        dr = (tr - gr) / (float)n;
        f = 1.0f;
        df = v->fade ? 1.0f / (float)n : 0.0f;
        for (k = 0; k < n; k++) {
            vb[2 * k] += yl[k] * gl * f;     /* each reader goes to both sides */
            vb[2 * k + 1] += yr[k] * gr * f;
            gl += dl;
            gr += dr;
            f -= df;
        }
        rd->gL = tl;
        rd->gR = tr;
    }
    glide_tick(v, n);                            /* 9.1 tail: offset for the next quantum */
    /* 7. voice filter and voice stream on the L/R pair, then the bus
     * (17.6, 18.5). Record +0xa0: 0 filter only, 1 filter then stream,
     * 2 stream then filter; values > 2 add nothing to the output. */
    if (v->filt.place == 2) strm_run(&v->strm, vb, n);
    filt_run(&v->filt, vb, n);
    if (v->filt.place == 1) strm_run(&v->strm, vb, n);
    if ((uint32_t)v->filt.place <= 2)
        for (k = 0; k < 2 * n; k++)
            mix[k] += vb[k];
    if (v->fade) {
        v->active = 0;
        return;
    }
    /* a voice whose readers all ran out of samples is finished */
    for (c = 0; c < v->nreader; c++)
        if (v->rd[c].z && !v->rd[c].ended) return;
    v->active = 0;
}

void sp_voices_render(sp_voices_t *e, float *lr, int frames)
{
    int done = 0, k;
    if (!e || !lr) return;
    memset(lr, 0, (size_t)frames * 2 * sizeof *lr);
    if (!e->p || !e->p->layers) return;
    while (done < frames) {
        int n = frames - done;
        if (n > SP_VOICE_BLOCK) n = SP_VOICE_BLOCK;
        chan_smooth(e);
        e->chan[SRC_CLFO] = 2.0f * (vlfo_tick(&e->clfo, &e->lcg) + 0.5f) * (e->clfo_depth);
        /* pending note-ons whose stolen voice has faded out */
        if (e->npend) {
            int i, j = 0;
            for (i = 0; i < e->npend; i++) {
                int slot = -1;
                for (k = 0; k < SP_VOICE_MAX; k++)
                    if (!e->v[k].active) { slot = k; break; }
                if (slot < 0) e->pend[j++] = e->pend[i];
                else start_voice(e, &e->v[slot], e->pend[i].note, e->pend[i].vel);
            }
            e->npend = j;
        }
        for (k = 0; k < SP_VOICE_MAX; k++)
            if (e->v[k].active) voice_block(e, &e->v[k], lr + 2 * done, n);
        done += n;
    }
}
