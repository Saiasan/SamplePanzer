/* sp_delta.h - delta table of the 8-bit differential sample codec, learned
 * on the device from the user's own sample files.
 *
 * Written from the public specification only (specs_pub/engine_stw.md 4 and
 * 6.2-6.3, specs_pub/engine_sti.md 2-5). The table is never shipped: every
 * block of the differential format stores 64 accumulator snapshots, so
 * pair[k+1] - pair[k] = sum of delta[code] over the codes of the segment.
 * Accumulating these equations over the library gives a linear system whose
 * exact integer solution is the table.
 *
 * The equations are kept in a cache file in the plugin data folder, so the
 * library is read once; new files are added on later starts while the table
 * is still incomplete. A code that no equation determines stays unknown, and
 * a block that uses it must be played as silence (with a message).
 */
#ifndef SP_DELTA_H
#define SP_DELTA_H

#include <stddef.h>
#include <stdint.h>

/* Load the cache from data_dir, learn from the .sti/.stw files found under
 * library_dir (recursively) when the table is not complete yet, save the
 * cache, solve. Either argument may be NULL. Returns the number of known
 * codes (0..256); 256 means the table is complete. */
int sp_delta_init(const char *data_dir, const char *library_dir);

/* Learn from one more preset (path of its .sti; the .stw is found next to
 * it). Used for presets loaded from outside the library (third-party .stip).
 * Returns 1 when the preset added equations, 0 otherwise. Call
 * sp_delta_commit() afterwards to save and re-solve. */
int sp_delta_learn_preset(const char *sti_path, const char *key);
/* Save the cache (when changed) and solve again. Returns known codes. */
int sp_delta_commit(void);

/* 256 entries indexed by the code byte; unknown entries hold 0. NULL when no
 * code at all is known. */
const int16_t *sp_delta_table(void);
/* 1 when delta[code] is known. */
int sp_delta_known(uint8_t code);
/* 1 when every code of the buffer is known (decode allowed), else 0. */
int sp_delta_codes_ok(const uint8_t *codes, size_t n);
/* Short status line for the display, e.g. "codec table: 256/256 codes". */
const char *sp_delta_status(void);

/* Release the module memory. */
void sp_delta_shutdown(void);

#endif
