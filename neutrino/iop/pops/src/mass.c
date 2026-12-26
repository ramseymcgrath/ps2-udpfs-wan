/*
 * The "mass" device: POPStarter's USB drive, with the files of a UDPFS server.
 *
 * What POPStarter expects from the USB driver (its error numbers, results and
 * file modes) is from UDPFS Assault, Copyright (c) 2026 Okeanos, licensed
 * under the Academic Free License version 2.0. Written anew on udpfs_core,
 * which also waits out connection losses and opens files again after them.
 */
#include <errno.h>
#include <iomanX.h>
#include <stdint.h>
#include <string.h>
#include <thbase.h>
#include <thsemap.h>
#include <usbhdfsd-common.h>

#include "mass.h"
#include "udpfs_core.h"

#define FLAG_MASK (FIO_O_RDWR | FIO_O_APPEND | FIO_O_CREAT | FIO_O_TRUNC)
#define PATH_TRIES 4 /* in case the session is lost during a request */

#define WRITES_QUIET 500000 /* usec without a write: the game is done saving */
#define WRITES_TRIES 10

/* The USB driver's errors: FatFs codes, negated */
#define ERR_DISK          -1
#define ERR_NO_FILE       -4
#define ERR_NO_PATH       -5
#define ERR_NAME          -6
#define ERR_DENIED        -7
#define ERR_EXISTS        -8
#define ERR_WRITE_PROTECT -10
#define ERR_TOO_MANY_OPEN -18
#define ERR_PARAMETER     -19

static int g_ready = -1; /* semaphore, free once mass_ready was called */
static volatile unsigned int g_writes_begun, g_writes_done;

static void wait_ready(void)
{
    WaitSema(g_ready);
    SignalSema(g_ready);
}

static int mass_err(int err, int no_entry)
{
    switch (-err) {
        case ENOENT:
            return no_entry;
        case ENOTDIR:
            return ERR_NO_PATH;
        case ENAMETOOLONG:
            return ERR_NAME;
        case EACCES:
        case EPERM:
            return ERR_DENIED;
        case EEXIST:
            return ERR_EXISTS;
        case EROFS:
            return ERR_WRITE_PROTECT;
        case EMFILE:
            return ERR_TOO_MANY_OPEN;
        case EINVAL:
            return ERR_PARAMETER;
        default:
            return ERR_DISK;
    }
}

/* privdata is the core's handle + 1, 0 = not open */
static int get_handle(iomanX_iop_file_t *f)
{
    return (int)(intptr_t)f->privdata - 1;
}

static void set_mode(iox_stat_t *stat, int is_dir)
{
    stat->mode = (is_dir ? FIO_S_IFDIR : FIO_S_IFREG) | FIO_S_IROTH | FIO_S_IWOTH | FIO_S_IXOTH;
}

static void fix_stat(iox_stat_t *stat)
{
    set_mode(stat, (stat->mode & FIO_S_IFMT) == FIO_S_IFDIR);
    stat->attr = 0777;
}

static int open_path(iomanX_iop_file_t *f, const char *name, int flags, int is_dir)
{
    int32_t handle;
    int i, r = -EIO;

    wait_ready();
    for (i = 0; i < PATH_TRIES && r == -EIO; i++)
        r = udpfs_core_open(name, flags, 0666, is_dir, &handle);
    if (r < 0)
        return mass_err(r, is_dir ? ERR_NO_PATH : ERR_NO_FILE);
    f->privdata = (void *)(intptr_t)(handle + 1);
    return 0;
}

static int fs_open(iomanX_iop_file_t *f, const char *name, int flags, int mode)
{
    int r;
    (void)mode;

    flags &= FLAG_MASK;
    if ((flags & FIO_O_RDWR) == 0)
        flags |= FIO_O_RDONLY;
    r = open_path(f, name, flags, 0);
    return r < 0 ? r : 1;
}

static int fs_dopen(iomanX_iop_file_t *f, const char *name)
{
    return open_path(f, name, FIO_O_RDONLY, 1);
}

static int fs_close(iomanX_iop_file_t *f)
{
    int handle = get_handle(f);
    if (handle < 0)
        return -EBADF;
    f->privdata = NULL;
    udpfs_core_close(handle);
    return 0;
}

static int fs_read(iomanX_iop_file_t *f, void *buffer, int size)
{
    int r = get_handle(f);
    if (r < 0)
        return -EBADF;
    r = udpfs_core_read(r, buffer, size);
    return r < 0 ? mass_err(r, ERR_NO_FILE) : r;
}

static int fs_write(iomanX_iop_file_t *f, void *buffer, int size)
{
    int r = get_handle(f);
    if (r < 0)
        return -EBADF;
    g_writes_begun++;
    r = udpfs_core_write(r, buffer, size);
    g_writes_done++;
    return r < 0 ? mass_err(r, ERR_NO_FILE) : r;
}

static s64 fs_lseek64(iomanX_iop_file_t *f, s64 offset, int whence)
{
    int64_t pos = get_handle(f);
    if (pos < 0)
        return -EBADF;
    pos = udpfs_core_lseek((int32_t)pos, offset, whence);
    return pos < 0 ? mass_err((int)pos, ERR_NO_FILE) : pos;
}

static int fs_lseek(iomanX_iop_file_t *f, int offset, int whence)
{
    return (int)fs_lseek64(f, offset, whence);
}

