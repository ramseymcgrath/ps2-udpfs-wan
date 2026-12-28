/*
 * UDPRDMA v2 client connection core. The packets are in wire2.h.
 *
 * Pure C, no IOP headers: the protocol state machine for one client
 * session. It covers HELLO payload probing, stall-driven resume and
 * session loss, the receiver (rxmap, ACK policy, trigger seq), the sender
 * (fixed window, SACK/dupthresh and RTO retransmits, Karn) and the request
 * table (24-bit ids, post-before-send, R13, byte-identical re-issue).
 *
 * The platform injects everything else through conn_ops_t: datagram
 * send, a monotonic microsecond clock, wake-ups, payload placement (copy)
 * and a short critical section (lock/unlock).
 *
 * Threads (see udprdma.c for the IOP mapping):
 *   - conn_rx:    the receive path. On the IOP it runs on the smap RX
 *                 thread, so it never transmits and never blocks. It
 *                 places payload through ops.copy with the lock released.
 *   - conn_poll:  the network thread. It is the only caller of ops.send
 *                 (always with the lock released) and runs all timers.
 *   - conn_post, conn_send, conn_take, conn_cancel: any thread.
 * Core functions call ops.wake after releasing the lock. ops.now_us is
 * also called outside the lock.
 */
#ifndef UDPFS_V2_CONN_H
#define UDPFS_V2_CONN_H

#include <stdint.h>
#include "wire2.h"
#include "rxmap.h"
#include "rto.h"
#include "hmac_sha256.h"

#ifndef CONN_SLOTS
#define CONN_SLOTS 16 /* request slots (posted + zombie), wake bits 8..8+N-1 */
#endif
#define CONN_TX_WIN      16 /* sender window, packets (power of 2) */
#define CONN_ACKQ        32 /* queued immediate ACKs (one per arrival) */
#define CONN_DONE_IDS    32 /* recently finished/canceled request ids (>= 2 x CONN_SLOTS) */
/* Request app header bytes (conn_send). The wire allows 60 (15 words) and
 * every request we send is at most 20 (udpfs_packet.h). Each request slot
 * keeps a copy for re-issue, so the limit is the 32 from UDPRDMA.md
 * (UDPRDMA_MAX_APP_HDR), not 60. Reply headers are only limited by the
 * caller's rhcap. */
#define CONN_MAX_HDR     32
#define CONN_MIN_PAYLOAD 512  /* smallest payload hint */
#define CONN_MAX_PROBE   1408
#define CONN_NPROBE      3
#define CONN_ACK_EVERY   8
#define CONN_ACK_DELAY_US     20000u
#define CONN_HELLO_INTERVAL_US 300000u
#define CONN_REPROBE_US       3000000u /* unanswered resume: next payload, epoch + 1 */
#define CONN_RESUME_MAX_ADVANCE 8      /* epoch at most + 8 past the adopted one */
#define CONN_STALL_MIN_US     2000000u /* R17 floor */
#define CONN_STALL_CAP_US     3000000u
#define CONN_DUPTHRESH   3
/* Payload re-probe: a resume can adopt a payload below the highest one this
 * connection ever adopted (ceil_p). CONN_UPPROBE_US later, as soon as
 * nothing is outstanding, one HELLO goes out at ceil_p, epoch + 1. Each
 * unanswered attempt doubles the wait, up to CONN_UPPROBE_MAX_SHIFT times. */
#define CONN_UPPROBE_US        30000000u
#define CONN_UPPROBE_MAX_SHIFT 3
#define CONN_UPPROBE_WAIT_MIN_US 300000u /* answer wait: max(this, 3 x SRTT), */
#define CONN_UPPROBE_WAIT_MAX_US 1000000u /* capped at this */
#define CONN_MAX_WAIT_US 1000000u      /* conn_poll never asks to sleep longer */
#define CONN_AUTH_KEY_LEN 16
/* While UP, an ACK goes out after this long without sending anything. It
 * keeps a NAT's mapping for us alive across a game's idle stretches (home
 * routers forget idle UDP flows after 30 s or more) and tells the server
 * the session is still wanted. */
