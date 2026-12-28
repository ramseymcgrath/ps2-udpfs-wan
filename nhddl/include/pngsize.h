#ifndef _PNGSIZE_H_
#define _PNGSIZE_H_

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Decoded covers stay in EE memory, so larger ones run the heap out
#define COVER_MAX_WIDTH 256
#define COVER_MAX_HEIGHT 400
// The signature, then the IHDR chunk's length, type, width and height
#define PNG_SIZE_BYTES 24

static inline uint32_t pngBE32(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

// Whether the PNG that starts with these bytes is small enough to decode as a cover
static inline int coverSizeAllowed(const void *png, size_t size) {
  const uint8_t *p = png;
  if (size < PNG_SIZE_BYTES || memcmp(p, "\x89PNG\r\n\x1a\n", 8) || memcmp(p + 12, "IHDR", 4))
    return 0;
  return pngBE32(p + 16) <= COVER_MAX_WIDTH && pngBE32(p + 20) <= COVER_MAX_HEIGHT;
}

#endif
