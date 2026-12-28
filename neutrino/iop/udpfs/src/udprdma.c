/*
 * UDPRDMA v2 IOP glue: threads, event flags, alarms, smap RX hook and
 * ministack TX around the pure-C core (v2/conn.c). See udprdma.h.
 *
 * Threads:
 *   - smap RX thread (prio 8, smap driver): _ist -> conn_rx. Reads the v2
 *     header with smap_fifo_read, places payload straight into posted
 *     buffers (copy callback), never transmits, never blocks, no printf.
 *   - network thread (prio 6, R2): conn_poll -> every transmission, all
 *     timers (alarm -> iSetEventFlag), 5 s stats tick.
 *   - callers (cdvdman prio 8, the prefetch thread prio 7, loader):
 *     post/send/wait/cancel.
 * Core lock: CpuSuspendIntr/CpuResumeIntr. The core keeps critical
 * sections short and never calls send/copy/wake/now inside them. The lock
 * holder cannot be preempted (no interrupts -> no reschedule), so the RX
 * thread never blocks on it.
 */

#include <errno.h>
#include <intrman.h>
#include <thbase.h>
#include <thevent.h>
#include <thsemap.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "udprdma.h"
#include "ministack_udp.h"
#include "smap.h"
#include "main.h"
#include "v2/conn.h"
#include "v2/stats.h"
#include "v2/rxcopy.h"

#ifndef NET_THREAD_PRIO
#define NET_THREAD_PRIO  6
#endif
#define NET_THREAD_STACK 0x1000
#define NET_EF_WORK      1
#define NET_EF_PAUSE     2
#define NET_EF_PAUSED    4
#define NET_EF_RESUME    8
#define STATS_PERIOD_US  5000000u
#define ETH_UDP_PAYLOAD  0x2A /* eth 14 + ip 20 + udp 8 */
#define NSTAT_PORT       18194 /* the server's NSTAT listener (also udptty's port) */

typedef struct
{
    udp_packet_t pkt; /* the v2 header starts at pkt.align (UDP payload 0) */
    uint8_t body[1500];
} __attribute__((aligned(4))) tx_frame_t;

struct udprdma_socket
{
    conn_t c;
    udp_socket_t *udp;
    uint16_t port;
    int net_ef, req_ef, mut_sema, net_tid;
    uint32_t last_stats_us;
    uint32_t st_nobuf_waits; /* posts that waited for a free slot */
    /* Pre-initialised headers, one per destination: switching between the
     * peer (ACK/DATA/resume unicast) and discovery broadcast never runs
     * udp_packet_init / arp_resolve (up to 500 ms) on the hot path. NSTAT
     * reuses hdr_peer (same MAC) with only the UDP port changed. */
    udp_packet_t hdr_disc, hdr_peer;
    stats_up_t up;           /* stats: up, set once at the first connect */
    uint32_t prev_stalls, prev_resumes; /* event-line edges, network thread only */
    uint32_t peer_ip;
    uint16_t peer_port;
    uint8_t have_peer_hdr;
    /* udprdma_config: 0 = find the server by broadcast */
    uint32_t server_ip;
    uint16_t server_port;
    uint8_t have_key;
    uint8_t key[CONN_AUTH_KEY_LEN];
    tx_frame_t tx; /* network thread only */
};

/* The tx frame's body must follow the 2 align bytes of the header (op_send
 * and the NSTAT send rely on it). */
typedef char tx_frame_layout_check[(offsetof(tx_frame_t, body) == offsetof(tx_frame_t, pkt.align) + 2) ? 1 : -1];

static struct udprdma_socket g_sock;
static udprdma_stats_hook_t g_stats_hook;
static void *g_stats_hook_ctx;
static int g_intr_state;
/* RX bounce for the last bytes of a copy (smap RX thread only). Unaligned
 * destinations need no packet-sized bounce, see v2/rxcopy.h. */
static uint8_t g_rx_bounce[RXC_BOUNCE_LEN] __attribute__((aligned(4)));

