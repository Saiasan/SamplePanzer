/* sp_fx_avail.h - effects that the public edition does not provide yet.
 *
 * A preset that uses one of them loads and plays without that effect (the
 * slot is bypassed) and the display shows SP_FX_UNAVAILABLE_LABEL in place
 * of the effect name. Decision of 2026-11-24: the "CSR" reverb (type 0x4ef)
 * is left out of the public edition for now.
 */
#ifndef SP_FX_AVAIL_H
#define SP_FX_AVAIL_H

#include <stdint.h>

#define SP_FX_UNAVAILABLE_LABEL "Effect unavailable"

/* 1 when the public edition implements the effect type, else 0. */
static inline int sp_fx_available(uint32_t type)
{
    switch (type) {
    case 0x4ef: return 0;   /* CSR reverb: not in the public edition yet */
    default: return 1;
    }
}

#endif
