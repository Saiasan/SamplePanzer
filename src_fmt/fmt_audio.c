/* fmt_audio.c - WAV and AIFF/AIFC headers and sample decoding, plus the
 * SF2 smpl/sm24 decoding (see fmt_region.h). Written from the public RIFF
 * WAVE and Apple AIFF/AIFF-C descriptions. */
#define _FILE_OFFSET_BITS 64
#include "fmt_region.h"
#include "ui_finite.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#ifdef _WIN32
#define fmt_seek(f, o) _fseeki64((f), (__int64)(o), SEEK_SET)
#else
#define fmt_seek(f, o) fseeko((f), (off_t)(o), SEEK_SET)
#endif

static uint32_t le32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const unsigned char *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t be32(const unsigned char *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint16_t be16(const unsigned char *p) { return (uint16_t)(p[0] << 8 | p[1]); }

/* IEEE 754 80-bit extended (AIFF sample rate) */
static double ext80(const unsigned char *p)
{
    int e = ((p[0] & 0x7f) << 8 | p[1]) - 16383 - 63;
    uint64_t m = 0;
    int k;
    for (k = 0; k < 8; k++) m = m << 8 | p[2 + k];
    return (p[0] & 0x80 ? -1.0 : 1.0) * ldexp((double)m, e);
}

static int enc_bytes(int enc)
{
    switch (enc) {
    case FMT_ENC_U8: case FMT_ENC_S8: return 1;
    case FMT_ENC_S16LE: case FMT_ENC_S16BE: case FMT_ENC_SF2: return 2;
    case FMT_ENC_S24LE: case FMT_ENC_S24BE: return 3;
    case FMT_ENC_S32LE: case FMT_ENC_S32BE: case FMT_ENC_F32LE: case FMT_ENC_F32BE: return 4;
    case FMT_ENC_F64LE: case FMT_ENC_F64BE: return 8;
    }
    return 0;
}

/* chunks of the file at [base, fsize): base = 0, or the position of an audio
 * file inside a container (s->base); offsets stored are absolute */
static int wav_header(fmt_sample_t *s, FILE *f, uint64_t base, uint64_t fsize)
{
    unsigned char h[64];
    uint64_t pos = base + 12, data_size = 0;
    int tag = 0, bits = 0, have_fmt = 0, have_data = 0;
    while (pos + 8 <= fsize) {
        uint32_t sz;
        if (fmt_seek(f, pos) || fread(h, 1, 8, f) != 8) break;
        sz = le32(h + 4);
        if (!memcmp(h, "fmt ", 4) && sz >= 16) {
            size_t want = sz < 40 ? sz : 40;
            if (fread(h, 1, want, f) != want) return -1;
            tag = le16(h);
            s->ch = le16(h + 2);
            s->rate = le32(h + 4);
            bits = le16(h + 14);
            if (tag == 0xfffe && want >= 26) tag = le16(h + 24);  /* WAVE_FORMAT_EXTENSIBLE: sub-format */
            have_fmt = 1;
        } else if (!memcmp(h, "data", 4)) {
            s->data_off = pos + 8;
            data_size = sz;
            if (s->data_off + data_size > fsize) data_size = fsize - s->data_off;  /* truncated file */
            have_data = 1;
        } else if (!memcmp(h, "smpl", 4) && sz >= 36) {
            if (fread(h, 1, 60, f) >= 36) {
                uint32_t nl = le32(h + 28);
                s->root = (int)le32(h + 12) & 0x7f;
                if (nl >= 1 && sz >= 60) {
                    s->loop_start = le32(h + 36 + 8);
                    s->loop_end = (int64_t)le32(h + 36 + 12) + 1;   /* smpl end is inclusive */
                }
            }
        }
        pos += 8 + (uint64_t)sz + (sz & 1);
    }
    if (!have_fmt || !have_data || s->ch < 1 || s->ch > 2 || !s->rate) return -1;
    if (tag == 1) {
        s->enc = bits == 8 ? FMT_ENC_U8 : bits == 16 ? FMT_ENC_S16LE : bits == 24 ? FMT_ENC_S24LE :
                 bits == 32 ? FMT_ENC_S32LE : FMT_ENC_NONE;
    } else if (tag == 3) {
        s->enc = bits == 32 ? FMT_ENC_F32LE : bits == 64 ? FMT_ENC_F64LE : FMT_ENC_NONE;
    }
    if (s->enc == FMT_ENC_NONE) return -1;
    s->frames = (uint32_t)(data_size / (uint64_t)(enc_bytes(s->enc) * s->ch));
    return 0;
}

static int aiff_header(fmt_sample_t *s, FILE *f, uint64_t base, uint64_t fsize, int aifc)
{
    unsigned char h[64];
    uint64_t pos = base + 12;
    int bits = 0, have_comm = 0, have_ssnd = 0, nmark = 0, k;
    int loop_mode = 0, loop_b = -1, loop_e = -1;
    struct { int id; uint32_t pos; } mark[64];
    uint32_t comp = 0x4e4f4e45; /* NONE */
    while (pos + 8 <= fsize) {
        uint32_t sz;
        if (fmt_seek(f, pos) || fread(h, 1, 8, f) != 8) break;
        sz = be32(h + 4);
        if (!memcmp(h, "COMM", 4) && sz >= 18) {
            if (fread(h, 1, sz < 22 ? sz : 22, f) < 18) return -1;
            s->ch = be16(h);
            s->frames = be32(h + 2);
            bits = be16(h + 6);
            s->rate = (uint32_t)(ext80(h + 8) + 0.5);
            if (aifc && sz >= 22) comp = be32(h + 18);
            have_comm = 1;
        } else if (!memcmp(h, "SSND", 4) && sz >= 8) {
            if (fread(h, 1, 8, f) != 8) return -1;
            s->data_off = pos + 16 + be32(h);
            have_ssnd = 1;
        } else if (!memcmp(h, "MARK", 4) && sz >= 2) {
            unsigned char *buf = malloc(sz);
            if (buf && fread(buf, 1, sz, f) == sz) {
                int n = be16(buf);
                uint32_t q = 2;
                for (k = 0; k < n && q + 7 <= sz && nmark < 64; k++) {
                    mark[nmark].id = be16(buf + q);
                    mark[nmark].pos = be32(buf + q + 2);
                    nmark++;
                    q += 6;
                    if (q < sz) {   /* pstring: count byte + text, padded to an even length */
                        uint32_t len = 1u + buf[q];
                        q += len + (len & 1u);
                    }
                }
            }
            free(buf);
        } else if (!memcmp(h, "INST", 4) && sz >= 20) {
            if (fread(h, 1, 20, f) == 20) {
                s->root = h[0] & 0x7f;
                loop_mode = be16(h + 8);
                loop_b = be16(h + 10);
                loop_e = be16(h + 12);
            }
        }
        pos += 8 + (uint64_t)sz + (sz & 1);
    }
    if (!have_comm || !have_ssnd || s->ch < 1 || s->ch > 2 || !s->rate) return -1;
    if (comp == 0x4e4f4e45 || comp == 0x74776f73 /* twos */) {
        s->enc = bits <= 8 ? FMT_ENC_S8 : bits <= 16 ? FMT_ENC_S16BE : bits <= 24 ? FMT_ENC_S24BE :
                 bits <= 32 ? FMT_ENC_S32BE : FMT_ENC_NONE;
    } else if (comp == 0x736f7774 /* sowt */) {
        s->enc = bits <= 16 ? FMT_ENC_S16LE : bits <= 24 ? FMT_ENC_S24LE : bits <= 32 ? FMT_ENC_S32LE : FMT_ENC_NONE;
    } else if (comp == 0x666c3332 || comp == 0x464c3332) {   /* fl32 / FL32 */
        s->enc = FMT_ENC_F32BE;
    } else if (comp == 0x666c3634 || comp == 0x464c3634) {   /* fl64 / FL64 */
        s->enc = FMT_ENC_F64BE;
    }
    if (s->enc == FMT_ENC_NONE || s->data_off >= fsize) return -1;
    if (s->data_off + (uint64_t)s->frames * (uint64_t)(enc_bytes(s->enc) * s->ch) > fsize)
        s->frames = (uint32_t)((fsize - s->data_off) / (uint64_t)(enc_bytes(s->enc) * s->ch));
    if (loop_mode != 0) {   /* sustain loop: markers bound [begin, end) */
        int64_t b = -1, e = -1;
        for (k = 0; k < nmark; k++) {
            if (mark[k].id == loop_b) b = mark[k].pos;
            if (mark[k].id == loop_e) e = mark[k].pos;
        }
        if (b >= 0 && e > b) { s->loop_start = b; s->loop_end = e; }
    }
    return 0;
}

int fmt_sample_open(fmt_sample_t *s)
{
    unsigned char h[12];
    FILE *f;
    uint64_t fsize;
    int r = -1;
    s->enc = FMT_ENC_NONE;
    s->loop_start = s->loop_end = -1;
    s->root = -1;
    s->frames = 0;
    if (!s->path || (f = fmt_fopen(s->path)) == NULL) {
        s->status = FMT_SMP_MISSING;
        return FMT_ERR_OPEN;
    }
#ifdef _WIN32
    _fseeki64(f, 0, SEEK_END);
    fsize = (uint64_t)_ftelli64(f);
#else
    fseeko(f, 0, SEEK_END);
    fsize = (uint64_t)ftello(f);
#endif
    if (s->size) {   /* audio file inside a container (ST3 .pak) */
        if (s->base + s->size > fsize || s->size < 12) fsize = 0;
        else fsize = s->base + s->size;
    }
    if (fsize && fmt_seek(f, s->base) == 0 && fread(h, 1, 12, f) == 12) {
        if (!memcmp(h, "RIFF", 4) && !memcmp(h + 8, "WAVE", 4)) r = wav_header(s, f, s->base, fsize);
        else if (!memcmp(h, "FORM", 4) && !memcmp(h + 8, "AIFF", 4)) r = aiff_header(s, f, s->base, fsize, 0);
        else if (!memcmp(h, "FORM", 4) && !memcmp(h + 8, "AIFC", 4)) r = aiff_header(s, f, s->base, fsize, 1);
    }
    fclose(f);
    if (r == 0 && s->loop_end > (int64_t)s->frames) s->loop_end = s->frames;
    if (r == 0 && (s->loop_start < 0 || s->loop_end <= s->loop_start)) s->loop_start = s->loop_end = -1;
    s->status = r == 0 ? FMT_SMP_OK : FMT_SMP_BAD;
    return r == 0 ? FMT_OK : FMT_ERR_FORMAT;
}

/* float sample of a file: NaN and infinity read as 0 (one of them would stay
 * in every filter and effect after it), absurd levels held to +-1000 */
static float sane(float x)
{
    if (!ui_finite(x)) return 0.0f;
    return x > 1000.0f ? 1000.0f : x < -1000.0f ? -1000.0f : x;
}

static float dec(const unsigned char *p, int enc)
{
    union { uint32_t u; float f; } c;
    union { uint64_t u; double d; } c8;
    int k;
    switch (enc) {
    case FMT_ENC_U8:    return ((int)p[0] - 128) * (1.0f / 128.0f);
    case FMT_ENC_S8:    return (int8_t)p[0] * (1.0f / 128.0f);
    case FMT_ENC_S16LE: return (int16_t)le16(p) * (1.0f / 32768.0f);
    case FMT_ENC_S16BE: return (int16_t)be16(p) * (1.0f / 32768.0f);
    case FMT_ENC_S24LE: return (float)((int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) >> 8) * (1.0f / 8388608.0f);
    case FMT_ENC_S24BE: return (float)((int32_t)((uint32_t)p[2] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[0] << 24) >> 8) * (1.0f / 8388608.0f);
    case FMT_ENC_S32LE: return (float)((int32_t)le32(p) * (1.0 / 2147483648.0));
    case FMT_ENC_S32BE: return (float)((int32_t)be32(p) * (1.0 / 2147483648.0));
    case FMT_ENC_F32LE: c.u = le32(p); return sane(c.f);
    case FMT_ENC_F32BE: c.u = be32(p); return sane(c.f);
    case FMT_ENC_F64LE: c8.u = 0; for (k = 7; k >= 0; k--) c8.u = c8.u << 8 | p[k]; return sane((float)c8.d);
    case FMT_ENC_F64BE: c8.u = 0; for (k = 0; k < 8; k++) c8.u = c8.u << 8 | p[k]; return sane((float)c8.d);
    }
    return 0.0f;
}

int fmt_sample_read(const fmt_sample_t *s, FILE *f, uint32_t first, uint32_t n, float *out)
{
    unsigned char buf[4096], b24[2048];
    int bpf, eb = enc_bytes(s->enc);
    uint32_t done = 0;
    if (s->status != FMT_SMP_OK || !eb || first >= s->frames) return 0;
    if (n > s->frames - first) n = s->frames - first;
    bpf = eb * s->ch;
    while (done < n) {
        uint32_t m = (uint32_t)(sizeof buf / (size_t)bpf), k;
        int c;
        if (m > n - done) m = n - done;
        if (s->enc == FMT_ENC_SF2 && m > sizeof b24) m = sizeof b24;
        if (fmt_seek(f, s->data_off + (uint64_t)(first + done) * (uint64_t)bpf) ||
            fread(buf, (size_t)bpf, m, f) != m)
            break;
        if (s->enc == FMT_ENC_SF2) {
            int has24 = s->data24_off &&
                        !fmt_seek(f, s->data24_off + first + done) && fread(b24, 1, m, f) == m;
            for (k = 0; k < m; k++) {
                int32_t v = (int16_t)le16(buf + 2 * k);
                out[done + k] = has24 ? (float)(v * 256 + b24[k]) * (1.0f / 8388608.0f) : v * (1.0f / 32768.0f);
            }
        } else {
            for (k = 0; k < m; k++)
                for (c = 0; c < s->ch; c++)
                    out[(done + k) * (uint32_t)s->ch + (uint32_t)c] = dec(buf + k * (uint32_t)bpf + (uint32_t)(c * eb), s->enc);
        }
        done += m;
    }
    return (int)done;
}