/* ---- conn_ops_t ---- */

static uint32_t op_now(void *ctx)
{
    iop_sys_clock_t clk;
    u32 sec, usec;
    (void)ctx;
    GetSystemTime(&clk);
    SysClock2USec(&clk, &sec, &usec);
    return sec * 1000000u + usec;
}

static void op_lock(void *ctx)
{
    (void)ctx;
    CpuSuspendIntr(&g_intr_state);
}

static void op_unlock(void *ctx)
{
    (void)ctx;
    CpuResumeIntr(g_intr_state);
}

/* Thread context only (RX thread, network thread, callers). */
static void op_wake(void *ctx, uint32_t bits)
{
    struct udprdma_socket *s = ctx;
    if (bits & CONN_WAKE_NET)
        SetEventFlag(s->net_ef, NET_EF_WORK);
    bits &= ~CONN_WAKE_NET;
    if (bits)
        SetEventFlag(s->req_ef, bits);
}

/* UDP payload bytes of the current frame that _ist already read from the
 * FIFO (the v2 header pre-read). op_copy serves these from RAM, so the FIFO
 * is only ever read forwards: no seek back into a frame (see smap xfer.c). */
static uint8_t g_pre[W2_HELLO_LEN + 4];
static uint32_t g_pre_len; /* valid bytes in g_pre, from UDP payload offset 0 */

/* Payload placement from the smap RX FIFO (valid only inside _ist). */
static void op_copy(void *ctx, void *rx, uint32_t off, void *dst, uint32_t len)
{
    uint8_t *d = dst;
    (void)ctx;
    (void)rx;
    if (off < g_pre_len) {
        uint32_t n0 = g_pre_len - off;
        if (n0 > len)
            n0 = len;
        memcpy(d, g_pre + off, n0);
        d += n0;
        off += n0;
        len -= n0;
    }
    if (len == 0)
        return;
    /* The FIFO offset is 4-aligned for all v2 offsets. DMA (>= 64 B) or PIO
     * goes straight into the posted buffer, whatever its alignment. */
    rxc_copy(smap_fifo_read, (uint16_t)(ETH_UDP_PAYLOAD + off), d, len, g_rx_bounce);
}

/* Network thread only. */
static int op_send(void *ctx, uint32_t ip, uint16_t port, const uint8_t *hdr, uint32_t hdr_len,
                   const void *data, uint32_t data_len)
{
    struct udprdma_socket *s = ctx;
    uint8_t *p = (uint8_t *)&s->tx.pkt.align;
    if (hdr_len + data_len > 2 + sizeof(s->tx.body))
        return -1;
    if (ip == 0xFFFFFFFF && port == W2_DISCOVERY_PORT) {
        memcpy(&s->tx.pkt, &s->hdr_disc, sizeof(udp_packet_t));
    } else {
        if (!s->have_peer_hdr || ip != s->peer_ip || port != s->peer_port) {
            /* New peer: resolve its MAC (ARP) once, in thread context. For a
             * server on another subnet ministack resolves the router. If
             * that fails (router not answering yet), send nothing and try
             * again with the next packet, rather than cache a dead header. */
            const uint8_t *m = s->hdr_peer.eth.addr_dst;
            s->have_peer_hdr = 0;
            memset(s->hdr_peer.eth.addr_dst, 0, 6);
            udp_packet_init(&s->hdr_peer, ip, port);
            if ((m[0] | m[1] | m[2] | m[3] | m[4] | m[5]) == 0)
                return -1;
            s->peer_ip = ip;
            s->peer_port = port;
            s->have_peer_hdr = 1;
        }
        memcpy(&s->tx.pkt, &s->hdr_peer, sizeof(udp_packet_t));
    }
    memcpy(p, hdr, hdr_len); /* the v2 header starts at the align bytes */
    if (data_len == 0)
        return udp_packet_send_ll(s->udp, &s->tx.pkt, (uint16_t)hdr_len, NULL, 0);
    if (data == NULL) {
        memset(p + hdr_len, 0, data_len); /* HELLO padding */
        return udp_packet_send_ll(s->udp, &s->tx.pkt, (uint16_t)(hdr_len + data_len), NULL, 0);
    }
    /* Header and data go to the TX FIFO separately, word by word: the data
     * part needs a 4-aligned pointer and a header ending on a word. */
    if (((uint32_t)data & 3) == 0 && ((ETH_UDP_PAYLOAD + hdr_len) & 3) == 0)
        return udp_packet_send_ll(s->udp, &s->tx.pkt, (uint16_t)hdr_len, data, (uint16_t)data_len);
    memcpy(p + hdr_len, data, data_len);
    return udp_packet_send_ll(s->udp, &s->tx.pkt, (uint16_t)(hdr_len + data_len), NULL, 0);
}

