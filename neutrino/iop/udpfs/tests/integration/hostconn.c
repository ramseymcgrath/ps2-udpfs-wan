/* Host glue for the v2 connection core, see hostconn.h. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "hostconn.h"

static int h_send(void *ctx, uint32_t ip, uint16_t port, const uint8_t *hdr, uint32_t hdr_len,
                  const void *data, uint32_t data_len)
{
    hostconn_t *h = ctx;
    uint8_t buf[2048];
    struct sockaddr_in a;
    if (hdr_len + data_len > sizeof(buf))
        return -1;
    memcpy(buf, hdr, hdr_len);
    if (data)
        memcpy(buf + hdr_len, data, data_len);
    else
        memset(buf + hdr_len, 0, data_len);
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(ip);
    a.sin_port = htons(port);
    return (int)sendto(h->fd, buf, hdr_len + data_len, 0, (struct sockaddr *)&a, sizeof(a));
}

static uint32_t h_now(void *ctx)
{
    struct timespec ts;
    (void)ctx;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u);
}

static void h_wake(void *ctx, uint32_t bits)
{
    hostconn_t *h = ctx;
    if (bits & CONN_WAKE_NET) {
        char x = 1;
        if (write(h->wakefd[1], &x, 1) < 0) {
            /* pipe full: the thread is awake anyway */
        }
    }
    if (bits & ~CONN_WAKE_NET) {
        pthread_mutex_lock(&h->wmu);
        pthread_cond_broadcast(&h->wcv);
        pthread_mutex_unlock(&h->wmu);
    }
}

static void h_copy(void *ctx, void *rx, uint32_t off, void *dst, uint32_t len)
{
    hostconn_t *h = ctx;
    if (h->copy_hook)
        h->copy_hook(h->hook_arg, dst, len);
    memcpy(dst, (const uint8_t *)rx + off, len);
}

static void h_lock(void *ctx)
{
    pthread_mutex_lock(&((hostconn_t *)ctx)->mu);
}

static void h_unlock(void *ctx)
{
    pthread_mutex_unlock(&((hostconn_t *)ctx)->mu);
}

static void *net_thread(void *arg)
{
    hostconn_t *h = arg;
    struct pollfd pf[2];
    uint32_t wait = 0;
    pf[0].fd = h->fd;
    pf[0].events = POLLIN;
    pf[1].fd = h->wakefd[0];
    pf[1].events = POLLIN;
    while (!h->stop) {
        struct timespec ts;
        ts.tv_sec = wait / 1000000u;
        ts.tv_nsec = (long)(wait % 1000000u) * 1000;
        if (ppoll(pf, 2, &ts, NULL) > 0) {
            if (pf[1].revents & POLLIN) {
                char b[64];
                while (read(h->wakefd[0], b, sizeof(b)) > 0)
                    ;
            }
            if (pf[0].revents & POLLIN) {
                for (;;) {
                    struct sockaddr_in a;
                    socklen_t al = sizeof(a);
                    ssize_t n = recvfrom(h->fd, h->rxbuf, sizeof(h->rxbuf), 0, (struct sockaddr *)&a, &al);
                    if (n <= 0)
                        break;
                    /* As on the IOP: the RX path places the payload, then the
                     * network thread (higher priority) sends what it queued. */
                    conn_rx(&h->c, h->rxbuf, h->rxbuf, (uint32_t)n, (uint32_t)n, ntohl(a.sin_addr.s_addr),
                            ntohs(a.sin_port));
                    conn_poll(&h->c);
                }
            }
        }
        wait = conn_poll(&h->c);
    }
    return NULL;
}

static uint32_t rand32(void)
{
    uint32_t v = 0;
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        if (read(fd, &v, sizeof(v)) != sizeof(v))
            v = 0;
        close(fd);
    }
    return v ^ h_now(NULL);
}

static uint8_t g_auth_on, g_auth_key[CONN_AUTH_KEY_LEN], g_auth_mac[6];

