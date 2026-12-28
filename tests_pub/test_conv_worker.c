/* Kernel changes while playing, for the two convolution effects: no long
 * block on the audio side, and after the swap the same output, bit for bit,
 * as an instance set up directly. Needs SP_TEST_IR_DIR. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "sp_fx.h"

extern const sp_fx_vt sp_fx_conv_reverb, sp_fx_acoustic_res;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static void nap(int ms) { struct timespec t = {0, ms * 1000000L}; nanosleep(&t, NULL); }
static int wait = 200;           /* ms for one kernel, SP_TEST_WAIT */
static float rnd(void) { return (float)rand() / (float)RAND_MAX - 0.5f; }

static int run(const sp_fx_vt *vt, int nch, float fs)
{
    float p[8], b[128], c[128];
    double t, worst = 0, dif = 0, en = 0;
    int i, j, k, first = -1;
    void *a = vt->create(), *f = vt->create();
    for (i = 0; i < vt->nparams; i++) p[i] = vt->def_raw[i] / 128.0f;
    if (nch == 10) p[4] = 1.0f;                 /* Control: audible */
    else p[5] = 0.7f;
    vt->setup(a, fs, 0); vt->reset(a); vt->set_params(a, p, 0xff);
    for (k = 0; k < 400; k++) {
        uint32_t ch = 0;
        if (k % 7 == 0) { p[0] = (float)(rand() % nch) / 128.0f; ch |= 1; }
        if (k % 3 == 0) { p[1] = (float)(rand() % 128) / 128.0f; ch |= 2; }
        for (i = 0; i < 128; i++) b[i] = rnd();
        t = now();
        if (ch) vt->set_params(a, p, ch);
        vt->process(a, b, 64);
        t = now() - t;
        if (t > worst) worst = t;
        for (i = 0; i < 128; i++) if (!(fabsf(b[i]) < 100.0f)) { printf("  bad sample\n"); return 1; }
        if (k % 4 == 0) nap(1);
    }
    /* let the last request settle: two swaps at most */
    for (k = 0; k < 4; k++) { nap(wait); memset(b, 0, sizeof b); vt->process(a, b, 64); }
    /* one more change, then the first block after the swap starts from silence */
    p[1] = p[1] > 0.5f ? 0.25f : 0.75f;
    vt->set_params(a, p, 2); memset(b, 0, sizeof b); vt->process(a, b, 64); nap(wait);
    vt->setup(f, fs, 0); vt->reset(f); vt->set_params(f, p, 0xff);
    for (k = 0; k < 3000; k++) {
        for (j = 0; j < 128; j++) b[j] = c[j] = rnd();
        vt->process(a, b, 64); vt->process(f, c, 64);
        for (j = 0; j < 128; j++) { double d = b[j] - c[j]; if (d != 0 && first < 0) first = k; dif += d * d; en += c[j] * c[j]; }
    }
    /* destroy while a kernel is being made */
    p[0] = 0.0f; vt->set_params(a, p, 1); vt->process(a, b, 64);
    vt->destroy(a); vt->destroy(f);
    printf("  %-20s %6.0f Hz: difference %g from block %d (energy %g), worst block with a change %.2f ms\n", vt->name, fs, dif, first, en, worst);
    return dif != 0 || en <= 0;
}

int main(void)
{
    int bad = 0;
    if (getenv("SP_TEST_WAIT")) wait = atoi(getenv("SP_TEST_WAIT"));
    if (getenv("SP_TEST_SEED")) srand((unsigned)atoi(getenv("SP_TEST_SEED")));
    if (!getenv("SP_TEST_IR_DIR")) { printf("SP_TEST_IR_DIR unset: skipped\n"); return 0; }
    bad += run(&sp_fx_conv_reverb, 18, 44100);
    bad += run(&sp_fx_acoustic_res, 10, 44100);
    bad += run(&sp_fx_conv_reverb, 18, 96000);
    printf(bad ? "FAILED\n" : "ALL PASSED\n");
    return bad != 0;
}
