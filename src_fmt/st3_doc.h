/* st3_doc.h - SampleTank 3 instrument reader: document, sample packs, zones.
 * Interface to implement. Runs on a worker thread: allocation allowed.
 * Files are untrusted: any text, number or size may be wrong; never read out
 * of bounds, never loop for ever, never crash. */
#ifndef ST3_DOC_H
#define ST3_DOC_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define ST3D_PATH 1024
#define ST3D_WEIGHTS 4

/* provided by the caller: opens a file for binary reading, NULL on failure */
extern FILE *st3d_fopen(const char *path);

typedef struct { void (*f)(void *ctx, const char *msg); void *ctx; } st3d_warn_t;   /* f may be NULL */

/* ---- document tree (section 1) ------------------------------------------- */
typedef struct st3d_doc st3d_doc_t;
st3d_doc_t *st3d_parse(const char *text);        /* NUL terminated, stays valid until st3d_free */
void st3d_free(st3d_doc_t *d);                   /* NULL allowed */
/* nodes are numbers >= 0; -1 = none, accepted by every call */
int  st3d_root(const st3d_doc_t *d);             /* the GlobalParameters node */
/* next child of parent named 'name' after child 'after' (-1: the first) */
int  st3d_child(const st3d_doc_t *d, int parent, const char *name, int after);
/* attribute text, entities decoded, cut to len - 1; 0 and "" when absent, else 1 */
int  st3d_attr(const st3d_doc_t *d, int node, const char *name, char *out, size_t len);
double st3d_num(const st3d_doc_t *d, int node, const char *name, double def);

/* ---- zones (sections 2 to 4) --------------------------------------------- */
enum { ST3D_OK = 0, ST3D_MISSING };
typedef struct {
    int      node;                               /* Waveform node, -1: unused number */
    int      status;                             /* ST3D_* */
    char    *pack;                               /* path of the sample pack */
    char    *name;                               /* name looked up in the pack */
    uint32_t base, size;                         /* audio file inside the pack */
} st3d_wave_t;

enum { ST3D_ATTACK = 0, ST3D_RELEASE, ST3D_FIRST, ST3D_LEGATO };
typedef struct { int cc, lo, hi, fade_lo, fade_hi; } st3d_weight_t;   /* cc -1: note velocity */
typedef struct {
    int elem;                                    /* element number, from 0 */
    int elem_node, region_node, set_node, osc_node;
    int osc, nosc;                               /* oscillator 0 or 1, of 1 or 2 */
    int wave;                                    /* index in waves[] */
    int lokey, hikey, lovel, hivel, root;
    int keytrack;                                /* 0: fixed pitch */
    int trigger;                                 /* ST3D_* */
    int sw_lo, sw_hi, sw_key;                    /* key switch; sw_key -1: none */
    int rr_n, rr_idx, rr_random, rr_group;       /* takes; rr_n 1: none, group -1 */
    int seq_n, seq_idx, seq_random;              /* articulation round robin; seq_n 1: none */
    int nweight;
    st3d_weight_t weight[ST3D_WEIGHTS];
    int mute;                                    /* mute group, -1: none */
    float tune, gain, start;                     /* octaves, dB, seconds */
    int grid;                                    /* compressed waveform */
} st3d_zone_t;

typedef struct {
    char name[64];
    float loop_bpm;                              /* 0: unknown */
    st3d_wave_t *waves; int nwaves;
    st3d_zone_t *zones; int nzones;
} st3d_inst_t;

/* path: the instrument file. 0, or -1 when there is no root or no memory */
int  st3d_load(st3d_inst_t *in, const st3d_doc_t *d, const char *path, const st3d_warn_t *w);
void st3d_unload(st3d_inst_t *in);

#endif
