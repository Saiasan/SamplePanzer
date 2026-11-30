/* sp_dsp.h - shared DSP primitives of the SamplePanzer public edition.
 *
 * Clean-room: written only from handoff/specs_pub/_primitives.md (section
 * numbers below refer to it) and handoff/specs_pub/eqcomp.md. Every effect of
 * the public edition builds on these blocks; none of them allocates memory in
 * its process call.
 *
 * Conventions
 *  - Audio is float. Stereo buffers are interleaved L,R,L,R.
 *  - "Raw" parameter values are the preset knob values 0..127.5; the
 *    normalized value used by every law is p = raw / 128 (section 7).
 *  - Each filter output whose exponent field is zero (denormal or zero) is
 *    forced to 0.0f, as the original does (section 1.3).
 *  - Facts marked [INFERE] are not fully given by the specification; they are
 *    the most plausible reading and are listed in the L2 hand-over.
 */
#ifndef SP_DSP_H
#define SP_DSP_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define SP_PI 3.14159265358979323846
#define SP_RAW_SCALE 0.0078125f   /* 1/128: raw knob -> normalized p */

/* ---- denormals (section 1.3, 13.2) ---------------------------------- */

/* 0.0f when the exponent field is zero (denormal or zero), else v. */
static inline float sp_flush(float v)
{
    uint32_t u;
    memcpy(&u, &v, 4);
    return (u & 0x7f800000u) ? v : 0.0f;
}

/* Threshold flush used in delay feedback paths (section 13.2: 1e-14). */
#define SP_TINY 1e-14f
static inline float sp_flush_tiny(float v)
{
    return (v < SP_TINY && v > -SP_TINY) ? 0.0f : v;
}

/* ---- conversions (section 5) ---------------------------------------- */

float sp_db_to_lin(float db);           /* 10^(db/20) */
float sp_lin_to_db(float g);            /* 20*log10(g), g <= 1e-30 -> -600 */
float sp_pow10(float x);                /* 10^x */
/* 2*fs*tan(pi*f/fs): Tustin pre-warped angular frequency (section 5). */
float sp_prewarp(float fs, float f);
/* 20 * 10^(3p): 20 Hz .. 20 kHz over p = 0..1, three decades (sections
 * 3, 5). [INFERE] scale = 3 (log10(1000)); an effect whose fiche gives
 * another scale computes 20*sp_pow10(p*scale) itself. */
float sp_freq_3dec(float p);
/* Samples per beat, fs*60/bpm (section 7.2). 22050 at 44100 Hz, 120 BPM. */
float sp_samples_per_beat(float fs, float bpm);

/* ---- parameter table with slew (section 7) --------------------------- */

/* One entry of the live parameter table: current value, target, slew step
 * (<= 0: jump), changed flag. Values are normalized (raw/128). */
typedef struct {
    float cur;
    float target;
    float step;
    int changed;
} sp_param_t;

#define SP_DEFAULT_SLEW 0.0002f   /* descriptor slew of most effects */

/* cur = target = raw/128, changed = 1. */
void sp_param_init(sp_param_t *p, float raw_default, float slew);
/* New target from a raw value; cur is not moved. */
void sp_param_set_raw(sp_param_t *p, float raw);
/* Jump cur to target (preset load). Sets changed. */
void sp_param_snap(sp_param_t *p);
/* Slew toward target for one block of `frames` frames: the step is
 * frames * slew (the slew is per frame: 0.0002 -> 0..1 in 5000 frames).
 * Returns 1 when cur moved or the changed flag was set, then clears it. */
int sp_param_tick(sp_param_t *p, int frames);

/* ---- one-pole smoother ---------------------------------------------- */

/* y += c * (x - y). Generic lissage block for gains and controls. */
typedef struct {
    float y;
    float c;
} sp_smooth_t;

/* c from a time constant in seconds at rate fs (c = 1 - exp(-1/(tau*fs)));
 * tau <= 0 gives c = 1 (no smoothing). */
