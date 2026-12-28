/* host_reng.c - PC test of the region engine (src_fmt/fmt_engine.c).
 *   host_reng unit <empty dir>                      synthetic WAV + SFZ, checked behaviour
 *   host_reng play <file.sfz|.sf2> <out.wav> [preset] [key...]
 *       renders a fixed phrase (or the given keys, 1 s each) to a WAV file
 *   host_reng sweep <file.sf2 | dir>   every preset / .sfz: short phrase, health checks
 *       REL=1: list the voices still sounding; STRM=1: also render with disk
 *       streaming (head of 1 chunk) and compare with the RAM render (bit exact)
 * Build: gcc -std=gnu99 -O2 -Wall -Wextra -Isrc_fmt tests_pub/host_reng.c src_fmt/fmt_*.c -lm */
#include "fmt_engine.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define SR 44100

static void put32le(FILE *f, uint32_t v) { fputc(v & 255, f); fputc(v >> 8 & 255, f); fputc(v >> 16 & 255, f); fputc(v >> 24 & 255, f); }
static void put16le(FILE *f, unsigned v) { fputc(v & 255, f); fputc(v >> 8 & 255, f); }

/* float WAV, mono: sine of 'hz' (or DC when hz = 0) at level 'a', n frames,
 * optional smpl loop [ls, le] inclusive */
static void sine_wav(const char *path, double hz, double a, int n, int ls, int le)
{
    FILE *f = fopen(path, "wb");
    int k, smpl = ls >= 0 ? 68 : 0;
    fwrite("RIFF", 1, 4, f); put32le(f, (uint32_t)(4 + 24 + 8 + n * 4 + smpl));
    fwrite("WAVEfmt ", 1, 8, f); put32le(f, 16);
    put16le(f, 3); put16le(f, 1); put32le(f, SR); put32le(f, SR * 4); put16le(f, 4); put16le(f, 32);
    if (ls >= 0) {
        fwrite("smpl", 1, 4, f); put32le(f, 60);
        put32le(f, 0); put32le(f, 0); put32le(f, 22675); put32le(f, 60); put32le(f, 0);
        put32le(f, 0); put32le(f, 0); put32le(f, 1); put32le(f, 0);
        put32le(f, 0); put32le(f, 0); put32le(f, (uint32_t)ls); put32le(f, (uint32_t)le); put32le(f, 0); put32le(f, 0);
    }
    fwrite("data", 1, 4, f); put32le(f, (uint32_t)(n * 4));
    for (k = 0; k < n; k++) {
        union { float f; uint32_t u; } u;
        u.f = (float)(hz > 0 ? a * sin(2 * M_PI * hz * k / SR) : a);
        put32le(f, u.u);
    }
    fclose(f);
}

static void write_text(const char *path, const char *t)
{
    FILE *f = fopen(path, "wb");
    fputs(t, f);
    fclose(f);
}

static float L[SR * 4], R[SR * 4];

static void run(fmt_engine_t *e, int from, int n)
{
    fmt_engine_render(e, L + from, R + from, n);
}

static double rms(const float *x, int n)
{
    double s = 0;
    int k;
    for (k = 0; k < n; k++) s += (double)x[k] * x[k];
    return n ? sqrt(s / n) : 0;
}

/* frequency from rising zero crossings */
static double freq(const float *x, int n)
{
    int k, first = -1, last = -1, cnt = 0;
    for (k = 1; k < n; k++)
        if (x[k - 1] < 0 && x[k] >= 0) {
            if (first < 0) first = k; else cnt++;
            last = k;
        }
    return cnt > 0 ? (double)cnt * SR / (last - first) : 0;
}

static fmt_engine_t *load(fmt_inst_t *in, const char *path)
{
    fmt_engine_t *e = fmt_engine_create(SR, 32);
    char rep[256];
    fmt_inst_free(in);
    if (fmt_sfz_load(in, path)) { printf("load failed %s\n", path); fails++; }
    if (fmt_engine_load(e, in, 0, rep, sizeof rep)) { printf("engine load failed %s\n", rep); fails++; }
    memset(L, 0, sizeof L); memset(R, 0, sizeof R);
    return e;
}

