/*
 * UDPRDMA v2 wire format, the same as udpfsd/udprdma2/wire.go.
 *
 * The structs below are decoded, host-order views of the packets, not
 * overlays: every field is packed and unpacked byte by byte, so buffers
 * may be unaligned. No IOP headers, so the host tests build it too.
 */
#ifndef UDPFS_V2_WIRE2_H
#define UDPFS_V2_WIRE2_H

#include <stdint.h>

#define W2_SERVICE_ID     0xF5F7
#define W2_VERSION        2
#define W2_DISCOVERY_PORT 62976
#define W2_DATA_PORT      62977

#define W2_T_HELLO     0
#define W2_T_HELLO_ACK 1
#define W2_T_DATA      2
#define W2_T_ACK       3

#define W2_FLAG_FIN   1 /* DATA: last packet of the message */
#define W2_FLAG_FIRST 2 /* DATA: first packet, carries the app header */

#define W2_HELLO_FLAG_RESUMED 1 /* HELLO_ACK flags bit0 */
#define W2_HELLO_FLAG_AUTH    2 /* HELLO flags bit1: the padding starts with an auth block */
#define W2_HELLO_FLAG_TOKEN   4 /* signed HELLO offers packet tokens */
#define W2_HELLO_ACK_TOKEN    8 /* HELLO_ACK accepts the offer for this epoch */

/* When negotiated, client DATA and ACK carry the first 8 bytes of
 * HMAC-SHA-256(key, "udpfs2-pkt" || session_id LE32 || epoch byte || device id)
 * just after the fixed header, before any app header. They count against
 * the DATA payload budget but neither hdr_words nor data_len includes them.
 * Server packets never carry a token. */
#define W2_TOKEN_LEN 8

/* Auth block, the first W2_AUTH_LEN bytes of a HELLO's padding:
 *   device id (8 bytes: the adapter's MAC, then two zero bytes)
 *   tag (16 bytes: HMAC-SHA-256(key, 22-byte HELLO header || device id),
 *        truncated)
 * The key is shared with the server, which looks it up by device id. */
#define W2_AUTH_ID_LEN  8
#define W2_AUTH_TAG_LEN 16
#define W2_AUTH_LEN     (W2_AUTH_ID_LEN + W2_AUTH_TAG_LEN)

#define W2_BASE_LEN      2
#define W2_HELLO_LEN     22 /* incl. base, excl. the pad_len bytes of padding */
#define W2_DATA_HDR_LEN  14 /* incl. base, excl. optional token */
#define W2_ACK_LEN       16 /* incl. base */
#define W2_MAX_HDR_WORDS 15 /* app header <= 60 bytes */

#define W2_SEQ_MASK       0x0FFF
#define W2_SEQ_HALF       2048
#define W2_MAX_WINDOW     1024
#define W2_MAX_REQUEST_ID 0xFFFFFFu

/* Parse results. */
#define W2_OK      0
#define W2_ESHORT  (-1) /* packet shorter than its fixed header */
#define W2_ETYPE   (-2) /* unknown type */
#define W2_EDATA   (-3) /* bad DATA: lengths exceed packet, hdr_words rules */
#define W2_EINVAL  (-4) /* encode: field out of range */

typedef struct {
    uint8_t  ack;           /* 0 HELLO, 1 HELLO_ACK */
    uint16_t service_id;
    uint16_t version;
    uint32_t session_id;
    uint16_t max_payload;
    uint16_t flags;         /* W2_HELLO_FLAG_* */
    uint16_t server_window; /* HELLO: 0 */
    uint8_t  epoch;         /* byte 16 (byte 17 is reserved, 0) */
    uint32_t pad_len;       /* padding after the 22-byte header (auth block if any, zeros) */
} w2_hello_t;

typedef struct {
    uint16_t seq;
    uint32_t request_id; /* low 24 bits */
    uint8_t  epoch;      /* byte 5 */
    uint32_t offset;
    uint16_t data_len;
    uint8_t  hdr_words;  /* app header words, only with FIRST, <= 15 */
    uint8_t  flags;      /* W2_FLAG_* */
} w2_data_t;

typedef struct {
    uint16_t seq;     /* trigger seq (R9), base header. Senders ignore 0
                         (no DATA yet, or a wrapped seq 0 still pending) */
    uint16_t cum;
    uint16_t rwnd;
    uint32_t sack_lo; /* bit i = seq cum+1+i received, i 0..31 */
    uint32_t sack_hi; /* bit i = seq cum+33+i received */
    uint8_t  epoch;   /* byte 14 (byte 15 is reserved, 0) */
} w2_ack_t;

/* Little-endian byte packing, safe on unaligned buffers. */
static inline uint16_t w2_get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}
static inline uint32_t w2_get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void w2_put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static inline void w2_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static inline uint16_t w2_base(uint8_t type, uint16_t seq)
{
    return (uint16_t)((type & 0xF) | ((seq & W2_SEQ_MASK) << 4));
}

/* 12-bit serial arithmetic (half-window 2048). */
static inline uint16_t w2_seq_add(uint16_t a, int n)
{
    return (uint16_t)((a + n) & W2_SEQ_MASK);
}
static inline int w2_seq_less(uint16_t a, uint16_t b)
{
    uint16_t d = (uint16_t)((b - a) & W2_SEQ_MASK);
    return d != 0 && d < W2_SEQ_HALF;
}

/*
 * Encoders write the fixed header only and return its length
 * (W2_HELLO_LEN, W2_DATA_HDR_LEN, W2_ACK_LEN). The HELLO caller appends
 * the pad_len bytes of padding. After any token the DATA caller appends
 * hdr_words*4 bytes of app header and data_len bytes of data.
 * w2_data_encode returns W2_EINVAL for
 * request_id > 24 bits, hdr_words > 15, or hdr_words without FIRST.
 */
int w2_hello_encode(uint8_t *b, const w2_hello_t *h);
int w2_data_encode(uint8_t *b, const w2_data_t *d);
int w2_ack_encode(uint8_t *b, const w2_ack_t *a);
int w2_token_encode(uint8_t *b, const uint8_t token[W2_TOKEN_LEN]);

/* Base header of any packet: W2_OK or W2_ESHORT. */
int w2_peek(const uint8_t *b, uint32_t len, uint8_t *type, uint16_t *seq);

/*
 * Decoders take the whole UDP payload from the server. They do not check
 * the type nibble (use w2_peek first). w2_hello_decode does not check the padding.
 * w2_data_decode rejects hdr_words != 0 without FIRST, hdr_words > 15 and
 * a packet shorter than 14 + hdr_words*4 + data_len (W2_EDATA). The app
 * header is at b + W2_DATA_HDR_LEN, the data right after it.
 */
int w2_hello_decode(const uint8_t *b, uint32_t len, w2_hello_t *h);
int w2_data_decode(const uint8_t *b, uint32_t len, w2_data_t *d);
int w2_ack_decode(const uint8_t *b, uint32_t len, w2_ack_t *a);

#endif
