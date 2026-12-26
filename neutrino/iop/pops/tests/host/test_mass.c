#include <errno.h>
#include <iomanX.h>
#include <string.h>
#include <thbase.h>
#include <thsemap.h>
#include <usbhdfsd-common.h>

#include "check.h"
#include "mass.h"
#include "udpfs_core.h"

static iomanX_iop_device_t *device;
static int ready, waits, deleted;
static int write_waits; /* mass_wait_writes is called during a write */

/* What the core was asked, and what it answers */
static struct {
    int calls, result, fail_times, flags, mode, is_dir, size, whence;
    int32_t handle;
    int64_t offset;
    const void *buffer;
    char path[256];
    iox_stat_t stat;
} core;

int CreateSema(iop_sema_t *sem)
{
    CHECK_EQ(sem->initial, 0);
    CHECK_EQ(sem->max, 1);
    return 5;
}

int WaitSema(int sem)
{
    CHECK_EQ(sem, 5);
    CHECK_EQ(ready, 1); /* the test can't block */
    ready = 0;
    waits++;
    return 0;
}

int SignalSema(int sem)
{
    CHECK_EQ(sem, 5);
    ready = 1;
    return 0;
}

int DelDrv(const char *name)
{
    CHECK(strcmp(name, "mass") == 0);
    CHECK(device == NULL);
    deleted++;
    return 0;
}

int AddDrv(iomanX_iop_device_t *d)
{
    device = d;
    return d->ops->init(d) < 0 ? -1 : 0;
}

static int core_path(const char *path)
{
    CHECK_EQ(waits, 1);
    core.calls++;
    strcpy(core.path, path);
    if (core.fail_times > 0) {
        core.fail_times--;
        return -EIO;
    }
    return core.result;
}

int udpfs_core_open(const char *path, int flags, int mode, int is_dir, int32_t *handle_out)
{
    int r = core_path(path);
    core.flags = flags;
    core.mode = mode;
    core.is_dir = is_dir;
    if (r == 0)
        *handle_out = core.handle;
    return r;
}

int udpfs_core_getstat(const char *path, iox_stat_t *stat)
{
    int r = core_path(path);
    if (r == 0)
        *stat = core.stat;
    return r;
}

int udpfs_core_mkdir(const char *path, int mode)
{
    core.mode = mode;
    return core_path(path);
}

int udpfs_core_remove(const char *path) { return core_path(path); }
int udpfs_core_rmdir(const char *path) { return core_path(path); }

static int core_handle(int32_t handle)
{
    core.calls++;
    CHECK_EQ(handle, core.handle);
    return core.result;
}

int udpfs_core_close(int32_t handle) { return core_handle(handle); }

int udpfs_core_read(int32_t handle, void *buffer, int size)
{
    core.buffer = buffer;
    core.size = size;
    return core_handle(handle);
}

int udpfs_core_write(int32_t handle, const void *buffer, int size)
{
    core.buffer = buffer;
    core.size = size;
    if (write_waits)
        mass_wait_writes();
    return core_handle(handle);
}

int64_t udpfs_core_lseek(int32_t handle, int64_t offset, int whence)
{
    int r = core_handle(handle);
    core.whence = whence;
    return r < 0 ? r : offset;
}

int udpfs_core_dread(int32_t handle, iox_stat_t *stat, char *name, int name_max)
{
    int r = core_handle(handle);
    CHECK_EQ(name_max, 256);
    if (r > 0) {
        *stat = core.stat;
        strcpy(name, "SLOT0.VMC");
    }
    return r;
}

static void expect_core(int result)
{
    memset(&core, 0, sizeof(core));
    core.result = result;
    waits = 0;
}

static void test_init(void)
{
    CHECK_EQ(mass_init(), 0);
    CHECK_EQ(deleted, 1);
    CHECK(strcmp(device->name, "mass") == 0);
    CHECK_EQ(device->type, IOP_DT_FS | IOP_DT_FSEXT);
    CHECK_EQ(ready, 0);
}

/* POPStarter checks the root to see that there is a drive. Answer at once */
static void test_root(void)
{
    static const char *const roots[] = {"", "/", "//", "/."};
    unsigned int i;

    for (i = 0; i < sizeof(roots) / sizeof(roots[0]); i++) {
        iox_stat_t st;
        expect_core(-EIO);
        memset(&st, 0xFF, sizeof(st));
        CHECK_EQ(device->ops->getstat(NULL, roots[i], &st), 0);
        CHECK_EQ(st.mode & FIO_S_IFMT, FIO_S_IFDIR);
        CHECK_EQ(st.size, 0);
        CHECK_EQ(core.calls, 0);
        CHECK_EQ(waits, 0);
    }
}

