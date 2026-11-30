/* host_glide_pub.c - public build: SYNTH voice modes. Loads the first sound of
 * the library, then for POLY / MONO / LEGATO 1 plays key 48, then key 55 while
 * 48 is held, and prints a rough pitch (autocorrelation) of the left
 * channel in 46 ms windows.
 * usage: host_glide <tmp dir> <library root>   (mount the library read-only)
 */
#include "engine.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define BLOCK 128
static const mpc_engine_t *E;
static int16_t buf[2 * BLOCK];

/* rough pitch (Hz) of the left channel: autocorrelation of 2048 frames,
 * first lag whose normalized value reaches 0.9 of the best one in 40..600 */
static double pitch(void *x, double *rms)
{
    static float w[2048];
    static double r[601];
    int n, i, l, best = 40;
    double e = 0, m = -1;
    for (n = 0; n < 16; n++) {
        E->render(x, buf, BLOCK);
        for (i = 0; i < BLOCK; i++) {
            w[n * BLOCK + i] = buf[2 * i];
            e += (double)buf[2 * i] * buf[2 * i];
        }
    }
    if (rms) *rms = sqrt(e / 2048.0);
    for (l = 40; l <= 600; l++) {
        double a = 0, b = 0, c = 0;
        for (i = 0; i + l < 2048; i++) {
            a += (double)w[i] * w[i + l];
            b += (double)w[i] * w[i];
            c += (double)w[i + l] * w[i + l];
        }
        r[l] = b > 0 && c > 0 ? a / sqrt(b * c) : 0;
        if (r[l] > m) m = r[l];
    }
    for (l = 41; l < 600; l++)
        if (r[l] >= 0.9 * m && r[l] >= r[l - 1] && r[l] >= r[l + 1]) { best = l; break; }
    return 44100.0 / best;
}

static void run(void *x, const char *mode, const char *ptime)
{
    uint8_t on48[3] = {0x90, 48, 100}, on55[3] = {0x90, 55, 100};
    uint8_t off48[3] = {0x80, 48, 0}, off55[3] = {0x80, 55, 0};
    double r;
    int w;
    E->set_param(x, "vmode", mode);
    E->set_param(x, "ptime", ptime);
    E->midi(x, on48, 3);
    for (w = 0; w < 4; w++) pitch(x, NULL);
    printf("vmode %s ptime %s  key 48: %.1f Hz\n  after 55 (46 ms windows):", mode, ptime, pitch(x, &r));
    E->midi(x, on55, 3);
    for (w = 0; w < 12; w++) printf(" %.1f", pitch(x, NULL));
    E->midi(x, off55, 3);
    printf("\n  55 released:");
    for (w = 0; w < 10; w++) printf(" %.1f", pitch(x, NULL));
    E->midi(x, off48, 3);
    for (w = 0; w < 20; w++) pitch(x, &r);
    printf("\n  all released, tail rms %.1f\n", r);
}

int main(int argc, char **argv)
{
    char data[512], s[1024];
    const char *tmp = argc > 1 ? argv[1] : "/tmp/spm", *root = argc > 2 ? argv[2] : "/banks";
    void *x;
    FILE *f;
    int ms, i;
    E = mpc_engine();
    snprintf(data, sizeof data, "%s/VST2 Plugins/local - VST - SamplePanzer/library", tmp);
    snprintf(s, sizeof s, "mkdir -p '%s/VST2 Plugins/local - VST - SamplePanzer'", tmp);
    if (system(s)) return 1;
    snprintf(s, sizeof s, "%s/VST2 Plugins/samplepanzer-library.txt", tmp);
    f = fopen(s, "wb");
    if (!f) return 1;
    fprintf(f, "%s\n", root);
    fclose(f);
    x = E->create(data);
    if (!x) { printf("create failed\n"); return 1; }
    for (ms = 0; ms < 600000; ms += 20) {
        E->render(x, buf, BLOCK);
        if (E->get_param(x, "status_display", s, sizeof s) > 0 && !strstr(s, "Reading") && !strstr(s, "scanning") && !strstr(s, "loading")) break;
        usleep(20000);
    }
    for (i = 0; i < 50; i++) { E->render(x, buf, BLOCK); usleep(20000); }
    E->get_param(x, "sound_display", s, sizeof s);
    printf("sound: %s\n", s);
    run(x, "4", "0");        /* POLY: both keys sound */
    run(x, "1", "0");        /* MONO: 55 replaces 48 */
    run(x, "2", "40");       /* LEGATO 1, long glide */
    E->destroy(x);
    return 0;
}