/* RAM budget that forces streaming with a head of 'chunks' chunks */
static size_t strm_budget(const fmt_inst_t *in, int voices, int chunks)
{
    size_t per = 0;
    int k, j;
    for (k = 0; k < in->nsmp; k++) {
        if (in->smp[k].status != FMT_SMP_OK) continue;
        for (j = 0; j < in->nrg; j++) if (in->rg[j].sample == k) break;
        if (j < in->nrg) per += (size_t)in->smp[k].ch * sizeof(float);
    }
    return (size_t)voices * FMT_STRM_SLOTS * FMT_STRM_CHUNK * 2 * sizeof(float) + per * FMT_STRM_CHUNK * (size_t)chunks;
}

typedef struct { int at, key, on; } ev_t;

/* renders the events in blocks of 'blk' frames; stream: call fmt_engine_stream
 * every 'every' blocks (0 = never) */
static void render_ev(fmt_engine_t *e, const ev_t *ev, int nev, float *l, float *r, int n, int blk, int every)
{
    int at = 0, k = 0, b = 0;
    while (at < n) {
        int m = n - at > blk ? blk : n - at;
        while (k < nev && ev[k].at <= at) {
            if (ev[k].on) fmt_engine_note_on(e, 1, ev[k].key, 100); else fmt_engine_note_off(e, 1, ev[k].key);
            k++;
        }
        if (every && b % every == 0) fmt_engine_stream(e);
        fmt_engine_render(e, l + at, r + at, m);
        at += m; b++;
    }
}

static void strm_unit(const char *dir, fmt_inst_t *in)
{
    static float l1[SR * 4], r1[SR * 4], l2[SR * 4], r2[SR * 4];
    static const ev_t ev[] = {
        { 0, 60, 1 }, { 1000, 62, 1 }, { 2000, 64, 1 }, { 3000, 65, 1 }, { 4000, 72, 1 },
        { 30000, 66, 1 }, { 60000, 67, 1 }, { 70000, 68, 1 },
        { 115000, 64, 0 }, { 120000, 62, 0 }, { 121000, 60, 0 }, { 125000, 72, 0 }, { 130000, 65, 0 },
        { 150000, 64, 1 }, { 151000, 60, 1 }, { 152000, 62, 1 }, { 153000, 65, 1 } };
    const int nev = (int)(sizeof ev / sizeof ev[0]), n = SR * 4;
    char p[1024];
    fmt_engine_t *a, *b;
    size_t bud;
    int k, diff = 0, rc;
    char rep[256];
    /* 3 s sine, loop on 100 cycles at 2.27 s; 1.5 s ramp */
    snprintf(p, sizeof p, "%s/long.wav", dir); sine_wav(p, 441, 0.5, SR * 3, 100000, 109999);
    snprintf(p, sizeof p, "%s/long2.wav", dir); sine_wav(p, 220.5, 0.4, SR * 3 / 2, -1, -1);
    snprintf(p, sizeof p, "%s/t9.sfz", dir);
    write_text(p, "<region> sample=long.wav key=60 loop_mode=no_loop\n"
                  "<region> sample=long.wav key=62 loop_mode=loop_continuous\n"
                  "<region> sample=long.wav key=64 loop_mode=loop_sustain ampeg_release=0.3\n"
                  "<region> sample=long2.wav key=65 offset=40000\n"
                  "<region> sample=long.wav lokey=66 hikey=72 pitch_keycenter=60 loop_mode=loop_continuous\n");
    fmt_inst_free(in);
    if (fmt_sfz_load(in, p)) { printf("load failed %s\n", p); fails++; return; }
    /* polyphony 2 < notes held at once: stealing changes the stream generation;
     * buffers of 2 voices (512 KB) + heads < 775 KB of samples */
    a = fmt_engine_create(SR, 2); b = fmt_engine_create(SR, 2);
    CHECK(fmt_engine_load(a, in, 0, rep, sizeof rep) == FMT_OK && !fmt_engine_streaming(a));
    bud = strm_budget(in, 2, 1);
    rc = fmt_engine_load(b, in, bud, rep, sizeof rep);
    printf("stream: %s\n", rep);
    CHECK(rc == FMT_OK && fmt_engine_streaming(b));
    memset(l1, 0, sizeof l1); memset(r1, 0, sizeof r1); memset(l2, 0, sizeof l2); memset(r2, 0, sizeof r2);
    render_ev(a, ev, nev, l1, r1, n, 256, 0);
    render_ev(b, ev, nev, l2, r2, n, 256, 1);
    for (k = 0; k < n; k++) if (l1[k] != l2[k] || r1[k] != r2[k]) diff++;
    printf("stream vs RAM: %d frames differ, underruns %lu, rms %.4f\n", diff,
           (unsigned long)fmt_engine_underruns(b), rms(l1, n));
    CHECK(diff == 0 && fmt_engine_underruns(b) == 0 && rms(l1, n) > 0.1);
    /* no stealing: sustain loop held past the loop, released (tail streamed),
     * continuous loop wrapping, offset beyond the head */
    {
        static const ev_t ev2[] = { { 0, 64, 1 }, { 500, 62, 1 }, { 120000, 64, 0 }, { 140000, 62, 0 },
                                    { 141000, 65, 1 }, { 141500, 60, 1 } };
        fmt_engine_t *c = fmt_engine_create(SR, 2), *d = fmt_engine_create(SR, 2);
        int dd = 0;
        CHECK(fmt_engine_load(c, in, 0, rep, sizeof rep) == FMT_OK);
        CHECK(fmt_engine_load(d, in, bud, rep, sizeof rep) == FMT_OK && fmt_engine_streaming(d));
        memset(l1, 0, sizeof l1); memset(r1, 0, sizeof r1); memset(l2, 0, sizeof l2); memset(r2, 0, sizeof r2);
        render_ev(c, ev2, 6, l1, r1, n, 256, 0);
        render_ev(d, ev2, 6, l2, r2, n, 256, 1);
        for (k = 0; k < n; k++) if (l1[k] != l2[k] || r1[k] != r2[k]) dd++;
        printf("stream (sustain, loop, offset): %d frames differ, underruns %lu, rms %.4f (before loop %.4f) / tail %.4f\n", dd,
               (unsigned long)fmt_engine_underruns(d), rms(l1 + 110000, 10000), rms(l1 + 50000, 10000), rms(l1 + 121000, 5000));
        CHECK(dd == 0 && fmt_engine_underruns(d) == 0 && rms(l1 + 110000, 10000) > 0.95 * rms(l1 + 50000, 10000) && rms(l1 + 121000, 5000) > 0.05);
        fmt_engine_destroy(c); fmt_engine_destroy(d);
    }
    /* starved stream (never called): silence after the head, counted, no crash */
    fmt_engine_destroy(b);
    b = fmt_engine_create(SR, 2);
    CHECK(fmt_engine_load(b, in, bud, rep, sizeof rep) == FMT_OK);
    memset(l2, 0, sizeof l2); memset(r2, 0, sizeof r2);
    render_ev(b, ev, nev, l2, r2, n, 256, 0);
    printf("starved: underruns %lu, rms %.4f\n", (unsigned long)fmt_engine_underruns(b), rms(l2, n));
    CHECK(fmt_engine_underruns(b) > 0 && rms(l2, n) < rms(l1, n));
    /* budget below the stream buffers: refused */
    fmt_engine_destroy(b);
    b = fmt_engine_create(SR, 2);
    CHECK(fmt_engine_load(b, in, bud / 4, rep, sizeof rep) == FMT_ERR_MEM);
    fmt_engine_destroy(a); fmt_engine_destroy(b);
}

