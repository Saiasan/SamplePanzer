/* sp_voice.h - SamplePanzer public edition, voice engine (lot L3).
 *
 * Clean-room: handoff/specs_pub only (engine_voice.md 2-12, engine_sti.md 6,
 * engine_macro.md, engine_vectors.md). Every law marked [INFERE] in a
 * comment is a port decision, not a proven behaviour.
 *
 * Model
 *   note -> layer = keymap[note]; per layer channel ch < nch:
 *   split = sp_layer_split(), zone = sp_layer_zone(); one voice = one layer
 *   note with up to two readers (reader 0 = layer channel 0, reader 1 =
 *   layer channel 1). Rendering runs in quanta of SP_VOICE_BLOCK frames:
 *   sources refreshed, amplitude envelope ticked, modulation entries of the
 *   layer record applied, then each reader is interpolated (4 kernels chosen
 *   by the Q15 step), filtered, gain-ramped and panned into the stereo mix.
 *
 * Threads: none of its own. All calls for one engine must be serialized by
 * the caller (the framework already does it per instance). No allocation
 * and no lock in midi/render. The preset pointer must stay valid while it
 * is set (the host layer holds a library reference for it).
 *
 * Output: float, interleaved stereo, full scale 1.0, ADDED to nothing: the
 * render call overwrites the buffer.
 */
#ifndef SP_VOICE_H
#define SP_VOICE_H

#include <stdint.h>

#include "sp_dsp.h"
#include "sp_preset.h"
#include "sp_psts.h"

#define SP_VOICE_MAX     64     /* polyphony */
#define SP_VOICE_BLOCK   64     /* quantum (engine_voice.md 2.3, 9) */
#define SP_SRC_COUNT     30     /* channel source table (11.4) */
#define SP_DST_COUNT     32     /* destinations per voice (9.2) */

/* Envelope machine (engine_voice.md 5.0): output in dB/96 (0 = 0 dB,
 * -1 = end of voice), counters in 64-frame blocks. */
typedef struct {
    int attack, delay, decay, release;   /* durations in blocks */
    float sustain;                /* dB/96, clamped to [-1, 0] */
    int state;                    /* 0..4 */
    int count;
    float step;
    float out;                    /* -1.0 = finished */
} sp_env_t;

/* One reader = one zone played at a Q15 step. */
typedef struct {
    const sp_zone_t *z;           /* NULL = silent reader */
    int64_t pos;                  /* Q15 position, frames */
    int step;                     /* Q15 step, <= 0x60000 */
    int kernel;                   /* 0..3 (engine_voice.md 4.3) */
    int ended;                    /* end of a non-looped zone reached */
    float expo0;                  /* pitch in octaves, before modulation */
    float rate_ratio;             /* zone.rate / out rate, or 1 */
    float gL, gR;                 /* gain*pan reached at the last block end */
    int snap;                     /* first block: no ramp */
    /* lot L4 (added at the end): PS-TS / STRETCH state. ps.mode == 0 ->
     * the PCM interpolator above plays the zone (reader mode 0, or PS-TS
     * fallback when no bank or no pitch map). */
    sp_psts_rd_t ps;
} sp_reader_t;

/* LFO machine (engine_voice.md 7.1): one tick per quantum. */
typedef struct {
    int shape;                    /* 0 tri, 1 square, 2 saw, 3 sine, 4 sample-hold */
    int flags;                    /* bit1 output 2x+1, bit2 inverse saw */
    int count;                    /* depth fade ticks left */
    float step, phase, out;
    float fac, acc;               /* depth fade factor and accumulator */
} sp_vlfo_t;

/* Voice filter (engine_voice.md 17): one or two biquads, or one pole, on the
 * voice L/R pair after the reader mix. Coefficients f32, run in double. */
