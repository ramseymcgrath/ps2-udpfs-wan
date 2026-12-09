/* HMAC-SHA-256 (FIPS 180-4, RFC 2104); see hmac_sha256.h. */
#include "hmac_sha256.h"

static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void compress(hs_work_t *s)
{
    uint32_t a, b, c, d, e, f, g, h, t1, t2;
    uint32_t *w = s->w;
    int i;

    a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3];
    e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
    for (i = 0; i < 64; i++) {
        if (i >= 16) {
            /* w[i] = w[i-16] + s0(w[i-15]) + w[i-7] + s1(w[i-2]), mod 16 */
            uint32_t x = w[(i + 1) & 15], y = w[(i + 14) & 15];
            w[i & 15] += (ROR(x, 7) ^ ROR(x, 18) ^ (x >> 3)) + w[(i + 9) & 15] +
                         (ROR(y, 17) ^ ROR(y, 19) ^ (y >> 10));
        }
        t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i & 15];
        t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g, g = f, f = e, e = d + t1;
        d = c, c = b, b = a, a = t1 + t2;
    }
    s->h[0] += a, s->h[1] += b, s->h[2] += c, s->h[3] += d;
    s->h[4] += e, s->h[5] += f, s->h[6] += g, s->h[7] += h;
}

static void sha_init(hs_work_t *s)
{
    s->h[0] = 0x6a09e667, s->h[1] = 0xbb67ae85, s->h[2] = 0x3c6ef372, s->h[3] = 0xa54ff53a;
    s->h[4] = 0x510e527f, s->h[5] = 0x9b05688c, s->h[6] = 0x1f83d9ab, s->h[7] = 0x5be0cd19;
    s->fill = 0;
    s->total = 0;
}

/* One byte into the block, big-endian: four shifts replace a word's old
 * contents entirely, so w needs no clearing between blocks. */
static void put_byte(hs_work_t *s, uint8_t v)
{
    s->w[s->fill >> 2] = (s->w[s->fill >> 2] << 8) | v;
    if (++s->fill == HS_BLOCK_LEN) {
        compress(s);
        s->fill = 0;
    }
}

static void sha_update(hs_work_t *s, const uint8_t *p, uint32_t len)
{
    s->total += len;
    while (len--)
        put_byte(s, *p++);
}

/* Key block XOR x (HMAC ipad/opad): key_len <= HS_BLOCK_LEN, zero-padded. */
static void put_key(hs_work_t *s, const uint8_t *key, uint32_t key_len, uint8_t x)
{
    uint32_t i;
    for (i = 0; i < HS_BLOCK_LEN; i++)
        put_byte(s, (uint8_t)((i < key_len ? key[i] : 0) ^ x));
    s->total += HS_BLOCK_LEN;
}

static void sha_final(hs_work_t *s, uint8_t out[HS_DIGEST_LEN])
{
    uint32_t bits = s->total << 3, hi = s->total >> 29;
    int i;

    put_byte(s, 0x80);
    while (s->fill != 56)
        put_byte(s, 0);
    for (i = 0; i < 4; i++)
        put_byte(s, (uint8_t)(hi >> (24 - 8 * i)));
    for (i = 0; i < 4; i++)
        put_byte(s, (uint8_t)(bits >> (24 - 8 * i)));
    for (i = 0; i < HS_DIGEST_LEN; i++)
        out[i] = (uint8_t)(s->h[i >> 2] >> (24 - 8 * (i & 3)));
}

#ifndef _IOP /* host tests only: the IOP modules link no unused code */
void hs_sha256(hs_work_t *w, const uint8_t *msg, uint32_t len, uint8_t out[HS_DIGEST_LEN])
{
    sha_init(w);
    sha_update(w, msg, len);
    sha_final(w, out);
}
#endif

int hs_hmac(hs_work_t *w, const uint8_t *key, uint32_t key_len, const uint8_t *msg, uint32_t len,
            uint8_t out[HS_DIGEST_LEN])
{
    uint32_t i;

    if (key_len > HS_BLOCK_LEN) {
        for (i = 0; i < HS_DIGEST_LEN; i++)
            out[i] = 0;
        return -1;
    }
    /* inner = H(key ^ ipad || msg), out = H(key ^ opad || inner). inner
     * is kept in out: pass 2 reads all of it before its final writes out. */
    for (i = 0; i < 2; i++) {
        sha_init(w);
        put_key(w, key, key_len, i ? 0x5c : 0x36);
        sha_update(w, msg, len);
        sha_final(w, out);
        msg = out;
        len = HS_DIGEST_LEN;
    }
    return 0;
}
