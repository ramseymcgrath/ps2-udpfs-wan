/* UDPRDMA v2 codec. See wire2.h. */
#include "wire2.h"

int w2_hello_encode(uint8_t *b, const w2_hello_t *h)
{
    w2_put16(b + 0, w2_base(h->ack ? W2_T_HELLO_ACK : W2_T_HELLO, 0));
    w2_put16(b + 2, h->service_id);
    w2_put16(b + 4, h->version);
    w2_put32(b + 6, h->session_id);
    w2_put16(b + 10, h->max_payload);
    w2_put16(b + 12, h->flags);
    w2_put16(b + 14, h->server_window);
    b[16] = h->epoch;
    b[17] = 0;
    w2_put32(b + 18, h->pad_len);
    return W2_HELLO_LEN;
}

int w2_data_encode(uint8_t *b, const w2_data_t *d)
{
    if (d->request_id > W2_MAX_REQUEST_ID || d->hdr_words > W2_MAX_HDR_WORDS ||
        (d->hdr_words != 0 && !(d->flags & W2_FLAG_FIRST)))
        return W2_EINVAL;
    w2_put16(b + 0, w2_base(W2_T_DATA, d->seq));
    w2_put32(b + 2, d->request_id | ((uint32_t)d->epoch << 24));
    w2_put32(b + 6, d->offset);
    w2_put16(b + 10, d->data_len);
    b[12] = d->hdr_words;
    b[13] = d->flags;
    return W2_DATA_HDR_LEN;
}

int w2_ack_encode(uint8_t *b, const w2_ack_t *a)
{
    w2_put16(b + 0, w2_base(W2_T_ACK, a->seq));
    w2_put16(b + 2, a->cum);
    w2_put16(b + 4, a->rwnd);
    w2_put32(b + 6, a->sack_lo);
    w2_put32(b + 10, a->sack_hi);
    b[14] = a->epoch;
    b[15] = 0;
    return W2_ACK_LEN;
}

/* Append to the fixed DATA or ACK header. DATA ends at an unaligned offset. */
int w2_token_encode(uint8_t *b, const uint8_t token[W2_TOKEN_LEN])
{
    int i;
    for (i = 0; i < W2_TOKEN_LEN; i++)
        b[i] = token[i];
    return W2_TOKEN_LEN;
}

int w2_peek(const uint8_t *b, uint32_t len, uint8_t *type, uint16_t *seq)
{
    uint16_t w;
    if (len < W2_BASE_LEN)
        return W2_ESHORT;
    w = w2_get16(b);
    *type = (uint8_t)(w & 0xF);
    *seq = (uint16_t)(w >> 4);
    return W2_OK;
}

int w2_hello_decode(const uint8_t *b, uint32_t len, w2_hello_t *h)
{
    if (len < W2_HELLO_LEN)
        return W2_ESHORT;
    h->ack = (b[0] & 0xF) == W2_T_HELLO_ACK;
    h->service_id = w2_get16(b + 2);
    h->version = w2_get16(b + 4);
    h->session_id = w2_get32(b + 6);
    h->max_payload = w2_get16(b + 10);
    h->flags = w2_get16(b + 12);
    h->server_window = w2_get16(b + 14);
    h->epoch = b[16];
    h->pad_len = w2_get32(b + 18);
    return W2_OK;
}

int w2_data_decode(const uint8_t *b, uint32_t len, w2_data_t *d)
{
    uint32_t w;
    if (len < W2_DATA_HDR_LEN)
        return W2_ESHORT;
    d->seq = (uint16_t)(w2_get16(b) >> 4);
    w = w2_get32(b + 2);
    d->request_id = w & W2_MAX_REQUEST_ID;
    d->epoch = (uint8_t)(w >> 24);
    d->offset = w2_get32(b + 6);
    d->data_len = w2_get16(b + 10);
    d->hdr_words = b[12];
    d->flags = b[13];
    if (d->hdr_words > W2_MAX_HDR_WORDS || (d->hdr_words != 0 && !(d->flags & W2_FLAG_FIRST)))
        return W2_EDATA;
    if (len - W2_DATA_HDR_LEN < (uint32_t)d->hdr_words * 4 + d->data_len)
        return W2_EDATA;
    return W2_OK;
}

int w2_ack_decode(const uint8_t *b, uint32_t len, w2_ack_t *a)
{
    if (len < W2_ACK_LEN)
        return W2_ESHORT;
    a->seq = (uint16_t)(w2_get16(b) >> 4);
    a->cum = w2_get16(b + 2);
    a->rwnd = w2_get16(b + 4);
    a->sack_lo = w2_get32(b + 6);
    a->sack_hi = w2_get32(b + 10);
    a->epoch = b[14];
    return W2_OK;
}
