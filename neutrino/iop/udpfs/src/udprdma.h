#ifndef UDPRDMA_H
#define UDPRDMA_H

/*
 * UDPRDMA v2 client transport for the IOP.
 *
 * Thin glue around the pure-C core in v2/conn.c: a network thread
 * (priority 6, R2), event flags, an alarm for timers, the smap RX hook and
 * ministack TX. One socket per module.
 *
 * Requests: post the reply buffers (udprdma_post_recv, which allocates the
 * request id), then send the request (udprdma_send_msg), then wait
 * (udprdma_wait_recv) or cancel (udprdma_cancel_recv). udprdma_call does
 * post, send and wait, and serializes mutating requests (R13). Reads may
 * pipeline: up to CONN_SLOTS (v2/conn.h) requests at a time.
 */

#include <stdint.h>
#include "v2/stats.h"
#include "udprdma_packet.h"

/* Error codes */
#define UDPRDMA_OK            0
#define UDPRDMA_ERR_TIMEOUT  -1 /* wait timed out (request still posted) */
#define UDPRDMA_ERR_SESSION  -2 /* server lost the session: handles are gone */
#define UDPRDMA_ERR_NOSOCKET -3
#define UDPRDMA_ERR_INVAL    -4
#define UDPRDMA_ERR_NOTCONN  -5
#define UDPRDMA_ERR_NOBUF    -6 /* too many requests posted */
#define UDPRDMA_ERR_SHORT    -7 /* reply larger than the posted buffer */
#define UDPRDMA_ERR_BUSY     -8 /* R13 violation (use udprdma_call) */

#define UDPRDMA_MAX_POSTED 4 /* udpfs_core_bread: requests in flight */

/* udprdma_send_msg / udprdma_call flags */
#define UDPRDMA_F_MUTATING 1

typedef struct udprdma_socket udprdma_socket_t;

/* Bind local UDP port (0 = UDPFS_PORT) and start the network thread. */
udprdma_socket_t *udprdma_create(uint16_t port);
void udprdma_destroy(udprdma_socket_t *s);

/*
 * Optional, before udprdma_connect:
 *   server_ip    the server's address (host byte order), for one that
 *                broadcast cannot reach (another subnet, the internet).
 *                0 = find it by broadcast
 *   server_port  its data port (0 = 62977)
 *   key          CONN_AUTH_KEY_LEN bytes shared with the server, to sign
 *                HELLOs with (NULL = unsigned)
 */
void udprdma_config(udprdma_socket_t *s, uint32_t server_ip, uint16_t server_port, const uint8_t *key);

/*
 * Draw the session id, probe the payload (1408/1280/1152, or only
 * max_payload_hint if non-zero) with HELLOs to broadcast:62976 (or to the
 * server set with udprdma_config) and block until the server answers or
 * timeout_ms passes (0 = no limit). While waiting it logs
 * "udprdma: waiting for server" every 10 s.
 */
int udprdma_connect(udprdma_socket_t *s, uint16_t max_payload_hint, uint32_t timeout_ms);
int udprdma_is_connected(udprdma_socket_t *s);
uint32_t udprdma_get_peer_ip(udprdma_socket_t *s);
uint16_t udprdma_get_payload(udprdma_socket_t *s);
/* Bumped every time the server reports the session lost (R14b): handles
 * from an older value are invalid. */
uint32_t udprdma_session_gen(udprdma_socket_t *s);

/*
 * Post the reply buffers of a new request: data to buf (size bytes, any
 * alignment: DMA goes to its first word boundary, see v2/rxcopy.h), the
 * reply's app header to app_hdr. Allocates *request_id. Must precede
 * udprdma_send_msg.
 */
int udprdma_post_recv(udprdma_socket_t *s, uint32_t *request_id, void *buf, uint32_t size,
                      void *app_hdr, uint32_t app_hdr_size);

/*
 * As udprdma_post_recv, but while every request slot is busy (prefetches,
 * zombies awaiting ACKs) wait for one to free. UDPRDMA_ERR_NOBUF after
 * timeout_ms (0 = forever).
 */
int udprdma_post_recv_wait(udprdma_socket_t *s, uint32_t *request_id, void *buf, uint32_t size,
                           void *app_hdr, uint32_t app_hdr_size, uint32_t timeout_ms);

/*
 * Wait until bit is set in event flag ef (not cleared), at most timeout_ms
 * (0 = forever): UDPRDMA_OK or UDPRDMA_ERR_TIMEOUT. Thread context.
 */
int udprdma_wait_bit(int ef, uint32_t bit, uint32_t timeout_ms);

/*
 * Queue the request message: app_hdr (<= 32 bytes, multiple of 4, copied)
 * and data (not copied: keep it until udprdma_wait_recv returns). Does not
 * block. UDPRDMA_ERR_BUSY if UDPRDMA_F_MUTATING while another mutating
 * request is outstanding.
 */
int udprdma_send_msg(udprdma_socket_t *s, uint32_t request_id, const void *app_hdr,
                     uint32_t app_hdr_size, const void *data, uint32_t data_size, uint32_t flags);

/*
 * Wait for the reply: returns its data length (>= 0) and *app_hdr_len, or
 * an error. timeout_ms 0 waits forever (the transport resumes stalls by
 * itself and fails requests only on session loss). On UDPRDMA_ERR_TIMEOUT
 * the request stays posted: wait again or cancel it.
 */
int udprdma_wait_recv(udprdma_socket_t *s, uint32_t request_id, uint32_t timeout_ms,
                      uint32_t *app_hdr_len);

/* Abandon a request. When it returns, nothing writes into its buffers any
 * more and its data is no longer read. */
int udprdma_cancel_recv(udprdma_socket_t *s, uint32_t request_id);

/* post (waiting for a free slot) + send + wait, all without a time limit.
 * Mutating requests are serialized (R13). */
int udprdma_call(udprdma_socket_t *s, const void *app_hdr, uint32_t app_hdr_size,
                 const void *data, uint32_t data_size, void *rbuf, uint32_t rbuf_size,
                 void *reply_hdr, uint32_t reply_hdr_size, uint32_t flags, uint32_t *reply_hdr_len);

/* 5 s statistics tick, called on the network thread. Builds the NSTAT line
 * (plus stall/reconnect event lines) and sends it unicast to the session's
 * server, UDP 18194, in ONE datagram built here (never through
 * printf/udptty, never from _ist). */
void udprdma_stats_tick(udprdma_socket_t *s);
/* Smoothed RTT and retransmit count, for a status line (any thread). */
void udprdma_get_rtt(udprdma_socket_t *s, uint32_t *srtt_ms, uint32_t *retx);

/* Optional hook for the application layer's keys (rd, rdkb, hit, miss, pf,
 * stallmax, ring, ringsz, mem, sum, sumbad, raoff, whit, rthru, phit, stall,
 * stallfill, rawin, ddepth). Called on the network thread each tick with
 * the transport keys filled. The hook must return without blocking.
 * With no hook the application keys stay 0. */
typedef void (*udprdma_stats_hook_t)(void *ctx, nstat_t *out);
void udprdma_set_stats_hook(udprdma_stats_hook_t fn, void *ctx);

#endif /* UDPRDMA_H */
