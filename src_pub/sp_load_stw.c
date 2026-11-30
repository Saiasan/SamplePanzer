/*
 * sp_load_stw.c - .stw sample data reader and decoder (lot L1).
 *
 * Spec: specs_pub/engine_stw.md 2-7. The .stw is the concatenation of the
 * zone blocks in .sti order; block i starts at the sum of the previous blk.
 *   codec 0: int16 LE, frames*ch interleaved samples.
 *   codec 1: 0x204-byte header (64 u32 positions, 64 int16 L/R state pairs,
 *            pair64), then ch code bytes per frame (low byte = left).
 *            acc (int32 per channel) starts at pair[0]; per frame
 *            acc += delta[code], output = low 16 bits of acc (no saturation).
 * The whole zone is decoded linearly into RAM by the loader thread; the
 * loop restart state (pair64) equals the linear decode at the loop frame,
 * so the player can loop over the decoded buffer directly.
 * A block that uses a code missing from the learned table is muted
 * (zero-filled, SP_ZONE_MUTED).
 */
#include "sp_load_formats.h"
#include "sp_delta.h"

#include <stdio.h>
#include <stdlib.h>

#define D8_HDR 0x204

static int decode_pcm16(sp_zone_t *z, const uint8_t *b, size_t n)
{
    size_t total = (size_t)z->frames * z->ch, avail = n / 2, i;
    if (avail > total)
        avail = total;
    for (i = 0; i < avail; i++)
        z->pcm[i] = sp_les16(b + 2 * i);
    return avail == total ? SP_ZONE_OK : SP_ZONE_NODATA;
}

static int decode_delta8(sp_zone_t *z, const uint8_t *b, size_t n)
{
    const int16_t *tab;
    size_t frames = z->frames, avail, t;
    uint32_t c, C = z->ch;
    int32_t acc[2];
    int ok;

    if (n < D8_HDR)
        return SP_ZONE_NODATA;
    avail = (n - D8_HDR) / C;
    if (avail > frames)
        avail = frames;

    sp_delta_lock();
    tab = sp_delta_table();
    ok = tab && sp_delta_codes_ok(b + D8_HDR, avail * C);
    if (ok) {
        acc[0] = sp_les16(b + 0x100);
        acc[1] = sp_les16(b + 0x102);
        for (t = 0; t < avail; t++)
            for (c = 0; c < C; c++) {
                acc[c] += tab[b[D8_HDR + C * t + c]];
                z->pcm[C * t + c] = (int16_t)(uint16_t)(acc[c] & 0xffff);
            }
    }
    sp_delta_unlock();
    if (!ok)
        return SP_ZONE_MUTED;     /* buffer stays zero-filled */
    return avail == frames ? SP_ZONE_OK : SP_ZONE_NODATA;
}

int sp_load_stw(const char *path, sp_preset_t *p)
{
    FILE *f = fopen(path, "rb");
    uint8_t *blk = NULL;
    size_t cap = 0;
    uint64_t fsize = 0, sum = 0;
    uint32_t i;
    int err = SP_ERR_NONE;

    for (i = 0; i < p->nzone; i++)
        sum += p->zones[i].blk;
    if (f) {
        if (fseek(f, 0, SEEK_END) == 0) {
            long e = ftell(f);
            fsize = e > 0 ? (uint64_t)e : 0;
        }
        if (fsize != sum)
            fprintf(stderr, "[samplepanzer] %s: blocks %llu, file %llu\n", path,
                    (unsigned long long)sum, (unsigned long long)fsize);
    } else {
        err = SP_ERR_NOSTW;
    }

    for (i = 0; i < p->nzone; i++) {
        sp_zone_t *z = &p->zones[i];
        size_t samples, got = 0;

        z->pcm = NULL;
        if ((z->codec != SP_CODEC_PCM16 && z->codec != SP_CODEC_DELTA8) ||
            z->ch < 1 || z->ch > 2) {
            z->status = SP_ZONE_BADFMT;
            continue;
        }
        if (z->frames == 0) {
            z->status = SP_ZONE_NODATA;
            p->nzone_nodata++;
            continue;
        }
        {
            /* frames comes from the .sti: it must fit in the zone block
             * (bounds the allocation, no size_t overflow on 32-bit targets) */
            uint32_t fit = z->codec == SP_CODEC_PCM16 ? z->blk / (2u * z->ch)
                         : z->blk >= D8_HDR ? (z->blk - D8_HDR) / z->ch : 0;
            if (z->frames > fit) {
                z->status = SP_ZONE_BADFMT;
                continue;
            }
        }
        samples = (size_t)z->frames * z->ch;
        z->pcm = calloc(samples, sizeof *z->pcm);
        if (!z->pcm) {
            err = SP_ERR_NOMEM;
            break;
        }
        p->pcm_bytes += samples * sizeof *z->pcm;
        if (!f) {
            z->status = SP_ZONE_NODATA;
            p->nzone_nodata++;
            continue;
        }
        if (z->blk > cap) {
            uint8_t *nb = realloc(blk, z->blk);
            if (!nb) {
                err = SP_ERR_NOMEM;
                break;
            }
            blk = nb;
            cap = z->blk;
        }
        if (z->stw_offset < fsize && fseek(f, (long)z->stw_offset, SEEK_SET) == 0)
            got = fread(blk, 1, z->blk, f);
        z->status = z->codec == SP_CODEC_PCM16 ? decode_pcm16(z, blk, got)
                                               : decode_delta8(z, blk, got);
        if (z->status == SP_ZONE_MUTED)
            p->nzone_muted++;
        else if (z->status == SP_ZONE_NODATA)
            p->nzone_nodata++;
    }
    free(blk);
    if (f)
        fclose(f);
    return err;
}
