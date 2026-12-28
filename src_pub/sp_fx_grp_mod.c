/* sp_fx_grp_mod.c - modulation and delay effects of SamplePanzer.
 *
 * NULL-terminated table of effect vtables (same format as the other
 * sp_fx_grp_* tables); the registry looks the entries up by vt->id.
 */
#include <stddef.h>

#include "sp_fx.h"

extern const sp_fx_vt sp_fx_stereo_echo;
extern const sp_fx_vt sp_fx_tremolo;
extern const sp_fx_vt sp_fx_auto_pan;
extern const sp_fx_vt sp_fx_flanger;
extern const sp_fx_vt sp_fx_stereo_chorus;
extern const sp_fx_vt sp_fx_am_modulation;
extern const sp_fx_vt sp_fx_fm_modulation;
extern const sp_fx_vt sp_fx_multi_chorus;
extern const sp_fx_vt sp_fx_leslie;
extern const sp_fx_vt sp_fx_leslie147;
extern const sp_fx_vt sp_fx_envelope_flanger;
extern const sp_fx_vt sp_fx_phaser;
extern const sp_fx_vt sp_fx_vibe_chorus;
extern const sp_fx_vt sp_fx_lamp_tremolo;
extern const sp_fx_vt sp_fx_vibe_pedal;
extern const sp_fx_vt sp_fx_small_phazer;
extern const sp_fx_vt sp_fx_pedal_flanger;

const sp_fx_vt *const sp_fx_grp_mod[] = {
    &sp_fx_stereo_echo,      /* 0x4b4 */
    &sp_fx_tremolo,          /* 0x4b5 */
    &sp_fx_auto_pan,         /* 0x4b6 */
    &sp_fx_flanger,          /* 0x4ba */
    &sp_fx_stereo_chorus,    /* 0x4bb */
    &sp_fx_am_modulation,    /* 0x4bc */
    &sp_fx_fm_modulation,    /* 0x4bd */
    &sp_fx_multi_chorus,     /* 0x4c8 */
    &sp_fx_leslie,           /* 0x4ca */
    &sp_fx_envelope_flanger, /* 0x4e2 */
    &sp_fx_phaser,           /* 0x4ed */
    &sp_fx_leslie147,        /* 0x4f6 */
    &sp_fx_vibe_chorus,      /* 0x4fc */
    &sp_fx_lamp_tremolo,     /* 0x4fd */
    &sp_fx_vibe_pedal,       /* 0x4fe */
    &sp_fx_small_phazer,     /* 0x4ff */
    &sp_fx_pedal_flanger,    /* 0x500 */
    NULL,
};
