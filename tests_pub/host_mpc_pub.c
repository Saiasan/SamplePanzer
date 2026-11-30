/* host_mpc_pub.c - public build started like on the MPC: the shared choice
 * file names a library root that holds several libraries; checks the scan,
 * the BROWSE page and that a note sounds.
 * usage: host_mpc <tmp dir> <library root>   (mount the library read-only)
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

static void get(void *x, const char *key, char *out, int len)
{
    if (E->get_param(x, key, out, len) <= 0) snprintf(out, len, "<none>");
}

int main(int argc, char **argv)
{
    char data[512], s[1024], k[64];
    const char *tmp = argc > 1 ? argv[1] : "/tmp/spm", *root = argc > 2 ? argv[2] : "/banks";
    void *x;
    FILE *f;
    int ms, i, n;
    double e = 0;
    E = mpc_engine();
    snprintf(data, sizeof data, "%s/VST2 Plugins/local - VST - SamplePanzer/library", tmp);
    snprintf(s, sizeof s, "mkdir -p '%s/VST2 Plugins/local - VST - SamplePanzer'", tmp);
    if (system(s)) return 1;
    snprintf(s, sizeof s, "%s/VST2 Plugins/samplepanzer-library.txt", tmp);
    f = fopen(s, "wb");
    if (!f) return 1;
    fprintf(f, "%s\n", root);
    fclose(f);
    x = E->create(data);       /* <plugin>/library does not exist, as on the MPC */
    if (!x) { printf("create failed\n"); return 1; }
    for (ms = 0; ms < 600000; ms += 20) {
        E->render(x, buf, BLOCK);
        get(x, "status_display", s, sizeof s);
        if (!strstr(s, "Reading") && !strstr(s, "scanning") && !strstr(s, "loading")) break;
        usleep(20000);
    }
    for (i = 0; i < 50; i++) { E->render(x, buf, BLOCK); usleep(20000); }
    printf("after %d ms status: %s\n", ms, s);
    get(x, "sound_display", s, sizeof s);
    printf("sound_display: %s\n", s);
    get(x, "lib_path", s, sizeof s);
    printf("lib_path: %s\n", s);
    for (i = 0; i < 40; i++) {
        static const char *keys[] = {"cat_display", "bank_display", "grp_display", "binfo", "bkinfo", "bank_tsel_1", "bank_tsel_2",
            "grp_tsel_1", "grp_tsel_2", "bp_tsel_1", "bp_tsel_2", "sound", "lib_status", NULL};
        if (!keys[i]) break;
        get(x, keys[i], s, sizeof s);
        printf("  %-14s %s\n", keys[i], s);
    }
    {
        static const int keys[] = {36, 38, 48, 60, 72};
        int j;
        for (j = 0; j < 5; j++) {
            uint8_t on[3] = {0x90, 0, 100}, off[3] = {0x80, 0, 0};
            on[1] = off[1] = (uint8_t)keys[j];
            e = 0;
            E->midi(x, on, 3);
            for (n = 0; n < 344; n++) {
                E->render(x, buf, BLOCK);
                for (i = 0; i < 2 * BLOCK; i++) e += (double)buf[i] * buf[i];
            }
            E->midi(x, off, 3);
            for (n = 0; n < 100; n++) E->render(x, buf, BLOCK);
            printf("note %d rms: %.1f\n", keys[j], sqrt(e / (344.0 * 2 * BLOCK)));
        }
        get(x, "status_display", s, sizeof s);
        printf("status after notes: %s\n", s);
    }
    E->destroy(x);
    return 0;
}