/* ---- smap RX hook: no TX, no blocking, no printf ---- */

static int _ist(udp_socket_t *udp_socket, void *arg, const uint8_t *hdr, uint16_t hdr_len)
{
    struct udprdma_socket *s = arg;
    const udp_packet_t *pkt = (const udp_packet_t *)hdr;
    uint8_t h[W2_HELLO_LEN];
    uint32_t tmp[6]; /* PIO stores words: aligned scratch */
    uint32_t ulen, avail, src_ip;
    (void)udp_socket;
    if (s->c.ops.now_us == NULL || hdr_len < sizeof(udp_packet_t))
        return -1;
    ulen = ntohs(pkt->udp.len);
    if (ulen < 8 + W2_BASE_LEN)
        return -1;
    ulen -= 8;
    /* The base header (2 B) is in the pre-read. Fetch the rest of the largest
     * fixed header (HELLO_ACK, 22 B) without reading past short frames. */
    memcpy(h, &pkt->align, 2);
    avail = ulen < W2_HELLO_LEN ? ulen : W2_HELLO_LEN;
    if (avail > 2) {
        smap_fifo_read(ETH_UDP_PAYLOAD + 2, tmp, (avail - 2 + 3) & ~3u);
        memcpy(h + 2, tmp, avail - 2);
    }
    memcpy(g_pre, h, avail);
    g_pre_len = avail;
    src_ip = IP_ADDR(pkt->ip.addr_src.addr[0], pkt->ip.addr_src.addr[1], pkt->ip.addr_src.addr[2],
                     pkt->ip.addr_src.addr[3]);
    conn_rx(&s->c, NULL, h, avail, ulen, src_ip, ntohs(pkt->udp.port_src));
    return 0;
}

/* ---- network thread ---- */

static unsigned int alarm_cb(void *arg)
{
    iSetEventFlag(((struct udprdma_socket *)arg)->net_ef, NET_EF_WORK);
    return 0;
}

static void net_thread(void *arg)
{
    struct udprdma_socket *s = arg;
    iop_sys_clock_t clk;
    for (;;) {
        uint32_t wait = conn_poll(&s->c), now = op_now(s), since;
        u32 events;
        since = now - s->last_stats_us;
        if (since >= STATS_PERIOD_US) {
            s->last_stats_us = now;
            udprdma_stats_tick(s);
            since = 0;
        }
        if (wait > STATS_PERIOD_US - since)
            wait = STATS_PERIOD_US - since;
        if (wait == 0)
            continue;
        if (wait < 200)
            wait = 200;
        USec2SysClock(wait, &clk);
        SetAlarm(&clk, alarm_cb, s);
        WaitEventFlag(s->net_ef, NET_EF_WORK | NET_EF_PAUSE, WEF_OR, &events);
        ClearEventFlag(s->net_ef, ~(events & (NET_EF_WORK | NET_EF_PAUSE)));
        CancelAlarm(alarm_cb, s);
        if (events & NET_EF_PAUSE) {
            SetEventFlag(s->net_ef, NET_EF_PAUSED);
            WaitEventFlag(s->net_ef, NET_EF_RESUME, WEF_OR, NULL);
            ClearEventFlag(s->net_ef, ~NET_EF_RESUME);
        }
    }
}

