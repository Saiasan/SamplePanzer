/* sp_fx_grp_rev.c - reverb / cabinet / slicer effects of the public edition
 * (lot L8). NULL-terminated table, see sp_fx_grp.h. The CSR plate (0x4ef)
 * is not in this lot: the chain bypasses it.
 */
#include <stddef.h>

#include "sp_fx_grp.h"

extern const sp_fx_vt sp_fx_slicer;
extern const sp_fx_vt sp_fx_plate_reverb;
extern const sp_fx_vt sp_fx_hall_reverb;
extern const sp_fx_vt sp_fx_room_reverb;
extern const sp_fx_vt sp_fx_cabinet;
extern const sp_fx_vt sp_fx_spring;

const sp_fx_vt *const sp_fx_grp_rev[] = {
    &sp_fx_slicer,
    &sp_fx_plate_reverb,
    &sp_fx_hall_reverb,
    &sp_fx_room_reverb,
    &sp_fx_cabinet,
    &sp_fx_spring,
    NULL,
};
