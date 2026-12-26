/*
 * HMAC-SHA-256 for the HELLO authentication tag (see conn.h, conn_set_auth).
 *
 * Pure C, no libc, no IOP headers, so the host tests build it too. Messages
 * are short (a few blocks) and rare (one per HELLO), so this is small code
 * rather than fast code.
 */
#ifndef UDPFS_V2_HMAC_SHA256_H
#define UDPFS_V2_HMAC_SHA256_H

#include <stdint.h>

#define HS_DIGEST_LEN 32
#define HS_BLOCK_LEN  64

/* Scratch space: 104 bytes. Kept off the caller's stack (IOP threads
 * have small ones): give it static storage. The message block is
 * collected straight into w (big-endian words), which then holds the
 * message schedule as a 16-word circular buffer. */
typedef struct
{
    uint32_t h[8];
    uint32_t w[16];
    uint32_t fill, total;
} hs_work_t;

/* SHA-256 of msg[0..len). Host builds only: the IOP just needs the HMAC. */
void hs_sha256(hs_work_t *w, const uint8_t *msg, uint32_t len, uint8_t out[HS_DIGEST_LEN]);

/* HMAC-SHA-256(key, msg). key_len <= HS_BLOCK_LEN (longer keys are refused:
 * out is zeroed and -1 returned). out also holds the inner hash in between,
 * so it must not overlap key. */
int hs_hmac(hs_work_t *w, const uint8_t *key, uint32_t key_len, const uint8_t *msg, uint32_t len,
            uint8_t out[HS_DIGEST_LEN]);

#endif
