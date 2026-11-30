/* sp_fx_multifilter.c - Multi Filter (effect id 0x4e3), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4e3_multi_filter.md.
 * Chamberlin state-variable filter run twice per frame on the same input
 * (x2 oversampling, mean of the two outputs), cubic term on the band
 * state, LP/HP/BP/Notch mix. Level boosts the input up to x10.9 (kept:
 * peaks above 1 are possible and not bounded).
 */
#include <math.h>
#include <stdlib.h>

#include "sp_dsp.h"
#include "sp_fx.h"

typedef struct {
    float fs;
    float p0, p1;
    float f, q, d, gl, gh, gb, gn, gin;
    float low[2], high[2], band[2];
} mf_t;

static const float k_def[8] = {100, 84, 2, 46, 0, 127, 0, 82};
static const float k_slew[8] = {0.0002f, 0.0002f, 0.0002f, 0.0002f,
                                0.0002f, 0.0002f, 0.0002f, 0.0002f};
static const char *const k_name[8] = {"Cutoff Freq", "Resonance", "Distortion", "LP Gain",
                                      "HP Gain", "BP Gain", "Notch Gain", "Level"};
static const char *const k_unit[8] = {"Hz", "", "", "", "", "", "", ""};

static double mf_fc(float p)
{
    return (pow(10.0, 3.0 * p) - 1.0) * (double)0.001001001f * 3980.0 + 20.0;
}

static void mf_f(mf_t *m)
{
    double f = 2.0 * sin(mf_fc(m->p0) * 3.14159265358979323846 / (2.0 * (double)m->fs));
    m->f = (float)(f < 0.25 ? f : 0.25);
}

static void mf_q(mf_t *m)
{
    double lim = 2.0 / m->f - m->f / 2.0, q;
    if (lim > 2.0) lim = 2.0;
    q = 2.0 * (1.0 - pow(m->p1, 0.25));
    if (!(q < lim)) q = lim;
    m->q = (float)q;
}

static float mf_law(int idx, float p)
{
    if (idx == 0) return (float)mf_fc(p);
    if (idx == 7) return (float)((p + 1.0) * 10.0 - 9.0);
    return p;
}

static void *mf_create(void)
{
    mf_t *m = (mf_t *)calloc(1, sizeof *m);
    if (!m) return NULL;
    m->fs = 44100.0f;
    m->p0 = 100.0f / 128.0f;
    m->p1 = 84.0f / 128.0f;
    mf_f(m);
    mf_q(m);
    m->d = 2.0f / 128.0f;
    m->gl = 46.0f / 128.0f;
    m->gb = 127.0f / 128.0f;
    m->gin = mf_law(7, 82.0f / 128.0f);
    return m;
}

static void mf_destroy(void *st) { free(st); }

static void mf_setup(void *st, float fs, uint32_t mode)
{
    mf_t *m = (mf_t *)st;
    (void)mode;
    m->fs = fs;
    mf_f(m);
    mf_q(m);
}

static void mf_reset(void *st)
{
    mf_t *m = (mf_t *)st;
    int ch;
    for (ch = 0; ch < 2; ch++) m->low[ch] = m->high[ch] = m->band[ch] = 0.0f;
}

static void mf_set_params(void *st, const float *p, uint32_t changed)
{
    mf_t *m = (mf_t *)st;
    if (changed & 1u) {
        m->p0 = p[0];
        mf_f(m);
    }
    if (changed & 3u) { /* the Q limit depends on f */
        m->p1 = p[1];
        mf_q(m);
    }
    if (changed & 4u) m->d = p[2];
    if (changed & 8u) m->gl = p[3];
    if (changed & 16u) m->gh = p[4];
    if (changed & 32u) m->gb = p[5];
    if (changed & 64u) m->gn = p[6];
    if (changed & 128u) m->gin = mf_law(7, p[7]);
}

static void mf_set_tempo(void *st, float spb) { (void)st; (void)spb; }

static void mf_process(void *st, float *lr, int frames)
{
    mf_t *m = (mf_t *)st;
    double f = m->f, q = m->q, d = m->d;
    double gl = m->gl, gh = m->gh, gb = m->gb, gn = m->gn;
    int i, ch;
    for (i = 0; i < frames; i++) {
        for (ch = 0; ch < 2; ch++) {
            double xi = (double)lr[2 * i + ch] * m->gin;
            double band = m->band[ch], v, lo, hi, b, s1, s2;
            float t;
            /* pass 1 */
            v = xi - band * q;
            lo = band * f + m->low[ch];
            m->low[ch] = (float)lo;
            hi = v - lo;
            m->high[ch] = (float)hi;
            b = hi * f + band - d * band * band * band;
            t = (float)b;
            m->band[ch] = t;
            s1 = 0.5 * (((gh * m->high[ch] + t * gb) + gn * v) + gl * m->low[ch]);
            /* pass 2, same input */
            v = xi - t * q;
            lo = t * f + m->low[ch];
            m->low[ch] = (float)lo;
            hi = v - lo;
            m->high[ch] = (float)hi;
            b = hi * f + t - d * (double)t * t * t;
            m->band[ch] = (float)b;
            s2 = 0.5 * (((gh * m->high[ch] + m->band[ch] * gb) + gn * v) + gl * m->low[ch]);
            lr[2 * i + ch] = sp_flush((float)(s1 + s2));
        }
        for (ch = 0; ch < 2; ch++) {
            m->band[ch] = sp_flush(m->band[ch]);
            m->low[ch] = sp_flush(m->low[ch]);
        }
    }
}

const sp_fx_vt sp_fx_multifilter = {
    0x4e3, "Multi Filter", 8, k_def, k_slew, k_name, k_unit,
    mf_create, mf_destroy, mf_setup, mf_reset, mf_set_params,
    mf_set_tempo, mf_process, mf_law,
};
