/* fx_probe.c - list the effect slots of a preset (public loader) and measure
 * the peak and RMS of note 60 vel 100 (1 s) after each prefix of the chain,
 * with each slot alone, and with each slot removed.
 * Usage: fx_probe <library root> <file.sth|.stip> */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "sp_fx_chain.h"
#include "sp_library.h"
#include "sp_voice.h"

#define NBLK 344   /* ~1 s of 128-frame blocks */
#define NFR (NBLK * 128)

static sp_voices_t V;
static sp_fx_chain_t C;
static float dry[2 * NFR];
static float buf[2 * 128];

static void render_dry(const sp_preset_t *p)
{
    uint8_t on[3] = {0x90, 60, 100};
    int b;
    sp_voices_init(&V, 44100.0f);
    sp_voices_set_preset(&V, p);
    sp_voices_midi(&V, on, 3);
    for (b = 0; b < NBLK; b++) sp_voices_render(&V, dry + 2 * 128 * b, 128);
}

/* mask bit k = slot k switched on (only slots that were on at load) */
static void run(const sp_preset_t *p, unsigned mask, double *rms, double *pk, double *pkL, double *pkR)
{
    double e = 0, m = 0, mL = 0, mR = 0;
    int b, i, k;
    sp_fx_chain_init(&C, 44100.0f);
    sp_fx_chain_set_bpm(&C, 120.0f);
    sp_fx_chain_load(&C, p->slots, p->nslots);
    for (k = 0; k < C.nslots; k++)
        if (!(mask & (1u << k))) sp_fx_chain_set_on(&C, k, 0);
    for (b = 0; b < NBLK; b++) {
        memcpy(buf, dry + 2 * 128 * b, sizeof buf);
        sp_fx_chain_process(&C, buf, 128);
        for (i = 0; i < 256; i++) {
            double a = fabs(buf[i]);
            e += (double)buf[i] * buf[i];
            if (a > m) m = a;
            if ((i & 1) == 0 && a > mL) mL = a;
            if ((i & 1) == 1 && a > mR) mR = a;
        }
    }
    sp_fx_chain_free(&C);
    *rms = sqrt(e / (2.0 * NFR));
    *pk = m; *pkL = mL; *pkR = mR;
}

static double db(double x, double ref) { return 20.0 * log10(x / ref); }

static void prep(void *ctx, sp_preset_t *p)
{
    (void)ctx;
    sp_voices_prepare(p, 44100.0f);
}

int main(int argc, char **argv)
{
    sp_library_t *l;
    sp_preset_t *p;
    struct timespec ts = {0, 20000000};
    double r, pk, pl, pr, r0, p0;
    int k, i, n;
    char st[200];
    if (argc < 3) return 2;
    l = sp_library_open(argv[1], NULL);
    sp_library_set_prepare(l, prep, NULL);   /* PS-TS bank in the loader thread */
    while (!sp_library_scan_done(l)) nanosleep(&ts, NULL);
    sp_library_request_path(l, argv[2]);
    while (!sp_library_ready(l)) nanosleep(&ts, NULL);
    p = sp_library_acquire(l);
    sp_library_status(l, st, sizeof st);
    if (!p) { printf("no preset (%s)\n", st); return 1; }
    printf("%s : nslots %d\n", argv[2], p->nslots);

    sp_fx_chain_init(&C, 44100.0f);
    sp_fx_chain_load(&C, p->slots, p->nslots);
    for (k = 0; k < p->nslots; k++) {
        const sp_fx_slot_t *s = &p->slots[k];
        const sp_fx_inst_t *in = &C.slot[k];
        printf("slot %d: present %d src %d reg_type %d effect_id %08x mode %u nraw %d -> state %d id %03x mode %u \"%s\"\n",
               k, s->present, s->source, (int)s->reg_type, s->effect_id, s->mode, s->nraw,
               in->state, in->id, in->mode, sp_fx_chain_label(&C, k));
        n = in->vt ? in->vt->nparams : s->nraw;
        for (i = 0; i < n && i < SP_SLOT_KNOBS; i++) {
            const char *nm = (in->vt && in->vt->pname) ? in->vt->pname[i] : "?";
            const char *un = (in->vt && in->vt->units) ? in->vt->units[i] : "";
            float raw = i < s->nraw ? s->raw[i] : -1.0f;
            if (in->vt && in->vt->law)
                printf("    k%d %-12s raw %7.3f -> %10.4f %s\n", i, nm, raw, in->vt->law(i, raw / 128.0f), un ? un : "");
            else
                printf("    k%d %-12s raw %7.3f\n", i, nm, raw);
        }
    }
    n = C.nslots;
    sp_fx_chain_free(&C);

    render_dry(p);
    run(p, 0, &r0, &p0, &pl, &pr);
    printf("dry            : rms %.4f peak %.4f (L %.4f R %.4f)\n", r0, p0, pl, pr);
    for (k = 0; k < n; k++) {
        run(p, (2u << k) - 1, &r, &pk, &pl, &pr);
        printf("slots 0..%d     : rms %.4f (%+.2f dB) peak %.4f (%+.2f dB) L %.4f R %.4f\n", k, r, db(r, r0), pk, db(pk, p0), pl, pr);
    }
    for (k = 0; k < n; k++) {
        run(p, 1u << k, &r, &pk, &pl, &pr);
        printf("slot %d alone   : rms %.4f (%+.2f dB) peak %.4f (%+.2f dB)\n", k, r, db(r, r0), pk, db(pk, p0));
    }
    for (k = 0; k < n; k++) {
        run(p, ~(1u << k), &r, &pk, &pl, &pr);
        printf("all but slot %d : rms %.4f (%+.2f dB) peak %.4f (%+.2f dB)\n", k, r, db(r, r0), pk, db(pk, p0));
    }
    sp_library_release(l, p);
    sp_library_close(l);
    return 0;
}