/* ---- public API ---- */

static uint32_t mix32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

udprdma_socket_t *udprdma_create(uint16_t port)
{
    struct udprdma_socket *s = &g_sock;
    iop_event_t ef;
    iop_sema_t sem;
    if (s->udp != NULL)
        return NULL;
    memset(s, 0, sizeof(*s));
    s->port = port ? port : UDPFS_PORT;
    ef.attr = EA_MULTI; /* the network thread and a reconnect caller can both wait */
    ef.option = 0;
    ef.bits = 0;
    s->net_ef = CreateEventFlag(&ef);
    s->req_ef = CreateEventFlag(&ef);
    sem.attr = 0;
    sem.option = 0;
    sem.initial = 1;
    sem.max = 1;
    s->mut_sema = CreateSema(&sem);
    if (s->net_ef <= 0 || s->req_ef <= 0 || s->mut_sema <= 0)
        goto fail;
    udp_packet_init(&s->hdr_disc, 0xFFFFFFFF, W2_DISCOVERY_PORT);
    s->udp = udp_bind(s->port, _ist, s);
    if (s->udp == NULL)
        goto fail;
    return s;

fail:
    if (s->mut_sema > 0)
        DeleteSema(s->mut_sema);
    if (s->req_ef > 0)
        DeleteEventFlag(s->req_ef);
    if (s->net_ef > 0)
        DeleteEventFlag(s->net_ef);
    return NULL;
}

void udprdma_config(udprdma_socket_t *s, uint32_t server_ip, uint16_t server_port, const uint8_t *key)
{
    if (s == NULL)
        return;
    s->server_ip = server_ip;
    s->server_port = server_port ? server_port : W2_DATA_PORT;
    s->have_key = key != NULL;
    if (key != NULL)
        memcpy(s->key, key, CONN_AUTH_KEY_LEN);
}

void udprdma_destroy(udprdma_socket_t *s)
{
    if (s == NULL || s->c.ops.now_us == NULL)
        return;
    conn_stop(&s->c);
    /* s is left inert. ministack cannot unbind (the _ist hook stays
     * registered with s as its argument), and the network thread and its
     * alarm stay too. So never unload a module that called udprdma_create:
     * every udpfs variant returns MODULE_RESIDENT_END even when the connect
     * failed (main.c). A stopped conn ignores packets and sleeps
     * CONN_MAX_WAIT_US per poll. */
}

