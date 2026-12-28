/* sp_fx_grp_rev.c - reverb / cabinet / slicer effects of SamplePanzer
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
extern const sp_fx_vt sp_fx_csr_hall;
extern const sp_fx_vt sp_fx_csr_plate;
extern const sp_fx_vt sp_fx_conv_reverb;
extern const sp_fx_vt sp_fx_acoustic_res;
extern const sp_fx_vt sp_fx_stereo_imager;
extern const sp_fx_vt sp_fx_lid;

const sp_fx_vt *const sp_fx_grp_rev[] = {
    &sp_fx_slicer,
    &sp_fx_plate_reverb,
    &sp_fx_hall_reverb,
    &sp_fx_room_reverb,
    &sp_fx_cabinet,
    &sp_fx_spring,
    &sp_fx_csr_hall,      /* 0x507 */
    &sp_fx_csr_plate,     /* 0x508 */
    &sp_fx_conv_reverb,   /* 0x509 */
    &sp_fx_acoustic_res,  /* 0x50a */
    &sp_fx_stereo_imager, /* 0x50b */
    &sp_fx_lid,           /* 0x4f5 */
    NULL,
};
