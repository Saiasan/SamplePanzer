/* sp_fx_overdrive.c - Overdrive (effect id 0x4ec), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4ec_overdrive.md.
 * Per channel: second-order high-pass "gain" filter -> sine knee clipper
 * (knee 0.4, ceiling 1) -> second-order "tone" filter. 100 % wet.
 *
 * Kept anomaly (fiche section 9): a parameter left at its default value
 * never reaches the law, so the effect runs with drive = tone = volume =
 * 0.5 until a knob moves. The port chain pushes every parameter at start,
 * so a parameter is applied only when its value differs from the last
 * value seen (initialised to the default raw / 128).
 */
#include <math.h>
#include <stdlib.h>

#include "sp_dsp.h"
#include "sp_fx.h"

typedef struct {
    float fs;
    float drive, tone, volume;
    float last[3];
    sp_biquad_t gain, tonef;
} od_t;

static const float k_def[3] = {80, 64, 48};
static const float k_slew[3] = {-1.0f, -1.0f, -1.0f};
static const char *const k_name[3] = {"Drive", "Tone", "Volume"};
static const char *const k_unit[3] = {"", "", "dB"};

static void od_drive(od_t *o)
{
    double d = o->drive;
    float x = (float)(1.0 + d * 1e5 / ((1.0 - d) * 1e5 + 4700.0));
    sp_biquad_bilinear(&o->gain, x, 0.0f, 0.0f, 1.0f, 1130.94f, 568455.69f);
}

static void od_tone(od_t *o)
{
    double pi = 3.14159265358979323846;
    double t = o->tone, v = o->volume;
    float t2 = (float)(t * t);
    float gv = (float)pow(10.0, ((30.0 * v - 15.0) - 9.0 * t2) / 20.0);
    float A = (float)(pow(9.0, t2) * 600.0 * pi);
    double B = pow(10.0, t2) * 600.0 * pi;
    float X = (float)(A * B * (double)1e-9f);
    float p1 = (float)((double)X * gv);
    float p2 = (float)((double)gv * X * (double)13194.689f);
    float p3 = (float)((double)gv * X * (double)7895684.0f);
    float p4 = 0.0078956839f;
    float p5 = (float)((A + B) * (double)0.0078956839f);
    float p6 = (float)(A * B * (double)0.0078956839f);
    sp_biquad_bilinear(&o->tonef, p1, p2, p3, p4, p5, p6);
}

/* Sine knee clipper, mode 8: knee +-0.4, ceiling +-1, r = 0.6. */
static float od_clip(float x)
{
    const double r = 0.6;
    float e = (float)(r * 1.57079632679489661923 + 0.4);
    if (x > 0.4f) return (x < e) ? (float)(sin((x - 0.4) / r) * r + 0.4) : 1.0f;
    if (x < -0.4f) return (x > -e) ? (float)(sin((x + 0.4) / r) * r - 0.4) : -1.0f;
    return x;
}

static float od_law(int idx, float p)
{
    if (idx == 2) return 30.0f * p - 15.0f; /* volume part of the output gain, dB */
    return p;
}

static void *od_create(void)
{
    od_t *o = (od_t *)calloc(1, sizeof *o);
    int k;
    if (!o) return NULL;
    o->fs = 44100.0f;
    o->drive = o->tone = o->volume = 0.5f;
    for (k = 0; k < 3; k++) o->last[k] = k_def[k] / 128.0f;
    sp_biquad_init(&o->gain, o->fs);
    sp_biquad_init(&o->tonef, o->fs);
    od_drive(o);
    od_tone(o);
    return o;
}

static void od_destroy(void *st) { free(st); }

static void od_setup(void *st, float fs, uint32_t mode)
{
    od_t *o = (od_t *)st;
    (void)mode;
    o->fs = fs;
    sp_biquad_set_fs(&o->gain, fs);
    sp_biquad_set_fs(&o->tonef, fs);
    od_drive(o);  /* stored values, no parameter read (fiche section 7) */
    od_tone(o);
}

static void od_reset(void *st)
{
    od_t *o = (od_t *)st;
    sp_biquad_reset(&o->gain);
    sp_biquad_reset(&o->tonef);
}

static void od_set_params(void *st, const float *p, uint32_t changed)
{
    od_t *o = (od_t *)st;
    int tone = 0;
    if ((changed & 1u) && p[0] != o->last[0]) {
        o->last[0] = o->drive = p[0];
        od_drive(o);
    }
    if ((changed & 2u) && p[1] != o->last[1]) {
        o->last[1] = o->tone = p[1];
        tone = 1;
    }
    if ((changed & 4u) && p[2] != o->last[2]) {
        o->last[2] = o->volume = p[2];
        tone = 1;
    }
    if (tone) od_tone(o);
}

static void od_set_tempo(void *st, float spb) { (void)st; (void)spb; }

static void od_process(void *st, float *lr, int frames)
{
    od_t *o = (od_t *)st;
    int i, ch;
    for (i = 0; i < frames; i++) {
        for (ch = 0; ch < 2; ch++) {
            float w = sp_biquad_tick(&o->gain, ch, lr[2 * i + ch]);
            w = od_clip(w);
            lr[2 * i + ch] = sp_biquad_tick(&o->tonef, ch, w);
        }
    }
}

const sp_fx_vt sp_fx_overdrive = {
    0x4ec, "Overdrive", 3, k_def, k_slew, k_name, k_unit,
    od_create, od_destroy, od_setup, od_reset, od_set_params,
    od_set_tempo, od_process, od_law,
};