void hc_set_auth(const uint8_t key[CONN_AUTH_KEY_LEN], const uint8_t mac[6])
{
    memcpy(g_auth_key, key, CONN_AUTH_KEY_LEN);
    memcpy(g_auth_mac, mac, 6);
    g_auth_on = 1;
}

int hc_open(hostconn_t *h, uint32_t disc_ip, uint16_t disc_port, uint16_t hint, uint32_t timeout_ms)
{
    conn_ops_t ops;
    struct sockaddr_in a;
    int rcv = 4 << 20;
    uint32_t t0, logged;

    memset(h, 0, sizeof(*h));
    h->fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (h->fd < 0)
        return -1;
    setsockopt(h->fd, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof(rcv));
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(h->fd, (struct sockaddr *)&a, sizeof(a)) < 0)
        return -1;
    fcntl(h->fd, F_SETFL, O_NONBLOCK);
    if (pipe(h->wakefd) < 0)
        return -1;
    fcntl(h->wakefd[0], F_SETFL, O_NONBLOCK);
    fcntl(h->wakefd[1], F_SETFL, O_NONBLOCK);
    pthread_mutex_init(&h->mu, NULL);
    {
        /* Recursive: conn_take/conn_post run under wmu and may raise a wake
         * (CONN_WAKE_CONN when a slot frees) that h_wake delivers under wmu. */
        pthread_mutexattr_t ma;
        pthread_mutexattr_init(&ma);
        pthread_mutexattr_settype(&ma, PTHREAD_MUTEX_RECURSIVE);
        pthread_mutex_init(&h->wmu, &ma);
        pthread_mutexattr_destroy(&ma);
    }
    pthread_mutex_init(&h->mut, NULL);
    pthread_cond_init(&h->wcv, NULL);

    ops.ctx = h;
    ops.send = h_send;
    ops.now_us = h_now;
    ops.wake = h_wake;
    ops.copy = h_copy;
    ops.lock = h_lock;
    ops.unlock = h_unlock;
    conn_init(&h->c, &ops, rand32(), (uint8_t)rand32(), disc_ip, disc_port);
    if (g_auth_on)
        conn_set_auth(&h->c, g_auth_key, g_auth_mac);
    if (pthread_create(&h->thr, NULL, net_thread, h) != 0)
        return -1;
    conn_start(&h->c, hint);

    t0 = h_now(NULL);
    logged = 0;
    pthread_mutex_lock(&h->wmu);
    while (conn_state(&h->c) != CONN_S_UP) {
        struct timespec ts;
        uint32_t el = h_now(NULL) - t0;
        if (timeout_ms != 0 && el > timeout_ms * 1000u) {
            pthread_mutex_unlock(&h->wmu);
            conn_stop(&h->c);
            return -1;
        }
        /* As udprdma_connect on the IOP: a line every 10 s while waiting. */
        if (el / 10000000u > logged) {
            logged = el / 10000000u;
            fprintf(stderr, "udprdma: waiting for server (%u s)\n", (unsigned)(el / 1000000u));
        }
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 50 * 1000000L;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000L;
        }
        pthread_cond_timedwait(&h->wcv, &h->wmu, &ts);
    }
    pthread_mutex_unlock(&h->wmu);
    return 0;
}

void hc_close(hostconn_t *h)
{
    h->stop = 1;
    h_wake(h, CONN_WAKE_NET);
    pthread_join(h->thr, NULL);
    close(h->fd);
    close(h->wakefd[0]);
    close(h->wakefd[1]);
}

int hc_wait(hostconn_t *h, uint32_t id, uint32_t *rhdr_len)
{
    return hc_wait_timeout(h, id, 0, rhdr_len);
}