typedef struct {
    int on;                       /* 0 = no filter, 1 = run, 2 = bypassed */
    int type;                     /* 0 low-pass, 1 band-pass, 2 high-pass */
    int topo;                     /* 1 one pole, 2 one biquad, 4 two biquads */
    int place;                    /* record +0xa0 */
    float cut_mem, q_mem;         /* last cut / q the coefficients were made for */
    float b[2][3], a[2][2];       /* per stage: b0 b1 b2, a1 a2 */
    float x1[2][2], x2[2][2], y1[2][2], y2[2][2];  /* [stage][L/R] */
    double p1[2];                 /* one pole: y1 in double over a quantum */
} sp_vfilt_t;

/* Voice stream (engine_voice.md 18.5): clipper (types 1..4) or rectifier
 * plus DC blocker (types 5..7) on the voice pair, placed by record +0xa0. */
typedef struct {
    int type;                     /* record +0x9c, 0 = none */
    double c8, cc;                /* DC blocker coefficients */
    float xp[2], y[2];            /* blocker state, L/R */
} sp_vstream_t;


typedef struct {
    int active;                   /* 0 = free */
    int note, vel;
    int layer;                    /* index in preset layers */
    uint32_t group;               /* layer w0, 0xffffffff = no group */
    unsigned age;                 /* start order, for stealing */
    int released;                 /* release triggered */
    int held;                     /* note-off deferred by CC64 */
    int fade;                     /* stolen: fade out over one block then free */
    int nreader;
    sp_reader_t rd[SP_LAYER_CH];
    sp_env_t amp;
    float src[SP_SRC_COUNT];      /* per-voice copy of the source table */
    float dst[SP_DST_COUNT];
    /* engine_voice.md 16 (added at the end) */
    sp_vlfo_t lfo;                /* voice LFO, source 2 */
    int lfo_on;                   /* an applied entry reads source 2 */
    float lfo_hz;                 /* record +0x8c */
    sp_env_t cut;                 /* second envelope, source 5 */
    float split_db[SP_LAYER_CH];  /* split gain of each channel, dB */
    sp_vfilt_t filt;              /* voice filter, dest 4/5 (17) */
    sp_vstream_t strm;            /* voice stream (18.5) */
    /* glide (engine_voice.md 2, 9.1 tail; added at the end): pitch offset
     * in semitones from the start note, t = pow((cum + n) / fin, curve) *
     * (dest - dest0) + dest0 at the end of each quantum. */
    int gnote;                    /* key the voice plays now (note-off match) */
    float g_cur, g_dest0, g_dest, g_curve;
    int g_cum, g_fin;             /* frames; g_fin 0 = no glide */
} sp_voice_t;

typedef struct {
    float fs;
    const sp_preset_t *p;
    float chan[SP_SRC_COUNT];     /* channel sources (raw + smoothed) */
    int sustain;                  /* CC64 down */
    unsigned age;
    float rnd[128];               /* per-note random table (11.4, idx 14) */
    sp_voice_t v[SP_VOICE_MAX];
    /* pending note-ons waiting for a stolen voice to fade out */
    int npend;
    struct { int note, vel; } pend[SP_VOICE_MAX];
    /* lot L4 (added at the end): PS-TS bank of the current preset, NULL
     * when no layer channel uses reader mode 1/2. Borrowed from the preset
     * (sp_preset_t.voice_data, see sp_voices_prepare), never freed here. */
    sp_psts_bank_t *psts;
    /* engine_voice.md 16.4 (added at the end): channel LFO, source 3 */
    sp_vlfo_t clfo;
    uint32_t lcg;                 /* shared LCG of the LFO machines */
    /* PART SYNC (engine_psts.md 10, added at the end): host / loop tempo
     * factor, 1.0 when off. Taken by each note at note-on. */
    float sync;
    /* SYNTH voice mode and glide (engine_edit.md 4, added at the end), raw
     * edit values set by the host before each render: vmode 0 PRESET,
     * 1 MONO, 2 LEGATO 1, 3 LEGATO 2, 4 POLY; ptime / pcurve -63..63 /
     * -90..200, 0 = preset. */
    int vmode, ptime, pcurve;
    int nheld;                    /* keys held, ascending (legato list) */
    uint8_t held[128];
    /* LFO 2 edits (engine_edit.md 4, added at the end), set by the host,
     * then sp_voices_clfo_edit: shape 0 = preset, 1..5; rate step -63..63
     * (rate * 2^(v/8)); depth -100..100 (depth += v/100); sync_hz > 0 =
     * BPM rate; any = an LFO 2 knob is edited (a preset rate 0 then runs
     * at 1 Hz). clfo_depth is the depth in use. */
    int l2shape, l2rate, l2depth, l2any;
    float l2sync_hz, clfo_depth;
} sp_voices_t;