int udprdma_connect(udprdma_socket_t *s, uint16_t hint, uint32_t timeout_ms)
{
    conn_ops_t ops;
    iop_thread_t thp;
    iop_sys_clock_t clk;
    int intr_state;
    uint32_t seed, t0, id;
    const uint8_t *mac;

    if (s == NULL)
        return UDPRDMA_ERR_INVAL;
    mac = s->hdr_disc.eth.addr_src; /* filled by udp_packet_init */
    /* R14a: >= 32 random bits per boot: timer, MAC, stack address, mixed. */
    GetSystemTime(&clk);
    seed = mix32(clk.lo ^ (clk.hi << 16));
    seed = mix32(seed ^ ((uint32_t)mac[2] << 24 | (uint32_t)mac[3] << 16 | (uint32_t)mac[4] << 8 | mac[5]));
    seed = mix32(seed ^ (uint32_t)&clk ^ ((uint32_t)mac[0] << 8 | mac[1]));
    {
        /* Scheduling jitter: where 1 ms thread delays land on the
         * 36.864 MHz system clock (interrupt latency, other threads).
         * sceCdReadClock is not imported: udpfs_fhi loads before the
         * in-game cdvdman, and the loader phase may lack it. */
        int i;
        for (i = 0; i < 8; i++) {
            DelayThread(1000);
            GetSystemTime(&clk);
            seed = mix32(seed ^ clk.lo ^ ((uint32_t)i << 28));
        }
    }
    id = seed ^ mix32(seed + 0x9e3779b9u);
    GetSystemTime(&clk); /* a few more timer bits for the epoch */
    seed = mix32(seed ^ clk.lo);

    ops.ctx = s;
    ops.send = op_send;
    ops.now_us = op_now;
    ops.wake = op_wake;
    ops.copy = op_copy;
    ops.lock = op_lock;
    ops.unlock = op_unlock;
    /* A timed-out poll may still be sending a HELLO or waiting on ARP.
     * Let it finish before resetting the connection on this same socket. */
    if (s->net_tid > 0) {
        SetEventFlag(s->net_ef, NET_EF_PAUSE);
        WaitEventFlag(s->net_ef, NET_EF_PAUSED, WEF_OR, NULL);
        ClearEventFlag(s->net_ef, ~NET_EF_PAUSED);
    }
    CpuSuspendIntr(&intr_state);
    if (s->server_ip != 0) {
        /* The data port, not the discovery port: the server answers from
         * its data port, and a NAT only lets back in what comes from the
         * address and port we sent to. */
        conn_init(&s->c, &ops, id, (uint8_t)seed, s->server_ip, s->server_port);
    } else {
        conn_init(&s->c, &ops, id, (uint8_t)seed, 0xFFFFFFFF, W2_DISCOVERY_PORT);
    }
    if (s->have_key)
        conn_set_auth(&s->c, s->key, mac);

    CpuResumeIntr(intr_state);
    if (s->server_ip != 0)
        printf("udprdma: server %u.%u.%u.%u:%u%s\n", (unsigned)(s->server_ip >> 24),
            (unsigned)((s->server_ip >> 16) & 0xFF), (unsigned)((s->server_ip >> 8) & 0xFF),
            (unsigned)(s->server_ip & 0xFF), (unsigned)s->server_port, s->have_key ? ", signed" : "");
    if (s->net_tid <= 0) {
        thp.attr = TH_C;
        thp.option = 0;
        thp.thread = net_thread;
        thp.stacksize = NET_THREAD_STACK;
        thp.priority = NET_THREAD_PRIO;
        s->net_tid = CreateThread(&thp);
        if (s->net_tid <= 0)
            return UDPRDMA_ERR_NOSOCKET;
        s->last_stats_us = op_now(s);
        if (StartThread(s->net_tid, s) < 0) {
            DeleteThread(s->net_tid);
            s->net_tid = 0;
            return UDPRDMA_ERR_NOSOCKET;
        }
    } else {
        SetEventFlag(s->net_ef, NET_EF_RESUME);
    }
    conn_start(&s->c, hint);
    t0 = op_now(s);
    {
        /* timeout_ms 0: wait without limit (udpfs_fhi). The logged time is
         * counted in 20 ms steps, not from the 32-bit us clock, so it does
         * not wrap after 71 minutes. */
        uint32_t waited_ms = 0, logged_ms = 0;
        while (conn_state(&s->c) != CONN_S_UP) {
            if (timeout_ms != 0 && op_now(s) - t0 >= timeout_ms * 1000u) {
                conn_stop(&s->c);
                return UDPRDMA_ERR_TIMEOUT;
            }
            DelayThread(20 * 1000);
            waited_ms += 20;
            if (waited_ms - logged_ms >= 10000u) {
                logged_ms = waited_ms;
                printf("udprdma: waiting for server (%u s)\n", (unsigned)(waited_ms / 1000u));
            }
        }
    }
    stats_up_start(&s->up, op_now(s)); /* first connect only */
    M_DEBUG("udprdma: session %08x up, payload %u\n", id, s->c.payload);
    return UDPRDMA_OK;
}

int udprdma_is_connected(udprdma_socket_t *s)
{
    int st;
    if (s == NULL)
        return 0;
    st = conn_state(&s->c);
    return st == CONN_S_UP || st == CONN_S_RESUMING;
}

