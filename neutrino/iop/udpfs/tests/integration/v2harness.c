/*
 * Integration harness: the v2 connection core (src/v2/conn.c) over real
 * UDP against the Go v2 server (udpfsd -v2), optionally through
 * udpfsd/cmd/linkproxy. Driven by run.sh.
 *
 *   v2harness [opts] read PATH OUT    pipelined offset READs of the whole file
 *   v2harness [opts] write PATH [N]   N (256 KiB) bytes in <= 64 KiB WRITEs, reopen, read back
 * opts: --disc IP:PORT  --hint P  --depth N  --chunk BYTES
 *       --hook-at BYTES --hook-cmd CMD   run CMD once that many bytes are read or written
 *       --expect-lost                    read must fail with session loss
 *       --connect-timeout MS             default 10000, 0 = no limit
 *       --key HEX MAC                    sign HELLOs (server started with -keys)
 *   v2harness [opts] nstat PORT       send NSTAT datagrams (formatted by src/v2/stats.c, the
 *                                     IOP code) to the server listener on 127.0.0.1:PORT
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/socket.h>
#include <unistd.h>
#include "hostconn.h"
#include "netargs.h"
#include "stats.h"

#define MSG_OPEN_REQ     0x10
#define MSG_OPEN_REPLY   0x11
#define MSG_CLOSE_REQ    0x12
#define MSG_CLOSE_REPLY  0x13
#define MSG_READ_REQ     0x14
#define MSG_WRITE_REQ    0x16
#define MSG_WRITE_DONE   0x18
#define MSG_RESULT_REPLY 0x26
#define F_RDONLY 0x01
#define F_RDWR   0x03
#define F_CREATE 0x0200
#define F_TRUNC  0x0400

static hostconn_t H;
static uint32_t opt_depth = 4, opt_chunk = 65536;
static uint32_t opt_connect_ms = 10000; /* --connect-timeout, 0 = no limit (fhi) */
static uint64_t opt_hook_at = ~0ull;
static const char *opt_hook_cmd;
static int opt_expect_lost;

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

static void put32(uint8_t *p, uint32_t v)
{
    memcpy(p, &v, 4); /* little-endian host */
}
static uint32_t get32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static void print_stats(const char *tag)
{
    conn_stats_t s;
    conn_get_stats(&H.c, &s);
    printf("%s: payload=%u epoch=%u srtt_ms=%.1f rto_ms=%.1f data_rx=%u dup_rx=%u acks_tx=%u data_tx=%u "
           "retx=%u timeouts=%u hellos_tx=%u stalls=%u resumes=%u reissued=%u sessions_lost=%u "
           "reprobes=%u unposted=%u stale=%u discarded=%u keepalives=%u\n",
           tag, s.payload, s.epoch, s.srtt_us / 1000.0, s.rto_us / 1000.0, s.data_rx, s.dup_rx, s.acks_tx,
           s.data_tx, s.retx, s.timeouts, s.hellos_tx, s.stalls, s.resumes, s.reissued, s.sessions_lost,
           s.reprobes, s.unposted, s.stale_epoch, s.discarded, s.keepalives);
}

/* OPEN: returns handle >= 0 (size in *size) or < 0. Mutating (R13). */
static int32_t do_open(const char *path, uint16_t flags, uint64_t *size)
{
    uint8_t hdr[8] = {0}, data[264] = {0}, rh[60];
    uint32_t pl = (uint32_t)strlen(path) + 1, rhl = 0;
    int r;
    hdr[0] = MSG_OPEN_REQ;
    hdr[2] = (uint8_t)flags;
    hdr[3] = (uint8_t)(flags >> 8);
    memcpy(data, path, pl);
    r = hc_call(&H, hdr, 8, data, (pl + 3) & ~3u, NULL, 0, rh, sizeof(rh), 1, &rhl);
    if (r < 0)
        return r;
    if (rhl < 20 || rh[0] != MSG_OPEN_REPLY)
        return -1000;
    if (size)
        *size = get32(rh + 12) | ((uint64_t)get32(rh + 16) << 32);
    return (int32_t)get32(rh + 4);
}

static int do_close(int32_t h)
{
    uint8_t hdr[8] = {0}, rh[60];
    uint32_t rhl = 0;
    int r;
    hdr[0] = MSG_CLOSE_REQ;
    put32(hdr + 4, (uint32_t)h);
    r = hc_call(&H, hdr, 8, NULL, 0, NULL, 0, rh, sizeof(rh), 1, &rhl);
    if (r < 0)
        return r;
    return rhl >= 8 && rh[0] == MSG_CLOSE_REPLY ? (int32_t)get32(rh + 4) : -1000;
}