#define CONN_KEEPALIVE_US 20000000u

/* Results. */
#define CONN_OK        0
#define CONN_EINVAL   (-1)
#define CONN_ENOSLOT  (-2) /* all slots in use */
#define CONN_EBUSY    (-3) /* R13: a mutating request is outstanding, or the slot is pinned */
#define CONN_ESESSION (-4) /* server lost the session (resumed=0) */
#define CONN_ESHORT   (-5) /* reply larger than the posted buffer */
#define CONN_ENOTCONN (-6)
#define CONN_EAGAIN   (-7) /* not finished yet */

/* conn_state(). */
#define CONN_S_IDLE     0
#define CONN_S_PROBING  1 /* first HELLO exchange */
#define CONN_S_UP       2
#define CONN_S_RESUMING 3 /* stall: HELLO epoch+1 until answered */

/* Wake bits passed to ops.wake. */
#define CONN_WAKE_NET  (1u << 0) /* network thread has work (or new timer) */
#define CONN_WAKE_CONN (1u << 1) /* connection state changed, or a slot freed */
#define CONN_WAKE_SLOT(i) (1u << (8 + (i)))
#define CONN_WAKE_ALL_SLOTS (((1u << CONN_SLOTS) - 1) << 8)

typedef struct
{
    void *ctx;
    /* Send one datagram to ip:port: hdr[0..hdr_len) then data_len bytes of
     * data. data == NULL with data_len > 0 means data_len zero bytes
     * (HELLO padding). hdr_len is 22 (HELLO), 46 (signed HELLO), 16 (ACK)
     * or 14 + 4k (DATA). */
    int (*send)(void *ctx, uint32_t ip, uint16_t port, const uint8_t *hdr, uint32_t hdr_len,
                const void *data, uint32_t data_len);
    uint32_t (*now_us)(void *ctx); /* monotonic, wraps at 2^32 */
    void (*wake)(void *ctx, uint32_t bits);
    /* Copy len bytes of the packet being received, starting at UDP payload
     * offset off, to dst. rx is conn_rx's rx argument. */
    void (*copy)(void *ctx, void *rx, uint32_t off, void *dst, uint32_t len);
    void (*lock)(void *ctx);
    void (*unlock)(void *ctx);
} conn_ops_t;

typedef struct
{
    uint32_t data_tx, retx, timeouts, acks_tx, acks_rx;
    uint32_t data_rx, dup_rx, unposted, stale_epoch, discarded;
    uint32_t hellos_tx, stalls, resumes, sessions_lost, reissued, reprobes;
    uint32_t sack_retx;      /* fast retransmits marked by SACK holes (subset of retx) */
    uint32_t upprobes, upprobe_ok; /* payload re-probes sent / answered */
    uint32_t keepalives;     /* idle ACKs sent (CONN_KEEPALIVE_US) */
    uint32_t srtt_us, rto_us;
    uint32_t peer_ip;       /* snapshot under the same lock as the counters */
    uint16_t payload;
    uint8_t epoch, state, have_peer;
} conn_stats_t;

typedef struct
{
    uint16_t trig, cum;
    uint32_t lo, hi;
} conn_ackq_t;

typedef struct
{
    uint32_t offset;
    uint32_t first_us, last_us;
    uint16_t data_len;
    uint8_t used, acked, retx, need_tx;
    uint8_t slot, flags, hdr_words;
} conn_txpkt_t;

