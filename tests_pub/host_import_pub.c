/* host_import_pub.c - public build: SETUP page PREVIEW and IMPORT, Linux only.
 * A writable empty library <tmp>/lib/MyLib is chosen (USE), then the chooser
 * highlights <srcdir>/<file.sf2>: PREVIEW plays its presets one after the
 * other without touching the index, IMPORT adds them to the user bank and
 * only the user bank is walked again (list mode 3), a new instance reads
 * them from the list file. The status counts npre .pnz + the npre presets of
 * the copy in User/Sources (indexed for linking, hidden in the browser).
 * usage: host_import <tmp dir> <src dir> <file.sf2> <nb presets>
 */
#include "engine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define BLOCK 128
static const mpc_engine_t *E;
static int16_t buf[2 * BLOCK];
static int fails;

static void get(void *x, const char *key, char *out, int len)
{
    if (E->get_param(x, key, out, len) <= 0) snprintf(out, len, "<none>");
}

static void set(void *x, const char *key, const char *v) { E->set_param(x, key, v); }

static int check(int ok, const char *what)
{
    printf("%-46s %s\n", what, ok ? "ok" : "FAIL");
    fails += !ok;
    return ok;
}

static void wait_list(void *x)
{
    char s[64];
    int ms;
    for (ms = 0; ms < 5000; ms += 5) {
        get(x, "lib_dpage_display", s, sizeof s);
        if (strcmp(s, "...")) return;
        usleep(5000);
    }
}

static void wait_scan(void *x)
{
    char st[256];
    int ms;
    for (ms = 0; ms < 60000; ms += 5) {
        E->render(x, buf, BLOCK);
        get(x, "status_display", st, sizeof st);
        if (!strstr(st, "Reading") && !strstr(st, "scanning") && !strstr(st, "oading")) break;
        usleep(5000);
    }
    E->render(x, buf, BLOCK);
}

/* waits until lib_target no longer starts with `busy` */
static void wait_msg(void *x, const char *busy)
{
    char s[256];
    int ms;
    for (ms = 0; ms < 60000; ms += 5) {
        E->render(x, buf, BLOCK);
        get(x, "lib_target", s, sizeof s);
        if (strncmp(s, busy, strlen(busy))) return;
        usleep(5000);
    }
}

static int open_row(void *x, const char *name)
{
    char s[256], k[32], v[16];
    int i, n, r;
    get(x, "lib_dpage_display", s, sizeof s);
    n = atoi(strchr(s, '/') ? strchr(s, '/') + 1 : s);
    for (i = 0; i < n; i++) {
        snprintf(v, sizeof v, "%d", i);
        set(x, "lib_dcur", "0");
        set(x, "lib_dcur", v);
        get(x, "lib_dcur", s, sizeof s);
        if (atoi(s) != i) continue;
        s[0] = 0;
        for (r = 1; r <= 8; r++) {
            snprintf(k, sizeof k, "lib_dsel_%d_on", r);
            get(x, k, v, sizeof v);
            if (v[0] == '1') {
                snprintf(k, sizeof k, "lib_dsel_%d", r);
                get(x, k, s, sizeof s);
                break;
            }
        }
        if (!strncmp(s, name, strlen(name)) && (!s[strlen(name)] || s[strlen(name)] == ' ')) {
            set(x, "lib_open", "1");
            wait_list(x);
            return 1;
        }
    }
    return 0;
}

/* chooser: drives, then each '/' component of path */
static int browse_path(void *x, const char *path)
{
    char p[512], *t, *save = NULL;
    set(x, "lib_drives", "1");
    wait_list(x);
    if (!open_row(x, "/")) return 0;
    snprintf(p, sizeof p, "%s", path);
    for (t = strtok_r(p, "/", &save); t; t = strtok_r(NULL, "/", &save))
        if (!open_row(x, t)) return 0;
    return 1;
}

