/* In-memory filesystem for host tests, with failure injection. */
#ifndef FAKEFS_H
#define FAKEFS_H

#include <stdint.h>
#include "../src/sync.h"

#define FF_MAX 256

typedef struct {
    char path[320];
    uint8_t *data;
    uint32_t len;
    int is_dir;
    int used;
} ff_node_t;

typedef struct {
    ff_node_t n[FF_MAX];
    /* failure injection: substring match on path ("" or NULL = off) */
    const char *fail_read;     /* read_all returns -5 */
    const char *fail_write;    /* write_all returns -5 */
    const char *corrupt_write; /* write_all stores data with one byte flipped */
    int corrupt_write_count;   /* how many corrupting writes are left (-1 = all) */
    int corrupt_skip;          /* matching writes to let through first */
    const char *fail_remove;
    const char *fail_list;     /* list returns -5 */
    int fail_rename;
    int writes, renames, removes;
} fakefs_t;

void fakefs_init(fakefs_t *f, vfs_t *v);
void fakefs_free(fakefs_t *f);
int fakefs_put(fakefs_t *f, const char *path, const void *data, uint32_t len); /* creates parents */
ff_node_t *fakefs_get(fakefs_t *f, const char *path);
int fakefs_mkdir_p(fakefs_t *f, const char *path);

#endif
