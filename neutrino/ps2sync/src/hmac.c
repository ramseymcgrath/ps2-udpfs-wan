#include "hmac.h"
#include "sha256.h"

#include <string.h>

void hmac_sha256(const uint8_t *key, size_t klen, const void *msg, size_t n, uint8_t out[32])
{
    uint8_t k[64], pad[64], inner[32];
    sha256_ctx c;
    int i;

    memset(k, 0, sizeof(k));
    if (klen > sizeof(k))
        sha256(key, klen, k);
    else
        memcpy(k, key, klen);

    for (i = 0; i < 64; i++)
        pad[i] = k[i] ^ 0x36;
    sha256_init(&c);
    sha256_update(&c, pad, sizeof(pad));
    sha256_update(&c, msg, n);
    sha256_final(&c, inner);

    for (i = 0; i < 64; i++)
        pad[i] = k[i] ^ 0x5c;
    sha256_init(&c);
    sha256_update(&c, pad, sizeof(pad));
    sha256_update(&c, inner, sizeof(inner));
    sha256_final(&c, out);

    memset(k, 0, sizeof(k));
    memset(pad, 0, sizeof(pad));
}

void manifest_sig(const uint8_t key[SYNC_KEY_LEN], const void *txt, size_t n, uint8_t out[32])
{
    /* HMAC over label || txt, without joining them in memory */
    uint8_t k[64], pad[64], inner[32];
    sha256_ctx c;
    int i;

    memset(k, 0, sizeof(k));
    memcpy(k, key, SYNC_KEY_LEN);
    for (i = 0; i < 64; i++)
        pad[i] = k[i] ^ 0x36;
    sha256_init(&c);
    sha256_update(&c, pad, sizeof(pad));
    sha256_update(&c, MANIFEST_SIG_LABEL, sizeof(MANIFEST_SIG_LABEL) - 1);
    sha256_update(&c, txt, n);
    sha256_final(&c, inner);
    for (i = 0; i < 64; i++)
        pad[i] = k[i] ^ 0x5c;
    sha256_init(&c);
    sha256_update(&c, pad, sizeof(pad));
    sha256_update(&c, inner, sizeof(inner));
    sha256_final(&c, out);
    memset(k, 0, sizeof(k));
    memset(pad, 0, sizeof(pad));
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

int sync_parse_key(const char *hex, uint8_t key[SYNC_KEY_LEN])
{
    int i;
    for (i = 0; i < SYNC_KEY_LEN; i++) {
        int hi = hexval(hex[2 * i]), lo = hi < 0 ? -1 : hexval(hex[2 * i + 1]);
        if (hi < 0 || lo < 0)
            return -1;
        key[i] = (uint8_t)(hi << 4 | lo);
    }
    return hex[2 * SYNC_KEY_LEN] == '\0' ? 0 : -1;
}

int ct_memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *x = a, *y = b;
    uint8_t d = 0;
    size_t i;
    for (i = 0; i < n; i++)
        d |= x[i] ^ y[i];
    return d;
}
