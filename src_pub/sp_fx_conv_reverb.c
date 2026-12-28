/* sp_fx_conv_reverb.c - 0x509 Convolution Reverb: one of 18 stereo impulse
 * responses of the user, stretched, filtered and mixed with the input. */
/* Clean-room: written from a behaviour sheet and test measurements only, by an
 * author who had access neither to the original program nor to any earlier
 * version of this effect. */
#include "sp_fx.h"
#include "sp_fx_conv.h"

enum { P_IR, P_TIME, P_HP, P_LP, P_STEREO, P_MIX, NPARAM };
#define NIR 18

static const char *const cr_file[NIR] = {
    "TightAmb", "Overhead", "MidRoom", "FarRoom", "Condensers1", "Condensers2",
    "Ribbon1", "Ribbon2", "Ribbon3", "Amp Closet", "Small Studio", "Mid Studio",
    "Large Studio", "Hall", "Miro 2 IRs_Church", "Miro 2 IRs_Concert Hall",
    "Miro 2 IRs_Studio", "Miro 2 IRs_Theater"
};

/* Second order section in state variable form (trapezoidal, exact cutoff):
 * same response as the RBJ low-pass and high-pass, but accurate in single
 * precision down to a few Hz. */
typedef struct {
    int on;
    float a1, a2, a3, k;
    float s1[2], s2[2];
} cr_svf;

typedef struct {
    spc_bank bank;
    int any;                /* at least one response is there */
    int ready;              /* setup succeeded */
    int ir, rate;           /* what the kernel was made for; ir < 0: nothing */
    float fs, stereo, wet, dry;
    cr_svf hp, lp;
} cr_state;

static void cr_svf_set(cr_svf *f, int on, float hz, float fs)
{
    float g, lim = 0.49f * fs;
    if (!on) {
        memset(f, 0, sizeof *f);
        return;
    }
    if (hz > lim) hz = lim;
    g = tanf((float)SPC_PI * hz / fs);
    f->on = 1;
    f->k = 1.0f / 0.7f;
    f->a1 = 1.0f / (1.0f + g * (g + f->k));
    f->a2 = g * f->a1;
    f->a3 = g * f->a2;
}

static void cr_svf_clear(cr_svf *f)
{
    f->s1[0] = f->s1[1] = f->s2[0] = f->s2[1] = 0.0f;
}

static void cr_svf_run(cr_svf *f, int ch, float *x, int n, int high)
{
    const float a1 = f->a1, a2 = f->a2, a3 = f->a3, k = f->k;
    float s1 = f->s1[ch], s2 = f->s2[ch];
    int i;
    for (i = 0; i < n; i++) {
        float v0 = x[i], v3 = v0 - s2;
        float v1 = a1 * s1 + a2 * v3, v2 = s2 + a2 * s1 + a3 * v3;
        s1 = 2.0f * v1 - s1;
        s2 = 2.0f * v2 - s2;
        x[i] = high ? v0 - k * v1 - v2 : v2;
    }
    /* End of a decay: no denormals, and back to true silence. */
    if (fabsf(s1) + fabsf(s2) < 1e-15f) s1 = s2 = 0.0f;
    f->s1[ch] = s1; f->s2[ch] = s2;
}

static void *cr_create(void)
{
    cr_state *st = calloc(1, sizeof *st);
    int n;
    if (!st) return NULL;
    n = spc_bank_open(&st->bank, cr_file, NIR);
    if (n < 0) { free(st); return NULL; }
    st->any = n > 0;
    st->ir = -1;
    st->dry = 1.0f;
    return st;
}

static void cr_destroy(void *p)
{
    cr_state *st = p;
    if (!st) return;
    spc_bank_close(&st->bank);
    free(st);
}

static void cr_setup(void *p, float fs, uint32_t mode)
{
    cr_state *st = p;
    int r = (int)(fs + 0.5f);
    (void)mode;
    if (!st->any || (st->ready && st->bank.fs == r)) return;
    st->ready = spc_bank_rate_init(&st->bank, r) == 0;
    st->fs = fs;
    st->ir = -1;
}

