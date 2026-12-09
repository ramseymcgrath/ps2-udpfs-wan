/*
 * Host (Linux) glue for the v2 connection core: the same role as
 * src/udprdma.c on the IOP, over a UDP socket and pthreads.
 *   - network thread: ppoll on the socket and a wake pipe; every received
 *     datagram goes to conn_rx (copy = memcpy), then conn_poll runs.
 *   - waiters: a mutex + condvar broadcast on every slot/state wake.
 *   - R13: a mutex serializes mutating calls, as udprdma_call does.
 */
#ifndef HOSTCONN_H
#define HOSTCONN_H

#include <pthread.h>
#include <stdint.h>
#include "conn.h"

typedef struct
{
    conn_t c;
    int fd;
    int wakefd[2];
    pthread_mutex_t mu;  /* core lock */
    pthread_mutex_t wmu; /* waiters */
    pthread_cond_t wcv;
    pthread_mutex_t mut; /* R13 */
    pthread_t thr;
    volatile int stop;
    /* Test hook: called before each payload copy into a posted buffer. */
    void (*copy_hook)(void *arg, const void *dst, uint32_t len);
    void *hook_arg;
    uint32_t nobuf_waits; /* posts that waited for a free slot (under wmu) */
    uint32_t call_slot_waits; /* hc_call (writes, opens) that waited for a slot */
    uint8_t rxbuf[2048];
} hostconn_t;

/* Bind a UDP socket, start the network thread and probe the server at
 * disc_ip:disc_port (host order); timeout_ms 0 waits without limit, as
 * udpfs_fhi does (logs every 10 s). 0 on success. */
/* Before hc_open: sign HELLOs with key as device mac (a server with -keys). */
void hc_set_auth(const uint8_t key[CONN_AUTH_KEY_LEN], const uint8_t mac[6]);
int hc_open(hostconn_t *h, uint32_t disc_ip, uint16_t disc_port, uint16_t hint, uint32_t timeout_ms);
void hc_close(hostconn_t *h);

/* post + send + wait (no timeout). Returns the reply data length or a
 * CONN_E* error; *rhdr_len gets the reply header length. */
int hc_call(hostconn_t *h, const void *hdr, uint32_t hdr_len, const void *data, uint32_t data_len,
            void *rbuf, uint32_t rcap, void *rhdr, uint32_t rhcap, int mutating, uint32_t *rhdr_len);

/* Pipelining: post + send without waiting (non-mutating only). */
int hc_start(hostconn_t *h, const void *hdr, uint32_t hdr_len, void *rbuf, uint32_t rcap,
             void *rhdr, uint32_t rhcap, uint32_t *id);
int hc_wait(hostconn_t *h, uint32_t id, uint32_t *rhdr_len);
/* As hc_wait, at most timeout_ms (0 = forever): CONN_EAGAIN on timeout
 * (still posted). CONN_EINVAL: id unknown (another thread took it). */
/* conn_post, waiting while all slots are busy (timeout_ms, 0 = forever);
 * CONN_ENOSLOT on timeout. hc_call uses it with no limit. */
int hc_post_wait(hostconn_t *h, void *rbuf, uint32_t rcap, void *rhdr, uint32_t rhcap, uint32_t *id,
                 uint32_t timeout_ms);
int hc_wait_timeout(hostconn_t *h, uint32_t id, uint32_t timeout_ms, uint32_t *rhdr_len);
int hc_cancel(hostconn_t *h, uint32_t id);

#endif