static void read_hdr(uint8_t *hdr, int32_t h, uint64_t off, uint32_t n)
{
    memset(hdr, 0, 20);
    hdr[0] = MSG_READ_REQ;
    put32(hdr + 4, (uint32_t)h);
    put32(hdr + 8, n);
    put32(hdr + 12, (uint32_t)off);
    put32(hdr + 16, (uint32_t)(off >> 32));
}

/* Pipelined offset READs (20-byte header, depth opt_depth). Returns bytes
 * read or a negative error. */
static int64_t read_all(int32_t h, uint8_t *buf, uint64_t size, double *secs)
{
    struct
    {
        uint32_t id, n;
        uint64_t off;
        uint8_t rh[60];
    } q[64];
    uint32_t head = 0, n_out = 0, depth = opt_depth > 64 ? 64 : opt_depth;
    uint64_t next = 0, done = 0;
    int hooked = 0;
    double t0 = now_s();
    while (done < size) {
        while (n_out < depth && next < size) {
            uint8_t hdr[20];
            uint32_t n = size - next < opt_chunk ? (uint32_t)(size - next) : opt_chunk;
            uint32_t k = (head + n_out) % 64;
            int r;
            read_hdr(hdr, h, next, n);
            q[k].n = n;
            q[k].off = next;
            r = hc_start(&H, hdr, 20, buf + next, n, q[k].rh, sizeof(q[k].rh), &q[k].id);
            if (r < 0) {
                fprintf(stderr, "read: start at %llu: %d\n", (unsigned long long)next, r);
                return r;
            }
            next += n;
            n_out++;
        }
        {
            uint32_t rhl = 0;
            int r = hc_wait(&H, q[head].id, &rhl);
            if (r < 0) {
                fprintf(stderr, "read: request at %llu failed: %d after %.2f s\n",
                        (unsigned long long)q[head].off, r, now_s() - t0);
                /* collect the rest so no buffer stays posted */
                while (--n_out) {
                    head = (head + 1) % 64;
                    hc_wait(&H, q[head].id, &rhl);
                }
                *secs = now_s() - t0;
                return r;
            }
            if (rhl < 8 || q[head].rh[0] != MSG_RESULT_REPLY || (int32_t)get32(q[head].rh + 4) != (int32_t)r ||
                (uint32_t)r != q[head].n) {
                fprintf(stderr, "read: bad reply at %llu: len %d type 0x%02x result %d\n",
                        (unsigned long long)q[head].off, r, q[head].rh[0], (int32_t)get32(q[head].rh + 4));
                return -2000;
            }
            done += (uint32_t)r;
            head = (head + 1) % 64;
            n_out--;
        }
        if (!hooked && done >= opt_hook_at && opt_hook_cmd) {
            hooked = 1;
            printf("hook at %llu bytes (%.2f s): %s\n", (unsigned long long)done, now_s() - t0, opt_hook_cmd);
            fflush(stdout);
            if (system(opt_hook_cmd) != 0)
                fprintf(stderr, "hook command failed\n");
        }
    }
    *secs = now_s() - t0;
    return (int64_t)done;
}

static int cmd_read(const char *path, const char *out)
{
    uint64_t size = 0;
    int32_t h = do_open(path, F_RDONLY, &size);
    uint8_t *buf;
    int64_t got;
    double secs = 0;
    FILE *f;
    if (h < 0) {
        fprintf(stderr, "open %s: %d\n", path, h);
        return 1;
    }
    buf = malloc(size ? size : 1);
    got = read_all(h, buf, size, &secs);
    print_stats("read");
    if (got < 0) {
        if (opt_expect_lost && got == CONN_ESESSION) {
            int32_t h2;
            printf("read: failed with session loss (CONN_ESESSION) after %.2f s, as expected\n", secs);
            /* The old handle is gone. A fresh open must work in the new session. */
            h2 = do_open(path, F_RDONLY, &size);
            printf("reopen after loss: handle %d\n", h2);
            return h2 >= 0 ? 0 : 1;
        }
        fprintf(stderr, "read failed: %lld\n", (long long)got);
        return 1;
    }
    if (opt_expect_lost) {
        fprintf(stderr, "read completed but session loss was expected\n");
        return 1;
    }
    printf("read: %llu bytes in %.3f s = %.3f MB/s (%.3f MiB/s), depth %u chunk %u\n",
           (unsigned long long)got, secs, got / secs / 1e6, got / secs / 1048576.0, opt_depth, opt_chunk);
    do_close(h);
    f = fopen(out, "wb");
    if (!f || fwrite(buf, 1, size, f) != size) {
        fprintf(stderr, "write %s failed\n", out);
        return 1;
    }
    fclose(f);
    free(buf);
    return 0;
}

