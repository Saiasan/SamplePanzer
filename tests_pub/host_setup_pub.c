/* host_setup_pub.c - public build: SETUP page (library folder chooser), Linux only (absolute
 * '/' paths): create on an empty data folder, walk to a library with the
 * chooser, UTILISER, check the scan, the shared choice file and the state.
 * usage: host_setup <tmp dir> <library parent> <library folder name>
 * The library is only read (mount it read-only).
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

/* waits for the chooser listing ("..." gone) */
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
    for (ms = 0; ms < 120000; ms += 5) {
        E->render(x, buf, BLOCK);
        get(x, "status_display", st, sizeof st);
        if (!strstr(st, "Reading") && !strstr(st, "scanning") && !strstr(st, "loading")) break;
        usleep(5000);
    }
    E->render(x, buf, BLOCK);
}

/* highlights the row named `name` (cursor steps like Q-Link 1) and opens it */
static int open_row(void *x, const char *name)
{
    char s[256], k[32], v[16];
    int i, n, r;
    get(x, "lib_dpage_display", s, sizeof s);
    n = atoi(strchr(s, '/') ? strchr(s, '/') + 1 : s);
    for (i = 0; i < n; i++) {
        snprintf(v, sizeof v, "%d", i);
        set(x, "lib_dcur", "0");      /* first step lights the top row */
        set(x, "lib_dcur", v);
        get(x, "lib_dcur", s, sizeof s);
        if (atoi(s) != i) continue;
        s[0] = 0;
        for (r = 1; r <= 8; r++) { /* the lit row */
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

static void show(void *x, const char *tag)
{
    char s[256], k[32];
    int r;
    get(x, "lib_bdir", s, sizeof s);
    printf("[%s] bdir: %s\n", tag, s);
    for (r = 1; r <= 8; r++) {
        char on[8];
        snprintf(k, sizeof k, "lib_dsel_%d", r);
        get(x, k, s, sizeof s);
        snprintf(k, sizeof k, "lib_dsel_%d_on", r);
        get(x, k, on, sizeof on);
        if (strcmp(s, "<none>")) printf("   %s %s\n", on[0] == '1' ? "*" : " ", s);
    }
    get(x, "lib_dpage_display", s, sizeof s);
    printf("   rows %s\n", s);
    get(x, "lib_target", s, sizeof s);
    printf("   %s\n", s);
}

int main(int argc, char **argv)
{
    char data[512], pref[600], s[1024], state[2048], want[600];
    void *x;
    const char *tmp = argc > 1 ? argv[1] : "/tmp/sp", *parent = argc > 2 ? argv[2] : "/banks",
               *libname = argc > 3 ? argv[3] : "SampleTank 2";
    FILE *f;
    E = mpc_engine();
    snprintf(data, sizeof data, "%s/plugins/SamplePanzer/library", tmp);
    snprintf(s, sizeof s, "mkdir -p '%s'", data);
    if (system(s)) return 1;
    snprintf(pref, sizeof pref, "%s/plugins/samplepanzer-library.txt", tmp);
    remove(pref);

    x = E->create(data);
    wait_scan(x);
    get(x, "status_display", s, sizeof s);
    printf("status: %s\n", s);
    check(strstr(s, "0 sounds") != NULL || strstr(s, "No ") != NULL, "empty data folder: no sounds");
    wait_list(x);
    show(x, "start");
    {   /* public build: <plugin>/cache sits next to library, so find the lit row by name */
        int r, lit = 0;
        char k[32], on[8];
        for (r = 1; r <= 8; r++) {
            snprintf(k, sizeof k, "lib_dsel_%d_on", r);
            get(x, k, on, sizeof on);
            snprintf(k, sizeof k, "lib_dsel_%d", r);
            get(x, k, s, sizeof s);
            if (on[0] == '1' && !strncmp(s, "library", 7)) lit = 1;
        }
        check(lit, "chooser opens on the data folder, lit");
    }

    set(x, "lib_drives", "1");
    wait_list(x);
    show(x, "drives");
    check(open_row(x, "/"), "drives: open /");
    show(x, "root");
    check(open_row(x, parent + 1), "open the library parent");
    show(x, "parent");
    get(x, "lib_bdir", s, sizeof s);
    check(strstr(s, "[ST]") != NULL, "parent marked [ST] (ST2InstrCache.dat)");
    check(open_row(x, libname), "open the library folder");
    show(x, "library");
    check(open_row(x, ".."), "..: back to the parent");
    show(x, "up");
    get(x, "lib_target", s, sizeof s);
    check(strstr(s, libname) != NULL, "..: folder we came from highlighted");

    set(x, "lib_use", "1");
    wait_scan(x);
    get(x, "status_display", s, sizeof s);
    printf("status: %s\n", s);
    get(x, "state", state, sizeof state);
    snprintf(want, sizeof want, ";path=%s/%s/", parent, libname);
    check(strstr(state, want) != NULL, "UTILISER: a sound of the new library");
    get(x, "sound_display", s, sizeof s);
    printf("sound: %s\n", s);
    check(strcmp(s, "-") && strcmp(s, "<none>"), "first sound loaded");
    get(x, "lib_path", s, sizeof s);
    printf("lib_path: %s\n", s);
    snprintf(want, sizeof want, "%s/%s", parent, libname);
    f = fopen(pref, "rb");
    s[0] = 0;
    if (f) {
        if (!fgets(s, sizeof s, f)) s[0] = 0;
        fclose(f);
    }
    s[strcspn(s, "\n")] = 0;
    check(!strcmp(s, want), "shared choice file written");
    get(x, "state", state, sizeof state);
    printf("state tail: %s\n", strstr(state, ";path=") ? strstr(state, ";path=") : state);
    snprintf(s, sizeof s, ";lib=%s", want);
    check(strstr(state, s) != NULL, "state holds lib=");
    get(x, "sound_display", want, sizeof want);
    E->destroy(x);

    /* a new instance reads the shared choice */
    x = E->create(data);
    wait_scan(x);
    get(x, "status_display", s, sizeof s);
    check(strstr(s, "sounds") != NULL && !strstr(s, " 0 sounds") && strncmp(s, "0 sounds", 8), "new instance: shared choice scanned");

    /* project restore on another library choice: lib= wins, sound found again */
    remove(pref);
    E->destroy(x);
    x = E->create(data);
    set(x, "state", state);
    wait_scan(x);
    get(x, "sound_display", s, sizeof s);
    printf("restored sound: %s (want %s)\n", s, want);
    check(!strcmp(s, want), "state restore: library and sound");
    E->destroy(x);
    printf("%s\n", fails ? "FAILED" : "PASSED");
    return fails != 0;
}