static void cr_reset(void *p)
{
    cr_state *st = p;
    if (!st->ready) return;
    spc_conv_reset(spc_bank_conv(&st->bank));
    cr_svf_clear(&st->hp);
    cr_svf_clear(&st->lp);
}

static float cr_law(int i, float p)
{
    float v = spc_knob(p);
    switch (i) {
    case P_IR: return (float)(spc_choice(p, NIR) + 1);
    case P_HP: return 20.0f * powf(15.0f, v);
    case P_LP: return 1000.0f * powf(20.0f, v);
    default:   return 100.0f * v;
    }
}

static void cr_set_params(void *p, const float *v, uint32_t changed)
{
    cr_state *st = p;
    if (!st->ready) return;
    if (changed & (1u << P_IR | 1u << P_TIME)) {
        int ir = spc_choice(v[P_IR], NIR);
        int rate = spc_bank_rate(&st->bank, 0.5f * (spc_knob(v[P_TIME]) + 1.0f));
        /* Heavy: only when the kernel would really be another one. */
        if (ir != st->ir || rate != st->rate) {
            st->ir = ir; st->rate = rate;
            spc_bank_select(&st->bank, ir, rate);
        }
    }
    if (changed & (1u << P_HP))
        cr_svf_set(&st->hp, spc_knob(v[P_HP]) > 0.0f, cr_law(P_HP, v[P_HP]), st->fs);
    if (changed & (1u << P_LP))
        cr_svf_set(&st->lp, spc_knob(v[P_LP]) < 1.0f, cr_law(P_LP, v[P_LP]), st->fs);
    if (changed & (1u << P_STEREO)) st->stereo = spc_knob(v[P_STEREO]);
    if (changed & (1u << P_MIX)) {
        st->wet = spc_knob(v[P_MIX]);
        st->dry = sqrtf(1.0f - st->wet * st->wet);
    }
}

static void cr_process(void *p, float *lr, int frames)
{
    cr_state *st = p;
    float a[SP_FX_BLOCK], b[SP_FX_BLOCK];
    if (!st->ready) return;
    if (spc_bank_poll(&st->bank)) { cr_svf_clear(&st->hp); cr_svf_clear(&st->lp); }
    while (frames > 0) {
        int n = frames < SP_FX_BLOCK ? frames : SP_FX_BLOCK, i;
        const float same = st->wet * st->stereo, cross = st->wet - same, dry = st->dry;
        for (i = 0; i < n; i++) {
            float l = lr[2 * i], r = lr[2 * i + 1];
            a[i] = 0.55f * l + 0.45f * r;
            b[i] = 0.55f * r + 0.45f * l;
        }
        spc_conv_process(spc_bank_conv(&st->bank), a, b, n);
        if (st->hp.on) { cr_svf_run(&st->hp, 0, a, n, 1); cr_svf_run(&st->hp, 1, b, n, 1); }
        if (st->lp.on) { cr_svf_run(&st->lp, 0, a, n, 0); cr_svf_run(&st->lp, 1, b, n, 0); }
        for (i = 0; i < n; i++) {
            lr[2 * i] = dry * lr[2 * i] + same * a[i] + cross * b[i];
            lr[2 * i + 1] = dry * lr[2 * i + 1] + same * b[i] + cross * a[i];
        }
        lr += 2 * n; frames -= n;
    }
}

static const float cr_def[NPARAM] = {2, 128, 0, 128, 128, 32};
static const float cr_slew[NPARAM] = {-1, -1, 0.0002f, 0.0002f, 0.0002f, 0.0002f};
static const char *const cr_pname[NPARAM] = {"IR", "Time", "HP", "LP", "Stereo", "Mix"};
static const char *const cr_unit[NPARAM] = {"", "%", "Hz", "Hz", "%", "%"};

const sp_fx_vt sp_fx_conv_reverb = {
    0x509, "ConvoRoom", NPARAM, cr_def, cr_slew, cr_pname, cr_unit,
    cr_create, cr_destroy, cr_setup, cr_reset, cr_set_params, NULL, cr_process, cr_law
};
