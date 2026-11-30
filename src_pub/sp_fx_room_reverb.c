/* sp_fx_room_reverb.c - Room Reverb (effect id 0x4c9), public edition.
 *
 * Clean-room: handoff/specs_pub/0x4c9_room_reverb.md only.
 * One 16384-sample line per channel holding a main loop and five all-pass
 * sections that read and rewrite the same line (24 moving offsets).
 * out = (output tap + first all-pass point) * 0.15 * Level + (1 - Level) * in.
 * Color and Density have no effect (faithful, fiche section 7); Time sets
 * the loop coefficient D = 0.001^((S + 0.104) / T).
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sp_dsp.h"
#include "sp_fx.h"

#define ROOM_LINE 16384

/* Offset slots, named after the object offsets of the fiche (section 3). */
enum {
    O40, O44, O48, O4C, O50, O54, O58, O5C, O60, O64, O68, O6C,
    O70, O74, O78, O7C, O80, O84, O88, O8C, O90, O94, O98, O9C, ROOM_NOFF
};

typedef struct {
    float fs;
    float T, S, L;           /* time factor, normalized size, level */
    float D;                 /* loop coefficient a0 = a4 (a8 = 1) */
    float wet, dry;
    int have;
    uint32_t cap, mask, n;   /* line ring, frame counter (common advance) */
    int off[ROOM_NOFF];
    float st_a[2], st_b[2];  /* +0xac/+0xb0 (L), +0xb4/+0xb8 (R) */
    float *line[2];
} room_t;

static const float k_def[5] = {40, 64, 64, 64, 16};
static const char *const k_name[5] = {"Time", "Color", "Density", "Level", "Size"};
static const char *const k_unit[5] = {"s", "Hz", "", "", "s"};

static int trc(double x) { return (int)x; }              /* truncation */

/* Section 3, for the current fs and Size. */
static void room_offsets(room_t *r)
{
    double fs = r->fs;
    int *o = r->off;
    int A = trc(fs * 0.066), B = 0, S = trc(fs * r->S), R;
    memset(o, 0, sizeof r->off);
    o[O40] = A;
    o[O54] = R = trc(fs * 0.064);
    o[O44] = o[O58] = trc(fs * 0.045);
    o[O6C] = trc(fs * 0.015);
    o[O80] = trc(fs * 0.014);
    o[O70] = A - B;
    o[O84] = R - B;
    o[O48] = A - trc(fs * -0.036);
    o[O4C] = A - trc(fs * -0.0093);
    o[O74] = A - trc(fs * -0.001);
    o[O50] = A - trc(fs * -0.032);
    o[O78] = A - trc(fs * -0.01);
    o[O5C] = R - trc(fs * -0.038);
    o[O60] = R - trc(fs * -0.0103);
    o[O88] = R - trc(fs * -0.001);
    o[O64] = R - trc(fs * -0.032);
    o[O8C] = R - trc(fs * -0.02);
    o[O68] = o[O7C] = B;
    o[O90] = o[O94] = 0;
    o[O98] = o[O48] + S;          /* input taps: +0x48 + S and +0x5c + S */
    o[O9C] = o[O5C] + S;
}

static void *room_create(void)
{
    room_t *r = (room_t *)calloc(1, sizeof *r);
    if (!r) return NULL;
    r->fs = 44100.0f;
    r->S = 0.03f * 0.125f + 0.01f;
    r->T = 0.1f;
    return r;
}

static void room_destroy(void *st)
{
    room_t *r = (room_t *)st;
    if (!r) return;
    free(r->line[0]);
    free(r->line[1]);
    free(r);
}

static void room_setup(void *st, float fs, uint32_t mode)
{
    room_t *r = (room_t *)st;
    uint32_t cap = ROOM_LINE, need;
    (void)mode;
    r->fs = fs;
    /* Largest offset at Size 127 (S = 0.04 s); grow above 96 kHz [INFERE]. */
    need = (uint32_t)(fs * (0.064 + 0.038 + 0.04)) + 4;
    while (cap < need) cap <<= 1;
    if (cap != r->cap || !r->line[0] || !r->line[1]) {
        free(r->line[0]);
        free(r->line[1]);
        r->line[0] = (float *)calloc(cap, sizeof(float));
        r->line[1] = (float *)calloc(cap, sizeof(float));
        r->cap = (r->line[0] && r->line[1]) ? cap : 0;
        r->mask = r->cap ? cap - 1 : 0;
    }
}

