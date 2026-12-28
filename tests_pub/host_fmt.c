/* host_fmt.c - PC test of the SF2 / SFZ readers (src_fmt/).
 *   host_fmt unit <empty dir>     synthetic WAV/AIFF/SFZ files, checked values
 *   host_fmt sfz <file or dir>    reads every .sfz (read only), summary
 *   host_fmt sf2 <file.sf2>       reads every preset, summary
 *   host_fmt dump <file.sfz|.sf2> [preset]   regions of one instrument
 * Build: gcc -std=gnu99 -O1 -Wall -Wextra -Isrc_fmt tests_pub/host_fmt.c src_fmt/fmt_*.c -lm */
#include "fmt_region.h"

#include <dirent.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define NEAR(a, b) (fabs((double)(a) - (double)(b)) < 1e-4)

/* ---- synthetic files ---- */

static void put32le(FILE *f, uint32_t v) { fputc(v & 255, f); fputc(v >> 8 & 255, f); fputc(v >> 16 & 255, f); fputc(v >> 24 & 255, f); }
static void put16le(FILE *f, unsigned v) { fputc(v & 255, f); fputc(v >> 8 & 255, f); }
static void put32be(FILE *f, uint32_t v) { fputc(v >> 24 & 255, f); fputc(v >> 16 & 255, f); fputc(v >> 8 & 255, f); fputc(v & 255, f); }
static void put16be(FILE *f, unsigned v) { fputc(v >> 8 & 255, f); fputc(v & 255, f); }

/* WAV: tag 1 or 3, n frames of ramp k/n, optional smpl loop [ls, le] inclusive */
static void make_wav(const char *path, int tag, int bits, int ch, int n, int ls, int le, int root)
{
    FILE *f = fopen(path, "wb");
    int bpf = bits / 8 * ch, k, c, smpl = ls >= 0 ? 60 + 8 : 0;
    fwrite("RIFF", 1, 4, f); put32le(f, (uint32_t)(4 + 8 + 16 + 8 + n * bpf + smpl));
    fwrite("WAVEfmt ", 1, 8, f); put32le(f, 16);
    put16le(f, (unsigned)tag); put16le(f, (unsigned)ch); put32le(f, 44100); put32le(f, (uint32_t)(44100 * bpf));
    put16le(f, (unsigned)bpf); put16le(f, (unsigned)bits);
    if (ls >= 0) {
        fwrite("smpl", 1, 4, f); put32le(f, 60);
        put32le(f, 0); put32le(f, 0); put32le(f, 22675); put32le(f, (uint32_t)root); put32le(f, 0);
        put32le(f, 0); put32le(f, 0); put32le(f, 1); put32le(f, 0);
        put32le(f, 0); put32le(f, 0); put32le(f, (uint32_t)ls); put32le(f, (uint32_t)le); put32le(f, 0); put32le(f, 0);
    }
    fwrite("data", 1, 4, f); put32le(f, (uint32_t)(n * bpf));
    for (k = 0; k < n; k++)
        for (c = 0; c < ch; c++) {
            double v = (c ? -1.0 : 1.0) * k / n;
            if (tag == 3) { union { float f; uint32_t u; } u; u.f = (float)v; put32le(f, u.u); }
            else if (bits == 16) put16le(f, (unsigned)(int)lrint(v * 32767) & 0xffff);
            else { int32_t x = (int32_t)lrint(v * 8388607); fputc(x & 255, f); fputc(x >> 8 & 255, f); fputc(x >> 16 & 255, f); }
        }
    fclose(f);
}