static int unit(const char *dir)
{
    char p[1024], s[2048];
    fmt_inst_t in;
    fmt_engine_t *e;
    double a, b, f;
    fmt_inst_init(&in);

    snprintf(p, sizeof p, "%s/s440.wav", dir); sine_wav(p, 440, 0.5, SR, -1, -1);
    snprintf(p, sizeof p, "%s/s220.wav", dir); sine_wav(p, 220, 0.5, SR, -1, -1);
    snprintf(p, sizeof p, "%s/dc.wav", dir); sine_wav(p, 0, 0.5, 4410, -1, -1);
    /* 441 Hz: 100 frames per cycle, loop on whole cycles */
    snprintf(p, sizeof p, "%s/loop.wav", dir); sine_wav(p, 441, 0.5, 4410, 2000, 2999);

    /* 1. pitch: keycenter 69, key 81 -> 880 Hz; tune +1200 -> 880 at key 69 */
    snprintf(s, sizeof s, "<region> sample=s440.wav pitch_keycenter=69 lokey=60 hikey=90\n"
                          "<region> sample=s440.wav pitch_keycenter=69 tune=1200 key=50\n");
    snprintf(p, sizeof p, "%s/t1.sfz", dir); write_text(p, s);
    e = load(&in, p);
    fmt_engine_note_on(e, 1, 81, 127); run(e, 0, 22050);
    f = freq(L + 1000, 20000);
    printf("pitch key 81: %.2f Hz\n", f); CHECK(fabs(f - 880) < 0.5);
    fmt_engine_all_off(e, 1); memset(L, 0, sizeof L);
    fmt_engine_note_on(e, 1, 50, 127); run(e, 0, 22050);
    f = freq(L + 1000, 20000); CHECK(fabs(f - 880) < 0.5);
    /* bend +8191 -> +2 semitones */
    fmt_engine_all_off(e, 1); memset(L, 0, sizeof L);
    fmt_engine_bend(e, 1, 8191);
    fmt_engine_note_on(e, 1, 69, 127); run(e, 0, 22050);
    f = freq(L + 1000, 20000); printf("bend: %.2f Hz\n", f); CHECK(fabs(f - 440 * pow(2, 2.0 / 12)) < 0.6);
    fmt_engine_destroy(e);

    /* 2. velocity: (vel/127)^2; centre pan -3 dB; amp_veltrack=0 -> flat */
    snprintf(s, sizeof s, "<region> sample=dc.wav key=60\n<region> sample=dc.wav key=61 amp_veltrack=0 pan=-100\n");
    snprintf(p, sizeof p, "%s/t2.sfz", dir); write_text(p, s);
    e = load(&in, p);
    fmt_engine_note_on(e, 1, 60, 127); run(e, 0, 2000); a = L[1500];
    fmt_engine_all_off(e, 1); memset(L, 0, sizeof L);
    fmt_engine_note_on(e, 1, 60, 64); run(e, 0, 2000); b = L[1500];
    printf("vel: %.5f %.5f ratio %.5f\n", a, b, b / a);
    CHECK(fabs(a - 0.5 * 0.70710678) < 1e-4);
    CHECK(fabs(b / a - (64.0 / 127) * (64.0 / 127)) < 1e-4);
    fmt_engine_all_off(e, 1); memset(L, 0, sizeof L); memset(R, 0, sizeof R);
    fmt_engine_note_on(e, 1, 61, 20); run(e, 0, 2000);
    CHECK(fabs(L[1500] - 0.5) < 1e-4 && fabs(R[1500]) < 1e-6);
    fmt_engine_destroy(e);

    /* 3. envelope: attack 0.1 s linear, release 0.2 s (-96 dB) */
    snprintf(s, sizeof s, "<region> sample=loop.wav ampeg_attack=0.1 ampeg_release=0.2\n");
    snprintf(p, sizeof p, "%s/t3.sfz", dir); write_text(p, s);
    e = load(&in, p);
    fmt_engine_note_on(e, 1, 60, 127); run(e, 0, SR);
    a = rms(L + 2205 - 100, 200); b = rms(L + 22050, 4410);
    printf("attack mid / full: %.4f\n", a / b); CHECK(fabs(a / b - 0.5) < 0.03);
    /* 4. loop: the 4410-frame sample still plays after 1 s */
    CHECK(rms(L + SR - 4410, 4410) > 0.2);
    fmt_engine_note_off(e, 1, 60); run(e, SR, SR);
    a = rms(L + SR + (int)(0.1 * SR) - 441, 882);
    printf("release at 0.1 s: %.2f dB\n", 20 * log10(a / b)); CHECK(fabs(20 * log10(a / b) + 48) < 1.5);
    CHECK(fmt_engine_active(e) == 0);
    fmt_engine_destroy(e);

    /* 5. round robin + 6. off_by choke + 7. release trigger + 8. one_shot + 9. keyswitch */
    snprintf(s, sizeof s,
             "<group> key=60 seq_length=2\n"
             "<region> sample=s440.wav seq_position=1\n"
             "<region> sample=s220.wav seq_position=2\n"
             "<group> group=1 off_by=1\n"
             "<region> sample=s440.wav key=62\n"
             "<region> sample=s220.wav key=63\n"
             "<group> key=64\n"
             "<region> sample=dc.wav trigger=release\n"
             "<region> sample=s440.wav loop_mode=one_shot key=65 ampeg_release=0.01\n"
             "<group> lokey=70 hikey=80 sw_lokey=36 sw_hikey=37 sw_default=36\n"
             "<region> sample=s440.wav sw_last=36\n"
             "<region> sample=s220.wav sw_last=37\n");
    snprintf(p, sizeof p, "%s/t5.sfz", dir); write_text(p, s);
    e = load(&in, p);
    fmt_engine_note_on(e, 1, 60, 127); run(e, 0, 8820); a = freq(L + 500, 8000);
    fmt_engine_all_off(e, 1); memset(L, 0, sizeof L);
    fmt_engine_note_on(e, 1, 60, 127); run(e, 0, 8820); b = freq(L + 500, 8000);
    printf("round robin: %.1f %.1f\n", a, b); CHECK(fabs(a - 440) < 1 && fabs(b - 220) < 1);
    fmt_engine_all_off(e, 1); memset(L, 0, sizeof L);
    fmt_engine_note_on(e, 1, 62, 127); run(e, 0, 4410);
    fmt_engine_note_on(e, 1, 63, 127); run(e, 4410, 8820);
    printf("choke: voices %d, f %.1f\n", fmt_engine_active(e), freq(L + 4410 + 1000, 8000));
    CHECK(fmt_engine_active(e) == 1 && fabs(freq(L + 4410 + 1000, 8000) - 220) < 1);
    fmt_engine_all_off(e, 1); memset(L, 0, sizeof L);
    fmt_engine_note_on(e, 1, 64, 127); run(e, 0, 4410);
    CHECK(fmt_engine_active(e) == 0 && rms(L, 4410) == 0);
    fmt_engine_note_off(e, 1, 64); run(e, 4410, 1000);
    CHECK(fmt_engine_active(e) == 1 && L[4410 + 500] > 0.3);
    fmt_engine_all_off(e, 1); memset(L, 0, sizeof L);
    fmt_engine_note_on(e, 1, 65, 127); run(e, 0, 441); fmt_engine_note_off(e, 1, 65); run(e, 441, 22050);
    CHECK(rms(L + 20000, 2000) > 0.2);
    fmt_engine_all_off(e, 1); memset(L, 0, sizeof L);
    fmt_engine_note_on(e, 1, 72, 127); run(e, 0, 8820); a = freq(L + 500, 8000);
    fmt_engine_all_off(e, 1); memset(L, 0, sizeof L);
    fmt_engine_note_on(e, 1, 37, 127); fmt_engine_note_off(e, 1, 37);
    fmt_engine_note_on(e, 1, 72, 127); run(e, 0, 8820); b = freq(L + 500, 8000);
    printf("keyswitch: %.1f %.1f\n", a, b); CHECK(fabs(a - 880) < 1 && fabs(b - 440) < 1);
    /* sustain pedal */
    fmt_engine_all_off(e, 1); memset(L, 0, sizeof L);
    fmt_engine_cc(e, 1, 64, 127);
    fmt_engine_note_on(e, 1, 60, 127); fmt_engine_note_off(e, 1, 60); run(e, 0, 22050);
    CHECK(fmt_engine_active(e) == 1);
    fmt_engine_cc(e, 1, 64, 0); run(e, 22050, 4410);
    CHECK(fmt_engine_active(e) == 0);
    fmt_engine_destroy(e);

    strm_unit(dir, &in);

    fmt_inst_free(&in);
    printf(fails ? "FAILED (%d)\n" : "PASSED\n", fails);
    return fails != 0;
}