uint32_t udprdma_get_peer_ip(udprdma_socket_t *s)
{
    return s ? s->c.peer_ip : 0;
}

uint16_t udprdma_get_payload(udprdma_socket_t *s)
{
    return s ? s->c.payload : 0;
}

uint32_t udprdma_session_gen(udprdma_socket_t *s)
{
    return s ? conn_session_gen(&s->c) : 0;
}

static int map_err(int r)
{
    switch (r) {
        case CONN_ENOSLOT:
            return UDPRDMA_ERR_NOBUF;
        case CONN_EBUSY:
            return UDPRDMA_ERR_BUSY;
        case CONN_ESESSION:
            return UDPRDMA_ERR_SESSION;
        case CONN_ESHORT:
            return UDPRDMA_ERR_SHORT;
        case CONN_ENOTCONN:
            return UDPRDMA_ERR_NOTCONN;
        default:
            return r < 0 ? UDPRDMA_ERR_INVAL : r;
    }
}

int udprdma_post_recv(udprdma_socket_t *s, uint32_t *request_id, void *buf, uint32_t size,
                      void *app_hdr, uint32_t app_hdr_size)
{
    int r;
    if (s == NULL || request_id == NULL)
        return UDPRDMA_ERR_INVAL;
    r = conn_post(&s->c, buf, size, app_hdr, app_hdr_size, request_id);
    return r < 0 ? map_err(r) : UDPRDMA_OK;
}

int udprdma_send_msg(udprdma_socket_t *s, uint32_t request_id, const void *app_hdr,
                     uint32_t app_hdr_size, const void *data, uint32_t data_size, uint32_t flags)
{
    int r;
    if (s == NULL)
        return UDPRDMA_ERR_INVAL;
    r = conn_send(&s->c, request_id, app_hdr, app_hdr_size, data, data_size,
                  (flags & UDPRDMA_F_MUTATING) != 0);
    return r < 0 ? map_err(r) : UDPRDMA_OK;
}

typedef struct
{
    int ef;
    uint32_t bit;
    volatile int fired;
} wait_alarm_t;

static unsigned int wait_alarm_cb(void *arg)
{
    wait_alarm_t *w = arg;
    w->fired = 1;
    iSetEventFlag(w->ef, w->bit);
    return 0;
}

int udprdma_wait_bit(int ef, uint32_t bit, uint32_t timeout_ms)
{
    wait_alarm_t w;
    iop_sys_clock_t clk;
    u32 bits;
    w.ef = ef;
    w.bit = bit;
    w.fired = 0;
    if (timeout_ms) {
        USec2SysClock(timeout_ms * 1000u, &clk);
        SetAlarm(&clk, wait_alarm_cb, &w);
    }
    WaitEventFlag(ef, bit, WEF_OR, &bits);
    if (timeout_ms)
        CancelAlarm(wait_alarm_cb, &w);
    return w.fired ? UDPRDMA_ERR_TIMEOUT : UDPRDMA_OK;
}

#define SLOT_WAIT_SLICE_MS 50 /* re-check bound: CONN_WAKE_CONN has several clearers */

int udprdma_post_recv_wait(udprdma_socket_t *s, uint32_t *request_id, void *buf, uint32_t size,
                           void *app_hdr, uint32_t app_hdr_size, uint32_t timeout_ms)
{
    uint32_t t0 = op_now(NULL);
    int r;
    for (;;) {
        uint32_t slice = SLOT_WAIT_SLICE_MS;
        /* Clear before trying: a slot freed after the try leaves the bit set. */
        if (s != NULL)
            ClearEventFlag(s->req_ef, ~CONN_WAKE_CONN);
        r = udprdma_post_recv(s, request_id, buf, size, app_hdr, app_hdr_size);
        if (r != UDPRDMA_ERR_NOBUF)
            return r;
        if (timeout_ms) {
            uint32_t el = (op_now(NULL) - t0) / 1000u;
            if (el >= timeout_ms)
                return r;
            if (timeout_ms - el < slice)
                slice = timeout_ms - el;
        }
        s->st_nobuf_waits++;
        udprdma_wait_bit(s->req_ef, CONN_WAKE_CONN, slice);
    }
}