/* AIFF 16 bits mono (or AIFC sowt), loop markers [ls, le) */
static void make_aiff(const char *path, int sowt, int n, int ls, int le)
{
    static const unsigned char rate44100[10] = { 0x40, 0x0e, 0xac, 0x44, 0, 0, 0, 0, 0, 0 };
    FILE *f = fopen(path, "wb");
    int k, comm = sowt ? 18 + 4 + 6 : 18, mark = 2 + 2 * (6 + 2), inst = 20;
    fwrite("FORM", 1, 4, f);
    put32be(f, (uint32_t)(4 + 8 + comm + 8 + mark + 8 + inst + 8 + 8 + 2 * n));
    fwrite(sowt ? "AIFC" : "AIFF", 1, 4, f);
    fwrite("COMM", 1, 4, f); put32be(f, (uint32_t)comm);
    put16be(f, 1); put32be(f, (uint32_t)n); put16be(f, 16); fwrite(rate44100, 1, 10, f);
    if (sowt) { fwrite("sowt", 1, 4, f); fputc(4, f); fwrite("sowt", 1, 4, f); fputc(0, f); }
    fwrite("MARK", 1, 4, f); put32be(f, (uint32_t)mark); put16be(f, 2);
    put16be(f, 1); put32be(f, (uint32_t)ls); fputc(1, f); fputc('a', f);
    put16be(f, 2); put32be(f, (uint32_t)le); fputc(1, f); fputc('b', f);
    fwrite("INST", 1, 4, f); put32be(f, (uint32_t)inst);
    fputc(57, f); fputc(0, f); fputc(0, f); fputc(127, f); fputc(1, f); fputc(127, f); put16be(f, 0);
    put16be(f, 1); put16be(f, 1); put16be(f, 2);   /* sustain loop: forward, markers 1..2 */
    put16be(f, 0); put16be(f, 0); put16be(f, 0);
    fwrite("SSND", 1, 4, f); put32be(f, (uint32_t)(8 + 2 * n)); put32be(f, 0); put32be(f, 0);
    for (k = 0; k < n; k++) {
        unsigned v = (unsigned)(int)lrint(32767.0 * k / n) & 0xffff;
        if (sowt) put16le(f, v); else put16be(f, v);
    }
    fclose(f);
}

static void write_text(const char *path, const char *t)
{
    FILE *f = fopen(path, "wb");
    fputs(t, f);
    fclose(f);
}

