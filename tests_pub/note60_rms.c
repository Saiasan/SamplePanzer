/* note60_rms.c - render note 60 vel 100 on real sounds of the library and
 * print the RMS (dry voices, then after the effect chain), with the layer
 * gain as loaded and forced to 0.
 * Usage: note60_rms <library root> <file.sth|.stip>... */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "sp_fx_chain.h"
#include "sp_library.h"
#include "sp_voice.h"

#define NBLK 344   /* ~1 s of 128-frame blocks */

static sp_voices_t V;
static sp_fx_chain_t C;
static float buf[2 * 128];

static void run(const sp_preset_t *p, int fx, double *rms, double *peak)
{
    uint8_t on[3] = {0x90, 60, 100};
    double e = 0, pk = 0;
    int b, i;
    sp_voices_init(&V, 44100.0f);
    sp_voices_set_preset(&V, p);
    if (fx) {
        sp_fx_chain_init(&C, 44100.0f);
        sp_fx_chain_set_bpm(&C, 120.0f);
        sp_fx_chain_load(&C, p->slots, p->nslots);
    }
    sp_voices_midi(&V, on, 3);
    for (b = 0; b < NBLK; b++) {
        sp_voices_render(&V, buf, 128);
        if (fx) sp_fx_chain_process(&C, buf, 128);
        for (i = 0; i < 256; i++) {
            e += (double)buf[i] * buf[i];
            if (fabs(buf[i]) > pk) pk = fabs(buf[i]);
        }
    }
    if (fx) sp_fx_chain_free(&C);
    *rms = sqrt(e / (NBLK * 256.0));
    *peak = pk;
}

static void prep(void *ctx, sp_preset_t *p)
{
    (void)ctx;
    sp_voices_prepare(p, 44100.0f);
}

int main(int argc, char **argv)
{
    sp_library_t *l;
    int a, bad = 0;
    struct timespec ts = {0, 20000000};
    if (argc < 3) return 2;
    l = sp_library_open(argv[1], NULL);
    sp_library_set_prepare(l, prep, NULL);   /* PS-TS bank in the loader thread */
    while (!sp_library_scan_done(l)) nanosleep(&ts, NULL);
    for (a = 2; a < argc; a++) {
        sp_preset_t *p;
        char st[200];
        double r0, p0, r1, p1, r2, p2;
        uint32_t k;
        int lay;
        sp_library_request_path(l, argv[a]);
        while (!sp_library_ready(l)) nanosleep(&ts, NULL);
        p = sp_library_acquire(l);
        sp_library_status(l, st, sizeof st);
        if (!p) { printf("%s: no preset (%s)\n", argv[a], st); bad++; continue; }
        lay = p->keymap[60];
        printf("%s\n  nlayer %u nzone %u slots %d keymap[60] %d\n", argv[a], p->nlayer, p->nzone, p->nslots, lay);
        if (lay >= 0) {
            const sp_layer_t *L = &p->layers[lay];
            printf("  layer: nch %u layer_gain %.3f/%.3f split_gain_db[0][0] %.3f zidx[0][0] %d\n",
                   L->nch, L->layer_gain[0], L->layer_gain[1], L->split_gain_db[0][0], L->zidx[0][0]);
            if (p->fxrec && L->fx_index < p->nfxrec) {
                const sp_fx_record_t *r = &p->fxrec[L->fx_index];
                uint32_t j;
                for (j = 0; j < r->nent; j++) {
                    uint32_t b = SP_FXR_HDR_WORDS + SP_FXR_ENT_WORDS * j;
                    if (b + SP_FXR_ENT_WORDS > r->nwords) break;
                    printf("    ent %u: src %08x dst %u off %.3f idx %d amt %.3f mode %08x\n", j, r->w[b], r->w[b + 1],
                           sp_fxr_f(r, b + 2), (int)r->w[b + 3], sp_fxr_f(r, b + 4), r->w[b + 5]);
                }
            }
        }
        run(p, 0, &r0, &p0);
        run(p, 1, &r1, &p1);
        printf("  dry  rms %.4f peak %.4f\n  +fx  rms %.4f peak %.4f\n", r0, p0, r1, p1);
        for (k = 0; k < p->nlayer; k++) p->layers[k].layer_gain[0] = p->layers[k].layer_gain[1] = 0;
        run(p, 0, &r2, &p2);
        printf("  dry, layer_gain forced 0: rms %.4f peak %.4f\n", r2, p2);
        if (r0 < 1e-5) bad++;
        sp_library_release(l, p);
    }
    sp_library_close(l);
    return bad ? 1 : 0;
}
