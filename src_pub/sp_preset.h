/*
 * sp_preset.h - in-memory model of one loaded SamplePanzer instrument/preset.
 *
 * OWNER   : lot L1 (formats, delta codec, library).  FROZEN v1 (2026-11-25).
 *           Only additive changes at the END of structures are allowed.
 * READERS : lot L2 (effects) reads ONLY the "fx slot" part:
 *               sp_fx_slot_t, sp_preset_t.slots[], sp_preset_t.nslots.
 *           lot L3 (voices) reads layers, zones (sp_zone_t.pcm) and the
 *               per-layer modulation records (sp_fx_record_t).
 *
 * Source of truth: handoff/specs_pub (engine_load, engine_sti, engine_stw,
 * engine_stip).  Every structure below is filled by the loader thread
 * (sp_library.c) and is immutable once sp_library reports it ready; the audio
 * thread may read it without locking while it holds a reference.
 *
 * Units: velocities and notes 0..127, gains in dB, tune in octaves,
 * pan 0..1 (0.5 = centre), sample rate in Hz, frames per channel.
 */
#ifndef SP_PRESET_H
#define SP_PRESET_H

#include <stdint.h>
#include <stddef.h>

#define SP_PRESET_ABI      1      /* bump only on incompatible change */

#define SP_NAME_MAX        64
#define SP_PATH_MAX        512
#define SP_SPLITS          8      /* velocity splits per layer channel */
#define SP_LAYER_CH        2      /* channels per layer (gate ch < nch) */
#define SP_NOTES           128
#define SP_SLOT_KNOBS      8      /* raw knob values carried per fx slot */
#define SP_MAX_SLOTS       8      /* .sth carries 5; .stip may carry more */
#define SP_STH_SLOTS       5
#define SP_MACROS          4

/* ---------------------------------------------------------------------- */
/* FX slot (part insert chain).  Read by L2.                               */
/* ---------------------------------------------------------------------- */
enum {
    SP_SLOT_SRC_NONE = 0,
    SP_SLOT_SRC_STH  = 1,    /* from the .sth header (5 slots, 5 knobs)    */
    SP_SLOT_SRC_STIP = 2     /* replaced by a .stip preset (8 knobs)       */
};

#define SP_FX_ID_EMPTY   0xffffffffu  /* .sth: slot explicitly empty        */
#define SP_FX_ID_UNSET   0x00000000u  /* .sth: slot never set               */

typedef struct {
    int      present;          /* 1 = the slot is switched on              */
    uint32_t mode;             /* .sth mode word (0/1/2/4); 0 for .stip    */
    uint32_t effect_id;        /* effect id (e.g. 0x4b2..0x4ef), or
                                  SP_FX_ID_EMPTY / SP_FX_ID_UNSET           */
    int32_t  reg_type;         /* .stip: index in the 34-entry effect
                                  registry; -1 when the slot came from .sth */
    int      nraw;             /* number of valid raw[] values (5 or 8)    */
    float    raw[SP_SLOT_KNOBS]; /* raw knob values, 0..127.5, unscaled   */
    int      source;           /* SP_SLOT_SRC_*                            */
    uint32_t mw_id;            /* effect the mod wheel amounts belong to   */
    float    mw[SP_SLOT_KNOBS]; /* mod wheel: knob = raw + mw (cc1/127 - 1) */
} sp_fx_slot_t;

/* Reverb 0x4c4 and Hall Reverb 0x4c5: the files hold knob 3 = Size and
 * knob 4 = Level, the reverse of the effect's parameters (Level = 3,
 * Size = 4). Seen in the preset files: in 2225 Reverb slots knob 3 is 0, 1
 * or 127 (a two-way choice) and knob 4 a small mix amount; one piano preset
 * with knobs 110 0 80 0 12 shows a 9 % mix on the original. */
static inline void sp_slot_from_file(sp_fx_slot_t *o)
{
    if (o->effect_id == 0x4c4u || o->effect_id == 0x4c5u) {
        float t = o->raw[3];
        o->raw[3] = o->raw[4];
        o->raw[4] = t;
    }
}

/* ---------------------------------------------------------------------- */
/* Zone = one sample record of the .sti plus its decoded PCM.  Read by L3. */
/* ---------------------------------------------------------------------- */
#define SP_NO_LOOP 0xffffffffu

enum {
    SP_CODEC_PCM16 = 0,      /* int16 LE, interleaved                       */
    SP_CODEC_DELTA8 = 1      /* 8-bit differential, decoded by L1           */
};

enum {
    SP_ZONE_OK      = 0,
    SP_ZONE_MUTED   = 1,     /* unknown delta code: block muted (pcm zero)  */
    SP_ZONE_NODATA  = 2,     /* block missing / short in the .stw           */
    SP_ZONE_BADFMT  = 3      /* unknown codec or channel count              */
};