static int unit(const char *dir)
{
    char p[1024], q[1024];
    fmt_sample_t s;
    fmt_inst_t in;
    float buf[64];
    const fmt_region_t *r;
    int key;

    CHECK(fmt_note_number("c4", &key) == 0 && key == 60);
    CHECK(fmt_note_number("C#4", &key) == 0 && key == 61);
    CHECK(fmt_note_number("eb-1", &key) == 0 && key == 3);
    CHECK(fmt_note_number("b3", &key) == 0 && key == 59);
    CHECK(fmt_note_number("127", &key) == 0 && key == 127);
    CHECK(fmt_note_number("h2", &key) != 0);

    snprintf(p, sizeof p, "%s/s16.wav", dir); make_wav(p, 1, 16, 1, 1000, 100, 899, 62);
    memset(&s, 0, sizeof s); s.path = p;
    CHECK(fmt_sample_open(&s) == FMT_OK && s.enc == FMT_ENC_S16LE && s.frames == 1000 && s.ch == 1 && s.rate == 44100);
    CHECK(s.loop_start == 100 && s.loop_end == 900 && s.root == 62);
    { FILE *f = fopen(p, "rb"); CHECK(fmt_sample_read(&s, f, 500, 4, buf) == 4); fclose(f); }
    CHECK(fabs(buf[0] - 0.5) < 1e-4 && fabs(buf[3] - 0.503) < 1e-4);

    snprintf(p, sizeof p, "%s/s24.wav", dir); make_wav(p, 1, 24, 2, 300, -1, -1, 0);
    memset(&s, 0, sizeof s); s.path = p;
    CHECK(fmt_sample_open(&s) == FMT_OK && s.enc == FMT_ENC_S24LE && s.frames == 300 && s.ch == 2 && s.loop_start < 0);
    { FILE *f = fopen(p, "rb"); CHECK(fmt_sample_read(&s, f, 150, 2, buf) == 2); fclose(f); }
    CHECK(fabs(buf[0] - 0.5) < 1e-6 && fabs(buf[1] + 0.5) < 1e-6);

    snprintf(p, sizeof p, "%s/f32.wav", dir); make_wav(p, 3, 32, 1, 100, -1, -1, 0);
    memset(&s, 0, sizeof s); s.path = p;
    CHECK(fmt_sample_open(&s) == FMT_OK && s.enc == FMT_ENC_F32LE && s.frames == 100);
    { FILE *f = fopen(p, "rb"); CHECK(fmt_sample_read(&s, f, 99, 8, buf) == 1); fclose(f); }
    CHECK(buf[0] == 0.99f);

    snprintf(p, sizeof p, "%s/a16.aif", dir); make_aiff(p, 0, 400, 10, 390);
    memset(&s, 0, sizeof s); s.path = p;
    CHECK(fmt_sample_open(&s) == FMT_OK && s.enc == FMT_ENC_S16BE && s.frames == 400 && s.rate == 44100);
    CHECK(s.loop_start == 10 && s.loop_end == 390 && s.root == 57);
    { FILE *f = fopen(p, "rb"); CHECK(fmt_sample_read(&s, f, 200, 1, buf) == 1); fclose(f); }
    CHECK(fabs(buf[0] - 0.5) < 1e-4);

    snprintf(p, sizeof p, "%s/a16s.aifc", dir); make_aiff(p, 1, 400, 10, 390);
    memset(&s, 0, sizeof s); s.path = p;
    CHECK(fmt_sample_open(&s) == FMT_OK && s.enc == FMT_ENC_S16LE && s.loop_end == 390);
    { FILE *f = fopen(p, "rb"); CHECK(fmt_sample_read(&s, f, 200, 1, buf) == 1); fclose(f); }
    CHECK(fabs(buf[0] - 0.5) < 1e-4);

    s.path = "nowhere.wav";
    CHECK(fmt_sample_open(&s) == FMT_ERR_OPEN && s.status == FMT_SMP_MISSING);

    /* SFZ: inheritance, define, include, comments, names with blanks, backslashes */
    snprintf(p, sizeof p, "%s/My Samples", dir);
#ifdef _WIN32
    mkdir(p);
#else
    mkdir(p, 0777);
#endif
    snprintf(p, sizeof p, "%s/My Samples/Low C.wav", dir); make_wav(p, 1, 16, 1, 1000, 100, 899, 48);
    snprintf(p, sizeof p, "%s/inc.sfz", dir);
    write_text(p, "<region> sample=s16.wav key=$HI tune=-7 // comment\n");
    snprintf(p, sizeof p, "%s/t.sfz", dir);
    write_text(p,
        "/* block\n comment */\n#define $HI 72\n#define $VOL -3\n"
        "<control> default_path=My Samples\\ \n"
        "<global> volume=$VOL ampeg_release=0.5 fil_type=hpf_2p cutoff=1000\n"
        "<group> lovel=64 hivel=127 ampeg_attack=0.01 group=2 off_by=3\n"
        "<region> sample=Low C.wav lokey=c3 hikey=e3 pitch_keycenter=sample loop_mode=loop_continuous\n"
        "<region>sample=Low C.wav key=d#3 trigger=release fileg_depth=1200 pitchlfo_freq=5 pitchlfo_depth=20 weird_op=1\n"
        "<group> lokey=10 hikey=20 seq_length=2\n"
        "<region> sample=Low C.wav seq_position=2 lorand=0.5 sw_last=c1 amplfo_depth=3\n"
        "<control> default_path=\n"
        "#include \"inc.sfz\"\n");
    CHECK(fmt_sfz_load(&in, p) == FMT_OK);
    CHECK(in.nrg == 4 && in.nsmp == 2);
    if (in.nrg == 4) {
        r = &in.rg[0];
        CHECK(r->lokey == 48 && r->hikey == 52 && r->pitch_keycenter == 48 && r->lovel == 64);
        CHECK(NEAR(r->volume, -3) && NEAR(r->eg[0].release, 0.5) && NEAR(r->eg[0].attack, 0.01));
        CHECK(r->fil_type == FMT_FIL_HPF_2P && NEAR(r->cutoff, 1000) && r->group == 2 && r->off_by == 3);
        CHECK(r->loop_mode == FMT_LOOP_CONTINUOUS && r->sample == 0);
        snprintf(q, sizeof q, "%s/My Samples/Low C.wav", dir);
        CHECK(!strcmp(in.smp[0].path, q) && in.smp[0].status == FMT_SMP_OK);
        r = &in.rg[1];
        CHECK(r->lokey == 51 && r->hikey == 51 && r->pitch_keycenter == 51 && r->trigger == FMT_TRIG_RELEASE);
        CHECK(NEAR(r->eg[1].to_cutoff, 1200) && NEAR(r->lfo[2].freq, 5) && NEAR(r->lfo[2].to_pitch, 20));
        CHECK(r->loop_mode == FMT_LOOP_DEFAULT);
        r = &in.rg[2];
        CHECK(r->lokey == 10 && r->hikey == 20 && r->lovel == 1 && r->seq_length == 2 && r->seq_position == 2);
        CHECK(NEAR(r->lorand, 0.5) && r->sw_last == 24 && NEAR(r->lfo[0].to_volume, 3) && NEAR(r->volume, -3));
        r = &in.rg[3];
        CHECK(r->lokey == 72 && r->pitch_keycenter == 72 && NEAR(r->tune, -7) && r->sample == 1);
        CHECK(r->lovel == 1 && r->lokey == 72 && in.smp[1].status == FMT_SMP_OK);   /* include: second group still open */
        CHECK(in.nunknown == 1 && !strcmp(in.unknown, "weird_op"));
    }
    fmt_inst_free(&in);
    printf("unit: %s (%d failure(s))\n", fails ? "FAILED" : "PASSED", fails);
    return fails != 0;
}