static void test_file(void)
{
    iomanX_iop_file_t f = {0};
    char data[8];

    expect_core(0);
    core.handle = 0; /* a handle like any other */
    CHECK_EQ(device->ops->open(&f, "/POPS/Game.VCD", FIO_O_RDONLY, 0), 1);
    CHECK_EQ(waits, 1);
    CHECK_EQ(ready, 1); /* the next request can go too */
    CHECK_EQ(core.flags, FIO_O_RDONLY);
    CHECK_EQ(core.is_dir, 0);
    CHECK(strcmp(core.path, "/POPS/Game.VCD") == 0);
    core.result = 8;
    CHECK_EQ(device->ops->read(&f, data, 8), 8);
    CHECK(core.buffer == data);
    CHECK_EQ(core.size, 8);
    CHECK_EQ(device->ops->write(&f, data, 8), 8);
    CHECK_EQ(device->ops->lseek(&f, 700000000, 1), 700000000);
    CHECK_EQ(core.whence, 1);
    CHECK_EQ(device->ops->lseek64(&f, 5LL << 30, 0), 5LL << 30);
    core.result = -EINVAL;
    CHECK_EQ(device->ops->lseek(&f, -1, 0), -19);
    core.result = -EIO;
    CHECK_EQ(device->ops->read(&f, data, 8), -1);
    core.result = 0;
    CHECK_EQ(device->ops->close(&f), 0);
    core.calls = 0;
    CHECK(device->ops->read(&f, data, 8) < 0);
    CHECK(device->ops->close(&f) < 0);
    CHECK_EQ(core.calls, 0);
}

/* The server's names for the flags are the same, but only for these */
static void test_open_flags(void)
{
    static const int flags[][2] = {
        {0, FIO_O_RDONLY},
        {FIO_O_RDWR, FIO_O_RDWR},
        {FIO_O_RDWR | FIO_O_CREAT | FIO_O_TRUNC, FIO_O_RDWR | FIO_O_CREAT | FIO_O_TRUNC},
        {FIO_O_WRONLY | FIO_O_APPEND | FIO_O_EXCL | 0x18000, FIO_O_WRONLY | FIO_O_APPEND},
    };
    unsigned int i;

    for (i = 0; i < sizeof(flags) / sizeof(flags[0]); i++) {
        iomanX_iop_file_t f = {0};
        expect_core(0);
        CHECK_EQ(device->ops->open(&f, "/a", flags[i][0], 0x55), 1);
        CHECK_EQ(core.flags, flags[i][1]);
        CHECK_EQ(core.mode, 0666);
    }
}

/* POPStarter knows the USB driver's error numbers */
static void test_errors(void)
{
    static const int errors[][2] = {
        {-ENOENT, -4}, {-ENOTDIR, -5}, {-ENAMETOOLONG, -6}, {-EACCES, -7}, {-EPERM, -7}, {-EEXIST, -8},
        {-EROFS, -10}, {-EMFILE, -18}, {-EINVAL, -19}, {-EIO, -1}, {-ENODEV, -1}, {-ENOSPC, -1},
    };
    iomanX_iop_file_t f = {0};
    iox_stat_t st;
    unsigned int i;

    for (i = 0; i < sizeof(errors) / sizeof(errors[0]); i++) {
        expect_core(errors[i][0]);
        CHECK_EQ(device->ops->open(&f, "/a", FIO_O_RDONLY, 0), errors[i][1]);
        expect_core(errors[i][0]);
        CHECK_EQ(device->ops->getstat(&f, "/a", &st), errors[i][1]);
    }
    /* A folder that isn't there is another error */
    expect_core(-ENOENT);
    CHECK_EQ(device->ops->dopen(&f, "/a"), -5);
    expect_core(-ENOENT);
    CHECK_EQ(device->ops->mkdir(&f, "/a/b", 0), -5);
    CHECK(f.privdata == NULL);
}

/* The session can be lost during an open. Asking again gets a new one.
 * POPStarter would make a new memory card if it couldn't open the old one */
static void test_open_again(void)
{
    iomanX_iop_file_t f = {0};
    iox_stat_t st;

    expect_core(0);
    core.fail_times = 2;
    CHECK_EQ(device->ops->open(&f, "/a", FIO_O_RDWR, 0), 1);
    CHECK_EQ(core.calls, 3);
    expect_core(-EIO);
    CHECK_EQ(device->ops->open(&f, "/a", FIO_O_RDWR, 0), -1);
    CHECK(core.calls <= 4);
    expect_core(-ENOENT);
    CHECK_EQ(device->ops->open(&f, "/a", FIO_O_RDWR, 0), -4);
    CHECK_EQ(core.calls, 1);
    expect_core(0);
    core.fail_times = 2;
    CHECK_EQ(device->ops->getstat(&f, "/a", &st), 0);
}

