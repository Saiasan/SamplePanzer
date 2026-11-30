/* sp_fx_preamp.c - Pre Amp (effect id 0x4e8), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4e8_pre_amp.md (sections 2-10).
 * Ten amp models: three filters, gain, clipper (hard / quadratic knee /
 * sine knee), optional two tail filters (model 8), output level from Volume.
 * Default Model raw 44 (> 9) keeps the model-1 filters and clipper set by
 * the constructor with half = 0 (fiche anomaly, kept).
 */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "sp_dsp.h"
#include "sp_fx.h"

typedef struct {
    float fs;
    int model;
    float a, b, c;         /* Gain, (always 0), Volume */
    float gain;
    int half, count;
    int cmode;             /* clipper mode */
    float ca, cb, cc, cd;  /* clipper ceilings / knees */
    float eh, el;          /* sine knee ends */
    sp_clip_t clip;        /* modes 1 and 7 */
    sp_biquad_t F1, F2, F3, G0, G1;
} pre_t;

static const float k_def[3] = {44, 64, 88};
static const float k_slew[3] = {-1.0f, 0.0002f, 0.0002f};
static const char *const k_name[3] = {"Model", "Gain", "Volume"};
static const char *const k_unit[3] = {"", "", ""};

static float hf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

#define K_C4 50000.0
#define K_C0 6800.0
#define K_BC ((double)0x1.69df0cp-32f)
#define K_B8 ((double)0x1.360afep-15f)
#define K_B4 ((double)0x1.32617cp-3f)
#define K_B0 220000.0
#define K_AC ((double)0x1.112210p-11f)
#define K_A8 2200.0
#define K_A4 ((double)0x1.e147aep-1f)
#define K_A0 500000.0
#define K_9C 68000.0
#define K_98 ((double)0x1.02629ep-31f)
#define K_94 ((double)0x1.b7cdfep-34f)
#define K_90 ((double)0x1.bbe706p-65f)
#define K_68 ((double)0x1.6db6dcp+0f)
#define K_48 470000.0
#define K_44 ((double)0x1.cf42c8p-13f)
#define K_40 ((double)0x1.f16c2cp-43f)
#define K_34 ((double)0x1.0587a6p+11f)
#define K_30 50264.0
#define K_2C 12566.0
#define K_28 ((double)0x1.99999ap+0f)
#define K_18 3300.0
#define K_14 ((double)0x1.98bb6cp-13f)
#define K_10 ((double)0x1.f8a89ep-22f)
#define K_0C ((double)0x1.9a5fa6p-41f)
#define K_08 ((double)0x1.9695dap-10f)
#define K_04 ((double)0x1.f929d0p-22f)
#define K_00 ((double)0x1.3a2666p+11f)
#define K_FC 62830.0
#define F_003 ((double)0x1.eb851ep-6f)
#define F_6283 ((double)0x1.921cacp+2f)
#define F_628 ((double)0x1.91eb86p+2f)
#define F_06 ((double)0x1.333334p-1f)
#define F_03 ((double)0x1.333334p-2f)
#define F_1E9 ((double)0x1.12e0bep-30f)
#define F_005 ((double)0x1.99999ap-5f)

static void set5(sp_biquad_t *b, double p1, double p2, double p3, double p4, double p5, double p6)
{
    sp_biquad_bilinear(b, (float)p1, (float)p2, (float)p3, (float)p4, (float)p5, (float)p6);
}

/* Tail peaking filter of model 8 (fiche section 6, "queue"). */
static void queue(pre_t *s, sp_biquad_t *g, double f0, double k, double boost)
{
    double w = tan(f0 / s->fs) * (s->fs * 0x1.45f306dc9c883p-2) * F_6283;
    float wf = (float)w;
    float w2 = (float)(w * wf);
    float p5 = (float)(wf * k);
    float p2 = (float)(pow(10.0, boost) * wf * k);
    set5(g, 1, p2, w2, 1, p5, w2);
}

