/* ui_fxtypes.h - effect menu that both editions share (fx_type key).
 *
 * The value of fx_type is index + 1 into UI_FX_TYPES, 0 = no effect. Projects
 * save that value, so entries are only ever appended. The names are common
 * music terms. Envelope Filter is the Filter effect (0x4b3) with slot mode
 * bit 2 set; id 0 is the EQ/COMP effect. sync = the effect can follow the
 * tempo (BPM SYNC).
 */
#ifndef UI_FXTYPES_H
#define UI_FXTYPES_H

#include <stdint.h>

typedef struct {
    uint32_t id;
    uint32_t env;   /* slot mode bit 2 (0 or 4), Filter only */
    int sync;
    const char *name;
} ui_fx_type_t;

static const ui_fx_type_t UI_FX_TYPES[] = {
    {0x4c4, 0, 0, "Reverb"},        {0x4c9, 0, 0, "Ambience"},        {0x4c5, 0, 0, "Reverb Delay"},
    {0x4e6, 0, 0, "Spring Reverb"}, {0x4b4, 0, 1, "Delay"},           {0x4b3, 0, 1, "Filter"},
    {0x4b3, 4, 1, "Envelope Filter"}, {0x4cb, 0, 0, "Wah-Wah"},       {0x4bb, 0, 0, "Chorus"},
    {0x4c8, 0, 0, "Multi Chorus"},  {0x4ed, 0, 0, "Phaser"},          {0x4bc, 0, 0, "AM Modulation"},
    {0x4bd, 0, 0, "FM Modulation"},
    {0x4ba, 0, 1, "Flanger"},       {0x4b6, 0, 1, "Auto Pan"},        {0x4b5, 0, 1, "Tremolo"},
    {0x4ca, 0, 0, "Rotary Speaker"}, {0x4b9, 0, 0, "Lo-Fi"},          {0x4b2, 0, 0, "Distortion"},
    {0x4b7, 0, 0, "Phonograph"},    {0x4e4, 0, 0, "ToneControl"},     {0x4e5, 0, 0, "Cabinet"},
    {0x4e7, 0, 0, "Parametriq EQ"}, {0x4eb, 0, 0, "Compressor"},      {0x4e9, 0, 0, "Limiter"},
    {0x4b8, 0, 1, "Slicer"},       {0, 0, 0, "EQ/COMP"},
    {0x4e3, 0, 0, "Multi Filter"},  {0x4e2, 0, 0, "Envelope Flanger"}, {0x4ee, 0, 0, "Crusher"},
    {0x4ec, 0, 0, "Overdrive"},     {0x4e8, 0, 0, "PreAmp"},          {0x4c7, 0, 0, "Channel Strip"},
    {0x4ef, 0, 0, "CSReverb"},
};
#define UI_FX_NTYPES ((int)(sizeof UI_FX_TYPES / sizeof UI_FX_TYPES[0]))

/* fx_type value (1..UI_FX_NTYPES) of an effect id and slot mode, 0 = none. */
static inline int ui_fx_type_index(uint32_t id, uint32_t mode)
{
    int i;
    for (i = 0; i < UI_FX_NTYPES; i++)
        if (UI_FX_TYPES[i].id == id && (id != 0x4b3u || UI_FX_TYPES[i].env == (mode & 4u))) return i + 1;
    return 0;
}

/* Entry of an fx_type value, NULL for 0 or out of range. */
static inline const ui_fx_type_t *ui_fx_type(int v)
{
    return v > 0 && v <= UI_FX_NTYPES ? &UI_FX_TYPES[v - 1] : (const ui_fx_type_t *)0;
}

/* Slot mode for a newly chosen type: keeps the other bits, sets bit 2 for Filter. */
static inline uint32_t ui_fx_type_mode(const ui_fx_type_t *t, uint32_t mode)
{
    return t && t->id == 0x4b3u ? (mode & ~4u) | t->env : mode;
}

#endif
