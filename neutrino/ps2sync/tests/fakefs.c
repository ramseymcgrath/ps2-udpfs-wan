#include "fakefs.h"

#include <stdlib.h>
#include <string.h>

static int hit(const char *pat, const char *path)
{
    return pat && *pat && strstr(path, pat) != NULL;
}

ff_node_t *fakefs_get(fakefs_t *f, const char *path)
{
    int i;
    for (i = 0; i < FF_MAX; i++)
        if (f->n[i].used && strcmp(f->n[i].path, path) == 0)
            return &f->n[i];
    return NULL;
}

static ff_node_t *alloc_node(fakefs_t *f, const char *path)
{
    int i;
    for (i = 0; i < FF_MAX; i++)
        if (!f->n[i].used) {
            memset(&f->n[i], 0, sizeof(f->n[i]));
            f->n[i].used = 1;
            strncpy(f->n[i].path, path, sizeof(f->n[i].path) - 1);
            return &f->n[i];
        }
    return NULL;
}

/* parent dir exists? device roots ("mass0:", "udpfs:") always do */
static int parent_ok(fakefs_t *f, const char *path)
{
    char tmp[320];
    char *s;
    ff_node_t *p;
    strncpy(tmp, path, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = 0;
    s = strrchr(tmp, '/');
    if (!s)
        return 1;
    *s = 0;
    if (s > tmp && s[-1] == ':')
        return 1;
    p = fakefs_get(f, tmp);
    return p && p->is_dir;
}

static int f_read_all(void *ctx, const char *path, uint8_t **buf, uint32_t *len, uint32_t max)
{
    fakefs_t *f = (fakefs_t *)ctx;
    ff_node_t *n;
    if (hit(f->fail_read, path))
        return -5;
    n = fakefs_get(f, path);
    if (!n || n->is_dir)
        return SYNC_ENOENT;
    if (n->len > max)
        return -27;
    *buf = (uint8_t *)malloc(n->len ? n->len : 1);
    memcpy(*buf, n->data, n->len);
    *len = n->len;
    return 0;
}

static int f_write_all(void *ctx, const char *path, const uint8_t *buf, uint32_t len)
{
    fakefs_t *f = (fakefs_t *)ctx;
    ff_node_t *n;
    f->writes++;
    if (hit(f->fail_write, path))
        return -5;
    if (!parent_ok(f, path))
        return SYNC_ENOENT;
    n = fakefs_get(f, path);
    if (n && n->is_dir)
        return -21;
    if (!n && !(n = alloc_node(f, path)))
        return -28;
    free(n->data);
    n->data = (uint8_t *)malloc(len ? len : 1);
    memcpy(n->data, buf, len);
    n->len = len;
    if (hit(f->corrupt_write, path) && f->corrupt_skip > 0) {
        f->corrupt_skip--;
    } else if (hit(f->corrupt_write, path) && f->corrupt_write_count != 0 && len > 0) {
        n->data[len - 1] ^= 0x5a;
        if (f->corrupt_write_count > 0)
            f->corrupt_write_count--;
    }
    return 0;
}

static int f_read_at(void *ctx, const char *path, uint32_t off, uint8_t *buf, uint32_t len)
{
    fakefs_t *f = (fakefs_t *)ctx;
    ff_node_t *n;
    if (hit(f->fail_read, path))
        return -5;
    n = fakefs_get(f, path);
    if (!n || n->is_dir)
        return SYNC_ENOENT;
    if (off >= n->len)
        return 0;
    if (len > n->len - off)
        len = n->len - off;
    memcpy(buf, n->data + off, len);
    return (int)len;
}

/* like FatFs: a write past the end fills up to it with garbage */
static int f_write_at(void *ctx, const char *path, uint32_t off, const uint8_t *buf, uint32_t len)
{
    fakefs_t *f = (fakefs_t *)ctx;
    ff_node_t *n;
    f->writes++;
    if (hit(f->fail_write, path))
        return -5;
    n = fakefs_get(f, path);
    if (!n && (!parent_ok(f, path) || !(n = alloc_node(f, path))))
        return SYNC_ENOENT;
    if (n->is_dir)
        return -21;
    if (off == 0)
        n->len = 0;
    if (off + len > n->len) {
        n->data = (uint8_t *)realloc(n->data, off + len);
        if (off > n->len)
            memset(n->data + n->len, 0xee, off - n->len);
        n->len = off + len;
    }
    memcpy(n->data + off, buf, len);
    if (hit(f->corrupt_write, path))
        n->data[off + len / 2] ^= 0x5a;
    return 0;
}

static int f_size(void *ctx, const char *path)
{
    ff_node_t *n = fakefs_get((fakefs_t *)ctx, path);
    return !n || n->is_dir ? SYNC_ENOENT : (int)n->len;
}

static int f_remove(void *ctx, const char *path)
{
    fakefs_t *f = (fakefs_t *)ctx;
    ff_node_t *n;
    f->removes++;
    if (hit(f->fail_remove, path))
        return -5;
    n = fakefs_get(f, path);
    if (!n || n->is_dir)
        return SYNC_ENOENT;
    free(n->data);
    n->data = NULL;
    n->used = 0;
    return 0;
}

static int f_rename(void *ctx, const char *from, const char *to)
{
    fakefs_t *f = (fakefs_t *)ctx;
    ff_node_t *n;
    f->renames++;
    if (f->fail_rename)
        return -5;
    n = fakefs_get(f, from);
    if (!n || n->is_dir)
        return SYNC_ENOENT;
    if (fakefs_get(f, to))
        return -17; /* exFAT: target must not exist */
    if (!parent_ok(f, to))
        return SYNC_ENOENT;
    strncpy(n->path, to, sizeof(n->path) - 1);
    return 0;
}

static int f_mkdir(void *ctx, const char *path)
{
    fakefs_t *f = (fakefs_t *)ctx;
    ff_node_t *n = fakefs_get(f, path);
    if (n)
        return n->is_dir ? 0 : -17;
    if (!parent_ok(f, path))
        return SYNC_ENOENT;
    n = alloc_node(f, path);
    if (!n)
        return -28;
    n->is_dir = 1;
    return 0;
}

static int f_list(void *ctx, const char *dir, void (*cb)(void *u, const char *name, int is_dir), void *u)
{
    fakefs_t *f = (fakefs_t *)ctx;
    size_t dl = strlen(dir);
    ff_node_t *d = fakefs_get(f, dir);
    int i;
    if (hit(f->fail_list, dir))
        return -5;
    if (!d || !d->is_dir)
        return SYNC_ENOENT;
    for (i = 0; i < FF_MAX; i++) {
        ff_node_t *n = &f->n[i];
        if (n->used && strncmp(n->path, dir, dl) == 0 && n->path[dl] == '/' &&
            strchr(n->path + dl + 1, '/') == NULL)
            cb(u, n->path + dl + 1, n->is_dir);
    }
    return 0;
}

void fakefs_init(fakefs_t *f, vfs_t *v)
{
    memset(f, 0, sizeof(*f));
    f->corrupt_write_count = -1;
    v->ctx = f;
    v->read_all = f_read_all;
    v->write_all = f_write_all;
    v->read_at = f_read_at;
    v->write_at = f_write_at;
    v->size = f_size;
    v->remove = f_remove;
    v->rename = f_rename;
    v->mkdir = f_mkdir;
    v->list = f_list;
}

void fakefs_free(fakefs_t *f)
{
    int i;
    for (i = 0; i < FF_MAX; i++)
        if (f->n[i].used)
            free(f->n[i].data);
    memset(f->n, 0, sizeof(f->n));
}

int fakefs_mkdir_p(fakefs_t *f, const char *path)
{
    char tmp[320];
    char *p;
    strncpy(tmp, path, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = 0;
    p = strchr(tmp, ':');
    p = p ? p + 2 : tmp;
    for (; *p; p++)
        if (*p == '/') {
            *p = 0;
            f_mkdir(f, tmp);
            *p = '/';
        }
    return f_mkdir(f, tmp);
}

int fakefs_put(fakefs_t *f, const char *path, const void *data, uint32_t len)
{
    char tmp[320];
    char *s;
    strncpy(tmp, path, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = 0;
    s = strrchr(tmp, '/');
    if (s && !(s > tmp && s[-1] == ':')) {
        *s = 0;
        fakefs_mkdir_p(f, tmp);
    }
    {
        const char *save_fw = f->fail_write, *save_cw = f->corrupt_write;
        int r;
        f->fail_write = NULL;
        f->corrupt_write = NULL;
        r = f_write_all(f, path, (const uint8_t *)data, len);
        f->fail_write = save_fw;
        f->corrupt_write = save_cw;
        f->writes = 0;
        return r;
    }
}
