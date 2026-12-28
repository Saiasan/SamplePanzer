/* ui_finite.h - NaN / infinity test that survives -ffast-math.
 *
 * The device builds use -ffast-math, where the compiler may assume that no
 * value is NaN and drop x != x, isfinite() and the like. The exponent bits
 * are tested as an integer instead. */
#ifndef UI_FINITE_H
#define UI_FINITE_H

#include <stdint.h>
#include <string.h>

static inline int ui_finite(float x)
{
    uint32_t u;
    memcpy(&u, &x, sizeof u);
    return (u & 0x7f800000u) != 0x7f800000u;
}

static inline int ui_finited(double x)
{
    uint64_t u;
    memcpy(&u, &x, sizeof u);
    return (u & 0x7ff0000000000000ull) != 0x7ff0000000000000ull;
}

#endif
