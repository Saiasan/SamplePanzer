/* st3_voice.h - building blocks of a sampler voice: interface to implement.
 *
 * Every call below except st3v_init() runs on the real time audio thread: no
 * allocation, no lock, no static state modified, bounded work. n is 1..32.
 * The structures are embedded in the caller's voices: their size is part of
 * the interface; members marked "yours" are free to use.
 */
#ifndef ST3_VOICE_H
#define ST3_VOICE_H

#include <stdint.h>

/* builds shared tables; called once, before any other call, not real time */
void st3v_init(void);

/* ---- filters (section 1) ------------------------------------------------- */
enum {
    ST3V_LP1 = 0, ST3V_HP1,
    ST3V_LP2, ST3V_HP2, ST3V_BP2,
    ST3V_LP3, ST3V_HP3, ST3V_BP3,
    ST3V_LP4, ST3V_HP4, ST3V_BP4,
    ST3V_LADDER, ST3V_NOTCH, ST3V_FORMANT, ST3V_PHASER
};
typedef struct {
    int   kind;                  /* ST3V_* */
    int   sat;                   /* LADDER .. PHASER: 1 = saturation stage on */
    float drive;                 /* 0..1 */
    float mix[5];                /* LADDER: input and stage 1..4 levels */
    float size;                  /* FORMANT: 0..1 */
    int   stages;                /* PHASER: 1..12 */
} st3v_fmodel_t;
typedef struct { float u[104]; } st3v_filt_t;    /* yours; all zero = at rest */

/* new cutoff (Hz) and resonance (raw 0..40); keeps the signal memories */
void st3v_filt_set(st3v_filt_t *f, const st3v_fmodel_t *m, float fc, float q, float rate);
/* n frames in place; r NULL: mono */
void st3v_filt_run(st3v_filt_t *f, const st3v_fmodel_t *m, float *l, float *r, int n);
/* cutoff follower of the kinds LP1..BP4: returns the next cutoff after n frames */
float st3v_cut_follow(float current, float target, int n, float rate);

/* ---- waveshaper (section 2) ---------------------------------------------- */
enum { ST3V_WS_NONE = 0, ST3V_WS_CLIP1, ST3V_WS_CLIP2, ST3V_WS_SOFTSYM, ST3V_WS_SOFTASYM,
       ST3V_WS_RECT1, ST3V_WS_RECT2, ST3V_WS_SQUARE };
typedef struct { float u[4]; } st3v_ws_t;        /* yours; all zero = at rest */
void st3v_ws_run(st3v_ws_t *w, int curve, float rate, float *l, float *r, int n);

/* ---- envelope (section 3) ------------------------------------------------ */
typedef struct {
    float val;                   /* current value, -1 (rest) .. 0 (peak) */
    float u[8]; int i[8];        /* yours */
} st3v_env_t;
/* p: attack, hold, decay (s), sustain (-1..0), release (s) */
void st3v_env_start(st3v_env_t *e, const float p[5], float rate);
void st3v_env_release(st3v_env_t *e);
float st3v_env_step(st3v_env_t *e, int n);       /* returns val after n frames */

/* ---- LFO (section 4) ----------------------------------------------------- */
enum { ST3V_TRI = 0, ST3V_SQUARE, ST3V_SAW, ST3V_SINE, ST3V_RANDOM };
typedef struct {
    float bip;                   /* last value, bipolar -1..1, with fade, without depth */
    float u[8]; uint32_t x[2]; int i[4];         /* yours */
} st3v_lfo_t;
void st3v_lfo_start(st3v_lfo_t *o, int shape, int invert, int free_run, float phase, float fade_s,
                    float rate, uint32_t seed);
/* voice LFO: advances n frames, then returns the value times depth */
float st3v_lfo_step(st3v_lfo_t *o, int shape, int invert, int sym, float hz, float depth, int n, float rate);
/* element LFO: returns the bipolar value times depth, then advances n frames */
float st3v_lfo2_step(st3v_lfo_t *o, int shape, float hz, float depth, int n, float rate);

/* ---- modulation matrix (section 5) --------------------------------------- */
enum { ST3V_S_VEL = 0, ST3V_S_NOTE, ST3V_S_PRESS, ST3V_S_BEND, ST3V_S_WHEEL, ST3V_S_ENV2, ST3V_S_LFO1,
       ST3V_S_RAND, ST3V_S_LFO2, ST3V_S_ENV1, ST3V_S_ONE, ST3V_S_EXPR, ST3V_S_N, ST3V_S_NONE = 0xff };
enum { ST3V_C_LIN = 0, ST3V_C_COMPRESS, ST3V_C_EXPAND, ST3V_C_RANDOM, ST3V_C_LOG, ST3V_C_POW };
#define ST3V_CTL_MINUS1 1        /* control value - 1 */
#define ST3V_CTL_RAW    2        /* control from the wheel: raw value */
typedef struct { unsigned char src, curve, asym, ctl, ctl_mode; float amt, ctlamt; } st3v_conn_t;
typedef struct { float v[ST3V_S_N]; float wheel_raw; } st3v_src_t;

float st3v_vel(int vel);                         /* velocity 0..127 -> source */
float st3v_rnd(int i);                           /* fixed value in [-1, 1) for i & 127 */
float st3v_curve(int curve, int asym, float x, int wheel);
/* fills v[] from the MIDI state (press, expr: 0..1; bend: -8192..8191; wheel: 0..127) */
void st3v_sources(st3v_src_t *s, int vel, int key, float press, float expr, int bend, int wheel,
                  float env1, float env2, float lfo1, float lfo2);
float st3v_sum(const st3v_conn_t *c, int n, const st3v_src_t *s);

/* ---- gains, pan, reader settings (section 6) ----------------------------- */
float st3v_vca_gain(float base_db, float add_db);
float st3v_balance_gain(int osc, float b0, float add);
void  st3v_pan_mono(float pan, float *gl, float *gr);         /* pan -100..100 */
/* base, add: Stretch, Grain, HarmPres, Formant; out: speed, Hz, correction, semitones */
void  st3v_reader(const float base[4], const float add[4], float out[4]);
/* first frame for a start time t (s); grid: compressed waveform */
int64_t st3v_start_frame(float t, float rate, int grid);

/* ---- notes (section 7) --------------------------------------------------- */
float st3v_zone_gain(float v, float lo, float hi, float fade_lo, float fade_hi);
/* next take of a round robin of n takes; *seed: generator state */
int   st3v_next_take(int last, int n, int random, uint32_t *seed);

typedef struct { float cur; float u[8]; int i[4]; } st3v_glide_t;   /* cur: semitones; rest yours */
/* from the current offset to 'to'; per_octave: ms is a time per octave */
void  st3v_glide_to(st3v_glide_t *g, float to, float ms, int per_octave, float curve, float rate);
float st3v_glide_step(st3v_glide_t *g, int n);                /* returns cur after n frames */

enum { ST3V_POLY = 0, ST3V_MONO, ST3V_LEGATO };
enum { ST3V_NOTHING = 0, ST3V_RESTART, ST3V_GLIDE, ST3V_RELEASE };
typedef struct { uint32_t held[4]; int last_key, last_vel; } st3v_keys_t;
void st3v_keys_reset(st3v_keys_t *k);
int  st3v_key_on(st3v_keys_t *k, int mode, int key, int vel);
/* *key2, *vel2: note to restart or to glide to */
int  st3v_key_off(st3v_keys_t *k, int mode, int key, int *key2, int *vel2);

#endif
