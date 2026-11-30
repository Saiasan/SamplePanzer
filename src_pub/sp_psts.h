/* sp_psts.h - SamplePanzer public edition, PS-TS / STRETCH reader (lot L4).
 *
 * Clean-room: handoff/specs_pub only (engine_psts.md 1-11, engine_p1.md 2,
 * engine_voice.md 4.5). Port decisions are marked [INFERE] in comments.
 *
 * Reader modes (layer FX record word 10 + c, c = layer channel):
 *   0 = PCM resampled reader (sp_voice.c, unchanged);
 *   1 = PS-TS poly: pitch-synchronous grains at a fixed period
 *       zone_rate / freq (no detector);
 *   2 = PS-TS mono ("STRETCH"): grains at the period read from a pitch map
 *       precomputed per zone (class A harmonic analysis or class B
 *       autocorrelation, engine_psts.md 8).
 *
 * Both modes run one segmenter per zone channel. A segmenter cuts Hann
 * grains of one or two periods around pitch marks of the source, resamples
 * each grain at step 1/g (formant), overlap-adds them every `hop` frames in
 * a ring and reads the ring back by Keys cubic interpolation at `rate`.
 * Speed (time) = r / t, independent of the pitch: r = zone_rate / out_rate,
 * t = 1 / (tempo * 0.001 * sync).
 *
 * Memory: everything is allocated by sp_psts_bank_create() (control or
 * preset-change time); start/render never allocate. The bank is created only
 * for a preset that has at least one layer channel in mode 1 or 2.
 */
#ifndef SP_PSTS_H
#define SP_PSTS_H

#include <stdint.h>

#include "sp_preset.h"

#define SP_PSTS_RING    16384   /* overlap-add ring, floats (power of two) [INFERE] */
#define SP_PSTS_GRAIN   8192    /* longest grain, frames [INFERE guard] */
#define SP_PSTS_PMAX    3840.0f /* longest period: 96000 / 25 (7) */
#define SP_PSTS_GMAX    4.0f    /* grain step bound (4) */
#define SP_PSTS_HANN    8192    /* Hann table points (7) */
#define SP_PSTS_CLAR    0.7f    /* minimum clarity (5) */
#define SP_PSTS_FREQ0   80.0f   /* mode 1 start frequency (6) */

/* Parameters read from the layer FX record for channel c (engine_psts.md 2). */
typedef struct {
    int mode;        /* 0, 1, 2 (other values -> 0) */
    int cls;         /* map class: 0 = A (selector > 0.5), 1 = B */
    float freq;      /* mode 1 frequency, Hz (<= 0 ignored) */
    float corr;      /* correction rate, x0.01 already applied */
    float fshift;    /* formant shift, semitones (1/10 units x 0.1) */
    int tempo;       /* per mille, <= 0 -> 1000 */
    float sync;      /* PART SYNC factor of the note (engine_psts.md 3, 10), <= 0 -> 1 */
} sp_psts_prm_t;

/* One pitch-map point (per channel). */
typedef struct {
    float per;       /* period, frames */
    float clar;      /* clarity 0..1 */
} sp_psts_pt_t;

typedef struct {
    int cls;         /* 0 = A, 1 = B */
    int n;           /* points per channel */
    int nch;         /* 1 or 2 */
    int nfft;        /* analysis size N */
    int hop;         /* analysis hop */
    uint32_t frames, loop_start;
    sp_psts_pt_t *pt;   /* n * nch, point i channel c at pt[i * nch + c] */
} sp_psts_map_t;

/* Overlap-add ring read by Keys cubic interpolation (engine_voice.md 4.5). */
typedef struct {
    float *ring;     /* SP_PSTS_RING floats */
    int64_t pos;     /* integer read position (absolute ring frames) */
    double frac;     /* fraction, starts at -1 */
    int64_t window;  /* last position the next produce reads */
    int64_t cleared; /* positions below are zeroed */
    int64_t wpos;    /* grain centre of the next add */
    int hop;         /* ring advance per grain */
    double rate;     /* read step */
} sp_psts_kern_t;