void sp_smooth_set_tau(sp_smooth_t *s, float fs, float tau);
static inline float sp_smooth_run(sp_smooth_t *s, float x)
{
    s->y = sp_flush(s->y + s->c * (x - s->y));
    return s->y;
}

/* ---- knob curves (section 3) ---------------------------------------- */

#define SP_CURVE_MAX 16
enum { SP_CURVE_LINEAR = 0, SP_CURVE_GEOMETRIC = 1 };

/* Breakpoint table x[i] -> y[i] (x increasing), points kept in double as in
 * the original. [INFERE] flavours: the specification names three
 * interpolation flavours without their formulas; LINEAR is piecewise linear,
 * GEOMETRIC interpolates log(y) (all y > 0). Outside [x0, xn-1] the value
 * is held at the end point. */
typedef struct {
    int n;
    int flavor;
    double x[SP_CURVE_MAX];
    double y[SP_CURVE_MAX];
} sp_curve_t;

int sp_curve_init(sp_curve_t *c, const float *x, const float *y, int n, int flavor);
float sp_curve_eval(const sp_curve_t *c, float p);

/* ---- biquad (section 1) --------------------------------------------- */

/* Second-order section, y = b0 x + b1 x1 + b2 x2 - a1 y1 - a2 y2, summed in
 * double in this order: x2 b2, x1 b1, x b0, then - y2 a2, - y1 a1 (section
 * 1.3, eqcomp.md 4.3), result rounded to float and flushed. One history set
 * per channel (two channels). */
typedef struct {
    float fs;
    float b0, b1, b2, a1, a2;
    float x1[2], x2[2], y1[2], y2[2];
} sp_biquad_t;

/* fs, identity coefficients, cleared history. */
void sp_biquad_init(sp_biquad_t *b, float fs);
void sp_biquad_set_fs(sp_biquad_t *b, float fs);
void sp_biquad_reset(sp_biquad_t *b);
/* Direct coefficients (slot 4, section 1.2). */
void sp_biquad_set(sp_biquad_t *b, float b0, float b1, float b2, float a1, float a2);
/* Bilinear transform of H(s) = (p1 s^2 + p2 s + p3) / (p4 s^2 + p5 s + p6),
 * k = 2 fs, no pre-warp (slot 5, section 1.4). The caller pre-warps. */
void sp_biquad_bilinear(sp_biquad_t *b, float p1, float p2, float p3, float p4, float p5, float p6);
/* One sample on channel ch (0 or 1). */
static inline float sp_biquad_tick(sp_biquad_t *b, int ch, float x)
{
    double acc = (double)b->x2[ch] * b->b2 + (double)b->x1[ch] * b->b1 + (double)x * b->b0
               - (double)b->y2[ch] * b->a2 - (double)b->y1[ch] * b->a1;
    float y = sp_flush((float)acc);
    b->x2[ch] = b->x1[ch];
    b->x1[ch] = x;
    b->y2[ch] = b->y1[ch];
    b->y1[ch] = y;
    return y;
}
/* Mono stream (channel 0 history). out may equal in. */
void sp_biquad_process_mono(sp_biquad_t *b, float *out, const float *in, int n);
/* Interleaved stereo, frames pairs, separate L/R histories. out may equal in. */
void sp_biquad_process_stereo(sp_biquad_t *b, float *out, const float *in, int frames);

/* ---- first-order section (section 2) -------------------------------- */

/* y = b0 x + b1 x1 - a1 y1, summed in double, flushed. Two channels. */
typedef struct {
    float fs;
    float b0, b1, a1;
    float x1[2], y1[2];
} sp_onepole_t;

void sp_onepole_init(sp_onepole_t *f, float fs);
void sp_onepole_set_fs(sp_onepole_t *f, float fs);
void sp_onepole_reset(sp_onepole_t *f);
void sp_onepole_set(sp_onepole_t *f, float b0, float b1, float a1);
/* Bilinear of H(s) = (a s + w) / (q s + p), k = 2 fs (section 2 vt5,
 * eqcomp.md 5: d = 1/(k q + p), b0 = (k a + w) d, b1 = (w - k a) d,
 * a1 = (p - k q) d). */
