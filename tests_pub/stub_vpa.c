/* stub_vpa.c - unit tests only: stands for fmt_st3_vpa() of src_fmt.
 * Returns the path in SP_TEST_VPA when set (effects that read their tables
 * from the instrument library then run for real), else -1 (they stay
 * transparent). fmt_st3_app_file() reads <SP_TEST_IR_DIR>/<name> (full
 * relative path, Leslie 147), else the file of the same base name in that
 * folder (Convolution Reverb), else fails. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int fmt_st3_vpa(char *out, size_t n)
{
    const char *p = getenv("SP_TEST_VPA");
    if (!p || !*p) return -1;
    snprintf(out, n, "%s", p);
    return 0;
}

int fmt_st3_vpa_f32(long off, unsigned hash, float *out, int n)
{
    char p[1024];
    FILE *f;
    size_t k;
    (void)hash;
    if (fmt_st3_vpa(p, sizeof p) != 0 || !(f = fopen(p, "rb"))) return -1;
    k = fseek(f, off, SEEK_SET) == 0 ? fread(out, sizeof *out, (size_t)n, f) : 0;
    fclose(f);
    return k == (size_t)n ? 0 : -1;
}

int fmt_st3_app_file(const char *name, uint8_t **out, size_t *len)
{
    const char *d = getenv("SP_TEST_IR_DIR"), *b = strrchr(name, '/');
    char fn[1024];
    FILE *f;
    long n;
    if (!d || !*d) return -1;
    snprintf(fn, sizeof fn, "%s/%s", d, name);
    if (!(f = fopen(fn, "rb"))) {
        snprintf(fn, sizeof fn, "%s/%s", d, b ? b + 1 : name);
        if (!(f = fopen(fn, "rb"))) return -1;
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    *out = (uint8_t *)malloc(n > 0 ? (size_t)n : 1);
    if (!*out || n <= 0 || fread(*out, 1, (size_t)n, f) != (size_t)n) {
        free(*out);
        *out = NULL;
        fclose(f);
        return -1;
    }
    fclose(f);
    *len = (size_t)n;
    return 0;
}
