#ifndef HOST_IOMANX_H
#define HOST_IOMANX_H

#include <stdint.h>

typedef int64_t s64;

#define FIO_O_RDONLY 0x0001
#define FIO_O_WRONLY 0x0002
#define FIO_O_RDWR   0x0003
#define FIO_O_APPEND 0x0100
#define FIO_O_CREAT  0x0200
#define FIO_O_TRUNC  0x0400
#define FIO_O_EXCL   0x0800

#define FIO_S_IFREG 0x2000
#define FIO_S_IFDIR 0x1000
#define FIO_S_IFMT  0xF000
#define FIO_S_IROTH 0x0004
#define FIO_S_IWOTH 0x0002
#define FIO_S_IXOTH 0x0001

#define IOP_DT_FS    0x10
#define IOP_DT_FSEXT 0x10000000

typedef struct {
    uint32_t mode, attr, size;
    uint8_t ctime[8], atime[8], mtime[8];
    uint32_t hisize;
    uint32_t private[6];
} iox_stat_t;

typedef struct {
    iox_stat_t stat;
    char name[256];
    void *privdata;
} iox_dirent_t;

typedef struct _iop_device iomanX_iop_device_t;
typedef struct {
    int mode, unit;
    iomanX_iop_device_t *device;
    void *privdata;
} iomanX_iop_file_t;

typedef struct {
    int (*init)(iomanX_iop_device_t *);
    int (*deinit)(iomanX_iop_device_t *);
    int (*format)(iomanX_iop_file_t *, const char *, const char *, void *, int);
    int (*open)(iomanX_iop_file_t *, const char *, int, int);
    int (*close)(iomanX_iop_file_t *);
    int (*read)(iomanX_iop_file_t *, void *, int);
    int (*write)(iomanX_iop_file_t *, void *, int);
    int (*lseek)(iomanX_iop_file_t *, int, int);
    int (*ioctl)(iomanX_iop_file_t *, int, void *);
    int (*remove)(iomanX_iop_file_t *, const char *);
    int (*mkdir)(iomanX_iop_file_t *, const char *, int);
    int (*rmdir)(iomanX_iop_file_t *, const char *);
    int (*dopen)(iomanX_iop_file_t *, const char *);
    int (*dclose)(iomanX_iop_file_t *);
    int (*dread)(iomanX_iop_file_t *, iox_dirent_t *);
    int (*getstat)(iomanX_iop_file_t *, const char *, iox_stat_t *);
    int (*chstat)(iomanX_iop_file_t *, const char *, iox_stat_t *, unsigned int);
    int (*rename)(iomanX_iop_file_t *, const char *, const char *);
    int (*chdir)(iomanX_iop_file_t *, const char *);
    int (*sync)(iomanX_iop_file_t *, const char *, int);
    int (*mount)(iomanX_iop_file_t *, const char *, const char *, int, void *, int);
    int (*umount)(iomanX_iop_file_t *, const char *);
    s64 (*lseek64)(iomanX_iop_file_t *, s64, int);
    int (*devctl)(iomanX_iop_file_t *, const char *, int, void *, unsigned int, void *, unsigned int);
    int (*symlink)(iomanX_iop_file_t *, const char *, const char *);
    int (*readlink)(iomanX_iop_file_t *, const char *, char *, unsigned int);
    int (*ioctl2)(iomanX_iop_file_t *, int, void *, unsigned int, void *, unsigned int);
} iomanX_iop_device_ops_t;

struct _iop_device {
    const char *name;
    unsigned int type, version;
    const char *desc;
    iomanX_iop_device_ops_t *ops;
};

int AddDrv(iomanX_iop_device_t *device);
int DelDrv(const char *name);

#endif
