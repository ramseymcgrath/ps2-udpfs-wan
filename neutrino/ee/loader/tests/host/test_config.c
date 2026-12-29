/*
 * Host test of the module args parsing in config.c. The args are packed into
 * 256 bytes, and args that do not fit must fail the config instead of
 * overwriting the heap.
 */
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "config.h"

/*
 * The loader never frees its module list (it runs once and hands over to the
 * game), so the leak check is off for this test.
 */
const char *__asan_default_options(void);
const char *__asan_default_options(void)
{
    return "detect_leaks=0";
}

/* ---- fakes ---- */

struct SModule *modlist_get_by_name(struct SModList *ml, const char *name)
{
    (void)ml;
    (void)name;
    return NULL;
}

/* ---- helpers ---- */

/* Loads a config with one module whose args are n strings of len characters. */
static int load(int n, int len)
{
    static char src[2048];
    char arg[512];
    size_t used;
    toml_result_t res;
    int i, rv;

    memset(arg, 'x', sizeof(arg));
    used = snprintf(src, sizeof(src), "[[module]]\nfile = \"a.irx\"\nargs = [");
    for (i = 0; i < n; i++)
        used += snprintf(src + used, sizeof(src) - used, "\"%.*s\",", len, arg);
    snprintf(src + used, sizeof(src) - used, "]\n");

    memset(&drv, 0, sizeof(drv));
    res = toml_parse(src, (int)strlen(src));
    CHECK(res.ok);
    if (!res.ok)
        return -2;
    rv = load_config(res.toptab);
    toml_free(res);
    return rv;
}

/* ---- tests ---- */

static void test_args_fit(void)
{
    CHECK_EQ(load(2, 3), 0);
    CHECK_EQ(drv.mod.mod[0].arg_len, 8);
    CHECK(memcmp(drv.mod.mod[0].args, "xxx\0xxx", 8) == 0);
    CHECK_EQ(load(1, 255), 0); /* exactly 256 bytes with the terminator */
    CHECK_EQ(drv.mod.mod[0].arg_len, 256);
    CHECK_EQ(load(2, 127), 0);
    CHECK_EQ(drv.mod.mod[0].arg_len, 256);
}

static void test_args_too_long(void)
{
    CHECK_EQ(load(1, 256), -1);
    CHECK_EQ(load(2, 128), -1);
    CHECK_EQ(load(5, 100), -1);
    CHECK_EQ(load(1, 320), -1);
}

int main(void)
{
    RUN(test_args_fit);
    RUN(test_args_too_long);
    return DONE("test_config");
}