void sp_onepole_bilinear(sp_onepole_t *f, float a, float w, float q, float p);
/* Section 2 vt6 (all-pass): g = p0/p3, b0 = b1 = g p2, a1 = (p2 - p1) g. */
void sp_onepole_vt6(sp_onepole_t *f, float p0, float p1, float p2, float p3);
/* Section 2 vt7: g = p2/(p3 + p1), b0 = p0 g, b1 = p4 - p0 g, a1 = (p1 - p0) g. */
void sp_onepole_vt7(sp_onepole_t *f, float p0, float p1, float p2, float p3, float p4);
static inline float sp_onepole_tick(sp_onepole_t *f, int ch, float x)
{
    double acc = (double)x * f->b0 + (double)f->x1[ch] * f->b1 - (double)f->y1[ch] * f->a1;
    float y = sp_flush((float)acc);
    f->x1[ch] = x;
    f->y1[ch] = y;
    return y;
}
void sp_onepole_process_mono(sp_onepole_t *f, float *out, const float *in, int n);
void sp_onepole_process_stereo(sp_onepole_t *f, float *out, const float *in, int frames);

/* ---- equalizer designs shared by EQ/COMP and Channel Strip ----------- */

/* Low shelf 70 Hz (low_db) times high shelf 10 kHz (high_db) in one biquad
 * (0x4c7_channel_strip.md 4.1, used by eqcomp.md 5). */
void sp_eq_shelves(sp_biquad_t *b, float high_db, float low_db);
/* Bell at freq Hz, gain_db, fixed width (0x4c7_channel_strip.md 4.2). */
void sp_eq_bell(sp_biquad_t *b, float gain_db, float freq);

/* ---- clipper (section 14) ------------------------------------------- */

/* Modes: 0 symmetric hard clip, 1 clamp [b, a], 7 piecewise quadratic knee,
 * other: pass-through. p[0..11] mirror the fields written by vt2, see
 * eqcomp.md 5 (p0 = c, p1 = d, p2 = 2a-c, p3 = 2b-d, p4 = a, p5 = b,
 * p6..p8 negative knee, p9..p11 positive knee). */
typedef struct {
    int mode;
    float p[12];
} sp_clip_t;

void sp_clip_set(sp_clip_t *c, int mode, float a, float b, float cc, float d);
float sp_clip_tick(const sp_clip_t *c, float x);
/* In place, n samples (frames * channels). */
void sp_clip_process(const sp_clip_t *c, float *buf, int n);

/* ---- delay lines (section 4) ---------------------------------------- */

/* Circular buffer, power-of-two capacity, integer and linear reads.
 * Allocation only in sp_delay_alloc (never in the audio path). */
typedef struct {
    float *buf;
    uint32_t mask;
    uint32_t w;
} sp_delay_t;

/* Capacity = next power of two > max_len. Returns 0 on failure. */
int sp_delay_alloc(sp_delay_t *d, int max_len);
void sp_delay_free(sp_delay_t *d);
void sp_delay_clear(sp_delay_t *d);
static inline void sp_delay_write(sp_delay_t *d, float x)
{
    d->buf[d->w & d->mask] = x;
    d->w++;
}
/* Sample written n writes ago (n = 1: last one). */
static inline float sp_delay_read(const sp_delay_t *d, uint32_t n)
{
    return d->buf[(d->w - n) & d->mask];
}
/* Linear interpolation, delay in samples (>= 1). */
float sp_delay_read_lin(const sp_delay_t *d, float delay);

/* Schroeder all-pass on a delay of D samples (section 4):
 *   w[k] = w[k-D]*A + x[k],  y[k] = w[k-D] - A*x[k]
 * One or two channels; with two, buffers are interleaved stereo. */
typedef struct {
    int nch;
    float *buf[2];
    int cap;        /* buffer size, modulo of the heads */
    int size;       /* logical delay D */
    int wr, rd;
    float a;
} sp_allpass_t;