typedef struct
{
    uint8_t state; /* SLOT_* (conn.c) */
    uint8_t zombie;   /* unused, see SLOT_ZOMBIE (conn.c) */
    uint8_t mutating;
    uint8_t sent;     /* conn_send called */
    uint8_t pins;     /* conn_rx copies in progress into rbuf/rhdr */
    uint8_t tx_pending; /* packets left to sequence */
    uint8_t tx_first;   /* next packet is FIRST */
    uint8_t tx_empty;   /* canceled: retransmit without data */
    uint8_t rx_first, rx_fin, rx_short;
    uint8_t hdr_len, rhdr_got;
    uint16_t tx_unacked; /* sequenced, not yet ACKed */
    int32_t err;
    uint32_t id, order;
    uint32_t tx_off;     /* next data byte to sequence */
    const uint8_t *data; /* caller's request data (kept until ACKed) */
    uint32_t data_len;
    uint8_t *rbuf, *rhdr;
    uint32_t rcap, rhcap;
    uint32_t rx_bytes, rx_end;
    uint8_t hdr[CONN_MAX_HDR];
} conn_slot_t;

typedef struct
{
    conn_ops_t ops;
    uint32_t session_id;
    uint32_t disc_ip, peer_ip;
    uint16_t disc_port, peer_port;
    uint8_t have_peer;

    /* HELLO / probe / resume */
    uint8_t state, epoch, hello_epoch;
    uint16_t payload, max_probe;
    uint16_t sizes[CONN_NPROBE];
    uint8_t nsizes, probe_i;
    uint8_t sent_epoch[8];
    uint16_t sent_p[8];
    uint32_t probes;  /* probes sent (sent_* ring index) */
    uint8_t hello_peer_done; /* this round's HELLO already went to the peer */
    uint8_t best_valid, best_epoch, best_resumed, settling;
    uint8_t confirming; /* settled on an older probe: HELLO past all probes */
    uint16_t best_p;
    uint32_t best_ip;
    uint16_t best_port;
    uint16_t resume_p;
    uint8_t resume_rounds;
    uint8_t holding; /* resumed = 1 answered: wait one interval for a 0 */
    uint16_t hold_p;
    uint16_t hold_flags;
    uint16_t hold_port;
    uint32_t hold_ip, hold_us;
    uint32_t settle_us, hello_next_us, hello_start_us;
    /* payload re-probe (state UP only) */
    uint16_t ceil_p;    /* highest payload adopted on this connection */
    uint8_t upprobing;  /* a re-probe HELLO is out, new request packets wait */
    uint8_t up_sent, up_epoch, up_shift;
    uint32_t up_at_us, up_deadline_us;

    /* receive side */
    rxmap_t rx;
    uint8_t unacked, delack_on, rx_seen;
    uint16_t rx_high;
    uint32_t delack_us;
    conn_ackq_t ackq[CONN_ACKQ];
    uint8_t ackq_head, ackq_n;
    uint32_t done_ids[CONN_DONE_IDS];
    uint8_t done_head;
    uint32_t last_rx_us;
    uint32_t gen; /* transport generation (bumped by every reset) */

    /* send side */
    uint16_t next_seq, una, peer_rwnd;
    conn_txpkt_t ring[CONN_TX_WIN];
    rto_t rto;
    uint32_t last_progress_us;
    uint32_t last_tx_us; /* last datagram of any kind (keepalive timer) */

    /* requests */
    conn_slot_t slots[CONN_SLOTS];
    uint32_t next_id, next_order;
    uint8_t mut_busy;
    uint8_t mut_cancel;     /* mut_busy held by a canceled mutating request */
    uint32_t mut_cancel_id; /* ... until its reply is discarded or a reset */
    uint32_t session_gen; /* bumped on session loss (handles invalid) */

    /* Adoption requests a new token. Only the network thread hashes or sends it. */
    uint8_t token_on, token_pending;
    uint8_t token[W2_TOKEN_LEN];
    uint8_t auth_on;
    uint8_t auth_key[CONN_AUTH_KEY_LEN];
    uint8_t auth_id[W2_AUTH_ID_LEN];
    hs_work_t auth_work;

    uint32_t pending_wake;
    uint8_t txhdr[W2_DATA_HDR_LEN + CONN_MAX_HDR + W2_TOKEN_LEN];
    conn_stats_t st;
} conn_t;

