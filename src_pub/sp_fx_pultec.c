/* sp_fx_pultec.c - effect 0x505 "Pultec": passive EQ network, tube stage,
 * fixed filters. Written from the behaviour sheet 0x505_tube_eq.md only.
 *
 * The network is a 5-state linear system integrated with the trapezoidal
 * rule; its one-step matrices are rebuilt only when a knob moves, so the
 * audio loop is a plain matrix product. */
/* Clean-room: written from a behaviour sheet and test measurements only, by an
 * author who had access neither to the original program nor to any earlier
 * version of this effect. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "sp_fx.h"

#define PI 3.14159265358979323846
#define NP 7
#define NB 3            /* fixed biquads */

typedef struct { double b0, b1, b2, a1, a2; } biquad;

typedef struct {
    double fs;
    /* one-step network: X = m X1 + bd (u + u1); y = c X + e u */
    double m[5][5], bd[5], c[5], e;
    biquad bq[NB];
    int nbq;
    double fade_q, fade_g;      /* fade-in one-pole */
    double hp_q, hp_g;          /* last high-pass, +14 dB folded into hp_g */
    float v[4];                 /* lb, la, hb, ha positions */
    int lf, hf, sel;
    /* audio state */
    double x[5][2], u1[2];
    double z[NB][2][2];
    double hpz[2];
    double fade, fade_u1;
} tube_eq;

static float knob(float p) { return p >= 0.99609375f ? 1.0f : p > 0.0f ? p : 0.0f; }

static int choice(float p, int n)
{
    int i = (int)(128.0f * (p > 0.0f ? p : 0.0f) + 0.5f);
    return i < n ? i : n - 1;
}

static void *te_create(void) { return calloc(1, sizeof(tube_eq)); }
static void te_destroy(void *st) { free(st); }

static void te_reset(void *st)
{
    tube_eq *t = st;
    memset(t->x, 0, sizeof t->x);
    memset(t->u1, 0, sizeof t->u1);
    memset(t->z, 0, sizeof t->z);
    memset(t->hpz, 0, sizeof t->hpz);
    t->fade = t->fade_u1 = 0.0;
}

/* RBJ shelves, slope taken from Q as the sheet says. high: 1 = high shelf */
static biquad shelf(double fs, double f, double q, double db, int high)
{
    double A = pow(10.0, db / 40.0), w = 2.0 * PI * f / fs, c = cos(w);
    double al = 0.5 * sin(w) * sqrt((A + 1.0 / A) * (1.0 / q - 1.0) + 2.0);
    double r = 2.0 * sqrt(A) * al, s = high ? -1.0 : 1.0, a0;
    biquad k;
    /* the high shelf is the low shelf with the sign of cos(w) flipped */
    a0 = (A + 1.0) + s * (A - 1.0) * c + r;
    k.b0 = A * ((A + 1.0) - s * (A - 1.0) * c + r) / a0;
    k.b1 = s * 2.0 * A * ((A - 1.0) - s * (A + 1.0) * c) / a0;
    k.b2 = A * ((A + 1.0) - s * (A - 1.0) * c - r) / a0;
    k.a1 = -s * 2.0 * ((A - 1.0) + s * (A + 1.0) * c) / a0;
    k.a2 = ((A + 1.0) + s * (A - 1.0) * c - r) / a0;
    return k;
}

static biquad highpass(double fs, double f, double q)
{
    double w = 2.0 * PI * f / fs, c = cos(w), al = sin(w) / (2.0 * q), a0 = 1.0 + al;
    biquad k;
    k.b0 = k.b2 = 0.5 * (1.0 + c) / a0;
    k.b1 = -(1.0 + c) / a0;
    k.a1 = -2.0 * c / a0;
    k.a2 = (1.0 - al) / a0;
    return k;
}

static void te_setup(void *st, float fs, uint32_t mode)
{
    tube_eq *t = st;
    double w;
    (void)mode;
    t->fs = fs;
    t->nbq = 0;
    if (17500.0 < 0.5 * t->fs)
        t->bq[t->nbq++] = shelf(t->fs, 17500.0, 0.5, 0.5, 1);
    t->bq[t->nbq++] = shelf(t->fs, 100.0, 0.42, -0.6, 0);
    t->bq[t->nbq++] = highpass(t->fs, 10.0, 0.7);
    w = PI * 100.0;
    t->fade_q = (t->fs - w) / (t->fs + w);
    t->fade_g = w / (t->fs + w);
    w = PI * 10.0;
    t->hp_q = (t->fs - w) / (t->fs + w);
    t->hp_g = t->fs / (t->fs + w) * pow(10.0, 14.0 / 20.0);
    t->lf = t->sel = t->hf = -1;
}