static void pre_design(pre_t *s)
{
    double a = s->a, c = s->c;
    s->count = 0;
    switch (s->model) {
    case 0: {
        double R1 = (1 - c) * K_C4;
        float C2 = (float)(c * K_C4), A = (float)(K_C0 + R1);
        float T = (float)(K_BC * R1), X1 = (float)(K_B8 * R1 + K_B4);
        float Y1 = (float)(A + K_B0), Y0 = (float)(R1 * K_AC + K_B4);
        set5(&s->F1, T, Y0, Y1, T, X1, A);
        set5(&s->F2, 0.4f, 0, 0, 1, hf(0x441335f0), hf(0x4827ed76));
        sp_biquad_set(&s->F3, (float)(C2 / (C2 + K_A8)), 0, 0, 0, 0);
        s->gain = 0.8f; s->half = 1;
        break;
    }
    case 1: {
        double u = c * K_A4 + F_003, R1 = (1 - u) * K_A0, U = u * K_A0, S = K_9C + U;
        float p5 = (float)(K_98 * S + R1 * K_94 + R1 * K_98), p4 = (float)(S * R1 * K_90);
        float p2 = (float)(K_98 * U), p1 = (float)(U * R1 * K_90);
        set5(&s->F1, p1, p2, 0, p4, p5, 1);
        sp_biquad_set(&s->F2, 1, 0, 0, 0, 0);
        set5(&s->F3, 1, 0, 0, 1, hf(0x43df0be7), hf(0x47c0c11c));
        s->gain = 10.0f; s->half = 1;
        break;
    }
    case 9: {
        double u = c * K_A4 + F_003;
        float uf = (float)u;
        float V = (float)(((16503 - 2347 * u) * uf * uf - uf * 14716.0 + 7659) * F_628);
        float W = (float)((double)V * V);
        set5(&s->F1, 0, hf(0x3c827223), 0, 0, hf(0x3c827223), 1);
        set5(&s->F2, 0, 0, 1, 0, 0, 1);
        set5(&s->F3, 0, 0, (float)((double)W * uf), 1, (double)V + V, W);
        s->gain = 10.0f; s->half = 1;
        break;
    }
    case 2: case 7: case 8: {
        double v = c * K_A4 + F_003;
        float P = (float)((1 - v) * 1e6), Q = (float)(v * 1e6);
        if (s->b != 0.0f) {   /* dead branch in the original (b == 0) */
            float M = (float)((double)Q + P);
            set5(&s->F1, 0, (float)((double)M * P * K_94), M, 0, (float)((double)Q * P * K_94), M);
        } else {
            sp_biquad_set(&s->F1, 1, 0, 0, 0, 0);
        }
        sp_biquad_set(&s->F2, 1, 0, 0, 0, 0);
        set5(&s->F3, 1, 0, 0, 1, hf(0x441c21ee), hf(0x483ce635));
        s->gain = (float)((double)Q * 15 / ((double)Q + P)); s->half = 1;
        if (s->model == 8) {
            queue(s, &s->G0, 0x1.2a738888a9978p+10, K_68, 0.15);
            queue(s, &s->G1, 0x1.eadfb4c5d390cp+15, 5.0, 0.7);
            s->count = 2;
        }
        break;
    }
    case 3: {
        float a2 = (float)(a * a * F_06 + F_03);
        double R1 = (1 - a2) * 1e6;
        float U = (float)(a2 * 1e6);
        float D = (float)(U + R1 + K_48);
        double E = U + K_48;
        float p5 = (float)(E * R1 * F_1E9 + U * K_44 + R1 * K_44), p4 = (float)(U * R1 * K_40);
        float p2 = (float)((F_1E9 * R1 + K_44) * D), p1 = (float)(D * R1 * K_40);
        set5(&s->F1, p1, p2, D, p4, p5, D);
        set5(&s->F2, 1, hf(0x433c7d71), 0, 1, hf(0x4483f168), hf(0x48456165));
        set5(&s->F3, hf(0x361948a4), hf(0x3c29691a), 0, hf(0x361948a4), hf(0x3cab385d), 1);
        s->gain = (float)((double)U * a2 * 120 / D); s->half = 0;
        break;
    }
    case 4: case 6: {
        float M, p6;
        double Z, Y;
        if (s->model == 4) {
            float H = (float)(pow(1.9, 2 * a) * K_34);
            double L = pow(1.5, -a) * K_30;
            M = (float)(H + L); p6 = (float)(L * H);
        } else {
            double Pp = (2 * a + 1) * K_00;
            M = (float)(K_FC + Pp); p6 = (float)(Pp * K_FC);
        }
        set5(&s->F1, 0, M, 0, 1, M, p6);
        set5(&s->F2, 1, 0, 0, 1, hf(0x441335f0), hf(0x4827ed76));
        Z = 1 / (a + 1.5);
        Y = s->model == 4 ? a * F_03 + K_28 : a + 2;
        set5(&s->F3, 1, (float)(Y * Z * K_2C), hf(0x4d1696de), 1, (float)(K_2C * Z), hf(0x4d1696de));
        s->gain = (float)(pow(10.0, 3 * a) * 10); s->half = 0;
        break;
    }
    case 5: {
        double P = pow(a, (double)0x1.666666p-1f);
        float A1 = (float)(1e5 * P), C1 = (float)((1 - P) * 1e5);
        double X = C1 + K_18;
        float Kc = (float)(A1 * K_0C);
        set5(&s->F1, 1, hf(0x485eba39), hf(0x4d1696de), 1, hf(0x4721fbcd), hf(0x4d1696de));
        set5(&s->F2, hf(0x3d34f617), 0, 0, (float)(X * K_10), (float)(K_14 * X + 1), hf(0x43cf56c9));
        set5(&s->F3, Kc, (float)(A1 * K_04 + K_08), 1, Kc, (float)(A1 * K_98 + K_08), 1);
        s->gain = 1.5f; s->half = 0;
        break;
    }
    default:   /* > 9: half = 0 only (fiche section 6) */
        s->half = 0;
        break;
    }
}

