/* ui_fxtypes.h - effect menu (fx_type key).
 *
 * The value of fx_type is index + 1 into UI_FX_TYPES, 0 = no effect. Projects
 * save that value, so entries are only ever appended. The names are those of
 * the original menus. Envelope Filter is the Filter effect (0x4b3) with slot mode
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
    {0x4ef, 0, 0, "CSReverb"},      {0x4fc, 0, 1, "Chorus C1"},     {0x4ff, 0, 1, "Small Phazer"},
    {0x501, 0, 0, "Overscream"},     {0x4fe, 0, 1, "Uni-V"},
    {0x4fd, 0, 1, "Opto Tremolo"},  {0x500, 0, 1, "Electric Flanger"},
    {0x4f3, 0, 0, "Amp+Cab Eco"},       {0x4fa, 0, 0, "Jazz Amp 120"},
    {0x4f7, 0, 0, "American Vintage T"}, {0x4f8, 0, 0, "British Tube Lead"},
    {0x4f9, 0, 0, "Modern Tube Lead"}, {0x504, 0, 0, "Model 670"},
    {0x502, 0, 0, "Black 76"}, {0x505, 0, 0, "Vintage EQ-1A"}, {0x507, 0, 0, "Hall Reverb"},
    {0x509, 0, 0, "ConvoRoom"}, {0x4f6, 0, 0, "Rotary"},
    {0x503, 0, 0, "White 2A"},
    {0x506, 0, 1, "Tape Echo"},
    {0x508, 0, 0, "Plate Reverb"},
    {0x50a, 0, 0, "Acoustic Resonance"},
    {0x50b, 0, 0, "Stereo Imager"},
    {0x4f5, 0, 0, "Piano Lid"},
    {0x4fb, 0, 0, "SVT Classic"},   /* 0.2.8 */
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
