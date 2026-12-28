/* host_bank.c - loads every sound of a library (for instance a SoundFont bank
 * converted by tools/sf2_bank_to_st2.py) with the public engine (engine.h
 * only) and plays note 60 (vel 100, 0.5 s); prints level, peak frequency and
 * the sounds that stay silent, fail to load or clip.
 * usage: host_bank <dir> <library folder>
 */
#include "engine.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FS 44100
#define BLOCK 128
#define NBLK 520                       /* 1.51 s */
#define NCAP (NBLK * BLOCK * 2)

static const mpc_engine_t *E;
static int16_t buf[2 * BLOCK];
static int16_t cap[NCAP];

static void get(void *x, const char *key, char *out, int len)
{
    if (E->get_param(x, key, out, len) <= 0) snprintf(out, len, "<none>");
}

static void seti(void *x, const char *key, int v)
{
    char s[16];
    snprintf(s, sizeof s, "%d", v);
    E->set_param(x, key, s);
}

static void run(void *x, int blocks)
{
    while (blocks-- > 0) E->render(x, buf, BLOCK);
}

static void settle_worker(void *x)
{
    int i;
    for (i = 0; i < 40; i++) {
        run(x, 1);
        usleep(3000);
    }
}

static int wait_status(void *x, const char *want, int ms)
{
    char st[256];
    for (; ms > 0; ms -= 5) {
        run(x, 1);
        get(x, "status", st, sizeof st);
        if (!want ? (strncmp(st, "Reading", 7) && strncmp(st, "Loading", 7)) : !strcmp(st, want)) {
            run(x, 1);
            return 1;
        }
        usleep(5000);
    }
    return 0;
}


/* note held hold_s seconds, captured from note on for NBLK blocks */
static void play(void *x, int note, int vel, double hold_s, int16_t *c)
{
    static const uint8_t cc120[3] = {0xb0, 120, 0};
    uint8_t m[3];
    int b, hold = (int)(hold_s * FS / BLOCK);
    E->midi(x, cc120, 3);
    run(x, 40);
    m[0] = 0x90, m[1] = (uint8_t)note, m[2] = (uint8_t)vel;
    E->midi(x, m, 3);
    for (b = 0; b < NBLK; b++) {
        if (b == hold) {
            m[0] = 0x80, m[2] = 0;
            E->midi(x, m, 3);
        }
        E->render(x, c + b * 2 * BLOCK, BLOCK);
    }
}

/* rms (dBFS) of channel ch (2 = both) over [t0, t1) s */
static double rms_db(const int16_t *c, int ch, double t0, double t1)
{
    int i, a = (int)(t0 * FS), b = (int)(t1 * FS), n = 0;
    double p = 0;
    for (i = a; i < b; i++) {
        int k;
        for (k = 0; k < 2; k++)
            if (ch == 2 || ch == k) {
                double v = c[2 * i + k] / 32768.0;
                p += v * v;
                n++;
            }
    }
    return 10 * log10(p / (n ? n : 1) + 1e-20);
}

/* frequency of the strongest peak (40..4000 Hz) of channel ch over 8192 samples from t0 */
static double peak_hz(const int16_t *c, int ch, double t0)
{
    enum { N = 8192 };
    static double w[N];
    int i, a = (int)(t0 * FS);
    double best = 0, bf = 0, f;
    for (i = 0; i < N; i++) w[i] = c[2 * (a + i) + ch] * (0.5 - 0.5 * cos(2 * M_PI * i / (N - 1)));
    for (f = 40; f < 4000; f *= 1.0005) {
        double k = 2 * cos(2 * M_PI * f / FS), s0, s1 = 0, s2 = 0, pw;
        for (i = 0; i < N; i++) {
            s0 = w[i] + k * s1 - s2;
            s2 = s1, s1 = s0;
        }
        pw = s1 * s1 + s2 * s2 - k * s1 * s2;
        if (pw > best) best = pw, bf = f;
    }
    return bf;
}

static int pick(void *x, const char *want)
{
    char s[256], key[32], name[256];
    int n;
    for (n = 0;; n++) {
        snprintf(key, sizeof key, "sound:%d", n);
        get(x, key, s, sizeof s);
        if (!strcmp(s, "-") || !strcmp(s, "<none>")) break;
        if (!strcmp(s, want)) {
            seti(x, "sound", n);
            get(x, "sound_display", name, sizeof name);
            if (!wait_status(x, name, 60000)) return 0;
            settle_worker(x);
            printf("sound %d: %s\n", n, name);
            return 1;
        }
    }
    printf("sound '%s' not listed\n", want);
    return 0;
}


int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "/tmp", *lib = argc > 2 ? argv[2] : "/banks";
    static char names[1024][256];
    char s[600], key[32];
    void *x;
    int n, ns, nsil = 0, nclip = 0, nload = 0;
    E = mpc_engine();
    x = E->create(dir);
    snprintf(s, sizeof s, "sound=0\n;path=;lib=%s", lib);
    E->set_param(x, "state", s);
    for (n = 0; n < 600000; n += 20) {
        char st[256], d[256];
        run(x, 1);
        get(x, "status", st, sizeof st);
        get(x, "status_display", d, sizeof d);
        if (n > 400 && !strstr(st, "Reading") && !strstr(st, "Loading") && !strstr(st, "loading") &&
            !strstr(d, "Reading") && !strstr(d, "scanning") && !strstr(d, "loading")) break;
        usleep(20000);
    }
    if (!wait_status(x, NULL, 900000)) return 2;
    for (ns = 0; ns < 1024; ns++) {
        snprintf(key, sizeof key, "sound:%d", ns);
        get(x, key, names[ns], sizeof names[ns]);
        if (!strcmp(names[ns], "-") || !strcmp(names[ns], "<none>")) break;
    }
    printf("%d sound(s) listed\n", ns);
    for (n = 0; n < ns; n++) {
        double a, pk;
        int i, m = 0;
        if (!pick(x, names[n])) {
            printf("  LOAD FAIL %s\n", names[n]);
            nload++;
            continue;
        }
        play(x, 60, 100, 0.5, cap);
        a = rms_db(cap, 2, 0.0, 1.0);
        pk = peak_hz(cap, 0, 0.05);
        for (i = 0; i < NCAP; i++) m = abs(cap[i]) > m ? abs(cap[i]) : m;
        printf("  %-28s rms %6.1f dB  max %5d  peak %7.1f Hz%s%s\n", names[n], a, m, pk,
               a < -60 ? "  SILENT" : "", m >= 32767 ? "  CLIP" : "");
        nsil += a < -60;
        nclip += m >= 32767;
    }
    printf("done: %d sound(s), %d load failure(s), %d silent at note 60, %d clipping\n", ns, nload, nsil, nclip);
    E->destroy(x);
    return nload != 0;
}