typedef struct {
    uint32_t codec;          /* SP_CODEC_*                                  */
    uint32_t ch;             /* 1 or 2                                      */
    uint32_t rate;           /* Hz                                          */
    uint32_t blk;            /* block size in the .stw                      */
    uint32_t frames;         /* frames played (per channel)                 */
    uint32_t loop_start;     /* SP_NO_LOOP, else loop [loop_start, frames)  */
    float    tune;           /* fine tune, octaves (0 for v0x101)           */
    float    goff;           /* start offset, s (18.2); 0 for v0x101        */
    uint64_t stw_offset;     /* absolute offset of the block in the .stw    */
    int      status;         /* SP_ZONE_*                                   */
    int16_t *pcm;            /* frames*ch decoded samples, interleaved, or
                                NULL when status != OK and frames == 0.
                                A muted zone keeps a zero-filled buffer.    */
} sp_zone_t;

/* ---------------------------------------------------------------------- */
/* Layer (runtime image of the 0x164-byte record; v0x101 is converted).    */
/* ---------------------------------------------------------------------- */
typedef struct {
    uint32_t w0;                        /* raw +0x00, not interpreted        */
    uint32_t w4;                        /* raw +0x04, not interpreted        */
    uint32_t vel_hi[SP_LAYER_CH][SP_SPLITS]; /* velocity upper bounds;
                                           0 ends the list (sp_layer_split) */
    uint32_t nch;                       /* 1 or 2                            */
    int32_t  zidx[SP_LAYER_CH][SP_SPLITS]; /* 1-based zone index, 0 = none,
                                           negative copied raw; 0 outside the
                                           gate ch < nch                     */
    float    split_gain_db[SP_LAYER_CH][SP_SPLITS];
    uint32_t root[SP_LAYER_CH][SP_SPLITS]; /* integer root key 0..127        */
    float    layer_gain[SP_LAYER_CH];   /* reader start offset, s (18.2)     */
    float    keytrack[SP_LAYER_CH];     /* 1.0 = follows note, 0 = fixed     */
    float    pan;                       /* 0..1, 0.5 = centre                */
    uint32_t fx_index;                  /* index into sp_preset_t.fxrec      */
} sp_layer_t;

/* ---------------------------------------------------------------------- */
/* Per-layer FX/modulation record, kept as a v0x200 runtime word image.    */
/* v0x101 records are converted on load (engine_sti 8).                    */
/* ---------------------------------------------------------------------- */
#define SP_FXR_HDR_WORDS   (0xb0 / 4)   /* header words before the entries  */
#define SP_FXR_ENT_WORDS   6            /* src, dst, f32 off, idx, f32 mul, mode */
#define SP_FXR_FLAGS_W     (0x98 / 4)
#define SP_FXR_FIRST_W     (0xa8 / 4)
#define SP_FXR_END_W       (0xac / 4)

typedef struct {
    uint32_t  nwords;        /* total words in w[]                          */
    uint32_t *w;             /* w[0..0x2b] header (f32 or u32 by offset),
                                w[0x2c..] = standard entry then entries.
                                Entry j (j counted from the standard entry)
                                is at w[SP_FXR_HDR_WORDS + 6*j].            */
    uint32_t  nent;          /* entries stored after the header (std incl.) */
    int       from_v101;     /* 1 when converted from a v0x101 record       */
} sp_fx_record_t;

/* Float view of a header/entry word. */
static inline float sp_fxr_f(const sp_fx_record_t *r, uint32_t word)
{
    union { uint32_t u; float f; } c;
    c.u = (r && word < r->nwords) ? r->w[word] : 0u;
    return c.f;
}

/* ---------------------------------------------------------------------- */
/* Preset                                                                  */
/* ---------------------------------------------------------------------- */
enum {
    SP_PRESET_EMPTY   = 0,
    SP_PRESET_LOADING = 1,
    SP_PRESET_READY   = 2,
    SP_PRESET_FAILED  = 3
};

/* Loader error codes (sp_preset_t.error). */
enum {
    SP_ERR_NONE      = 0,
    SP_ERR_NOFILE    = -1,   /* .sti/.sth missing                           */
    SP_ERR_BADMAGIC  = -2,   /* bad magic or version                        */
    SP_ERR_FOREIGN   = -3,   /* "Sync" foreign container                    */
    SP_ERR_TRUNC     = -4,   /* body shorter than declared                  */
    SP_ERR_NOMEM     = -5,
    SP_ERR_NOSTW     = -6,   /* .stw missing (zones flagged NODATA)         */
    SP_ERR_NOSOUND   = -7    /* .stip whose instrument is not in the index  */
};

