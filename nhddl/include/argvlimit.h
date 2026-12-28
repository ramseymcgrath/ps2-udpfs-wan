#ifndef _ARGVLIMIT_H_
#define _ARGVLIMIT_H_

#include <string.h>

// The PS2 kernel passes at most this much to a program. A launch with more
// hangs on a black screen
#define ELF_MAX_ARGS 16
#define ELF_MAX_ARG_BYTES 256

// Bytes argv takes in the kernel: every string and its terminator
static inline int argumentBytes(int argc, char *const argv[]) {
  int bytes = 0;
  for (int i = 0; i < argc; i++)
    bytes += strlen(argv[i]) + 1;
  return bytes;
}

static inline int argumentsFit(int argc, char *const argv[]) {
  return argc <= ELF_MAX_ARGS && argumentBytes(argc, argv) <= ELF_MAX_ARG_BYTES;
}

#endif
