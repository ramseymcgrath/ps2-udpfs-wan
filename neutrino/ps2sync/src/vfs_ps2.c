/* vfs_t on fileXio: "udpfs:" (udpfs_ioman v2) and "mass0:" (bdmfs_fatfs). */
#define NEWLIB_PORT_AWARE /* fileXio used directly, never mixed with newlib fds */
#include <errno.h>
#include <fileXio_rpc.h>
#include <io_common.h>
#include <iox_stat.h>
#include <malloc.h>
#include <string.h>

#include "sync.h"
#include "vfs_ps2.h"

#define CHUNK (64 * 1024)

/* A driver error that is not from a stat must never read as "missing" */
static int not_missing(int err)
{
    return err == SYNC_ENOENT ? -EIO : err;
}

static int x_read_all(void *ctx, const char *path, uint8_t **buf, uint32_t *len, uint32_t max)
{
    int fd, size, total = 0;
    uint8_t *b;
    (void)ctx;

    fd = fileXioOpen(path, FIO_O_RDONLY);
    if (fd < 0) {
        iox_stat_t st;
        int r = fileXioGetStat(path, &st);
        /* bdmfs and udpfs give different error codes for "missing" */
        return r < 0 ? sync_vfs_error(path, r) : not_missing(fd);
    }
    size = fileXioLseek(fd, 0, FIO_SEEK_END);
    if (size < 0 || fileXioLseek(fd, 0, FIO_SEEK_SET) != 0) {
        fileXioClose(fd);
        return size < 0 ? not_missing(size) : -EIO;
    }
    if ((uint32_t)size > max) {
        fileXioClose(fd);
        return -EFBIG;
    }
    b = (uint8_t *)memalign(64, (size_t)size + 64);
    if (!b) {
        fileXioClose(fd);
        return -ENOMEM;
    }
    while (total < size) {
        int want = size - total > CHUNK ? CHUNK : size - total;
        int r = fileXioRead(fd, b + total, want);
        if (r <= 0) {
            free(b);
            fileXioClose(fd);
            return r < 0 ? not_missing(r) : -EIO; /* short file */
        }
        total += r;
    }
    fileXioClose(fd);
    *buf = b;
    *len = (uint32_t)size;
    return 0;
}

static int x_write_all(void *ctx, const char *path, const uint8_t *buf, uint32_t len)
{
    int fd, r;
    uint32_t done = 0;
    (void)ctx;

    fd = fileXioOpen(path, FIO_O_WRONLY | FIO_O_CREAT | FIO_O_TRUNC, 0666);
    if (fd < 0)
        return fd;
    while (done < len) {
        int want = len - done > CHUNK ? CHUNK : (int)(len - done);
        r = fileXioWrite(fd, buf + done, want);
        if (r <= 0) {
            fileXioClose(fd);
            return r < 0 ? r : -EIO;
        }
        done += (uint32_t)r;
    }
    r = fileXioClose(fd);
    return r < 0 ? r : 0;
}

static int x_read_at(void *ctx, const char *path, uint32_t off, uint8_t *buf, uint32_t len)
{
    uint32_t done = 0;
    int r = 0, fd = fileXioOpen(path, FIO_O_RDONLY);
    (void)ctx;
    if (fd < 0)
        return fd;
    if (fileXioLseek(fd, (int)off, FIO_SEEK_SET) != (int)off)
        r = -EIO;
    while (r >= 0 && done < len) {
        r = fileXioRead(fd, buf + done, len - done > CHUNK ? CHUNK : (int)(len - done));
        if (r <= 0)
            break;
        done += (uint32_t)r;
    }
    fileXioClose(fd);
    return r < 0 ? r : (int)done;
}

static int x_write_at(void *ctx, const char *path, uint32_t off, const uint8_t *buf, uint32_t len)
{
    uint32_t done = 0;
    int r = 1, fd = fileXioOpen(path, FIO_O_WRONLY | (off ? 0 : FIO_O_CREAT | FIO_O_TRUNC), 0666);
    int closed;
    (void)ctx;
    if (fd < 0)
        return fd;
    if (off && fileXioLseek(fd, (int)off, FIO_SEEK_SET) != (int)off)
        r = -EIO;
    while (r > 0 && done < len) {
        r = fileXioWrite(fd, buf + done, len - done > CHUNK ? CHUNK : (int)(len - done));
        if (r > 0)
            done += (uint32_t)r;
    }
    closed = fileXioClose(fd);
    return r <= 0 ? (r < 0 ? r : -EIO) : closed < 0 ? closed : 0;
}

static int x_size(void *ctx, const char *path)
{
    int size, fd = fileXioOpen(path, FIO_O_RDONLY);
    (void)ctx;
    if (fd < 0)
        return fd;
    size = fileXioLseek(fd, 0, FIO_SEEK_END);
    fileXioClose(fd);
    return size;
}

static int x_remove(void *ctx, const char *path)
{
    (void)ctx;
    return fileXioRemove(path);
}

static int x_rename(void *ctx, const char *from, const char *to)
{
    (void)ctx;
    return fileXioRename(from, to);
}

static int x_mkdir(void *ctx, const char *path)
{
    int r, fd;
    (void)ctx;
    r = fileXioMkdir(path, 0777);
    if (r >= 0)
        return 0;
    fd = fileXioDopen(path);
    if (fd >= 0) {
        fileXioDclose(fd);
        return 0;
    }
    return r;
}

static int x_list(void *ctx, const char *dir, void (*cb)(void *u, const char *name, int is_dir), void *u)
{
    iox_dirent_t ent;
    int fd, r;
    (void)ctx;
    fd = fileXioDopen(dir);
    if (fd < 0) {
        iox_stat_t st;
        r = fileXioGetStat(dir, &st);
        return r < 0 ? sync_vfs_error(dir, r) : not_missing(fd);
    }
    while ((r = fileXioDread(fd, &ent)) > 0)
        cb(u, ent.name, FIO_S_ISDIR(ent.stat.mode) ? 1 : 0);
    fileXioDclose(fd);
    return r < 0 ? not_missing(r) : 0;
}

void vfs_ps2_init(vfs_t *v)
{
    memset(v, 0, sizeof(*v));
    v->read_all = x_read_all;
    v->write_all = x_write_all;
    v->read_at = x_read_at;
    v->write_at = x_write_at;
    v->size = x_size;
    v->remove = x_remove;
    v->rename = x_rename;
    v->mkdir = x_mkdir;
    v->list = x_list;
}

int vfs_ps2_isdir(const char *path)
{
    int fd = fileXioDopen(path);
    if (fd < 0)
        return 0;
    fileXioDclose(fd);
    return 1;
}