void sp_allpass_init(sp_allpass_t *ap, int nch);
/* Grow to the next power of two above n when needed, delay = n, cleared.
 * Not real-time safe. Returns 0 on allocation failure. */
int sp_allpass_set_size(sp_allpass_t *ap, int n);
void sp_allpass_reset(sp_allpass_t *ap);
void sp_allpass_free(sp_allpass_t *ap);
void sp_allpass_process(sp_allpass_t *ap, float *out, const float *in, int frames);

/* ---- LFO (section 13.3) --------------------------------------------- */

enum {
    SP_LFO_TRI = 0,     /* abs(phase-0.5)*2 - 1        in [-1, 0] */
    SP_LFO_SQUARE = 1,  /* toggles v = -1 - v each half turn */
    SP_LFO_SAW = 2,     /* phase - 1                    in [-1, 0) */
    SP_LFO_SINE = 3,    /* (sin(2 pi phase) - 1) * 0.5  in [-1, 0] */
    SP_LFO_RANDOM = 4   /* LCG value                    in [-1, 0) */
};
#define SP_LFO_BIPOLAR 2   /* flags bit 1: v -> 2v + 1, range [-1, 1] */

typedef struct {
    int mode;
    int flags;
    float inc;      /* phase increment per call */
    float phase;
    float value;
    uint32_t seed;
} sp_lfo_t;

void sp_lfo_init(sp_lfo_t *l, int mode, int flags, float inc);
/* value = -1, phase = frac(phase0). */
void sp_lfo_reset(sp_lfo_t *l, float phase0);
/* Value at the current phase, then phase += inc. */
float sp_lfo_next(sp_lfo_t *l);

/* ---- noise ----------------------------------------------------------- */

/* LCG seed = seed * 0x41c64e6d + 12345 (multiplier from section 13.3;
 * [INFERE] increment 12345). */
static inline uint32_t sp_lcg(uint32_t *seed)
{
    *seed = *seed * 0x41c64e6du + 12345u;
    return *seed;
}
/* White noise in [-1, 1). */
float sp_noise(uint32_t *seed);

/* ---- modulated delay voice (section 13) ------------------------------ */

#define SP_MODV_LEN 8192
#define SP_MODV_MASK 0x1fff
#define SP_MODV_BLOCK 64   /* process at most 64 frames per call */

/* Chorus/flanger voice: 8192-sample line, read head moved by an LFO that is
 * advanced ONCE per call, delay in Q16.16 ramped over the block, linear
 * interpolation (section 13.2). Mono. */
typedef struct {
    float fs;
    float inv_fs;
    int base;           /* base delay in samples */
    float depth_amp;    /* -65536 * depth (depth in samples) */
    int32_t cur;        /* instantaneous extra delay, Q16.16 */
    uint32_t read;
    uint32_t write;
    float feedback;
    sp_lfo_t lfo;
    float buf[SP_MODV_LEN];
} sp_modvoice_t;

void sp_modvoice_setup(sp_modvoice_t *v, float fs);   /* base 20 ms, feedback 0 */
/* base = int(seconds * fs); the write head is placed base samples ahead of
 * the read head. */
void sp_modvoice_set_base(sp_modvoice_t *v, float seconds);
/* LFO mode, inc = 128 * rate / fs (one call per 64 frames: audible rate is
 * 2 * rate), depth in samples. */
void sp_modvoice_set_mod(sp_modvoice_t *v, int mode, float rate, float depth);
void sp_modvoice_reset(sp_modvoice_t *v, float phase0);
/* n in 1..SP_MODV_BLOCK. out may equal in. */
void sp_modvoice_process(sp_modvoice_t *v, float *out, const float *in, int n);

/* ---- dry/wet crossfade (section 12) ---------------------------------- */

/* dst[i] = dst[i] + (src[i] - dst[i]) * k, count samples, in place in dst.
 * Effects call it with dst = wet, src = dry, k = 1 - level. */
void sp_crossfade(float *dst, const float *src, int count, float k);

#endif