static int fs_dread(iomanX_iop_file_t *f, iox_dirent_t *entry)
{
    int r = get_handle(f);
    if (r < 0)
        return -EBADF;
    r = udpfs_core_dread(r, &entry->stat, entry->name, sizeof(entry->name));
    if (r > 0)
        fix_stat(&entry->stat);
    return r < 0 ? mass_err(r, ERR_NO_PATH) : r;
}

static int fs_getstat(iomanX_iop_file_t *f, const char *name, iox_stat_t *stat)
{
    const char *p = name;
    int i, r = -EIO;
    (void)f;

    while (*p == '/')
        p++;
    if (p[0] == 0 || (p[0] == '.' && p[1] == 0)) {
        /* The drive itself is always there, even before the server is */
        memset(stat, 0, sizeof(*stat));
        set_mode(stat, 1);
        return 0;
    }
    wait_ready();
    for (i = 0; i < PATH_TRIES && r == -EIO; i++)
        r = udpfs_core_getstat(name, stat);
    if (r < 0)
        return mass_err(r, ERR_NO_FILE);
    fix_stat(stat);
    return 0;
}

static int fs_mkdir(iomanX_iop_file_t *f, const char *name, int mode)
{
    int r;
    (void)f;
    (void)mode;
    wait_ready();
    r = udpfs_core_mkdir(name, 0777);
    return r < 0 ? mass_err(r, ERR_NO_PATH) : 0;
}

static int fs_remove(iomanX_iop_file_t *f, const char *name)
{
    int r;
    (void)f;
    wait_ready();
    r = udpfs_core_remove(name);
    return r < 0 ? mass_err(r, ERR_NO_PATH) : 0;
}

static int fs_rmdir(iomanX_iop_file_t *f, const char *name)
{
    int r;
    (void)f;
    wait_ready();
    r = udpfs_core_rmdir(name);
    return r < 0 ? mass_err(r, ERR_NO_PATH) : 0;
}

static int fs_rename(iomanX_iop_file_t *f, const char *name, const char *new_name)
{
    (void)f;
    (void)name;
    (void)new_name;
    return ERR_WRITE_PROTECT;
}

static int fs_ioctl2(iomanX_iop_file_t *f, int cmd, void *arg, unsigned int arglen, void *buf, unsigned int buflen)
{
    (void)f;
    (void)cmd;
    (void)arg;
    (void)arglen;
    (void)buf;
    (void)buflen;
    return -EINVAL;
}

static int fs_ioctl(iomanX_iop_file_t *f, int cmd, void *arg)
{
    return fs_ioctl2(f, cmd, arg, 0, NULL, 0);
}

static int fs_devctl(iomanX_iop_file_t *f, const char *name, int cmd, void *arg, unsigned int arglen, void *buf, unsigned int buflen)
{
    (void)f;
    (void)name;
    (void)arg;
    (void)arglen;
    (void)buf;
    (void)buflen;
    return cmd == USBMASS_DEVCTL_STOP_UNIT || cmd == USBMASS_DEVCTL_STOP_ALL ? 0 : -ENXIO;
}

static int fs_init(iomanX_iop_device_t *device)
{
    (void)device;
    return 1;
}

static int fs_unsupported(void)
{
    return -EIO;
}

static iomanX_iop_device_ops_t mass_ops = {
    .init = fs_init,
    .deinit = (void *)fs_unsupported,
    .format = (void *)fs_unsupported,
    .open = fs_open,
    .close = fs_close,
    .read = fs_read,
    .write = fs_write,
    .lseek = fs_lseek,
    .ioctl = fs_ioctl,
    .remove = fs_remove,
    .mkdir = fs_mkdir,
    .rmdir = fs_rmdir,
    .dopen = fs_dopen,
    .dclose = fs_close,
    .dread = fs_dread,
    .getstat = fs_getstat,
    .chstat = (void *)fs_unsupported,
    .rename = fs_rename,
    .chdir = (void *)fs_unsupported,
    .sync = (void *)fs_unsupported,
    .mount = (void *)fs_unsupported,
    .umount = (void *)fs_unsupported,
    .lseek64 = fs_lseek64,
    .devctl = fs_devctl,
    .symlink = (void *)fs_unsupported,
    .readlink = (void *)fs_unsupported,
    .ioctl2 = fs_ioctl2,
};

static iomanX_iop_device_t mass_device = {
    "mass",
    IOP_DT_FS | IOP_DT_FSEXT,
    2,
    "UDPFS for POPStarter",
    &mass_ops,
};

int mass_init(void)
{
    iop_sema_t sem;

    sem.attr = 0;
    sem.option = 0;
    sem.initial = 0;
    sem.max = 1;
    g_ready = CreateSema(&sem); /* requests can come as soon as the device is added */
    if (g_ready < 0)
        return g_ready;
    DelDrv(mass_device.name);
    return AddDrv(&mass_device) == 0 ? 0 : -1;
}

void mass_ready(void)
{
    SignalSema(g_ready);
}

void mass_wait_writes(void)
{
    unsigned int begun;
    int i;

    for (i = 0; i < WRITES_TRIES; i++) {
        begun = g_writes_begun;
        DelayThread(WRITES_QUIET);
        if (g_writes_begun == begun && g_writes_done == begun)
            break;
    }
}