/* session_id: >= 32 random bits per boot (R14a). epoch0: random. The
 * discovery address receives HELLOs: broadcast:62976 on a LAN, or the
 * server's own address and data port (62977) when it is configured. */
void conn_init(conn_t *c, const conn_ops_t *ops, uint32_t session_id, uint8_t epoch0,
               uint32_t disc_ip, uint16_t disc_port);

/*
 * Sign every HELLO with a key shared with the server (wire2.h, auth block).
 * mac is the adapter's MAC. The server looks the key up by it, so a key only
 * works from the device it was issued to. Call after conn_init and before
 * conn_start. Without it HELLOs are unsigned, and a server that requires
 * keys ignores them.
 */
void conn_set_auth(conn_t *c, const uint8_t key[CONN_AUTH_KEY_LEN], const uint8_t mac[6]);

/* Probe the hint (512..1408, default 1408), then smaller standard sizes. */
void conn_start(conn_t *c, uint16_t max_payload_hint);
/* Back to IDLE (connect timed out). Outstanding requests fail. */
void conn_stop(conn_t *c);
int conn_state(conn_t *c);

/* Receive path: one UDP payload of pkt_len bytes from src. hdr holds its
 * first avail bytes (avail >= min(pkt_len, 22)). The rest is read with
 * ops.copy(ctx, rx, ...). Never sends, never blocks. */
void conn_rx(conn_t *c, void *rx, const uint8_t *hdr, uint32_t avail, uint32_t pkt_len,
             uint32_t src_ip, uint16_t src_port);

/* Network thread: transmit everything due, run timers. Returns the
 * microseconds until it next needs to run (<= CONN_MAX_WAIT_US) unless
 * woken earlier with CONN_WAKE_NET. */
uint32_t conn_poll(conn_t *c);

/*
 * Requests. conn_post allocates a request id (wrapping 24-bit counter,
 * never 0, skipping ids in use) and posts the reply buffers: data lands in
 * rbuf (rcap bytes), the reply's app header in rhdr (rhcap bytes). It
 * returns the slot index (its wake bit is CONN_WAKE_SLOT(slot)) or an
 * error. conn_send then queues the request message: hdr (<= CONN_MAX_HDR bytes,
 * multiple of 4, copied) and data (NOT copied: it must stay valid until
 * conn_take returns a result). mutating != 0 marks it mutating (R13):
 * conn_send returns CONN_EBUSY while another mutating request is
 * outstanding.
 */
int conn_post(conn_t *c, void *rbuf, uint32_t rcap, void *rhdr, uint32_t rhcap, uint32_t *id_out);
int conn_send(conn_t *c, uint32_t id, const void *hdr, uint32_t hdr_len, const void *data,
              uint32_t data_len, int mutating);

/*
 * Collect a finished request: the reply's data length (>= 0), or
 * CONN_ESESSION / CONN_ESHORT / CONN_ENOTCONN (conn_stop), and *rhdr_len =
 * reply header bytes. Returns CONN_EAGAIN while it is not finished (wait for
 * its slot wake bit). After a result the buffers are released: no more
 * writes into rbuf/rhdr and no more reads of data.
 */
int conn_take(conn_t *c, uint32_t id, uint32_t *rhdr_len);

/*
 * Abandon a request. On CONN_OK nothing writes into its buffers any more
 * and its data is no longer read (unacknowledged request packets are
 * retransmitted empty). CONN_EBUSY: a copy into the buffer is in progress,
 * yield and retry. Late reply DATA for the id is ACKed and discarded.
 */
int conn_cancel(conn_t *c, uint32_t id);

int conn_slot_of(conn_t *c, uint32_t id);
uint32_t conn_session_gen(conn_t *c);
void conn_get_stats(conn_t *c, conn_stats_t *st);

#endif