/* ---- play ---- */

static void wav16(const char *path, const float *l, const float *r, int n)
{
    FILE *f = fopen(path, "wb");
    int k;
    if (!f) { printf("cannot write %s\n", path); return; }
    fwrite("RIFF", 1, 4, f); put32le(f, (uint32_t)(36 + n * 4));
    fwrite("WAVEfmt ", 1, 8, f); put32le(f, 16);
    put16le(f, 1); put16le(f, 2); put32le(f, SR); put32le(f, SR * 4); put16le(f, 4); put16le(f, 16);
    fwrite("data", 1, 4, f); put32le(f, (uint32_t)(n * 4));
    for (k = 0; k < n; k++) {
        long a = lrintf(l[k] * 32767), b = lrintf(r[k] * 32767);
        put16le(f, (unsigned)(a > 32767 ? 32767 : a < -32768 ? -32768 : a) & 0xffff);
        put16le(f, (unsigned)(b > 32767 ? 32767 : b < -32768 ? -32768 : b) & 0xffff);
    }
    fclose(f);
}

static int play(int argc, char **argv)
{
    static float ol[SR * 60], orr[SR * 60];
    fmt_inst_t in;
    fmt_engine_t *e = fmt_engine_create(SR, 64);
    char rep[256];
    size_t n = strlen(argv[2]);
    int preset = argc > 4 ? atoi(argv[4]) : 0, k, at = 0, keys[64], nk = 0, rc;
    float peak = 0;
    fmt_inst_init(&in);
    rc = n > 4 && (!strcmp(argv[2] + n - 4, ".sf2") || !strcmp(argv[2] + n - 4, ".SF2"))
             ? fmt_sf2_load(&in, argv[2], preset) : fmt_sfz_load(&in, argv[2]);
    if (rc) { printf("load error %d\n", rc); return 1; }
    rc = fmt_engine_load(e, &in, (size_t)1 << 30, rep, sizeof rep);
    printf("%s: %d regions, %s (rc %d)\n", in.name, in.nrg, rep, rc);
    for (k = 5; k < argc && nk < 50; k++) keys[nk++] = atoi(argv[k]);
    if (!nk) { static const int ph[] = { 48, 60, 64, 67, 72, 36 }; for (k = 0; k < 6; k++) keys[nk++] = ph[k]; }
    for (k = 0; k < nk && at + SR <= SR * 58; k++) {   /* each key 0.8 s on, 0.2 s off, vel 100 */
        fmt_engine_note_on(e, 1, keys[k], 100);
        fmt_engine_render(e, ol + at, orr + at, SR * 8 / 10); at += SR * 8 / 10;
        fmt_engine_note_off(e, 1, keys[k]);
        fmt_engine_render(e, ol + at, orr + at, SR * 2 / 10); at += SR * 2 / 10;
    }
    fmt_engine_render(e, ol + at, orr + at, SR); at += SR;
    for (k = 0; k < at; k++) { float a = fabsf(ol[k]) > fabsf(orr[k]) ? fabsf(ol[k]) : fabsf(orr[k]); if (a > peak) peak = a; }
    printf("frames %d, rms %.4f %.4f, peak %.4f, voices left %d\n", at, rms(ol, at), rms(orr, at), peak, fmt_engine_active(e));
    wav16(argv[3], ol, orr, at);
    fmt_engine_destroy(e);
    fmt_inst_free(&in);
    return 0;
}

