/* host_pnz.c - unit test of src_ui/ui_pnz.c (writes only under argv[1]). */
#include "ui_pnz.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)
int main(int argc, char **argv)
{
    const char *root = argc > 1 ? argv[1] : "pnz_tmp";
    ui_pnz_head_t h, r;
    char out[2048], san[64], *body;
    const char *state = "sound=12\ncutoff=0.25\nlevel=0.8\nsound_next=0\nlib_path=/x\nbank_tsel_3=1\n"
                        "fx_p1=0.5\nsave_name=abc\ncat=3\n;path=/a/b.sth;lib=/a\n";
    ui_pnz_sanitize(" ./My:Pad*?. ", san, sizeof san);
    CHECK(!strcmp(san, "_My_Pad__"));
    CHECK(ui_pnz_cat_index("piano") == 9 && ui_pnz_cat_index("Loops") == 5 && ui_pnz_cat_index("zz") == 14);
    memset(&h, 0, sizeof h);
    snprintf(h.name, sizeof h.name, "My Pad/1");
    snprintf(h.category, sizeof h.category, "Synth");
    snprintf(h.src_path, sizeof h.src_path, "SampleTank 2/Synth/Pad.sth");
    h.src_size = 1234;
    CHECK(ui_pnz_write(root, &h, state, 0, out, sizeof out) == 0);
    printf("written %s\n", out);
    CHECK(ui_pnz_write(root, &h, state, 0, out, sizeof out) == 1);
    CHECK(ui_pnz_write(root, &h, state, 1, out, sizeof out) == 0);
    CHECK(ui_pnz_read(out, &r, &body) == 0);
    CHECK(!strcmp(r.name, "My Pad/1") && !strcmp(r.category, "Synth") && r.src_size == 1234);
    CHECK(!strcmp(r.src_path, "SampleTank 2/Synth/Pad.sth"));
    printf("body:\n%s", body);
    CHECK(!strcmp(body, "cutoff=0.25\nlevel=0.8\nfx_p1=0.5\n"));
    free(body);
    CHECK(ui_pnz_read("host_pnz.c", &r, NULL) == -1);
    {   /* SAVE page */
        ui_save_t v;
        char b2[256], src[1024];
        int d;
        FILE *f;
        ui_save_init(&v);
        ui_save_prefill(&v, "Grand Piano", "", "/banks/SampleTank 2/Piano/Acoustic/GP.sth");
        CHECK(v.cat == ui_pnz_cat_index("Piano"));
        ui_save_prefill(&v, "Pad", "Synth", "/x/Other/a.pnz");
        CHECK(v.cat == ui_pnz_cat_index("Synth"));
        ui_save_prefill(&v, "Odd", "", "/x/y/z.sth");
        CHECK(v.cat == UI_PNZ_NCAT - 1);
        ui_save_set(&v, "kb_clear", 1, &d);
        ui_save_set(&v, "kb_A", 1, &d);
        ui_save_set(&v, "save_lower", 1, &d);
        ui_save_set(&v, "kb_B", 1, &d);
        ui_save_set(&v, "kb_B", 0, &d);           /* release: nothing */
        ui_save_set(&v, "kb_minus", 1, &d);
        ui_save_set(&v, "kb_left", 1, &d);
        ui_save_set(&v, "kb_back", 1, &d);        /* deletes the b */
        ui_save_get(&v, "save_name", "src", b2, sizeof b2);
        printf("save_name %s\n", b2);
        CHECK(!strncmp(b2, "A[-]", 4));
        CHECK(ui_save_get(&v, "save_ch_1", "", b2, sizeof b2) == 1 && !strcmp(b2, "A"));
        CHECK(ui_save_get(&v, "save_ch_2", "", b2, sizeof b2) == 1 && !strcmp(b2, "-"));
        CHECK(ui_save_get(&v, "save_ch_3", "", b2, sizeof b2) == 0 && !b2[0]);
        CHECK(ui_save_get(&v, "save_ch_2_on", "", b2, sizeof b2) == 1 && b2[0] == '1');
        CHECK(ui_save_get(&v, "save_ch_1_on", "", b2, sizeof b2) == 1 && b2[0] == '0');
        CHECK(ui_save_set(&v, "save_ch_1", 0, &d) == 1 && v.cpos == 1);
        ui_save_set(&v, "save_cat", 9, &d);
        ui_save_get(&v, "save_info", "Grand Piano", b2, sizeof b2);
        printf("save_info %s\n", b2);
        CHECK(strstr(b2, "User/Piano/A-.pnz") != NULL);
        ui_save_set(&v, "save_do", 1, &d);
        CHECK(d == 1);
        snprintf(src, sizeof src, "%s/src.sth", root);
        f = fopen(src, "wb");
        fputs("12345", f);
        fclose(f);
        CHECK(ui_save_do(&v, root, src, state, out, sizeof out) == 0);
        CHECK(ui_save_do(&v, root, src, state, out, sizeof out) == 1 && v.armed);
        printf("msg %s\n", v.msg);
        CHECK(ui_save_do(&v, root, src, state, out, sizeof out) == 0 && !v.armed);
        CHECK(ui_pnz_read(out, &r, NULL) == 0 && !strcmp(r.src_path, "src.sth") && r.src_size == 5);
        CHECK(!strcmp(r.category, "Piano") && !strcmp(r.name, "A-"));
        CHECK(ui_save_do(&v, root, "", state, out, sizeof out) == -1);
    }
    printf("PASSED\n");
    return 0;
}