int hc_wait_timeout(hostconn_t *h, uint32_t id, uint32_t timeout_ms, uint32_t *rhdr_len)
{
    struct timespec dl;
    int r;
    clock_gettime(CLOCK_REALTIME, &dl);
    dl.tv_sec += timeout_ms / 1000u;
    dl.tv_nsec += (long)(timeout_ms % 1000u) * 1000000L;
    if (dl.tv_nsec >= 1000000000L) {
        dl.tv_sec++;
        dl.tv_nsec -= 1000000000L;
    }
    pthread_mutex_lock(&h->wmu);
    while ((r = conn_take(&h->c, id, rhdr_len)) == CONN_EAGAIN) {
        if (!timeout_ms)
            pthread_cond_wait(&h->wcv, &h->wmu);
        else if (pthread_cond_timedwait(&h->wcv, &h->wmu, &dl) == ETIMEDOUT) {
            r = conn_take(&h->c, id, rhdr_len);
            break;
        }
    }
    pthread_mutex_unlock(&h->wmu);
    return r;
}

int hc_cancel(hostconn_t *h, uint32_t id)
{
    int r;
    while ((r = conn_cancel(&h->c, id)) == CONN_EBUSY)
        sched_yield();
    return r;
}

int hc_post_wait(hostconn_t *h, void *rbuf, uint32_t rcap, void *rhdr, uint32_t rhcap, uint32_t *id,
                 uint32_t timeout_ms)
{
    struct timespec dl;
    int r;
    clock_gettime(CLOCK_REALTIME, &dl);
    dl.tv_sec += timeout_ms / 1000u;
    dl.tv_nsec += (long)(timeout_ms % 1000u) * 1000000L;
    if (dl.tv_nsec >= 1000000000L) {
        dl.tv_sec++;
        dl.tv_nsec -= 1000000000L;
    }
    /* Slot frees raise CONN_WAKE_CONN, which h_wake broadcasts under wmu. */
    pthread_mutex_lock(&h->wmu);
    while ((r = conn_post(&h->c, rbuf, rcap, rhdr, rhcap, id)) == CONN_ENOSLOT) {
        h->nobuf_waits++;
        if (!timeout_ms)
            pthread_cond_wait(&h->wcv, &h->wmu);
        else if (pthread_cond_timedwait(&h->wcv, &h->wmu, &dl) == ETIMEDOUT) {
            r = conn_post(&h->c, rbuf, rcap, rhdr, rhcap, id);
            break;
        }
    }
    pthread_mutex_unlock(&h->wmu);
    return r;
}

int hc_start(hostconn_t *h, const void *hdr, uint32_t hdr_len, void *rbuf, uint32_t rcap,
             void *rhdr, uint32_t rhcap, uint32_t *id)
{
    int r = conn_post(&h->c, rbuf, rcap, rhdr, rhcap, id);
    if (r < 0)
        return r;
    r = conn_send(&h->c, *id, hdr, hdr_len, NULL, 0, 0);
    if (r < 0) {
        hc_cancel(h, *id);
        return r;
    }
    return 0;
}

int hc_call(hostconn_t *h, const void *hdr, uint32_t hdr_len, const void *data, uint32_t data_len,
            void *rbuf, uint32_t rcap, void *rhdr, uint32_t rhcap, int mutating, uint32_t *rhdr_len)
{
    uint32_t id;
    int r;
    if (mutating)
        pthread_mutex_lock(&h->mut);
    /* Post before send. With all slots busy, wait for one (as udprdma_call). */
    {
        uint32_t before = h->nobuf_waits;
        r = hc_post_wait(h, rbuf, rcap, rhdr, rhcap, &id, 0);
        if (h->nobuf_waits != before)
            h->call_slot_waits++;
    }
    if (r >= 0) {
        r = conn_send(&h->c, id, hdr, hdr_len, data, data_len, mutating);
        if (r == CONN_EBUSY) {
            /* A canceled mutating request still holds R13 (until its reply
             * is discarded or a reset): wait for the CONN wake. */
            pthread_mutex_lock(&h->wmu);
            while ((r = conn_send(&h->c, id, hdr, hdr_len, data, data_len, mutating)) == CONN_EBUSY)
                pthread_cond_wait(&h->wcv, &h->wmu);
            pthread_mutex_unlock(&h->wmu);
        }
        if (r < 0)
            hc_cancel(h, id);
        else
            r = hc_wait(h, id, rhdr_len);
    }
    if (mutating)
        pthread_mutex_unlock(&h->mut);
    return r;
}