/* ---- corpus runs ---- */

static long n_files, n_ok, n_rg, n_smp, n_missing, n_bad, n_unknown, n_warn, n_readfail;
static char unk_all[4096];

static void merge_unknown(const char *list)
{
    char w[64];
    const char *p = list;
    while (sscanf(p, "%63s", w) == 1) {
        char pad[70];
        snprintf(pad, sizeof pad, " %s ", w);
        if (!strstr(unk_all, pad) && strlen(unk_all) + strlen(pad) < sizeof unk_all)
            strcat(unk_all, pad + (unk_all[0] ? 1 : 0)), strcat(unk_all, "");
        p = strstr(p, w) + strlen(w);
    }
}

static void check_samples(fmt_inst_t *in, int verbose)
{
    float *buf = malloc(sizeof(float) * 2 * 256);
    int k;
    for (k = 0; k < in->nsmp; k++) {
        fmt_sample_t *s = &in->smp[k];
        n_smp++;
        if (s->status == FMT_SMP_MISSING) { n_missing++; if (verbose) printf("  missing %s\n", s->path); continue; }
        if (s->status != FMT_SMP_OK) { n_bad++; if (verbose) printf("  bad %s\n", s->path); continue; }
        {
            FILE *f = fmt_fopen(s->path);
            uint32_t first = s->frames > 256 ? s->frames - 256 : 0;
            int got = f ? fmt_sample_read(s, f, first, 256, buf) : 0, j, finite = 1;
            for (j = 0; j < got * s->ch; j++) if (!isfinite(buf[j]) || fabsf(buf[j]) > 1.0001f) finite = 0;
            if (got != (int)(s->frames - first) || !finite) { n_readfail++; if (verbose) printf("  read failed %s\n", s->path); }
            if (f) fclose(f);
        }
    }
    free(buf);
}

static int is_st3(const char *p)
{
    size_t n = strlen(p);
    return n > 5 && !strcasecmp(p + n - 5, ".st3i");
}

static void one_sfz(const char *path, int verbose)
{
    fmt_inst_t in;
    int r = is_st3(path) ? fmt_st3_load(&in, path) : fmt_sfz_load(&in, path);
    n_files++;
    if (r == FMT_OK) n_ok++;
    else printf("sfz error %d: %s\n", r, path);
    n_rg += in.nrg;
    n_unknown += in.nunknown;
    if (in.nwarn) { n_warn++; if (verbose || n_warn <= 10) printf("warn %s: %s (%d)\n", path, in.warn, in.nwarn); }
    merge_unknown(in.unknown);
    check_samples(&in, verbose || n_missing < 10);
    fmt_inst_free(&in);
}