static int nsounds(void *x)
{
    char st[256];
    get(x, "status_display", st, sizeof st);
    return strstr(st, " sounds") ? atoi(st) : -1;
}

int main(int argc, char **argv)
{
    char data[512], lib[512], s[1024], st[256], name1[256];
    void *x;
    const char *tmp = argc > 1 ? argv[1] : "/tmp/sp", *srcdir = argc > 2 ? argv[2] : "/src",
               *file = argc > 3 ? argv[3] : "test.sf2";
    int npre = argc > 4 ? atoi(argv[4]) : 3, n0, n1;
    E = mpc_engine();
    snprintf(data, sizeof data, "%s/plugins/SamplePanzer/library", tmp);
    snprintf(lib, sizeof lib, "%s/lib/MyLib", tmp);
    snprintf(s, sizeof s, "rm -rf '%s' && mkdir -p '%s' '%s/Strings'", tmp, data, lib);
    if (system(s)) return 1;

    x = E->create(data);
    wait_scan(x);
    check(browse_path(x, tmp + 1) && open_row(x, "lib"), "chooser: <tmp>/lib");
    check(open_row(x, "MyLib"), "open MyLib");
    set(x, "lib_use", "1");
    wait_scan(x);
    get(x, "status_display", st, sizeof st);
    printf("status: %s\n", st);
    n0 = nsounds(x);
    check(n0 == 0, "USE: empty library, 0 sounds");

    /* PREVIEW */
    check(browse_path(x, srcdir + 1), "chooser: source folder");
    open_row(x, file);                           /* a file: highlighted only */
    get(x, "lib_target", s, sizeof s);
    printf("target: %s\n", s);
    check(!strncmp(s, "PREVIEW / IMPORT", 16), "file highlighted: PREVIEW / IMPORT");
    set(x, "lib_preview", "1");
    wait_msg(x, "PREVIEW: loading");
    wait_scan(x);
    get(x, "lib_target", s, sizeof s);
    printf("preview 1: %s\n", s);
    check(!strncmp(s, "PREVIEW 1/", 10), "PREVIEW: first preset");
    get(x, "sound_display", name1, sizeof name1);
    get(x, "status_display", st, sizeof st);
    printf("sound: %s | status: %s\n", name1, st);
    check(strstr(s, name1) != NULL, "sound_display = previewed preset");
    set(x, "lib_preview", "1");
    wait_msg(x, "PREVIEW: loading");
    wait_scan(x);
    get(x, "lib_target", s, sizeof s);
    get(x, "sound_display", st, sizeof st);
    printf("preview 2: %s | sound: %s\n", s, st);
    check(npre < 2 || (!strncmp(s, "PREVIEW 2/", 10) && strcmp(st, name1)), "PREVIEW again: next preset");
    check(nsounds(x) == 0, "PREVIEW leaves the index alone");

    /* IMPORT: only the user bank is walked again */
    set(x, "lib_import", "1");
    wait_msg(x, "IMPORT: ");
    get(x, "lib_target", s, sizeof s);
    printf("import: %s\n", s);
    {
        int ms;
        for (ms = 0; ms < 60000 && nsounds(x) <= 0; ms += 5) { E->render(x, buf, BLOCK); usleep(5000); }
    }
    wait_scan(x);
    get(x, "status_display", st, sizeof st);
    printf("status: %s\n", st);
    n1 = nsounds(x);
    check(n1 == 2 * npre, "IMPORT: .pnz + hidden User/Sources presets");
    E->destroy(x);

    /* a new instance reads the list file written by the user rescan */
    x = E->create(data);
    wait_scan(x);
    get(x, "status_display", st, sizeof st);
    printf("new instance: %s\n", st);
    check(nsounds(x) == 2 * npre, "new instance: list file holds them");
    E->destroy(x);
    printf("%s\n", fails ? "FAILED" : "PASSED");
    return fails != 0;
}