/* Write total bytes in <= 64 KiB WRITEs (hook after --hook-at bytes),
 * reopen, read back, compare. Prints the WRITE count for the server's
 * writes_applied check. */
static int cmd_write(const char *path, uint32_t total)
{
    const uint32_t CHUNK = opt_chunk && opt_chunk <= 65536 ? opt_chunk : 65536; /* --chunk */
    uint8_t *src = malloc(total), *back = malloc(total);
    uint32_t i, seed = (uint32_t)time(NULL) * 2654435761u, writes = 0;
    uint64_t size = 0;
    int32_t h;
    int64_t got;
    double secs, t0;
    int hooked = 0;
    for (i = 0; i < total; i++) {
        seed = seed * 1103515245u + 12345u;
        src[i] = (uint8_t)(seed >> 16);
    }
    h = do_open(path, F_RDWR | F_CREATE | F_TRUNC, NULL);
    if (h < 0) {
        fprintf(stderr, "open for write: %d\n", h);
        return 1;
    }
    t0 = now_s();
    for (i = 0; i < total; i += CHUNK) {
        uint8_t hdr[20] = {0}, rh[60];
        uint32_t rhl = 0, n = total - i < CHUNK ? total - i : CHUNK;
        int r;
        hdr[0] = MSG_WRITE_REQ;
        put32(hdr + 4, (uint32_t)h);
        put32(hdr + 8, n);
        put32(hdr + 12, i);
        r = hc_call(&H, hdr, 20, src + i, n, NULL, 0, rh, sizeof(rh), 1, &rhl);
        if (r < 0 || rhl < 8 || rh[0] != MSG_WRITE_DONE || (int32_t)get32(rh + 4) != (int32_t)n) {
            fprintf(stderr, "write at %u: r=%d type 0x%02x result %d\n", i, r, rh[0], (int32_t)get32(rh + 4));
            return 1;
        }
        writes++;
        if (!hooked && opt_hook_cmd && i + n >= opt_hook_at) {
            hooked = 1;
            printf("hook at %u bytes written (%.2f s): %s\n", i + n, now_s() - t0, opt_hook_cmd);
            fflush(stdout);
            if (system(opt_hook_cmd) != 0)
                fprintf(stderr, "hook command failed\n");
        }
    }
    printf("write: %u bytes in %u WRITEs (<= %u B) ok, %.3f s\n", total, writes, CHUNK, now_s() - t0);
    printf("writes=%u\n", writes);
    if (do_close(h) != 0) {
        fprintf(stderr, "close failed\n");
        return 1;
    }
    h = do_open(path, F_RDONLY, &size);
    if (h < 0 || size != total) {
        fprintf(stderr, "reopen: handle %d size %llu\n", h, (unsigned long long)size);
        return 1;
    }
    opt_hook_cmd = NULL;
    got = read_all(h, back, total, &secs);
    do_close(h);
    print_stats("write");
    if (got != (int64_t)total || memcmp(src, back, total) != 0) {
        fprintf(stderr, "read back mismatch (got %lld)\n", (long long)got);
        return 1;
    }
    printf("write: read back %u bytes, identical\n", total);
    free(src);
    free(back);
    return 0;
}

/* What the IOP tick sends, unicast to the server over loopback. Datagram 1:
 * an event line plus the NSTAT line (one datagram, two terminated lines, two
 * spaces of udptty padding in front). Datagram 2, 300 ms later: a second NSTAT with
 * different values. Datagram 3 right after it (< 100 ms): dropped by the
 * server's rate limit. Datagram 4, 300 ms later: a truncated line (no
 * terminator), counted as unterminated. */
