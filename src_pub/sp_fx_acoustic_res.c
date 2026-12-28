/* sp_fx_acoustic_res.c - 0x50a Acoustic Resonance: adds to the input the
 * resonance of one of 10 instrument bodies (stereo responses of the user). */
/* Clean-room: written from a behaviour sheet and test measurements only, by an
 * author who had access neither to the original program nor to any earlier
 * version of this effect. */
#include "sp_fx.h"
#include "sp_fx_conv.h"

enum { P_INST, P_TIMBRE, P_WIDTH, P_LEVEL, P_CONTROL, P_SUSTAIN, NPARAM };
#define NIR 10

static const char *const ar_file[NIR] = {
    "Steinway D Undamped", "Yamaha C5 Undamped", "Yamaha U3 Undamped",
    "Ac_Gtr_HD28", "Ac_Gtr_D35", "Ac_Gtr_Giussani", "Ac_Gtr_Giannini",
    "Art Deco Soundboard", "Brandenburg Soundboard", "Philharmonik Grand Soundboard"
};
typedef struct {
    spc_bank bank;
    int any;                /* at least one response is there */
    int ready;              /* setup succeeded */
    int inst, rate;         /* what the kernel was made for; inst < 0: nothing */
    int sustain;
    float c;                /* Control gain */
    float same, cross;      /* Width matrix */
    float level;            /* 0.1 v^2 */
} ar_state;

static void *ar_create(void)
{
    ar_state *st = calloc(1, sizeof *st);
    int n;
    if (!st) return NULL;
    n = spc_bank_open(&st->bank, ar_file, NIR);
    if (n < 0) { free(st); return NULL; }
    st->any = n > 0;
    st->inst = -1;
    st->sustain = 1;
    st->same = 1.0f;
    return st;
}

static void ar_destroy(void *p)
{
    ar_state *st = p;
    if (!st) return;
    spc_bank_close(&st->bank);
    free(st);
}

static void ar_setup(void *p, float fs, uint32_t mode)
{
    ar_state *st = p;
    int r = (int)(fs + 0.5f);
    (void)mode;
    if (!st->any || (st->ready && st->bank.fs == r)) return;
    st->ready = spc_bank_rate_init(&st->bank, r) == 0;
    st->inst = -1;
    st->sustain = 1;
    st->c = 0.0f;
}

static void ar_reset(void *p)
{
    ar_state *st = p;
    if (st->ready) spc_conv_reset(spc_bank_conv(&st->bank));
}

static float ar_law(int i, float p)
{
    if (i == P_INST) return (float)(spc_choice(p, NIR) + 1);
    if (i == P_SUSTAIN) return (float)spc_choice(p, 2);
    return 100.0f * spc_knob(p);
}

static void ar_set_sustain(ar_state *st, int on)
{
    if (on == st->sustain) return;
    st->sustain = on;
    spc_conv_reset(spc_bank_conv(&st->bank));
}

static void ar_set_params(void *p, const float *v, uint32_t changed)
{
    ar_state *st = p;
    int inst, rate;
    if (!st->ready) return;
    if (changed & (1u << P_INST | 1u << P_TIMBRE)) {
        inst = spc_choice(v[P_INST], NIR);
        rate = spc_bank_rate(&st->bank, spc_knob(v[P_TIMBRE]));
        /* Heavy: only when the kernel would really be another one. */
        if (inst != st->inst || rate != st->rate) {
            st->inst = inst; st->rate = rate;
            spc_bank_select(&st->bank, inst, rate);
        }
    }
    if (changed & (1u << P_WIDTH)) {
        float h = 1.0f - spc_knob(v[P_WIDTH]);
        st->same = 1.0f / (1.0f + h);
        st->cross = h * st->same;
    }
    if (changed & (1u << P_LEVEL)) {
        float x = spc_knob(v[P_LEVEL]);
        st->level = 0.1f * x * x;
    }
    if (changed & (1u << P_CONTROL)) {
        if (st->sustain) {
            if (st->c <= 0.0f) spc_conv_reset(spc_bank_conv(&st->bank));
            st->c = spc_knob(v[P_CONTROL]);
        } else {
            st->c = 1.0f;
        }
    }
    /* The knob alone decides, whatever the instrument: what it shows plays. */
    if (changed & (1u << P_SUSTAIN))
        ar_set_sustain(st, spc_choice(v[P_SUSTAIN], 2));
}

static void ar_process(void *p, float *lr, int frames)
{
    ar_state *st = p;
    float a[SP_FX_BLOCK], b[SP_FX_BLOCK];
    float g, same, cross;
    if (!st->ready) return;
    spc_bank_poll(&st->bank);
    /* Control at 0: nothing is heard, and whatever brings the resonance back
     * (Control, Sustain, Instrument) clears it first. Nothing to compute. */
    if (st->sustain && st->c <= 0.0f) return;
    g = 0.912010839f * st->level;                       /* -0.8 dB */
    if (st->sustain) g *= st->c;
    same = g * st->same; cross = g * st->cross;
    while (frames > 0) {
        int n = frames < SP_FX_BLOCK ? frames : SP_FX_BLOCK, i;
        for (i = 0; i < n; i++) { a[i] = lr[2 * i]; b[i] = lr[2 * i + 1]; }
        spc_conv_process(spc_bank_conv(&st->bank), a, b, n);
        for (i = 0; i < n; i++) {
            lr[2 * i] += same * a[i] + cross * b[i];
            lr[2 * i + 1] += same * b[i] + cross * a[i];
        }
        lr += 2 * n; frames -= n;
    }
}

static const float ar_def[NPARAM] = {0, 64, 128, 64, 0, 1};
static const float ar_slew[NPARAM] = {-1, -1, 0.0002f, 0.0002f, 0.0002f, -1};
static const char *const ar_pname[NPARAM] =
    {"Instrument", "Timbre", "Width", "Level", "Control", "Sustain"};
static const char *const ar_unit[NPARAM] = {"", "%", "%", "%", "%", ""};

const sp_fx_vt sp_fx_acoustic_res = {
    0x50a, "Acoustic Resonance", NPARAM, ar_def, ar_slew, ar_pname, ar_unit,
    ar_create, ar_destroy, ar_setup, ar_reset, ar_set_params, NULL, ar_process, ar_law
};