static void test_folder(void)
{
    iomanX_iop_file_t f = {0};
    iox_dirent_t entry;

    expect_core(0);
    core.handle = 3;
    CHECK_EQ(device->ops->dopen(&f, "/POPS/"), 0);
    CHECK_EQ(core.is_dir, 1);
    core.result = 1;
    core.stat.mode = FIO_S_IFREG | 0644;
    core.stat.size = 131072;
    CHECK_EQ(device->ops->dread(&f, &entry), 1);
    CHECK(strcmp(entry.name, "SLOT0.VMC") == 0);
    CHECK_EQ(entry.stat.mode, FIO_S_IFREG | FIO_S_IROTH | FIO_S_IWOTH | FIO_S_IXOTH);
    CHECK_EQ(entry.stat.attr, 0777);
    CHECK_EQ(entry.stat.size, 131072);
    core.result = 0;
    CHECK_EQ(device->ops->dread(&f, &entry), 0);
    CHECK_EQ(device->ops->dclose(&f), 0);
}

static void test_paths(void)
{
    iomanX_iop_file_t f = {0};
    iox_stat_t st;

    expect_core(0);
    core.stat.mode = FIO_S_IFDIR | 0755;
    core.stat.mtime[3] = 9;
    CHECK_EQ(device->ops->getstat(&f, "/POPS", &st), 0);
    CHECK_EQ(st.mode, FIO_S_IFDIR | FIO_S_IROTH | FIO_S_IWOTH | FIO_S_IXOTH);
    CHECK_EQ(st.mtime[3], 9);
    expect_core(0);
    CHECK_EQ(device->ops->mkdir(&f, "/POPS/Game", 0), 0);
    CHECK(strcmp(core.path, "/POPS/Game") == 0);
    CHECK_EQ(core.mode, 0777);
    expect_core(0);
    CHECK_EQ(device->ops->remove(&f, "/a"), 0);
    expect_core(-EACCES);
    CHECK_EQ(device->ops->rmdir(&f, "/a"), -7);
}

static void test_other_calls(void)
{
    iomanX_iop_file_t f = {0};

    expect_core(0);
    CHECK_EQ(device->ops->devctl(&f, "", USBMASS_DEVCTL_STOP_UNIT, NULL, 0, NULL, 0), 0);
    CHECK_EQ(device->ops->devctl(&f, "", USBMASS_DEVCTL_STOP_ALL, NULL, 0, NULL, 0), 0);
    CHECK_EQ(device->ops->devctl(&f, "", 0x1234, NULL, 0, NULL, 0), -ENXIO);
    CHECK_EQ(device->ops->ioctl(&f, 1, NULL), -EINVAL);
    CHECK_EQ(device->ops->ioctl2(&f, 1, NULL, 0, NULL, 0), -EINVAL);
    CHECK_EQ(device->ops->rename(&f, "/a", "/b"), -10);
    CHECK_EQ(core.calls, 0);
}

/* Writes that begin while mass_wait_writes waits, one per delay */
static int late_writes, delays, delay_usec;
static iomanX_iop_file_t *late_file;

int DelayThread(int usec)
{
    char data[8] = {0};
    delays++;
    delay_usec += usec;
    if (late_writes > 0) {
        late_writes--;
        device->ops->write(late_file, data, 8);
    }
    return 0;
}

static void wait_writes(iomanX_iop_file_t *f, int late)
{
    late_file = f;
    late_writes = late;
    delays = delay_usec = 0;
    mass_wait_writes();
}

static void test_wait_writes(void)
{
    iomanX_iop_file_t f = {0};

    expect_core(0);
    core.handle = 3;
    CHECK_EQ(device->ops->open(&f, "/POPS/Game/SLOT0.VMC", FIO_O_RDWR, 0), 1);
    core.result = 8;

    /* Nothing to wait for but the next write of a save */
    wait_writes(&f, 0);
    CHECK_EQ(delays, 1);
    CHECK_EQ(delay_usec, 500000);
    /* A save is many writes, so it waits until they stop */
    wait_writes(&f, 3);
    CHECK_EQ(delays, 4);
    CHECK_EQ(late_writes, 0);
    /* but not forever */
    wait_writes(&f, 1000);
    CHECK_EQ(delay_usec, 5000000);

    /* A write that doesn't return, as without a server */
    late_writes = delay_usec = 0;
    write_waits = 1;
    CHECK_EQ(device->ops->write(&f, NULL, 8), 8);
    write_waits = 0;
    CHECK_EQ(delay_usec, 5000000);
    wait_writes(&f, 0);
    CHECK_EQ(delays, 1);
}

int main(void)
{
    RUN(test_init);
    RUN(test_root);
    mass_ready();
    RUN(test_file);
    RUN(test_open_flags);
    RUN(test_errors);
    RUN(test_open_again);
    RUN(test_folder);
    RUN(test_paths);
    RUN(test_other_calls);
    RUN(test_wait_writes);
    return DONE("mass");
}
