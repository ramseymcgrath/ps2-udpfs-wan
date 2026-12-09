/* HMAC-SHA-256 (RFC 2104) and the manifest signature built on it. */
#ifndef PS2SYNC_HMAC_H
#define PS2SYNC_HMAC_H

#include <stddef.h>
#include <stdint.h>

#define SYNC_KEY_LEN 16 /* the udpfs key: 32 hex digits */

void hmac_sha256(const uint8_t *key, size_t klen, const void *msg, size_t n, uint8_t out[32]);

/*
 * MANIFEST.sig: HMAC-SHA-256 with the udpfs key over a fixed label and
 * the exact bytes of MANIFEST.txt. The label keeps this MAC from ever
 * matching one made with the same key for something else (the HELLO).
 * scripts/mkmanifest.sh computes the same value.
 */
#define MANIFEST_SIG_LABEL "ps2sync-manifest-v1\n"
void manifest_sig(const uint8_t key[SYNC_KEY_LEN], const void *txt, size_t n, uint8_t out[32]);

/* 32 hex digits (either case) -> 16 bytes. 0 on success. */
int sync_parse_key(const char *hex, uint8_t key[SYNC_KEY_LEN]);

/* Constant-time compare: 0 when equal. */
int ct_memcmp(const void *a, const void *b, size_t n);

#endif