/* Rebuild the one-step matrices from the pot positions and selectors. */
static void network(tube_eq *t)
{
    static const double Ca_[4] = { 2.2, 1.0, 0.47, 0.33 }, La_[4] = { 100, 47, 22, 15 };
    static const double Cb_[7] = { 15, 15, 10, 10, 6.8, 6.8, 3.3 };
    static const double Lb_[7] = { 175, 100, 100, 50, 50, 22, 22 };
    static const double Rs_[3] = { 197, 94, 47 };
    double Ca = Ca_[t->lf], La = La_[t->lf], Cb = Cb_[t->hf], Lb = Lb_[t->hf];
    double lb = t->v[0], la = t->v[1], hb = t->v[2], ha = t->v[3], r = 1.0 - ha;
    double S = 1.19825e11 - 8.9e10 * r - 2.1e10 * r * r;
    double Q = (1.19e11 - 1e11 * r - 1e10 * r * r) / S;
    double E = (1e10 * r * ha + 7.5e8) / S;
    double g = 1e9 / (Rs_[t->sel] * S), k = 1000.0 / Lb;
    double c1 = 1e11 * ha / S, c2 = 1.0 - E;
    double c3 = (1e10 * r * r + 9e10 * r - 1.0825e11) / S, c5 = 1e4 * hb * E;
    double K = 2.0 * t->fs, w[5][10];
    const double A[5][5] = {
        { -1.31e8 * g, -1.1e7 * ha * g, 1e7 * ha * g, 0, 1.1e11 * hb * ha * g },
        { -1.1e13 * ha / (Ca * S), -100.0 * Q / Ca - 100.0 / (Ca * lb), -100.0 * E / Ca, 0,
          1e6 * hb * Q / Ca },
        { 1e16 * ha / (La * S), -1e5 * E / La, (1e5 * c3 - 1e4 / la) / La, 0, 1e5 * c5 / La },
        { 0, 0, 0, 0, 1e9 / Cb },
        { -1.1e11 * hb * ha * k / S, -hb * k * Q, -hb * k * E, -k,
          -1e4 * (1.0 - hb) * hb * k * Q - 1.1 * k * c5 }
    };
    const double B[5] = { 1.1e7 * ha * g, 100.0 * Q / Ca, 1e5 * E / La, 0, hb * k * Q };
    int i, j, l;

    /* Gauss-Jordan inverse of K I - A */
    for (i = 0; i < 5; i++)
        for (j = 0; j < 5; j++) {
            w[i][j] = (i == j ? K : 0.0) - A[i][j];
            w[i][5 + j] = i == j ? 1.0 : 0.0;
        }
    for (l = 0; l < 5; l++) {
        int pv = l;
        double d;
        for (i = l + 1; i < 5; i++)
            if (fabs(w[i][l]) > fabs(w[pv][l])) pv = i;
        if (pv != l)
            for (j = 0; j < 10; j++) { d = w[l][j]; w[l][j] = w[pv][j]; w[pv][j] = d; }
        d = 1.0 / w[l][l];
        for (j = l; j < 10; j++) w[l][j] *= d;
        for (i = 0; i < 5; i++) {
            if (i == l) continue;
            d = w[i][l];
            for (j = l; j < 10; j++) w[i][j] -= d * w[l][j];
        }
    }
    /* (K I - A)^-1 (K I + A) = 2 K (K I - A)^-1 - I */
    for (i = 0; i < 5; i++) {
        double s = 0.0;
        for (j = 0; j < 5; j++) {
            t->m[i][j] = 2.0 * K * w[i][5 + j] - (i == j ? 1.0 : 0.0);
            s += w[i][5 + j] * B[j];
        }
        t->bd[i] = s;
    }
    t->c[0] = c1; t->c[1] = c2; t->c[2] = c3; t->c[3] = 0.0; t->c[4] = c5;
    t->e = E;
}

static float audio_taper(float v)
{
    float r = powf(v, 3.321928f);
    return r > 0.001f ? r : 0.001f;
}

static void te_set_params(void *st, const float *p, uint32_t changed)
{
    tube_eq *t = st;
    int lf = choice(p[1], 4), sel = choice(p[6], 3);
    if (!(changed & 0x7fu)) return;
    if (changed & 1u) t->v[0] = audio_taper(knob(p[0]));
    if (changed & 4u) t->v[1] = audio_taper(knob(p[2]));
    t->v[2] = knob(p[3]);
    t->v[3] = knob(p[5]);
    t->hf = choice(p[4], 7);
    if (lf != t->lf || sel != t->sel) {
        memset(t->x, 0, sizeof t->x);
        memset(t->u1, 0, sizeof t->u1);
        t->lf = lf;
        t->sel = sel;
    }
    network(t);
}

