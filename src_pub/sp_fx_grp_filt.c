/* sp_fx_grp_filt.c - filter, EQ, dynamics and drive effects of the public
 * edition (lot L7).
 *
 * NULL-terminated table of effect vtables (same format as the other
 * sp_fx_grp_* tables, see sp_fx_grp.h); the registry looks the entries up
 * by vt->id.
 */
#include <stddef.h>

#include "sp_fx_grp.h"

extern const sp_fx_vt sp_fx_eqcs;     /* slot 0, Channel Strip DSP (sp_fx_eqcomp.c is kept, not registered) */
extern const sp_fx_vt sp_fx_distortion;
extern const sp_fx_vt sp_fx_resfilter;
extern const sp_fx_vt sp_fx_phonograph;
extern const sp_fx_vt sp_fx_lofi;
extern const sp_fx_vt sp_fx_chstrip;
extern const sp_fx_vt sp_fx_wah;
extern const sp_fx_vt sp_fx_multifilter;
extern const sp_fx_vt sp_fx_tonecontrol;
extern const sp_fx_vt sp_fx_parameq;
extern const sp_fx_vt sp_fx_preamp;
extern const sp_fx_vt sp_fx_limiter;
extern const sp_fx_vt sp_fx_compressor;
extern const sp_fx_vt sp_fx_overdrive;
extern const sp_fx_vt sp_fx_crusher;
extern const sp_fx_vt sp_fx_amp_sim;
extern const sp_fx_vt sp_fx_vintage_t;
extern const sp_fx_vt sp_fx_brit_lead2;
extern const sp_fx_vt sp_fx_modern_lead;
extern const sp_fx_vt sp_fx_jazz_amp;
extern const sp_fx_vt sp_fx_amp_svt;
extern const sp_fx_vt sp_fx_screamer;
extern const sp_fx_vt sp_fx_1176;
extern const sp_fx_vt sp_fx_la2a;
extern const sp_fx_vt sp_fx_fairchild;
extern const sp_fx_vt sp_fx_pultec;
extern const sp_fx_vt sp_fx_tape_echo;

const sp_fx_vt *const sp_fx_grp_filt[] = {
    &sp_fx_eqcs,        /* 0x4b1 */
    &sp_fx_distortion,  /* 0x4b2 */
    &sp_fx_resfilter,   /* 0x4b3 */
    &sp_fx_phonograph,  /* 0x4b7 */
    &sp_fx_lofi,        /* 0x4b9 */
    &sp_fx_chstrip,     /* 0x4c7 */
    &sp_fx_wah,         /* 0x4cb */
    &sp_fx_multifilter, /* 0x4e3 */
    &sp_fx_tonecontrol, /* 0x4e4 */
    &sp_fx_parameq,     /* 0x4e7 */
    &sp_fx_preamp,      /* 0x4e8 */
    &sp_fx_limiter,     /* 0x4e9 */
    &sp_fx_compressor,  /* 0x4eb */
    &sp_fx_overdrive,   /* 0x4ec */
    &sp_fx_crusher,     /* 0x4ee */
    &sp_fx_amp_sim,     /* 0x4f3 */
    &sp_fx_vintage_t,   /* 0x4f7 */
    &sp_fx_brit_lead2,  /* 0x4f8 */
    &sp_fx_modern_lead, /* 0x4f9 */
    &sp_fx_jazz_amp,    /* 0x4fa */
    &sp_fx_amp_svt,     /* 0x4fb */
    &sp_fx_screamer,    /* 0x501 */
    &sp_fx_1176,        /* 0x502 */
    &sp_fx_la2a,        /* 0x503 */
    &sp_fx_fairchild,   /* 0x504 */
    &sp_fx_pultec,      /* 0x505 */
    &sp_fx_tape_echo,   /* 0x506 */
    NULL,
};