int udprdma_wait_recv(udprdma_socket_t *s, uint32_t request_id, uint32_t timeout_ms,
                      uint32_t *app_hdr_len)
{
    wait_alarm_t w;
    iop_sys_clock_t clk;
    u32 bits;
    int slot, r;
    if (s == NULL)
        return UDPRDMA_ERR_INVAL;
    slot = conn_slot_of(&s->c, request_id);
    if (slot < 0)
        return UDPRDMA_ERR_INVAL;
    w.ef = s->req_ef;
    w.bit = CONN_WAKE_SLOT(slot);
    w.fired = 0;
    if (timeout_ms) {
        USec2SysClock(timeout_ms * 1000u, &clk);
        SetAlarm(&clk, wait_alarm_cb, &w);
    }
    for (;;) {
        /* Clear our bit before checking: a wake after the check stays set. */
        ClearEventFlag(s->req_ef, ~w.bit);
        r = conn_take(&s->c, request_id, app_hdr_len);
        if (r != CONN_EAGAIN)
            break;
        if (w.fired) {
            r = UDPRDMA_ERR_TIMEOUT;
            break;
        }
        WaitEventFlag(s->req_ef, w.bit, WEF_OR, &bits);
    }
    if (timeout_ms)
        CancelAlarm(wait_alarm_cb, &w);
    return r == UDPRDMA_ERR_TIMEOUT ? r : map_err(r);
}

int udprdma_cancel_recv(udprdma_socket_t *s, uint32_t request_id)
{
    int r;
    if (s == NULL)
        return UDPRDMA_ERR_INVAL;
    /* EBUSY: the RX thread is copying into the buffer, let it finish. */
    while ((r = conn_cancel(&s->c, request_id)) == CONN_EBUSY)
        DelayThread(100);
    return r < 0 ? map_err(r) : UDPRDMA_OK;
}

int udprdma_call(udprdma_socket_t *s, const void *app_hdr, uint32_t app_hdr_size,
                 const void *data, uint32_t data_size, void *rbuf, uint32_t rbuf_size,
                 void *reply_hdr, uint32_t reply_hdr_size, uint32_t flags, uint32_t *reply_hdr_len)
{
    uint32_t id;
    int r;
    if (s == NULL)
        return UDPRDMA_ERR_INVAL;
    if (flags & UDPRDMA_F_MUTATING)
        WaitSema(s->mut_sema); /* R13: one mutating request outstanding */
    /* All slots busy (prefetch, zombies): wait for one, never fail. */
    r = udprdma_post_recv_wait(s, &id, rbuf, rbuf_size, reply_hdr, reply_hdr_size, 0);
    if (r == UDPRDMA_OK) {
        r = udprdma_send_msg(s, id, app_hdr, app_hdr_size, data, data_size, flags);
        while (r == UDPRDMA_ERR_BUSY) {
            /* A canceled mutating request still holds R13 until the server
             * is done with it (its reply discarded, or a reset). */
            ClearEventFlag(s->req_ef, ~CONN_WAKE_CONN);
            r = udprdma_send_msg(s, id, app_hdr, app_hdr_size, data, data_size, flags);
            if (r == UDPRDMA_ERR_BUSY)
                udprdma_wait_bit(s->req_ef, CONN_WAKE_CONN, SLOT_WAIT_SLICE_MS);
        }
        if (r != UDPRDMA_OK)
            udprdma_cancel_recv(s, id);
        else
            r = udprdma_wait_recv(s, id, 0, reply_hdr_len);
    }
    if (flags & UDPRDMA_F_MUTATING)
        SignalSema(s->mut_sema);
    return r;
}

