/* st3_params.h - SampleTank 3 instrument settings: voices, elements, effects.
 * Interface to implement. Runs on a worker thread. Reads the document only
 * through st3d_child(), st3d_attr() and st3d_num() of st3_doc.h; values come
 * from untrusted files. Connections and enums are those of st3_voice.h. */
#ifndef ST3_PARAMS_H
#define ST3_PARAMS_H

#include "st3_doc.h"
#include "st3_voice.h"

#define ST3P_CONN 8                              /* connections kept per list */
typedef struct { int n; st3v_conn_t c[ST3P_CONN]; } st3p_list_t;

/* Macro1..8, 0..1 */
void st3p_macros(const st3d_doc_t *d, float mac[8]);

/* ---- one oscillator of one region (sections 1 to 3) ---------------------- */
enum { ST3P_AF = 0, ST3P_AFW, ST3P_AWF, ST3P_WAF, ST3P_FA, ST3P_WFA, ST3P_FAW, ST3P_FWA };
enum { ST3P_RESAMPLE = 0, ST3P_PSTS, ST3P_PHRASE, ST3P_NOTE };
typedef struct {
    int   silent;                                /* 1: never heard, the rest is not set */
    /* level */
    float gain;                                  /* dB, fixed part */
    float vca_base; float vca_add; st3p_list_t vca;      /* dB; list empty: folded in gain */
    st3p_list_t level;                           /* dB */
    float balance; st3p_list_t bal;              /* list empty: folded in gain */
    float pan; st3p_list_t pans;                 /* pan -100..100; connections: 0..1 scale */
    /* pitch */
    float tune; st3p_list_t pitch;               /* cents */
    float start; st3p_list_t starts;             /* seconds */
    /* filter */
    int   filter;                                /* 0: none */
    st3v_fmodel_t model;
    float cutoff; float cut_add; st3p_list_t cut;        /* Hz, octaves, octaves */
    float res; st3p_list_t ress;                 /* raw resonance, not limited */
    int   ws, order;                             /* ST3V_WS_*, ST3P_* */
    /* modulators */
    float env1[5], env2[5];                      /* as st3v_env_start() */
    float env_st[10]; st3p_list_t envs; unsigned char env_dst[ST3P_CONN];  /* section 2 */
    int   lfo_shape, lfo_invert, lfo_sym, lfo_free;
    float lfo_hz, lfo_sync, lfo_depth, lfo_phase, lfo_fade;   /* lfo_sync: cycles per bar, 0: use lfo_hz */
    /* sample reader */
    int   reader;                                /* ST3P_RESAMPLE .. */
    float rd[4]; st3p_list_t rds; unsigned char rd_dst[ST3P_CONN];         /* as st3v_reader() */
} st3p_voice_t;

/* z: elem, elem_node, region_node, set_node, osc_node, osc and nosc are used */
void st3p_voice(const st3d_doc_t *d, const st3d_zone_t *z, const float mac[8], st3p_voice_t *o, const st3d_warn_t *w);

/* ---- elements (section 4) ------------------------------------------------ */
typedef struct {
    int   mode;                                  /* ST3V_POLY .. */
    int   per_octave;                            /* glide time per octave */
    float glide_ms, glide_curve;
    int   lfo_shape;
    float lfo_hz, lfo_sync, lfo_depth, lfo_phase;
} st3p_elem_t;
void st3p_elem(const st3d_doc_t *d, int elem_node, st3p_elem_t *o, const st3d_warn_t *w);

/* ---- insert effects (section 5) ------------------------------------------ */
#define ST3P_FX 5
#define ST3P_KNOBS 8
typedef struct {
    uint32_t id;                                 /* 0: empty slot */
    int      on;
    uint32_t mode;
    float    knob[ST3P_KNOBS], wheel[ST3P_KNOBS];
} st3p_fx_t;
void st3p_effects(const st3d_doc_t *d, const float mac[8], st3p_fx_t fx[ST3P_FX], const st3d_warn_t *w);

#endif