static void walk(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *de;
    if (!d) { one_sfz(dir, 1); return; }
    while ((de = readdir(d)) != NULL) {
        char p[1024];
        struct stat st;
        size_t n = strlen(de->d_name);
        if (de->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", dir, de->d_name);
        if (stat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) walk(p);
        else if (n > 4 && (!strcmp(de->d_name + n - 4, ".sfz") || !strcmp(de->d_name + n - 4, ".SFZ"))) one_sfz(p, 0);
        else if (is_st3(p)) one_sfz(p, 0);
    }
    closedir(d);
}

static void summary(void)
{
    printf("files %ld ok %ld regions %ld samples %ld missing %ld bad %ld readfail %ld unknown %ld warn-files %ld\n",
           n_files, n_ok, n_rg, n_smp, n_missing, n_bad, n_readfail, n_unknown, n_warn);
    printf("unknown names: %s\n", unk_all);
}

static int sf2(const char *path)
{
    fmt_sf2_preset_t *p;
    int n, k, r = fmt_sf2_presets(path, &p, &n);
    if (r) { printf("sf2 error %d\n", r); return 1; }
    printf("presets %d\n", n);
    for (k = 0; k < n; k++) {
        fmt_inst_t in;
        n_files++;
        if (fmt_sf2_load(&in, path, p[k].index) == FMT_OK) n_ok++;
        else printf("preset %d:%d %s: no region\n", p[k].bank, p[k].program, p[k].name);
        n_rg += in.nrg;
        n_unknown += in.nunknown;
        merge_unknown(in.unknown);
        if (in.nwarn) { n_warn++; if (n_warn <= 10) printf("warn %s: %s (%d)\n", p[k].name, in.warn, in.nwarn); }
        check_samples(&in, 0);
        fmt_inst_free(&in);
    }
    free(p);
    return 0;
}

static void dump(const fmt_inst_t *in)
{
    int k;
    printf("%s: %d regions, %d samples, unknown %d [%s], warn %d [%s]\n", in->name, in->nrg, in->nsmp,
           in->nunknown, in->unknown, in->nwarn, in->warn);
    for (k = 0; k < in->nrg; k++) {
        const fmt_region_t *r = &in->rg[k];
        const fmt_sample_t *s = &in->smp[r->sample];
        printf("  key %d-%d vel %d-%d root %d tune %.1f vol %.2f pan %.1f loop %d [%lld %lld] end %lld "
               "eg0 %.3f/%.3f/%.3f/%.1f/%.3f cut %.0f q %.1f excl %lld | %s %u fr %u Hz st %d\n",
               r->lokey, r->hikey, r->lovel, r->hivel, r->pitch_keycenter, r->tune, r->volume, r->pan, r->loop_mode,
               (long long)r->loop_start, (long long)r->loop_end, (long long)r->end,
               r->eg[0].attack, r->eg[0].hold, r->eg[0].decay, r->eg[0].sustain, r->eg[0].release,
               r->cutoff, r->resonance, (long long)r->group, strrchr(s->path, '/') ? strrchr(s->path, '/') + 1 : s->path,
               s->frames, s->rate, s->status);
    }
}

int main(int argc, char **argv)
{
    if (argc >= 3 && !strcmp(argv[1], "unit")) return unit(argv[2]);
    if (argc >= 3 && !strcmp(argv[1], "sfz")) { walk(argv[2]); summary(); return 0; }
    if (argc >= 3 && !strcmp(argv[1], "sf2")) { int r = sf2(argv[2]); summary(); return r; }
    if (argc >= 3 && !strcmp(argv[1], "dump")) {
        fmt_inst_t in;
        size_t n = strlen(argv[2]);
        int r = n > 4 && (!strcmp(argv[2] + n - 4, ".sf2") || !strcmp(argv[2] + n - 4, ".SF2"))
                ? fmt_sf2_load(&in, argv[2], argc > 3 ? atoi(argv[3]) : 0)
                : is_st3(argv[2]) ? fmt_st3_load(&in, argv[2]) : fmt_sfz_load(&in, argv[2]);
        printf("result %d\n", r);
        dump(&in);
        fmt_inst_free(&in);
        return r != 0;
    }
    fprintf(stderr, "usage: host_fmt unit <dir> | sfz <path> | sf2 <file> | dump <file> [preset]\n");
    return 2;
}