static void pre_clip_set(pre_t *s, int mode, float a, float b, float c, float d)
{
    s->cmode = mode;
    if (mode > 8) return;   /* mode only, a..d unchanged */
    s->ca = a; s->cb = b; s->cc = c; s->cd = d;
    s->eh = (float)((a - c) * 1.5707963267948966 + c);
    s->el = (float)((b - d) * 1.5707963267948966 + d);
    if (mode == 1 || mode == 7) sp_clip_set(&s->clip, mode, a, b, c, d);
}

static void pre_clipper(pre_t *s)
{
    switch (s->model) {
    case 0: pre_clip_set(s, 7, 1.2f, -1.2f, 0.8f, -0.8f); break;
    case 1: pre_clip_set(s, 8, 1.3f, -1.2f, 1.1f, -1.0f); break;
    case 2: case 7: case 8: pre_clip_set(s, 8, 1.0f, hf(0xbfcccccd), 0.0f, -0.5f); break;
    case 3: pre_clip_set(s, 8, 1.2f, -1.2f, 0.96f, -0.96f); break;
    case 4: pre_clip_set(s, 8, 0.8f, -0.8f, 0.4f, -0.4f); break;
    case 5: pre_clip_set(s, 7, 1.0f, -1.0f, 0.8f, -0.8f); break;
    case 6: pre_clip_set(s, 1, 0.8f, -0.45f, 0.8f, -0.45f); break;
    case 9: pre_clip_set(s, 11, 0.7f, -0.72f, 0.3f, -0.5f); break;
    default: break;   /* > 9: unchanged */
    }
}