static void te_process(void *st, float *lr, int frames)
{
    static const float gin[2] = { 13.4121971f, 15.0487356f };
    static const float a[2][7] = {
        { 0.198550001f, 1.68766783e-4f, 7.6757533e-5f, -1.12658086e-6f,
          -1.9830054e-6f, 3.24586118e-8f, 9.19157515e-8f },
        { 0.177969038f, 2.93357662e-5f, 3.06352194e-6f, -2.52435939e-7f,
          -1.40730251e-7f, 9.14807963e-9f, 3.26129381e-8f }
    };
    const float lim = 6.30957344f;      /* dB(16) */
    tube_eq *t = st;
    const double (*m)[5] = (const double (*)[5])t->m;
    const double *bd = t->bd, *c = t->c;
    double fade0 = t->fade, fu0 = t->fade_u1, fade = fade0, fu = fu0;
    int ch, n, i, b;

    for (ch = 0; ch < 2; ch++) {
        double x0 = t->x[0][ch], x1 = t->x[1][ch], x2 = t->x[2][ch];
        double x3 = t->x[3][ch], x4 = t->x[4][ch], u1 = t->u1[ch], hz = t->hpz[ch];
        const float *ak = a[ch];
        float *s = lr + ch;
        fade = fade0; fu = fu0;
        for (n = 0; n < frames; n++, s += 2) {
            double u = *s, us = u + u1, y0, y1, y2, y3, y4, y;
            float v, q;
            u1 = u;
            y0 = m[0][0] * x0 + m[0][1] * x1 + m[0][2] * x2 + m[0][3] * x3 + m[0][4] * x4 + bd[0] * us;
            y1 = m[1][0] * x0 + m[1][1] * x1 + m[1][2] * x2 + m[1][3] * x3 + m[1][4] * x4 + bd[1] * us;
            y2 = m[2][0] * x0 + m[2][1] * x1 + m[2][2] * x2 + m[2][3] * x3 + m[2][4] * x4 + bd[2] * us;
            y3 = m[3][0] * x0 + m[3][1] * x1 + m[3][2] * x2 + m[3][3] * x3 + m[3][4] * x4 + bd[3] * us;
            y4 = m[4][0] * x0 + m[4][1] * x1 + m[4][2] * x2 + m[4][3] * x3 + m[4][4] * x4 + bd[4] * us;
            x0 = y0; x1 = y1; x2 = y2; x3 = y3; x4 = y4;
            v = (float)(c[0] * x0 + c[1] * x1 + c[2] * x2 + c[4] * x4 + t->e * u) * gin[ch];

            /* tube. Beyond 100 the output is on the clamp in any case; the
             * bound only keeps v^7 inside the float range. */
            v = v > 100.0f ? 100.0f : v < -100.0f ? -100.0f : v;
            q = v * (ak[0] + v * (ak[1] + v * (ak[2] + v * (ak[3] + v * (ak[4] + v * (ak[5] + v * ak[6]))))));
            y = q > lim ? lim : q < -lim ? -lim : q;

            for (b = 0; b < t->nbq; b++) {
                const biquad *k = &t->bq[b];
                double *z = t->z[b][ch], o = k->b0 * y + z[0];
                z[0] = k->b1 * y - k->a1 * o + z[1];
                z[1] = k->b2 * y - k->a2 * o;
                y = o;
            }
            fade = t->fade_q * fade + t->fade_g * (1.0 + fu);
            fu = 1.0;
            y = y * fade * t->hp_g;
            {   /* s / (s + w): (1 - z^-1) / (1 - q z^-1) */
                double o = y + hz;
                hz = t->hp_q * o - y;
                *s = (float)o;
            }
        }
        t->x[0][ch] = x0; t->x[1][ch] = x1; t->x[2][ch] = x2;
        t->x[3][ch] = x3; t->x[4][ch] = x4;
        t->u1[ch] = u1;
        /* keep dying tails out of the denormal range */
        for (i = 0; i < 5; i++) if (fabs(t->x[i][ch]) < 1e-30) t->x[i][ch] = 0.0;
        for (b = 0; b < NB; b++)
            for (i = 0; i < 2; i++) if (fabs(t->z[b][ch][i]) < 1e-30) t->z[b][ch][i] = 0.0;
        t->hpz[ch] = fabs(hz) < 1e-30 ? 0.0 : hz;
    }
    t->fade = fade;
    t->fade_u1 = fu;
}

static float te_law(int idx, float p)
{
    static const float lf[4] = { 20, 30, 60, 100 }, hf[7] = { 3, 4, 5, 8, 10, 12, 16 };
    static const float sel[3] = { 5, 10, 20 };
    switch (idx) {
    case 1: return lf[choice(p, 4)];
    case 4: return hf[choice(p, 7)];
    case 6: return sel[choice(p, 3)];
    default: return 10.0f * knob(p);
    }
}

static const float te_def[NP] = { 0, 1, 0, 0, 5, 0, 1 };
static const float te_slew[NP] = { -1, -1, -1, -1, -1, -1, -1 };
static const char *const te_names[NP] = { "LF Boost", "LF Freq", "LF Atten", "HF Boost",
                                          "HF Freq", "HF Atten", "HF Atten Sel" };
static const char *const te_units[NP] = { "", "cps", "", "", "kcs", "", "" };

const sp_fx_vt sp_fx_pultec = {
    0x505, "Vintage EQ-1A", NP, te_def, te_slew, te_names, te_units,
    te_create, te_destroy, te_setup, te_reset, te_set_params, NULL, te_process, te_law
};
