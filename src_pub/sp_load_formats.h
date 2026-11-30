/*
 * sp_load_formats.h - internal interface of the file readers (lot L1).
 *
 * Not part of the frozen API: only sp_library.c and the sp_load_*.c files
 * include it. Every reader runs in the loader thread, never in the audio
 * thread. Layouts follow handoff/specs_pub (engine_load 3, engine_sti 3-8,
 * engine_stw 2-7, engine_stip 2-6).
 */
#ifndef SP_LOAD_FORMATS_H
#define SP_LOAD_FORMATS_H

#include "sp_preset.h"

#include <stdint.h>
#include <stddef.h>
#include <string.h>

/* ---- byte helpers ----------------------------------------------------- */
static inline uint32_t sp_rd32(const uint8_t *p, int be)
{
    return be ? ((uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3])
              : ((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24);
}
static inline uint32_t sp_le32(const uint8_t *p) { return sp_rd32(p, 0); }
static inline int16_t sp_les16(const uint8_t *p) { return (int16_t)(uint16_t)(p[0] | p[1] << 8); }
static inline float sp_u2f(uint32_t u)
{
    float f;
    memcpy(&f, &u, 4);
    return f;
}
static inline uint32_t sp_f2u(float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

/* ---- paths (sp_library.c) --------------------------------------------- */
/* Case-insensitive resolution of the last path component (Linux file
 * systems are case-sensitive, the library was made on Windows). Returns 0
 * and writes the real path to out when found. */
int sp_path_resolve(const char *path, char *out, size_t n);
/* Same base name, extension ext (".sti"), resolved case-insensitively. */
int sp_path_sibling(const char *path, const char *ext, char *out, size_t n);
/* Whole file in memory (caller frees); max_bytes 0 = no limit. */
uint8_t *sp_read_file(const char *path, size_t max_bytes, size_t *size);

/* Process-wide lock around every sp_delta_* call (sp_delta keeps global,
 * non thread-safe state shared by all plugin instances). */
void sp_delta_lock(void);
void sp_delta_unlock(void);

/* ---- .sth (sp_load_sth.c) --------------------------------------------- */
/* Fills sound_id, sth_flags, macro_init and the 5 global fx slots. */
int sp_load_sth(const char *path, sp_preset_t *p);
/* Reads only the two sound ids (library index). Returns 0 on success. */
int sp_sth_ids(const char *path, uint32_t id[2]);

/* ---- .sti (sp_load_sti.c) --------------------------------------------- */
/* Fills keymap, layers, fx records and zone headers. Returns SP_ERR_*. */
int sp_load_sti(const char *path, sp_preset_t *p);

/* ---- .stw (sp_load_stw.c) --------------------------------------------- */
/* Decodes every zone of p from the .stw. Returns SP_ERR_NONE or
 * SP_ERR_NOSTW / SP_ERR_NOMEM; zone status flags mark partial failures. */
int sp_load_stw(const char *path, sp_preset_t *p);

/* ---- .stip (sp_load_stip.c) ------------------------------------------- */
typedef struct {
    int       ok;              /* RPSU chunk found and readable            */
    int       has_ivts;        /* IVTS version marker present              */
    uint32_t  sound_id[2];     /* pair #0 / #1 values                      */
    uint32_t  npair;           /* parameter pairs after the two ids        */
    uint32_t (*pair)[2];       /* (k, value), k = part-relative index:
                                  file index - first index (ids = k 0, 1) */
} sp_stip_t;

int  sp_stip_parse(const char *path, sp_stip_t *s);
/* Quick read of the sound ids only (library index). 0 on success. */
int  sp_stip_ids(const char *path, uint32_t id[2]);
void sp_stip_free(sp_stip_t *s);
/* Replaces the insert slots of p by the .stip ones and stores the raw
 * parameter pairs in p. */
void sp_stip_apply(const sp_stip_t *s, sp_preset_t *p);

#endif /* SP_LOAD_FORMATS_H */
