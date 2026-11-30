/* sp_fx_grp.h - effect group tables of the public edition (lots L6-L8).
 *
 * Each group file (sp_fx_grp_mod.c, sp_fx_grp_filt.c, sp_fx_grp_rev.c)
 * defines one NULL-terminated table of effect vtables. sp_fx_chain.c
 * (built with SP_FX_GROUPS) matches every entry to the registry line of the
 * same vt->id; a line no group provides stays bypassed ("unavailable").
 * Adding an effect = one line in its group table + its .c in vst.json.
 */
#ifndef SP_FX_GRP_H
#define SP_FX_GRP_H

#include "sp_fx.h"

extern const sp_fx_vt *const sp_fx_grp_mod[];   /* modulation and delay */
extern const sp_fx_vt *const sp_fx_grp_filt[];  /* filters, EQ, drive */
extern const sp_fx_vt *const sp_fx_grp_rev[];   /* reverbs */

#endif
