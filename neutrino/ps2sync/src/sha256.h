/* SHA-256 (FIPS 180-4). Small, portable, no dependencies. Public domain. */
#ifndef PS2SYNC_SHA256_H
#define PS2SYNC_SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t h[8];
    uint64_t len; /* bytes hashed so far */
    uint8_t buf[64];
    uint32_t used; /* bytes in buf */
} sha256_ctx;

void sha256_init(sha256_ctx *c);
void sha256_update(sha256_ctx *c, const void *data, size_t n);
void sha256_final(sha256_ctx *c, uint8_t out[32]);
void sha256(const void *data, size_t n, uint8_t out[32]);

/* 64 lowercase hex chars + NUL */
void sha256_hex(const uint8_t d[32], char out[65]);
/* Parse 64 hex chars (either case). Returns 0 on success, -1 otherwise. */
int sha256_parse_hex(const char *s, uint8_t out[32]);

#endif
