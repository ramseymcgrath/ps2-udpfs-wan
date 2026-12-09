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

static int x_read_all(void *ctx, const char *path, uint8_t **buf, uint32_t *len, uint32_t max)
{
    int fd, size, total = 0;
    uint8_t *b;
    (void)ctx;

    fd = fileXioOpen(path, FIO_O_RDONLY);
    if (fd < 0) {
        iox_stat_t st;
        /* bdmfs/udpfs error codes for "missing" vary: decide with a stat */
        if (fileXioGetStat(path, &st) < 0)
            return SYNC_ENOENT;
        return fd;
    }
    size = fileXioLseek(fd, 0, FIO_SEEK_END);
    if (size < 0 || fileXioLseek(fd, 0, FIO_SEEK_SET) != 0) {
        fileXioClose(fd);
        return size < 0 ? size : -EIO;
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
            return r < 0 ? r : -EIO; /* short file */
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
    int fd;
    (void)ctx;
    fd = fileXioDopen(dir);
    if (fd < 0)
        return fd;
    while (fileXioDread(fd, &ent) > 0)
        cb(u, ent.name, FIO_S_ISDIR(ent.stat.mode) ? 1 : 0);
    fileXioDclose(fd);
    return 0;
}

void vfs_ps2_init(vfs_t *v)
{
    memset(v, 0, sizeof(*v));
    v->read_all = x_read_all;
    v->write_all = x_write_all;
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