/* Empty engine at rate fs (44100 for the MPC). */
void sp_voices_init(sp_voices_t *e, float fs);
/* Cuts every voice and drops the preset; e stays usable with no preset.
 * Allocates and frees nothing (the bank belongs to the preset). */
void sp_voices_free(sp_voices_t *e);
/* Loader thread, before p is published (sp_library_set_prepare hook):
 * builds the PS-TS bank (segmenter pool for SP_VOICE_MAX voices and pitch
 * maps) when a layer channel uses reader mode 1/2, and attaches it to
 * p->voice_data; sp_preset_free releases it. Returns 1 when a bank was
 * attached. This is the only place the bank is allocated. */
int sp_voices_prepare(sp_preset_t *p, float fs);
/* Releases the bank attached by sp_voices_prepare (tests, presets that are
 * not freed by sp_preset_free). */
void sp_voices_unprepare(sp_preset_t *p);
/* New preset (NULL = none): every voice is cut, the channel sources are
 * reset (all 0, raw CC1 = -1; no macro init, engine_voice.md 16.4).
 * The PS-TS bank is taken from p (sp_voices_prepare): no allocation, safe
 * on the audio thread. Without a prepared bank, PS-TS layers play in PCM. */
void sp_voices_set_preset(sp_voices_t *e, const sp_preset_t *p);
/* LFO 2 edits changed (fields l2*): restarts the channel LFO. */
void sp_voices_clfo_edit(sp_voices_t *e);
/* One MIDI message (status byte first, any channel). */
void sp_voices_midi(sp_voices_t *e, const uint8_t *msg, int len);
/* Release every voice (CC123 behaviour). */
void sp_voices_all_off(sp_voices_t *e);
/* Render frames (multiple of SP_VOICE_BLOCK expected; a tail shorter than a
 * block is rendered as a short quantum) into lr (interleaved stereo float). */
void sp_voices_render(sp_voices_t *e, float *lr, int frames);
/* Voice mode the next note-on uses: 0 POLY, 1 MONO, 2 LEGATO; *prop = 1
 * when the glide time is proportional to the interval, *ms = glide time per
 * semitone (proportional) or per glide, *curve = glide exponent. */
int sp_voices_mode(const sp_voices_t *e, int *prop, float *ms, float *curve);
/* Number of voices playing. */
int sp_voices_active(const sp_voices_t *e);

/* ---- laws exposed for the unit tests --------------------------------- */
/* dB/20 -> linear by exponent shift: 0.9768715 * 10^x (engine_voice.md 8.1). */
float sp_s1869(float x);
/* Pan pair of index 0..127 (engine_voice.md 4.3). */
void sp_pan_pair(int idx, float *L, float *R);
/* Keys cubic weights for e = frac>>2 (0..8191), engine_voice.md 4.4. */
void sp_keys_weights(int e, int16_t w[4]);
/* Kernel index for a Q15 step (engine_voice.md 4.3). */
int sp_kernel_for_step(int step);
/* One interpolated sample of a window x[0..3] (x[1] = integer position)
 * at Q15 fraction frac, kernel k; result scaled like an int16 sample. */
int32_t sp_kernel_tap(int k, const int16_t x[4], int frac);
/* Envelope machine. */
void sp_env_init(sp_env_t *m, float fs, float attack_s, float delay_s, float decay_s, float sustain, float release_s);
double sp_env_tick(sp_env_t *m);
void sp_env_release(sp_env_t *m);
/* MSVC rand table value for note n (engine_voice.md 11.4, source 14). */
float sp_rand_value(int n);

#endif /* SP_VOICE_H */