static float pre_clip(const pre_t *s, float x)
{
    switch (s->cmode) {
    case 1:
    case 7:
        return sp_clip_tick(&s->clip, x);
    case 8:   /* sine knee */
        if (x > s->cc) {
            float rh = s->ca - s->cc;
            return x < s->eh ? sinf((x - s->cc) / rh) * rh + s->cc : s->ca;
        }
        if (x < s->cd) {
            float rl = s->cb - s->cd;
            return x > s->el ? sinf((x - s->cd) / rl) * rl + s->cd : s->cb;
        }
        return x;
    default:
        return x;
    }
}

static void *pre_create(void)
{
    pre_t *s = (pre_t *)calloc(1, sizeof *s);
    if (!s) return NULL;
    s->fs = 44100.0f;
    sp_biquad_init(&s->F1, s->fs); sp_biquad_init(&s->F2, s->fs); sp_biquad_init(&s->F3, s->fs);
    sp_biquad_init(&s->G0, s->fs); sp_biquad_init(&s->G1, s->fs);
    /* Simulation ctor, then mixer ctor: model 1, a = c = 0.5 (last design wins). */
    s->a = 0.2f; s->b = 0.0f; s->c = 0.8f; s->gain = 1.0f;
    s->model = 0; pre_clipper(s);
    s->model = 1; s->a = 0.5f; s->c = 0.5f;
    pre_design(s);
    pre_clipper(s);
    return s;
}

static void pre_destroy(void *st) { free(st); }

static void pre_setup(void *st, float fs, uint32_t mode)
{
    pre_t *s = (pre_t *)st;
    (void)mode;
    s->fs = fs;
    sp_biquad_set_fs(&s->F1, fs); sp_biquad_set_fs(&s->F2, fs); sp_biquad_set_fs(&s->F3, fs);
    sp_biquad_set_fs(&s->G0, fs); sp_biquad_set_fs(&s->G1, fs);
    /* no redesign here: the chain replays set_params with all bits */
}

static void pre_reset(void *st)
{
    pre_t *s = (pre_t *)st;
    sp_biquad_reset(&s->F1); sp_biquad_reset(&s->F2); sp_biquad_reset(&s->F3);
    sp_biquad_reset(&s->G0); sp_biquad_reset(&s->G1);
}

static void pre_set_params(void *st, const float *p, uint32_t changed)
{
    pre_t *s = (pre_t *)st;
    int redo = 0;
    if (changed & 1u) { s->model = (int)(p[0] * 128.0f); redo = 1; pre_clipper(s); }
    if (changed & 2u) { s->a = p[1]; redo = 1; }
    if (changed & 4u) { s->c = p[2]; redo = 1; }
    if (redo) pre_design(s);
}

static void pre_set_tempo(void *st, float spb) { (void)st; (void)spb; }

static void pre_process(void *st, float *lr, int frames)
{
    pre_t *s = (pre_t *)st;
    float lvl = (float)(s->c * 24.0 - 24.0), g;
    int i, ch;
    if (s->half) lvl = (float)(lvl * 0.5);
    g = (float)pow(10.0, (lvl - 8.0) * F_005);
    for (i = 0; i < frames; i++) {
        for (ch = 0; ch < 2; ch++) {
            float x = lr[2 * i + ch];
            float B = sp_biquad_tick(&s->F1, ch, x);
            float A = sp_biquad_tick(&s->F2, ch, B);
            B = sp_biquad_tick(&s->F3, ch, A);
            A = pre_clip(s, B * s->gain);
            B = A;
            if (s->count == 2) {
                A = sp_biquad_tick(&s->G0, ch, B);
                B = sp_biquad_tick(&s->G1, ch, A);
            }
            lr[2 * i + ch] = B * g;
        }
    }
}

static float pre_law(int idx, float p)
{
    if (idx == 0) return (float)(int)(p * 128.0f);
    return p;
}

const sp_fx_vt sp_fx_preamp = {
    0x4e8, "Pre Amp", 3, k_def, k_slew, k_name, k_unit,
    pre_create, pre_destroy, pre_setup, pre_reset, pre_set_params,
    pre_set_tempo, pre_process, pre_law,
};
