/* sp_fx.h - common interface of the effects of the SamplePanzer public
 * edition. One const table (sp_fx_vt) per effect id; the chain
 * (sp_fx_chain.h) owns the instances, the live parameter table and the
 * block splitting.
 *
 * Clean-room: written from handoff/specs_pub/_primitives.md section 7 (effect
 * base: parameter table with slew, set sample rate, tempo entry) and the
 * descriptor layout of the effect fiches (name, parameter count, raw
 * defaults, names, slew, units).
 *
 * Contract for an effect (lots L6-L8)
 *  - create(): allocate and return the state (may allocate: never called on
 *    the audio thread). NULL on failure. destroy(st) frees it.
 *  - setup(st, fs, mode): sample rate and the slot mode word (.sth 0/1/2/4,
 *    0 for .stip). Called once after create and on every rate change, never
 *    concurrently with process. May allocate delay lines (not real-time).
 *    The chain calls reset() and set_params(all bits) right after.
 *  - reset(st): clear the audio state (histories, delay lines, LFO phase).
 *  - set_params(st, p, changed): the effect's laws (the original "vt1").
 *    p[i] = raw_i / 128 after slew, for i < nparams; bit i of changed tells
 *    which values moved since the last call. Recompute only what depends on
 *    them. Called on the audio thread, before process, at most once per
 *    SP_FX_BLOCK frames: no allocation, no locks.
 *  - set_tempo(st, spb): samples per beat (fs*60/bpm, section 7.2). May be
 *    NULL for effects without tempo sync.
 *  - process(st, lr, frames): stereo interleaved float, in place,
 *    1 <= frames <= SP_FX_BLOCK. The dry/wet mix is the effect's own job.
 *  - law(idx, p): raw -> internal law of parameter idx, value in the unit of
 *    units[idx] (display). May be NULL.
 *
 * An effect table with process == NULL is "not implemented": its slot is
 * bypassed and shows SP_FX_UNAVAILABLE_LABEL (sp_fx_avail.h).
 */
#ifndef SP_FX_H
#define SP_FX_H

#include <stdint.h>

#define SP_FX_MAX_PARAMS 8   /* .sth carries 5 knobs, .stip 8 */
#define SP_FX_BLOCK 64       /* frames per process call (LFOs advance per block) */

typedef struct sp_fx_vt {
    uint32_t id;                    /* effect id, e.g. 0x4b5 */
    const char *name;               /* display name */
    int nparams;                    /* <= SP_FX_MAX_PARAMS */
    const float *def_raw;           /* nparams raw defaults (0..127), or NULL = 64 */
    const float *slew;              /* nparams slew steps per block, NULL = SP_DEFAULT_SLEW */
    const char *const *pname;       /* nparams parameter names, or NULL */
    const char *const *units;       /* nparams unit strings, or NULL */

    void *(*create)(void);
    void (*destroy)(void *st);
    void (*setup)(void *st, float fs, uint32_t mode);
    void (*reset)(void *st);
    void (*set_params)(void *st, const float *p, uint32_t changed);
    void (*set_tempo)(void *st, float samples_per_beat);
    void (*process)(void *st, float *lr, int frames);
    float (*law)(int idx, float p);
} sp_fx_vt;

/* Registry entry: one per known effect id. vt == NULL: not implemented. */
typedef struct {
    uint32_t id;
    const char *name;
    const sp_fx_vt *vt;
} sp_fx_reg_t;

/* Beats per LFO cycle of an ST3 tempo division carried in the slot mode
 * word (bit 0 sync, bits 8..15 n, bits 16..17: 1 triplet, 2 dotted); 0
 * when the slot has none. A division of n lasts 4/n beats. */
static inline float sp_fx_div_beats(uint32_t mode)
{
    unsigned n = (mode >> 8) & 0xffu, k = (mode >> 16) & 3u;
    if (!(mode & 1u) || !n) return 0.0f;
    return (float)(4.0 / ((double)n * (k == 1u ? 1.5 : k == 2u ? 2.0 / 3.0 : 1.0)));
}

#endif