static void room_reset(void *st)
{
    room_t *r = (room_t *)st;
    if (r->cap) {
        memset(r->line[0], 0, r->cap * sizeof(float));
        memset(r->line[1], 0, r->cap * sizeof(float));
    }
    r->st_a[0] = r->st_a[1] = r->st_b[0] = r->st_b[1] = 0.0f;
    r->n = 0;
    room_offsets(r);
}

static void room_set_params(void *st, const float *p, uint32_t changed)
{
    room_t *r = (room_t *)st;
    if (changed & 1u) r->T = (float)(0.1 * pow(3.0, 2.0 * p[0]));
    if (changed & 8u) {
        r->L = p[3];
        r->wet = r->L * 0.15f;          /* stereo factor (0.30 is mono) */
        r->dry = 1.0f - r->L;
    }
    if (changed & 16u) {
        float S = 0.03f * p[4] + 0.01f;
        if (S != r->S || !r->have) {
            r->S = S;
            room_reset(r);              /* slot 9 + slot 8: the tail is cleared */
        }
    }
    /* D is recomputed when Time or Color moves (not on a Size change),
     * with the current Size: D = 0.001^((S + 0.104) / T). */
    if (changed & 0x3u) r->D = (float)pow(0.001, ((double)r->S + 0.104) / r->T);
    r->have = 1;
}

static void room_process(void *st, float *lr, int frames)
{
    static const int ap_w[2][5] = {{O68, O6C, O70, O74, O78}, {O7C, O80, O84, O88, O8C}};
    static const int ap_r[2][5] = {{O40, O44, O48, O4C, O50}, {O54, O58, O5C, O60, O64}};
    static const float ap_g[5] = {0.1f, 0.4f, 0.3f, 0.6f, 0.4f};
    static const int lp_r[2] = {O90, O94}, lp_w[2] = {O98, O9C}, out_r[2] = {O40, O54},
                     out_ap[2] = {O68, O7C};
    room_t *r = (room_t *)st;
    const uint32_t m = r->mask;
    const float D = r->D;
    int i, c, k;
    if (!r->cap) return;
    for (i = 0; i < frames; i++) {
        float in = lr[2 * i] + lr[2 * i + 1];   /* mono sum, no 0.5 */
        uint32_t n = r->n;
        for (c = 0; c < 2; c++) {
            float *b = r->line[c];
            const int *o = r->off;
            float x = b[(o[out_r[c]] + n) & m];  /* read before any change */
            float A = b[(o[lp_r[c]] + n) & m];
            uint32_t wi = (o[lp_w[c]] + n) & m;
            float v = r->st_a[c] * D + A * D - r->st_b[c];
            b[wi] = v;
            r->st_b[c] = v;
            r->st_a[c] = A;
            b[wi] = v + in;
            for (k = 0; k < 5; k++) {
                uint32_t w = (o[ap_w[c][k]] + n) & m, rr = (o[ap_r[c][k]] + n) & m;
                b[w] -= b[rr] * ap_g[k];
                b[rr] += b[w] * ap_g[k];
            }
            lr[2 * i + c] = (x + b[(o[out_ap[c]] + n) & m]) * r->wet + r->dry * lr[2 * i + c];
        }
        r->n = (n + 1u) & m;
    }
}

static float room_law(int idx, float p)
{
    switch (idx) {
    case 0: return (float)(0.1 * pow(3.0, 2.0 * p));
    case 1: return (float)(69113.0 * pow(2.0, -3.2 * (1.0 - p)) / (2.0 * SP_PI));
    case 4: return 0.03f * p + 0.01f;
    default: return p;
    }
}

const sp_fx_vt sp_fx_room_reverb = {
    0x4c9, "Room Reverb", 5, k_def, NULL, k_name, k_unit,
    room_create, room_destroy, room_setup, room_reset, room_set_params,
    NULL, room_process, room_law,
};