void udprdma_get_rtt(udprdma_socket_t *s, uint32_t *srtt_ms, uint32_t *retx)
{
    conn_stats_t cs;

    *srtt_ms = *retx = 0;
    if (s == NULL || !s->up.set)
        return;
    conn_get_stats(&s->c, &cs); /* takes the core lock */
    *srtt_ms = cs.srtt_us / 1000u;
    *retx = cs.retx;
}

void udprdma_set_stats_hook(udprdma_stats_hook_t fn, void *ctx)
{
    g_stats_hook_ctx = ctx;
    g_stats_hook = fn;
}

/*
 * 5 s tick (network thread). One datagram: [event lines] + the NSTAT line,
 * each terminated by '\n'. A datagram may hold several lines (R15), so events
 * ride with the NSTAT line and need no datagram of their own. Event lines are
 * edge-triggered per tick, so there is at most one per kind per 5 s.
 *
 * The packet is not sent through printf. udptty's ttyWrite sends one datagram
 * per write, and whether printf makes one write per line is up to
 * sysclib. The packet goes unicast to the session's server IP, port 18194,
 * using hdr_peer (the MAC the transport already resolved) with the UDP port
 * swapped: no ARP and no stale MAC. The peer is read once under the core
 * lock (conn_get_stats). If hdr_peer was built for a different IP the tick
 * sends nothing. Nothing here prints or runs from _ist.
 */
void udprdma_stats_tick(udprdma_socket_t *s)
{
    conn_stats_t cs;
    nstat_t ns;
    uint8_t *b;
    uint32_t off = 0, room = sizeof(s->tx.body);
    int n;

    if (s == NULL || !s->up.set)
        return; /* never connected */
    b = s->tx.body;
    conn_get_stats(&s->c, &cs); /* peer snapshot taken under the core lock */
    if (!cs.have_peer || cs.peer_ip == 0)
        return; /* no session at the server yet: nobody to send to */
    memset(&ns, 0, sizeof(ns));
    ns.up_s = stats_up_tick(&s->up, op_now(s));
    ns.retx = cs.retx;
    ns.sack = cs.sack_retx;
    ns.to = cs.timeouts;
    ns.reconn = cs.resumes;
    ns.srtt_ms = cs.srtt_us / 1000u;
    ns.pl = cs.payload;
    if (g_stats_hook)
        g_stats_hook(g_stats_hook_ctx, &ns);

    if (cs.stalls != s->prev_stalls) {
        n = stats_format_event((char *)b + off, room - off, "stall", cs.stalls, cs.sessions_lost);
        off += (uint32_t)n;
        s->prev_stalls = cs.stalls;
    }
    if (cs.resumes != s->prev_resumes) {
        n = stats_format_event((char *)b + off, room - off, "reconn", cs.resumes, cs.sessions_lost);
        off += (uint32_t)n;
        s->prev_resumes = cs.resumes;
    }
    {
        const struct smap_rx_stats *ss = smap_get_rx_stats();
        ns.rxovr = ss->bd_overrun + ss->e3_overrun + ss->rxdnv;
        ns.rxerr = ss->bd_err;
        ns.rxq = ss->max_fcnt;
    }
    n = stats_format((char *)b + off, room - off, &ns);
    if (n <= 0)
        return; /* never send a partial line */
    off += (uint32_t)n;

    /* hdr_peer is written only by op_send on this thread. Skip this tick when
     * it is not (yet) the snapshot peer's header. */
    if (!s->have_peer_hdr || s->peer_ip != cs.peer_ip)
        return;
    memcpy(&s->tx.pkt, &s->hdr_peer, sizeof(udp_packet_t));
    s->tx.pkt.udp.port_dst = htons(NSTAT_PORT);
    s->tx.pkt.align = 0x2020; /* the two padding spaces udptty also sends */
    udp_packet_send_ll(s->udp, &s->tx.pkt, (uint16_t)(2 + off), NULL, 0);
}