/* Segmenter (engine_psts.md 7). Positions in source frames, double [port]. */
typedef struct {
    sp_psts_kern_t k;
    double x;        /* hop, output-side frames */
    double P, Po;    /* period, previous period */
    double t;        /* tempo divisor */
    double g;        /* grain step (1/g = source read step) */
    double r;        /* zone_rate / out_rate */
    double L;        /* last period change mark */
    double p;        /* source position */
    double maxend;   /* furthest grain end */
    double lastR;    /* start of the last grain */
    int64_t tail;    /* ring end of the last grain read inside a non-looped zone */
} sp_psts_seg_t;

/* State of one PS-TS reader (one voice reader = one zone). */
typedef struct {
    int mode;                    /* 0 = not running (PCM fallback) */
    int nseg;                    /* 1 mono zone, 2 stereo zone */
    sp_psts_seg_t *seg[2];
    const sp_zone_t *z;
    const sp_psts_map_t *map;    /* mode 2 */
    float zr;                    /* zone rate, Hz */
    float inv;                   /* 1 / pitch ratio */
    float corr, fshift, freq;
    float t;
    int ended;
} sp_psts_rd_t;

typedef struct sp_psts_bank sp_psts_bank_t;

/* Mode of layer channel c (0 when the record or the word is absent). */
int sp_psts_mode(const sp_fx_record_t *r, int c);
/* Fill o from the record (engine_psts.md 2); mode = sp_psts_mode(r, c). */
void sp_psts_params(const sp_fx_record_t *r, int c, sp_psts_prm_t *o);

/* Bank for preset p: segmenter pool for nvoice voices and the pitch maps of
 * every zone played in mode 2. Returns NULL when p has no PS-TS layer or on
 * allocation failure (the voices then play every layer in PCM). */
sp_psts_bank_t *sp_psts_bank_create(const sp_preset_t *p, int nvoice, float fs);
void sp_psts_bank_free(sp_psts_bank_t *b);
/* Bytes allocated by the bank (for reports). */
size_t sp_psts_bank_bytes(const sp_psts_bank_t *b);

/* Note-on of reader `reader` (0/1) of voice slot `voice`. Returns 1 when the
 * reader runs in PS-TS, 0 when it must play PCM (no bank, mode 0, no map). */
int sp_psts_start(sp_psts_bank_t *b, sp_psts_rd_t *rd, int voice, int reader,
                  const sp_zone_t *z, const sp_psts_prm_t *prm, float fs);
/* One block of n frames (n <= 64 expected) at pitch ratio `ratio`
 * (2^exponent, without the zone_rate/out_rate factor). Output float,
 * full scale 1.0, mono zones copy L to R. Returns -1 once the end of a
 * non-looped zone has been rendered, else 0. */
int sp_psts_render(sp_psts_bank_t *b, sp_psts_rd_t *rd, float ratio,
                   float *yl, float *yr, int n);

/* ---- laws exposed for the unit tests --------------------------------- */
/* Hann table value i (0..8191), engine_psts.md 7. */
float sp_psts_hann(int i);
/* Grain step of mode 2 before the gmax bound (engine_psts.md 4). */
float sp_psts_grain_step(float corr, float fshift, float inv);
/* Pitch map of zone z, class cls (0 = A, 1 = B); 0 on success. */
int sp_psts_map_build(sp_psts_map_t *m, const sp_zone_t *z, int cls);
void sp_psts_map_free(sp_psts_map_t *m);
/* Map lookup at source position pos for channel c. */
sp_psts_pt_t sp_psts_map_at(const sp_psts_map_t *m, double pos, int c);
/* Segmenter primitives (engine_psts.md 7), ring supplied by the caller. */
void sp_psts_seg_init(sp_psts_seg_t *s, float *ring, double r);
void sp_psts_seg_set_hop(sp_psts_seg_t *s, double x);
void sp_psts_seg_set_period(sp_psts_seg_t *s, double per);
void sp_psts_seg_seek(sp_psts_seg_t *s, double pos);
/* Run n outputs from channel c of zone z; scratch holds SP_PSTS_GRAIN
 * floats. Returns the start of the last grain (for the end test). */
double sp_psts_seg_run(sp_psts_seg_t *s, const sp_zone_t *z, int c,
                       float *scratch, float *out, int n);

#endif /* SP_PSTS_H */