static int cmd_nstat(uint16_t port)
{
    struct sockaddr_in to;
    nstat_t ns;
    char buf[640];
    int fd = socket(AF_INET, SOCK_DGRAM, 0), off, n;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(port);
    to.sin_addr.s_addr = htonl(0x7F000001);
    memset(&ns, 0, sizeof(ns));
    ns.up_s = 5; ns.rd = 10; ns.rd_kb = 640; ns.hit = 6; ns.miss = 3; ns.pf = 12; ns.retx = 4;
    ns.sack = 2; ns.to = 1; ns.reconn = 0; ns.srtt_ms = 38; ns.stallmax_ms = 250;
    ns.ring_kb = 512; ns.ringsz_kb = 768; ns.mem_kb = 812; ns.pl = 1408;
    ns.whit = 1; ns.rthru = 2; ns.phit = 1; ns.stall = 2; ns.stallfill = 75;
    buf[0] = buf[1] = ' ';
    off = 2;
    n = stats_format_event(buf + off, sizeof(buf) - off, "stall", 1, 0);
    off += n;
    n = stats_format(buf + off, sizeof(buf) - off, &ns);
    if (fd < 0 || n <= 0)
        return 1;
    off += n;
    sendto(fd, buf, off, 0, (struct sockaddr *)&to, sizeof(to));
    printf("nstat: sent 1: %d bytes\n%s", off, buf);
    usleep(300000);
    ns.up_s = 10; ns.srtt_ms = 41;
    buf[0] = buf[1] = ' ';
    n = stats_format(buf + 2, sizeof(buf) - 2, &ns);
    sendto(fd, buf, 2 + n, 0, (struct sockaddr *)&to, sizeof(to));
    printf("nstat: sent 2: %d bytes\n", 2 + n);
    usleep(20000);
    sendto(fd, buf, 2 + n, 0, (struct sockaddr *)&to, sizeof(to));
    printf("nstat: sent 3 (inside the 100 ms gap)\n");
    usleep(300000);
    sendto(fd, buf, 2 + n - 9, 0, (struct sockaddr *)&to, sizeof(to)); /* cut mid line, no '\n' */
    printf("nstat: sent 4 (truncated)\n");
    usleep(300000);
    close(fd);
    return 0;
}

int main(int argc, char **argv)
{
    uint32_t ip = 0x7F000001;
    uint16_t port = 62976, hint = 0;
    int i;
    for (i = 1; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "--disc") && i + 1 < argc) {
            char host[64];
            unsigned p;
            struct in_addr a;
            if (sscanf(argv[++i], "%63[^:]:%u", host, &p) != 2 || !inet_aton(host, &a))
                return 2;
            ip = ntohl(a.s_addr);
            port = (uint16_t)p;
        } else if (!strcmp(argv[i], "--key") && i + 2 < argc) {
            /* --key <32 hex> <mac>: sign HELLOs (server started with -keys) */
            uint8_t key[NA_KEY_LEN], mac[6];
            unsigned m[6];
            int k;
            if (na_parse_key(argv[++i], key) != 0 ||
                sscanf(argv[++i], "%x:%x:%x:%x:%x:%x", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) != 6) {
                fprintf(stderr, "bad --key <32 hex> <mac>\n");
                return 2;
            }
            for (k = 0; k < 6; k++)
                mac[k] = (uint8_t)m[k];
            hc_set_auth(key, mac);
        } else if (!strcmp(argv[i], "--hint") && i + 1 < argc) {
            hint = (uint16_t)atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--depth") && i + 1 < argc) {
            opt_depth = (uint32_t)atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--chunk") && i + 1 < argc) {
            opt_chunk = (uint32_t)atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--hook-at") && i + 1 < argc) {
            opt_hook_at = strtoull(argv[++i], NULL, 0);
        } else if (!strcmp(argv[i], "--hook-cmd") && i + 1 < argc) {
            opt_hook_cmd = argv[++i];
        } else if (!strcmp(argv[i], "--connect-timeout") && i + 1 < argc) {
            opt_connect_ms = (uint32_t)strtoul(argv[++i], NULL, 0); /* 0 = no limit */
        } else if (!strcmp(argv[i], "--expect-lost")) {
            opt_expect_lost = 1;
        } else {
            fprintf(stderr, "unknown option %s\n", argv[i]);
            return 2;
        }
    }
    if (i >= argc)
        return 2;
    if (hc_open(&H, ip, port, hint, opt_connect_ms) != 0) {
        fprintf(stderr, "connect failed\n");
        return 1;
    }
    {
        conn_stats_t s;
        conn_get_stats(&H.c, &s);
        printf("connected: session %08x payload %u epoch %u\n", H.c.session_id, s.payload, s.epoch);
    }
    if (!strcmp(argv[i], "nstat") && i + 1 < argc)
        return cmd_nstat((uint16_t)atoi(argv[i + 1]));
    if (!strcmp(argv[i], "read") && i + 2 < argc)
        return cmd_read(argv[i + 1], argv[i + 2]);
    if (!strcmp(argv[i], "write") && i + 1 < argc)
        return cmd_write(argv[i + 1], i + 2 < argc ? (uint32_t)strtoul(argv[i + 2], NULL, 0) : 256 * 1024);
    return 2;
}
