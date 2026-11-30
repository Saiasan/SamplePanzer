/* host_wrapsim_pub.c - public build driven roughly like the VST2 wrapper on the MPC:
 * every parameter written with its default, all "_display" texts polled by a second
 * thread while the audio thread renders, then a project reload ("state" restored on a
 * fresh instance before the scan). Prints the BROWSE lists and the rms of a few notes.
 * usage: host_wrapsim <tmp dir> <library root>   (mount the library read-only)
 */
#include "engine.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../tests/tmp/params_keys.h"

#define BLOCK 128
static const mpc_engine_t *E;
static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;   /* the wrapper's one-call-at-a-time lock */
static volatile int stop_poll;

static int get(void *x, const char *k, char *out, int n)
{
    int r;
    pthread_mutex_lock(&mx);
    r = E->get_param(x, k, out, n);
    pthread_mutex_unlock(&mx);
    if (r <= 0) snprintf(out, n, "<none>");
    return r;
}

static void set(void *x, const char *k, const char *v)
{
    pthread_mutex_lock(&mx);
    E->set_param(x, k, v);
    pthread_mutex_unlock(&mx);
}

static void render(void *x, int16_t *b)
{
    pthread_mutex_lock(&mx);
    E->render(x, b, BLOCK);
    pthread_mutex_unlock(&mx);
}

static void *poller(void *x)
{
    char k[96], s[256];
    int i;
    while (!stop_poll) {
        for (i = 0; i < NPK && !stop_poll; i++) {
            snprintf(k, sizeof k, "%s_display", PK[i].k);
            get(x, k, s, sizeof s);
            snprintf(k, sizeof k, "%s_name", PK[i].k);
            get(x, k, s, sizeof s);
        }
        get(x, "display_rev", s, sizeof s);
        usleep(100000);
    }
    return NULL;
}

static void defaults(void *x)
{
    char v[64];
    int i;
    for (i = 0; i < NPK; i++) {
        if (PK[i].mom) continue;
        snprintf(v, sizeof v, "%g", PK[i].d);
        set(x, PK[i].k, v);
    }
}

static void wait_scan(void *x)
{
    static int16_t b[2 * BLOCK];
    char s[256];
    int ms, i;
    for (ms = 0; ms < 600000; ms += 20) {
        render(x, b);
        get(x, "status_display", s, sizeof s);
        if (!strstr(s, "Reading") && !strstr(s, "scanning") && !strstr(s, "loading")) break;
        usleep(20000);
    }
    for (i = 0; i < 50; i++) { render(x, b); usleep(20000); }
    printf("  after %d ms status: %s\n", ms, s);
}

static void report(void *x)
{
    static const char *keys[] = {"sound_display", "cat_display", "bank_display", "grp_display", "binfo", "bkinfo",
        "bank_tsel_1_display", "bank_tsel_2_display", "grp_tsel_1_display", "grp_tsel_2_display",
        "bp_tsel_1_display", "bp_tsel_2_display", "sound", NULL};
    static const int notes[] = {36, 38, 48, 60};
    static int16_t b[2 * BLOCK];
    char s[1024];
    int i, j, n;
    for (i = 0; keys[i]; i++) {
        get(x, keys[i], s, sizeof s);
        printf("  %-20s %s\n", keys[i], s);
    }
    for (j = 0; j < 4; j++) {
        uint8_t on[3] = {0x90, 0, 100}, off[3] = {0x80, 0, 0};
        double e = 0;
        on[1] = off[1] = (uint8_t)notes[j];
        pthread_mutex_lock(&mx);
        E->midi(x, on, 3);
        pthread_mutex_unlock(&mx);
        for (n = 0; n < 344; n++) {
            render(x, b);
            for (i = 0; i < 2 * BLOCK; i++) e += (double)b[i] * b[i];
        }
        pthread_mutex_lock(&mx);
        E->midi(x, off, 3);
        pthread_mutex_unlock(&mx);
        for (n = 0; n < 100; n++) render(x, b);
        printf("  note %d rms %.1f\n", notes[j], sqrt(e / (344.0 * 2 * BLOCK)));
    }
}

static void *start(const char *data, pthread_t *th)
{
    void *x = E->create(data);
    if (!x) { printf("create failed\n"); exit(1); }
    stop_poll = 0;
    pthread_create(th, NULL, poller, x);
    return x;
}

static void finish(void *x, pthread_t th)
{
    stop_poll = 1;
    pthread_join(th, NULL);
    E->destroy(x);
}

int main(int argc, char **argv)
{
    static char state[65536];
    char data[512], s[1024];
    const char *tmp = argc > 1 ? argv[1] : "/tmp/spm", *root = argc > 2 ? argv[2] : "/banks";
    void *x;
    pthread_t th;
    FILE *f;
    E = mpc_engine();
    snprintf(data, sizeof data, "%s/VST2 Plugins/local - VST - SamplePanzer/library", tmp);
    snprintf(s, sizeof s, "mkdir -p '%s/VST2 Plugins/local - VST - SamplePanzer'", tmp);
    if (system(s)) return 1;
    snprintf(s, sizeof s, "%s/VST2 Plugins/samplepanzer-library.txt", tmp);
    f = fopen(s, "wb");
    if (!f) return 1;
    fprintf(f, "%s\n", root);
    fclose(f);

    printf("A: new instance, every parameter written with its default\n");
    x = start(data, &th);
    defaults(x);
    wait_scan(x);
    report(x);
    get(x, "state", state, sizeof state);
    printf("  state (%d bytes): %.300s\n", (int)strlen(state), state);
    finish(x, th);

    printf("B: project reload, state then defaults before the scan\n");
    x = start(data, &th);
    set(x, "state", state);
    defaults(x);
    wait_scan(x);
    report(x);
    finish(x, th);

    printf("C: project reload, defaults then state\n");
    x = start(data, &th);
    defaults(x);
    set(x, "state", state);
    wait_scan(x);
    report(x);
    finish(x, th);
    return 0;
}