/* ---- sweep: every SF2 preset / every .sfz, short phrase, health checks ---- */

static long sw_n, sw_silent, sw_bad, sw_loud, sw_left, sw_err, sw_strm, sw_strm_on, sw_strm_bad;

static void sweep_one(fmt_inst_t *in, const char *label)
{
    static float ol[SR * 3], orr[SR * 3];
    static const int keys[3] = { 36, 60, 84 };
    fmt_engine_t *e = fmt_engine_create(SR, 64);
    char rep[256];
    int k, at = 0, nan = 0;
    float peak = 0;
    double ms;
    sw_n++;
    if (fmt_engine_load(e, in, (size_t)1 << 30, rep, sizeof rep)) { sw_err++; printf("ERR %s: %s\n", label, rep); fmt_engine_destroy(e); return; }
    memset(ol, 0, sizeof ol); memset(orr, 0, sizeof orr);
    for (k = 0; k < 3; k++) {
        fmt_engine_note_on(e, 1, keys[k], 100);
        fmt_engine_render(e, ol + at, orr + at, SR / 2); at += SR / 2;
        fmt_engine_note_off(e, 1, keys[k]);
    }
    fmt_engine_render(e, ol + at, orr + at, SR * 3 / 2); at += SR * 3 / 2;
    for (k = 0; k < at; k++) {
        float a = fabsf(ol[k]) > fabsf(orr[k]) ? fabsf(ol[k]) : fabsf(orr[k]);
        if (!(a == a) || a > 1e6f) nan = 1; else if (a > peak) peak = a;
    }
    ms = rms(ol, at) + rms(orr, at);
    if (nan) { sw_bad++; printf("NAN %s\n", label); }
    else if (ms == 0) { sw_silent++; printf("SILENT %s (%s)\n", label, rep); }
    else if (peak > 4) { sw_loud++; printf("LOUD %s peak %.2f\n", label, peak); }
    if (getenv("STRM")) {
        static float sl[SR * 3], sr[SR * 3], ql[SR * 3], qr[SR * 3];
        static const ev_t ev[] = { { 0, 36, 1 }, { SR / 2, 36, 0 }, { SR / 2, 60, 1 }, { SR, 60, 0 },
                                   { SR, 84, 1 }, { SR * 3 / 2, 84, 0 } };
        fmt_engine_t *a = fmt_engine_create(SR, 4), *b = fmt_engine_create(SR, 4); /* small slot pool so most instruments stream */
        char r2[256];
        int d = 0;
        if (!fmt_engine_load(a, in, 0, rep, sizeof rep) && !fmt_engine_load(b, in, strm_budget(in, 4, 1), r2, sizeof r2)) {
            memset(sl, 0, sizeof sl); memset(sr, 0, sizeof sr); memset(ql, 0, sizeof ql); memset(qr, 0, sizeof qr);
            render_ev(a, ev, 6, sl, sr, SR * 3, 256, 0);
            render_ev(b, ev, 6, ql, qr, SR * 3, 256, 1);
            for (k = 0; k < SR * 3; k++) if (sl[k] != ql[k] || sr[k] != qr[k]) d++;
            sw_strm++;
            if (fmt_engine_streaming(b)) sw_strm_on++;
            if (d || fmt_engine_underruns(b)) {
                sw_strm_bad++;
                printf("STRM %s: %d frames differ, underruns %lu (%s)\n", label, d, (unsigned long)fmt_engine_underruns(b), r2);
            }
        } else { sw_strm_bad++; printf("STRM %s: load failed (%s)\n", label, r2); }
        fmt_engine_destroy(a); fmt_engine_destroy(b);
    }
    if (fmt_engine_active(e)) {
        float mr = 0;
        for (k = 0; k < in->nrg; k++) if (in->rg[k].eg[0].release > mr) mr = in->rg[k].eg[0].release;
        sw_left++;
        if (getenv("REL")) printf("LEFT %s max release %.2f s, voices %d\n", label, mr, fmt_engine_active(e));
    }
    fmt_engine_destroy(e);
}