typedef struct sp_preset {
    int      abi;                       /* SP_PRESET_ABI                     */
    int      state;                     /* SP_PRESET_*                       */
    int      error;                     /* SP_ERR_*                          */
    char     name[SP_NAME_MAX];         /* file name without extension       */
    char     category[SP_NAME_MAX];     /* parent folder                     */
    char     sth_path[SP_PATH_MAX];
    char     stip_path[SP_PATH_MAX];    /* "" when the instrument is loaded alone */

    /* .sth */
    uint32_t sound_id[2];               /* +0x0a / +0x0e                     */
    uint32_t sth_flags[3];              /* +0x52 / +0x56 / +0x5a             */
    float    macro_init[SP_MACROS];     /* 0..127, -1 = absent               */
    char     macro_name[SP_MACROS][0x21];  /* +0x6ee + 0x20k, "" = none    */
    char     macro_desc[SP_MACROS][0x41];  /* +0x5ee + 0x40k, "" = none    */
    float    loop_bpm;                  /* PART SYNC loop tempo, 0 = none    */

    /* insert chain (L2) */
    int          nslots;
    sp_fx_slot_t slots[SP_MAX_SLOTS];

    /* .sti */
    uint32_t sti_version;               /* 0x101 or 0x200                    */
    int8_t   keymap[SP_NOTES];          /* note -> layer, -1 = no voice      */
    uint32_t nlayer, nzone, nfxrec;
    sp_layer_t     *layers;
    sp_zone_t      *zones;
    sp_fx_record_t *fxrec;

    /* integrity */
    int      nzone_muted;               /* zones muted by unknown codes      */
    int      nzone_nodata;
    uint64_t pcm_bytes;                 /* total decoded PCM bytes           */

    /* .stip edit parameters, stored raw for the editor (not applied to the
     * layers yet: the per-field decimal table is not in the public spec).
     * k = part-relative parameter index (engine_stip 4). */
    int       stip_ivts;                /* 1 = direct numbering (IVTS)       */
    uint32_t  nstip_param;
    uint32_t (*stip_param)[2];          /* (k, raw value)                    */

    /* Voice engine data (PS-TS bank), attached by the library's prepare hook
     * in the loader thread before the preset is published, read-only for the
     * audio thread, freed by sp_preset_free (loader thread). NULL = none. */
    void    *voice_data;
    void   (*voice_data_free)(void *data);

    /* channel LFO (source 3) from the .sti header +0x11c shape, +0x120 Hz,
     * +0x124 depth clamped to [0, 1], NaN -> 0 (engine_voice 16.4) */
    uint32_t clfo_shape;
    float    clfo_hz, clfo_depth;
    float    glide_ms;                  /* instrument +0x12c, glide time in ms,
                                           0 = none (engine_voice.md 2)      */
    uint32_t vmode_bits;                /* instrument +0x128: bits 0-1 channel
                                           mode (3 plays POLY), bit 2 glide
                                           proportional (engine_edit.md 4)   */

    /* SF2 / SFZ sound (src_fmt): region engine built by the loader thread,
     * played by the audio thread in place of the voices, streamed by the
     * library's stream thread; fmt_free (called by sp_preset_free) releases
     * it. NULL = an ST2 sound. */
    void    *fmt;                       /* fmt_engine_t *                    */
    void    *fmt_inst;                  /* fmt_inst_t * (regions, samples)   */
    void   (*fmt_free)(void *fmt, void *inst);
    void    *fmt_base;                  /* fmt_base_t * shown by the SYNTH
                                           page (0.2.6), freed with fmt     */
} sp_preset_t;

/* Resolve layer slot -> zone pointer (NULL when none or out of range). */
static inline const sp_zone_t *sp_layer_zone(const sp_preset_t *p,
                                             const sp_layer_t *l,
                                             unsigned ch, unsigned split)
{
    int32_t i;
    if (!p || !l || ch >= SP_LAYER_CH || split >= SP_SPLITS || ch >= l->nch)
        return NULL;
    i = l->zidx[ch][split];
    if (i < 1 || (uint32_t)i > p->nzone)
        return NULL;
    return &p->zones[i - 1];
}

/* Velocity split (engine_voice 2.1): the first split whose bound is above
 * the velocity (vel < bound; a bound equal to the velocity goes to the next
 * split). A bound of 0 ends the list; with no bound above the velocity the
 * last valid split plays. */
static inline unsigned sp_layer_split(const sp_layer_t *l, unsigned ch,
                                      unsigned vel)
{
    unsigned n;
    if (!l || ch >= SP_LAYER_CH)
        return 0;
    for (n = 0; n < SP_SPLITS; n++) {
        if (l->vel_hi[ch][n] == 0)
            return n ? n - 1 : 0;
        if (vel < l->vel_hi[ch][n])
            return n;
    }
    return SP_SPLITS - 1;
}

/* Frees everything owned by the preset (safe on a zeroed struct). */
void sp_preset_free(sp_preset_t *p);

#endif /* SP_PRESET_H */
