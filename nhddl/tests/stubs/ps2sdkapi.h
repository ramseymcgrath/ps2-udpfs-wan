#pragma once
#include <limits.h>
#include <string.h>

static inline size_t testStrlcpy(char *dst, const char *src, size_t len) {
  size_t n = strlen(src);
  if (len) {
    size_t copy = n < len ? n : len - 1;
    memcpy(dst, src, copy);
    dst[copy] = 0;
  }
  return n;
}
#define strlcpy testStrlcpy
