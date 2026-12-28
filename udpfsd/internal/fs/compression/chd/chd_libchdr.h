// Minimal declarations for libchdr (CGo). Link with -lchdr.
// Install: apt install libchdr-dev (Debian/Ubuntu) or libchdr-git (Arch User Repository)
// Or build from: https://github.com/rtissera/libchdr
#ifndef CHD_LIBCHDR_H
#define CHD_LIBCHDR_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

#define CHD_OPEN_READ 1

struct chd_file;

// The leading fields of libchdr's chd_header, up to the last one used here
typedef struct _chd_header {
    uint32_t length;
    uint32_t version;
    uint32_t flags;
    uint32_t compression[4];
    uint32_t hunkbytes;
} chd_header;

int chd_open(const char *filename, int mode, struct chd_file *parent, struct chd_file **chd_out);
int chd_read(struct chd_file *chd, unsigned int hunknum, void *buffer);
void chd_close(struct chd_file *chd);
const chd_header *chd_get_header(struct chd_file *chd);

#ifdef __cplusplus
}
#endif

#endif