static void sweep_summary(void)
{
    printf("sweep: %ld instruments, %ld silent, %ld nan, %ld peak>4, %ld still sounding after 1.5 s, %ld load errors\n",
           sw_n, sw_silent, sw_bad, sw_loud, sw_left, sw_err);
    if (sw_strm) printf("stream: %ld compared, %ld streaming, %ld differ / underrun / failed\n", sw_strm, sw_strm_on, sw_strm_bad);
}

#include <dirent.h>
#include <sys/stat.h>
static void sweep_dir(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *de;
    if (!d) return;
    while ((de = readdir(d)) != NULL) {
        char p[2048];
        struct stat st;
        size_t n = strlen(de->d_name);
        if (de->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", dir, de->d_name);
        if (stat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) sweep_dir(p);
        else if (n > 4 && (!strcmp(de->d_name + n - 4, ".sfz") || !strcmp(de->d_name + n - 4, ".SFZ"))) {
            fmt_inst_t in;
            fmt_inst_init(&in);
            if (fmt_sfz_load(&in, p) == FMT_OK) sweep_one(&in, p); else { sw_err++; printf("ERR load %s\n", p); }
            fmt_inst_free(&in);
        }
    }
    closedir(d);
}

static int sweep(const char *path)
{
    size_t n = strlen(path);
    if (n > 4 && (!strcmp(path + n - 4, ".sf2") || !strcmp(path + n - 4, ".SF2"))) {
        fmt_sf2_preset_t *ps;
        int np, k;
        if (fmt_sf2_presets(path, &ps, &np)) { printf("presets error\n"); return 1; }
        for (k = 0; k < np; k++) {
            fmt_inst_t in;
            char lab[64];
            fmt_inst_init(&in);
            snprintf(lab, sizeof lab, "%03d:%03d %s", ps[k].bank, ps[k].program, ps[k].name);
            if (fmt_sf2_load(&in, path, ps[k].index) == FMT_OK) sweep_one(&in, lab); else { sw_err++; printf("ERR load %s\n", lab); }
            fmt_inst_free(&in);
        }
        free(ps);
    } else sweep_dir(path);
    sweep_summary();
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 3 && !strcmp(argv[1], "sweep")) return sweep(argv[2]);
    if (argc >= 3 && !strcmp(argv[1], "unit")) return unit(argv[2]);
    if (argc >= 4 && !strcmp(argv[1], "play")) return play(argc, argv);
    printf("usage: host_reng unit <dir> | play <file.sfz|.sf2> <out.wav> [preset] [key...]\n");
    return 2;
}
