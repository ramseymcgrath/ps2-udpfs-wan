/*
 * UDPFS Core - File System Protocol over UDPRDMA v2
 *
 * Each request and each reply is one v2 message (spec "UDPFS over v2"):
 * the fixed UDPFS struct in the app header, paths / file bytes / DREAD
 * names in the message data. Offset READ (20 B), BREAD and GETSTAT are
 * non-mutating and may pipeline. Everything else is mutating and goes
 * through udprdma_call's R13 serialization.
 */

#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <thbase.h>
#include <thsemap.h>
#include <mstack.h>
#include <stdio.h>
#ifdef FEATURE_UDPFS_IOMAN
#include <io_common.h>
#endif

#include "udpfs_core.h"
#include "udpfs_packet.h"
#include "udprdma.h"
#include "v2/netargs.h"
#include "v2/servers.h"
#include "main.h"

/*
 * How long to wait for the server.
 * udpfs_fhi is loaded in-game, again after every IOP reboot the game does.
 * Giving up there leaves the game with no disc, so it waits without limit and
 * rides out a WAN gap.
 * udpfs_bd (the udpbd alternative) loads with env LE and EE, so the same
 * binary also reloads in-game: no limit either.
 * udpfs_ioman only runs in the loader (env LE). The wait is bounded so Neutrino
 * can report a server that is down and return. 15 s rides out a short WAN
 * blip at launch.
 * The driver for PS1 games (iop/pops) starts right after the network adapter,
 * which can take a while to get a link, so it gets 30 s.
 */
#if defined(FEATURE_UDPFS_FHI) || defined(FEATURE_UDPFS_BD)
#define CONNECT_TIMEOUT_MS 0 /* no limit */
#elif defined(FEATURE_UDPFS_POPS)
#define CONNECT_TIMEOUT_MS 30000
#else
#define CONNECT_TIMEOUT_MS 15000
#endif
#define MAX_WRITE_MSG      (64 * 1024) /* spec: writes of <= 64 KiB recommended */

static udprdma_socket_t *g_socket = NULL;
static uint16_t g_payload_hint = 0; /* mtu= module arg (0 = probe) */
#ifdef FEATURE_UDPFS_IOMAN
static int g_buf_sema = -1; /* see _buf_lock */
#endif

/*
 * Request helpers.
 * hdr/data go out as one message. The reply's app header lands in rhdr and
 * its data in rbuf. Returns the reply data length, or a negative errno
 * (-EIO for transport errors and session loss).
 */
static int _call(const void *hdr, uint32_t hdr_len, const void *data, uint32_t data_len,
                 void *rbuf, uint32_t rbuf_len, void *rhdr, uint32_t rhdr_len, int mutating,
                 uint32_t *got_hdr)
{
    uint32_t gh = 0;
    int r = udprdma_call(g_socket, hdr, hdr_len, data, data_len, rbuf, rbuf_len, rhdr, rhdr_len,
                         mutating ? UDPRDMA_F_MUTATING : 0, &gh);
    if (got_hdr)
        *got_hdr = gh;
    if (r < 0) {
        M_DEBUG("udpfs: request 0x%02x failed: %d\n", ((const uint8_t *)hdr)[0], r);
        return -EIO;
    }
    return r;
}

/*
 * Handles. Server handles are server-wide (R11). After a session loss
 * (R14b) every handle of the old session is invalid, and a restarted server
 * gives out the same numbers again. So IOMAN's handles are indexes into
 * g_handles, which has the server's handle, its session generation and the
 * file position used for offset READ/WRITE. Handles opened elsewhere (the EE
 * loader, for FHI) are valid for the first confirmed session.
 */
#ifdef FEATURE_UDPFS_IOMAN
#define MAX_TRACKED 16
#ifdef FEATURE_UDPFS_POPS
/* PS1 games keep their memory card open, and can't open it again or repeat
 * a request. The server has every write it answered on its disk. */
#define REOPEN_WRITABLE 1
#define REOPEN_TRIES    4
#else
#define REOPEN_WRITABLE 0
#define REOPEN_TRIES    1
#endif
typedef struct
{
    int32_t server; /* the server's handle */
    uint32_t gen;
    int64_t pos;
    uint64_t size;
    uint8_t read_only;
    uint8_t reopen; /* access mode for _reopen, 0 = not reopened */
    uint8_t used;
    char path[UDPFS_MAX_PATH]; /* for _reopen */
} tracked_t;
static tracked_t g_handles[MAX_TRACKED];

/* NHDDL keeps nested directories open as it recurses. Past four, DREAD
 * returns one entry at a time. */
#define DREAD_PAGE_SLOTS 4
#define DREAD_PAGE_BYTES 4096
typedef struct
{
    uint8_t data[DREAD_PAGE_BYTES] __attribute__((aligned(4)));
    int32_t handle;
    uint32_t gen;
    uint32_t next;
    uint8_t used;
    uint8_t count;
    uint8_t eof;
} dread_page_t;
static dread_page_t g_dread_pages[DREAD_PAGE_SLOTS];

static tracked_t *_track_find(int32_t h)
{
    return h >= 0 && h < MAX_TRACKED && g_handles[h].used ? &g_handles[h] : NULL;
}

static int _handle_ok(int32_t h)
{
    tracked_t *t = _track_find(h);
    return t != NULL && t->gen == udprdma_session_gen(g_socket);
}
#else
static uint32_t g_handle_gen;

/* A fresh session resumes with resumed=0 until the server accepts a request.
 * BREAD on handle -1 gets EBADF without touching a file. Lose only this
 * probe if the first request never reaches the server. */
static void confirm_session(void)
{
    const udpfs_msg_bread_req_t req = {.msg_type = UDPFS_MSG_BREAD_REQ, .handle = -1};
    udpfs_msg_result_reply_t reply;
    uint32_t id, len;
    int r;

    for (;;) {
        if (udprdma_post_recv_wait(g_socket, &id, NULL, 0, &reply, sizeof(reply), 10000) == UDPRDMA_OK) {
            if (udprdma_send_msg(g_socket, id, &req, sizeof(req), NULL, 0, 0) != UDPRDMA_OK) {
                udprdma_cancel_recv(g_socket, id);
            } else {
                while ((r = udprdma_wait_recv(g_socket, id, 10000, &len)) == UDPRDMA_ERR_TIMEOUT)
                    printf("UDPFS: waiting for session confirmation\n");
                if (r == 0 && len == sizeof(reply) && reply.msg_type == UDPFS_MSG_RESULT_REPLY &&
                    reply.result == -EBADF) {
                    g_handle_gen = udprdma_session_gen(g_socket);
                    return;
                }
            }
        }
        printf("UDPFS: retrying session confirmation\n");
        DelayThread(300000);
    }
}

static int _handle_ok(int32_t h)
{
    return h >= 0 && udprdma_session_gen(g_socket) == g_handle_gen;
}
#endif

/*
 * Core UDPFS initialization: module arguments, then the socket and the v2
 * HELLO / payload probe
 */
void udpfs_core_set_payload_hint(uint16_t hint)
{
    g_payload_hint = hint;
}

/* Module arguments occupy at most 252 bytes, including "server=" and NUL. */
static char g_servers[252 - 7];
static udpfs_servers_report_t g_server_report;
static uint8_t g_key[NA_KEY_LEN], g_have_key; /* key= module arg */

void udpfs_core_parse_args(int argc, char *argv[])
{
    int i;
    for (i = 1; i < argc; i++) {
        const char *v;
        if (na_arg_is(argv[i], "server=", &v)) {
            unsigned int n;
            for (n = 0; n < sizeof(g_servers) - 1 && v[n]; n++)
                g_servers[n] = v[n];
            g_servers[n] = 0;
        } else if (na_arg_is(argv[i], "key=", &v)) {
            g_have_key = na_parse_key(v, g_key) == 0;
            if (!g_have_key) /* the key itself is never printed */
                printf("UDPFS: bad key= (want %d hex digits), not signing\n", 2 * NA_KEY_LEN);
        }
    }
}

static int resolve_server(void *ctx, const char *name, int retry, uint32_t *ip)
{
    int r;
    (void)ctx;
#ifdef FEATURE_UDPFS_POPS
    retry = 0; /* it has no resolver */
#endif
    printf("UDPFS: looking up %s\n", name);
    while ((r = ms_dns_resolve(name, ip)) != 0) {
        if (!retry)
            return r;
        DelayThread(1000 * 1000);
    }
    return 0;
}

static int connect_server(void *ctx, uint32_t ip, uint16_t port, uint32_t timeout_ms)
{
    udprdma_socket_t *socket = ctx;
    udprdma_config(socket, ip, port, g_have_key ? g_key : NULL);
    return udprdma_connect(socket, g_payload_hint, timeout_ms);
}

#ifdef FEATURE_UDPFS_IOMAN
const udpfs_servers_report_t *udpfs_core_server_report(void)
{
    return &g_server_report;
}

int udpfs_core_has_socket(void)
{
    return g_socket != NULL;
}
#endif

int udpfs_core_init(void)
{
    int ret;
    unsigned int i;

    M_DEBUG("UDPFS: initializing core (UDPRDMA v2)\n");
#ifdef FEATURE_UDPFS_IOMAN
    {
        iop_sema_t sem;
        sem.attr = 0;
        sem.option = 0;
        sem.initial = 1;
        sem.max = 1;
        g_buf_sema = CreateSema(&sem);
        if (g_buf_sema < 0) {
            /* Keep running unguarded (concurrent path ops could then
             * overwrite a pending request's path), but make it visible. */
            printf("UDPFS: CreateSema for the path buffers failed (%d); path ops unguarded\n", g_buf_sema);
        }
    }
#endif
    g_socket = udprdma_create(UDPFS_PORT);
    if (g_socket == NULL)
        printf("UDPFS: failed to create socket\n");

    ret = udpfs_try_servers(g_servers, CONNECT_TIMEOUT_MS, resolve_server,
                            connect_server, g_socket, &g_server_report);
    for (i = 0; i < g_server_report.count; i++) {
        const udpfs_server_entry_t *entry = &g_server_report.entries[i];
        const char *reason = udpfs_server_reason(entry->result);
        if (entry->result == UDPFS_SERVER_ANSWERED)
            printf("UDPFS: using %s\n", entry->text);
        else if (entry->result == UDPFS_SERVER_LOOKUP_FAILED)
            printf("UDPFS: %s: %s (%d)\n", entry->text, reason, (int)entry->detail);
        else if (reason)
            printf("UDPFS: %s: %s\n", entry->text, reason);
    }
    if (g_server_report.ignored)
        printf("UDPFS: ignoring %u extra server entries\n", (unsigned)g_server_report.ignored);

    if (ret == 1) {
        if (g_server_report.count)
            printf("UDPFS: no valid server entries, finding the server by broadcast\n");
        ret = connect_server(g_socket, 0, 0, CONNECT_TIMEOUT_MS);
        g_server_report.broadcast_result = ret == UDPRDMA_OK ? UDPFS_SERVER_ANSWERED : UDPFS_SERVER_NO_ANSWER;
    }
    if (ret != UDPRDMA_OK) {
        printf("UDPFS: no server answered\n");
        udprdma_destroy(g_socket);
        g_socket = NULL;
        return -1;
    }
#if defined(FEATURE_UDPFS_FHI) || defined(FEATURE_UDPFS_BD)
    confirm_session();
#endif
    M_DEBUG("UDPFS: connected to %d.%d.%d.%d, payload %d\n",
        (udprdma_get_peer_ip(g_socket) >> 24) & 0xFF,
        (udprdma_get_peer_ip(g_socket) >> 16) & 0xFF,
        (udprdma_get_peer_ip(g_socket) >>  8) & 0xFF,
        (udprdma_get_peer_ip(g_socket) >>  0) & 0xFF,
        udprdma_get_payload(g_socket));
    return 0;
}

void udpfs_core_get_rtt(uint32_t *srtt_ms, uint32_t *retx)
{
    udprdma_get_rtt(g_socket, srtt_ms, retx);
}

#if defined(FEATURE_UDPFS_BD) || defined(FEATURE_UDPFS_IOMAN) /* not used by FHI */
void udpfs_core_exit(void)
{
    if (g_socket != NULL) {
        udprdma_destroy(g_socket);
        g_socket = NULL;
    }
}

int udpfs_core_is_connected(void)
{
    return udprdma_is_connected(g_socket);
}
#endif

/*
 * File system operations (IOMAN only)
 */
#ifdef FEATURE_UDPFS_IOMAN

/* The request path (OPEN, GETSTAT, MKDIR/REMOVE/RMDIR) or the reply name
 * (DREAD without a page). One buffer is enough, as every user holds _buf_lock
 * from request to reply. */
static uint8_t g_path_buf[UDPFS_MAX_PATH + 4] __attribute__((aligned(4)));
/* Guards the path buffer and directory pages from request to reply.
 * The transport uses request data in place, including on re-issue.
 * A stalled request can hold this lock until the connection resumes.
 * READ and WRITE do not take it. */
static void _buf_lock(void)
{
    if (g_buf_sema >= 0)
        WaitSema(g_buf_sema);
}

static void _buf_unlock(void)
{
    if (g_buf_sema >= 0)
        SignalSema(g_buf_sema);
}

/* Copy path (leading slashes stripped) into g_path_buf, NUL-padded to 4. */
static int _path_data(const char *path, uint32_t *len)
{
    uint32_t n;
    while (path[0] == '/' || path[0] == '\\')
        path++;
    n = strlen(path) + 1;
    if (n > UDPFS_MAX_PATH)
        return -ENAMETOOLONG;
    memcpy(g_path_buf, path, n);
    memset(g_path_buf + n, 0, ((n + 3) & ~3u) - n);
    *len = (n + 3) & ~3u;
    return 0;
}

static int _path_op(uint8_t msg_type, const char *path, uint16_t mode)
{
    udpfs_msg_path_req_t req;
    udpfs_msg_result_reply_t reply;
    uint32_t plen, gh;
    int ret;

    if (!udprdma_is_connected(g_socket))
        return g_socket ? -EIO : -ENODEV;
    _buf_lock();
    if ((ret = _path_data(path, &plen)) < 0) {
        _buf_unlock();
        return ret;
    }
    req.msg_type = msg_type;
    req.reserved = 0;
    req.mode = mode;
    ret = _call(&req, sizeof(req), g_path_buf, plen, NULL, 0, &reply, sizeof(reply), 1, &gh);
    _buf_unlock();
    if (ret < 0)
        return ret;
    if (gh < sizeof(reply) || reply.msg_type != UDPFS_MSG_RESULT_REPLY)
        return -EIO;
    return reply.result;
}

/* OPEN: the server's handle and the size. The caller holds _buf_lock. */
static int _open_req(const char *path, int flags, int mode, int is_dir, int32_t *server, uint64_t *size)
{
    udpfs_msg_open_req_t req;
    uint8_t rbuf[60] __attribute__((aligned(4)));
    udpfs_msg_open_reply_t *reply = (udpfs_msg_open_reply_t *)rbuf;
    uint32_t plen, gh;
    int ret;

    if ((ret = _path_data(path, &plen)) < 0)
        return ret;
    req.msg_type = UDPFS_MSG_OPEN_REQ;
    req.is_dir = is_dir ? 1 : 0;
    req.flags = flags;
    req.mode = mode;
    ret = _call(&req, sizeof(req), g_path_buf, plen, NULL, 0, rbuf, sizeof(rbuf), 1, &gh);
    if (ret < 0)
        return ret;
    if (gh < 20 || reply->msg_type != UDPFS_MSG_OPEN_REPLY)
        return -EIO;
    if (reply->handle < 0)
        return reply->handle;
    *server = reply->handle;
    *size = ((uint64_t)reply->hisize << 32) | reply->size;
    return 0;
}

static void _close_req(int32_t server)
{
    udpfs_msg_close_req_t req;
    udpfs_msg_close_reply_t reply;

    req.msg_type = UDPFS_MSG_CLOSE_REQ;
    req.reserved[0] = req.reserved[1] = req.reserved[2] = 0;
    req.handle = server;
    _call(&req, sizeof(req), NULL, 0, NULL, 0, &reply, sizeof(reply), 1, NULL);
}

/* Open t's file again in the current session. The position stays. A file of
 * another size is not the one that was open, unless we were writing to it. */
static int _reopen(tracked_t *t)
{
    uint32_t gen;
    uint64_t size;
    int32_t server;
    int ret = 0, tries = REOPEN_TRIES;

    _buf_lock();
    while (t->gen != (gen = udprdma_session_gen(g_socket)) && tries-- > 0) { /* else another thread did it */
        ret = _open_req(t->path, t->reopen, 0, 0, &server, &size);
        if (ret == 0 && t->read_only && size != t->size) {
            _close_req(server);
            ret = -EIO;
        }
        if (ret == 0) {
            t->server = server;
            t->gen = gen;
        }
        printf("UDPFS: session lost, reopening %s: %d\n", t->path, ret);
        if (gen == udprdma_session_gen(g_socket))
            break; /* the session wasn't lost again */
    }
    _buf_unlock();
    return ret;
}

/* The tracked handle, usable in the current session. Without REOPEN_WRITABLE,
 * files open for writing are not reopened: the server may have lost what was
 * written to them. */
static int _handle_get(int32_t h, tracked_t **t)
{
    *t = _track_find(h);
    if (_handle_ok(h))
        return 0;
    return *t != NULL && (*t)->reopen ? _reopen(*t) : -EBADF;
}

/* After a failed request: whether the session was lost and the handle is
 * usable again, to repeat the request. */
static int _recovered(int32_t h, tracked_t **t, int *tries)
{
    return (*tries)-- > 0 && !_handle_ok(h) && _handle_get(h, t) == 0;
}

int udpfs_core_open(const char *path, int flags, int mode, int is_dir, int32_t *handle_out)
{
    tracked_t *t;
    uint32_t gen;
    int32_t h;
    int ret;

    M_DEBUG("udpfs_core_open(%s, is_dir=%d)\n", path, is_dir);
    if (!udprdma_is_connected(g_socket))
        return g_socket ? -EIO : -ENODEV;
    _buf_lock();
    for (h = 0; h < MAX_TRACKED && g_handles[h].used; h++)
        ;
    if (h == MAX_TRACKED) {
        ret = -EMFILE;
        goto out;
    }
    t = &g_handles[h];
    gen = udprdma_session_gen(g_socket);
    ret = _open_req(path, flags, mode, is_dir, &t->server, &t->size);
    if (ret < 0)
        goto out;
    t->gen = gen;
    t->pos = flags & 0x0100 ? (int64_t)t->size : 0; /* O_APPEND: offset writes start at the end */
    /* The write bit is set for both FIO_O_WRONLY and FIO_O_RDWR. */
    t->read_only = !is_dir && !(flags & FIO_O_WRONLY);
    t->reopen = t->read_only ? FIO_O_RDONLY : REOPEN_WRITABLE && !is_dir ? flags & FIO_O_RDWR : 0;
    memcpy(t->path, g_path_buf, sizeof(t->path));
    t->used = 1;
    *handle_out = h;
out:
    _buf_unlock();
    return ret;
}

int udpfs_core_close(int32_t handle)
{
    tracked_t *t = _track_find(handle);
    int ok = _handle_ok(handle);
    int32_t server = ok ? t->server : -1;
    unsigned int i;

    _buf_lock();
    for (i = 0; i < DREAD_PAGE_SLOTS; i++)
        if (g_dread_pages[i].used && g_dread_pages[i].handle == handle)
            g_dread_pages[i].used = 0;
    _buf_unlock();

    if (t != NULL)
        t->used = 0;
    if (!udprdma_is_connected(g_socket))
        return g_socket ? -EIO : -ENODEV;
    if (!ok)
        return -EBADF;
    _close_req(server);
    return 0;
}

int32_t udpfs_core_server_handle(int32_t handle)
{
    tracked_t *t;
    int ret = _handle_get(handle, &t);
    return ret < 0 ? ret : t->server;
}

/* Offset READ at the tracked position (64 KiB per request, sequential). */
int udpfs_core_read(int32_t handle, void *buffer, int size)
{
    tracked_t *t;
    int total = 0, tries = REOPEN_TRIES, err;

    if (!udprdma_is_connected(g_socket))
        return g_socket ? -EIO : -ENODEV;
    if ((err = _handle_get(handle, &t)) < 0)
        return err;
    while (size > 0) {
        udpfs_msg_rw_req_v2_t req;
        udpfs_msg_result_reply_t res;
        uint32_t gh;
        int chunk = size > UDPFS_MAX_READ ? UDPFS_MAX_READ : size, ret;

        req.msg_type = UDPFS_MSG_READ_REQ;
        req.reserved[0] = req.reserved[1] = req.reserved[2] = 0;
        req.handle = t->server;
        req.size = chunk;
        req.offset_lo = (uint32_t)t->pos;
        req.offset_hi = (uint32_t)((uint64_t)t->pos >> 32);
        ret = _call(&req, sizeof(req), NULL, 0, buffer, chunk, &res, sizeof(res), 0, &gh);
        if (ret < 0 && _recovered(handle, &t, &tries))
            continue;
        if (ret < 0 || gh < sizeof(res) || res.msg_type != UDPFS_MSG_RESULT_REPLY)
            return total > 0 ? total : -EIO;
        if (res.result < 0)
            return total > 0 ? total : res.result;
        if (res.result > chunk || res.result != ret)
            return -EIO;
        if (res.result == 0)
            break;
        t->pos += res.result;
        total += res.result;
        buffer = (uint8_t *)buffer + res.result;
        size -= res.result;
        if (res.result < chunk)
            break; /* short read = EOF */
    }
    return total;
}

/* Offset WRITEs at the tracked position, split into <= 64 KiB messages. */
int udpfs_core_write(int32_t handle, const void *buffer, int size)
{
    tracked_t *t;
    int total = 0, tries = REOPEN_TRIES, err;

    if (!udprdma_is_connected(g_socket))
        return g_socket ? -EIO : -ENODEV;
    if ((err = _handle_get(handle, &t)) < 0)
        return err;
    while (size > 0) {
        udpfs_msg_rw_req_v2_t req;
        udpfs_msg_write_done_t done;
        uint32_t gh;
        int chunk = size > MAX_WRITE_MSG ? MAX_WRITE_MSG : size, ret;

        req.msg_type = UDPFS_MSG_WRITE_REQ;
        req.reserved[0] = req.reserved[1] = req.reserved[2] = 0;
        req.handle = t->server;
        req.size = chunk;
        req.offset_lo = (uint32_t)t->pos;
        req.offset_hi = (uint32_t)((uint64_t)t->pos >> 32);
        ret = _call(&req, sizeof(req), buffer, chunk, NULL, 0, &done, sizeof(done), 1, &gh);
        if (ret < 0 && _recovered(handle, &t, &tries))
            continue; /* the same bytes at the same offset */
        if (ret < 0 || gh < sizeof(done) || done.msg_type != UDPFS_MSG_WRITE_DONE)
            return total > 0 ? total : -EIO;
        if (done.result < 0)
            return total > 0 ? total : done.result;
        if (done.result > chunk)
            return -EIO;
        t->pos += done.result;
        total += done.result;
        if (done.result < chunk)
            break;
        buffer = (const uint8_t *)buffer + chunk;
        size -= chunk;
    }
    return total;
}

/* Offset I/O keeps the position locally. SEEK_END on a handle that is not
 * read-only asks the server for the current size. */
int64_t udpfs_core_lseek(int32_t handle, int64_t offset, int whence)
{
    udpfs_msg_lseek_req_t req;
    udpfs_msg_lseek_reply_t reply;
    tracked_t *t;
    int64_t pos;
    uint32_t gh;
    int ret, tries = REOPEN_TRIES;

    if (!udprdma_is_connected(g_socket))
        return g_socket ? -EIO : -ENODEV;
    if ((ret = _handle_get(handle, &t)) < 0)
        return ret;
    if (whence == SEEK_SET || whence == SEEK_CUR || (whence == SEEK_END && t->read_only)) {
        int64_t base = whence == SEEK_CUR ? t->pos : 0;
        if (whence == SEEK_END) {
            if (t->size > INT64_MAX)
                return -EOVERFLOW;
            base = (int64_t)t->size;
        }
        if (offset > INT64_MAX - base)
            return -EOVERFLOW;
        if (offset < -base)
            return -EINVAL;
        pos = base + offset;
        t->pos = pos;
        return pos;
    }
    req.msg_type = UDPFS_MSG_LSEEK_REQ;
    req.whence = whence;
    req.reserved = 0;
    req.offset_lo = (int32_t)(offset & 0xFFFFFFFF);
    req.offset_hi = (int32_t)(offset >> 32);
    do {
        req.handle = t->server;
        ret = _call(&req, sizeof(req), NULL, 0, NULL, 0, &reply, sizeof(reply), 1, &gh);
    } while (ret < 0 && _recovered(handle, &t, &tries));
    if (ret < 0)
        return ret;
    if (gh < sizeof(reply) || reply.msg_type != UDPFS_MSG_LSEEK_REPLY)
        return -EIO;
    if (reply.position_lo < 0 && reply.position_hi == -1)
        return reply.position_lo;
    pos = ((int64_t)(uint32_t)reply.position_hi << 32) | (uint32_t)reply.position_lo;
    t->pos = pos;
    return pos;
}

/* Find the handle's page or a slot that can be reused. */
static dread_page_t *_dread_slot(int32_t handle, uint32_t gen)
{
    dread_page_t *free_slot = NULL;
    unsigned int i;

    for (i = 0; i < DREAD_PAGE_SLOTS; i++) {
        dread_page_t *page = &g_dread_pages[i];
        if (!page->used || page->gen != gen) {
            if (free_slot == NULL)
                free_slot = page;
        } else if (page->handle == handle) {
            return page;
        }
    }
    if (free_slot != NULL) {
        free_slot->used = 0;
        free_slot->handle = handle;
        free_slot->gen = gen;
    }
    return free_slot;
}

static uint32_t _dread_entry_size(uint16_t name_len)
{
    return sizeof(udpfs_dread_entry_t) + ((name_len + 4u) & ~3u);
}

/* Check the entire page before exposing any of its entries. */
static int _dread_page_valid(const dread_page_t *page, int count, uint32_t len)
{
    uint32_t offset = 0;
    int i;

    if (count > UDPFS_DREAD_PAGE_MAX || len > sizeof(page->data))
        return 0;
    for (i = 0; i < count; i++) {
        udpfs_dread_entry_t entry;
        const uint8_t *name;
        uint32_t size;

        if (len - offset < sizeof(entry))
            return 0;
        memcpy(&entry, page->data + offset, sizeof(entry));
        name = page->data + offset + sizeof(entry);
        size = _dread_entry_size(entry.name_len);
        if (size > len - offset || entry.reserved != 0 || entry.name_len == 0 ||
            name[entry.name_len] != 0 || strlen((const char *)name) != entry.name_len)
            return 0;
        offset += size;
    }
    return offset == len;
}

int udpfs_core_dread(int32_t handle, iox_stat_t *stat, char *name, int name_max)
{
    udpfs_msg_dread_req_t req;
    udpfs_msg_dread_reply_t reply;
    udpfs_dread_entry_t entry;
    dread_page_t *page;
    const uint8_t *entry_name;
    uint8_t *buf;
    uint32_t gh, gen, buf_size;
    int ret, n;

    _buf_lock();
    if (!udprdma_is_connected(g_socket)) {
        ret = g_socket ? -EIO : -ENODEV;
        goto out;
    }
    gen = udprdma_session_gen(g_socket);
    if (!_handle_ok(handle)) {
        ret = -EBADF;
        goto out;
    }
    page = _dread_slot(handle, gen);
    if (page != NULL && page->used) {
        if (page->count > 0)
            goto cached;
        if (page->eof) {
            ret = 0;
            goto out;
        }
    }
    if (page != NULL)
        page->used = 0;

    req.msg_type = UDPFS_MSG_DREAD_REQ;
    req.flags = page != NULL ? UDPFS_DREAD_F_PAGE : 0;
    req.reserved = 0;
    req.handle = _track_find(handle)->server;
    req.max_data = page != NULL ? sizeof(page->data) : 0;
    buf = page != NULL ? page->data : g_path_buf;
    buf_size = page != NULL ? req.max_data : sizeof(g_path_buf);
    ret = _call(&req, page != NULL ? sizeof(req) : offsetof(udpfs_msg_dread_req_t, max_data),
                NULL, 0, buf, buf_size, &reply, sizeof(reply), 1, &gh);
    if (ret < 0)
        goto out;
    if ((uint32_t)ret > buf_size || gh != sizeof(reply) || reply.msg_type != UDPFS_MSG_DREAD_REPLY) {
        ret = -EIO;
        goto out;
    }
    if (reply.flags == 0) {
        if (reply.result <= 0) {
            ret = reply.result;
            goto out;
        }
        entry.name_len = reply.name_len;
        memcpy((uint8_t *)&entry + offsetof(udpfs_dread_entry_t, mode),
               (const uint8_t *)&reply + offsetof(udpfs_msg_dread_reply_t, mode),
               sizeof(entry) - offsetof(udpfs_dread_entry_t, mode));
        entry_name = buf;
        n = entry.name_len < ret ? entry.name_len : ret;
        goto output;
    }
    if (page == NULL || !(reply.flags & UDPFS_DREAD_F_PAGE) ||
        (reply.flags & ~(UDPFS_DREAD_F_PAGE | UDPFS_DREAD_F_EOF)) ||
        reply.name_len != 0 || !_dread_page_valid(page, reply.result, ret)) {
        ret = -EIO;
        goto out;
    }
    ret = reply.result;
    if (ret < 0)
        goto out;
    page->used = 1;
    page->next = 0;
    page->count = ret;
    page->eof = ret == 0 || (reply.flags & UDPFS_DREAD_F_EOF);
    if (ret == 0)
        goto out;

cached:
    memcpy(&entry, page->data + page->next, sizeof(entry));
    entry_name = page->data + page->next + sizeof(entry);
    page->next += _dread_entry_size(entry.name_len);
    page->count--;
    n = entry.name_len;

output:
    memset(stat, 0, sizeof(iox_stat_t));
    stat->mode = entry.mode;
    stat->attr = entry.attr;
    stat->size = entry.size;
    stat->hisize = entry.hisize;
    memcpy(stat->ctime, entry.ctime, 8);
    memcpy(stat->atime, entry.atime, 8);
    memcpy(stat->mtime, entry.mtime, 8);
    if (n > 0 && n < name_max) {
        memcpy(name, entry_name, n);
        name[n] = '\0';
    } else if (name_max > 0) {
        name[0] = '\0';
    }
    ret = 1;
out:
    _buf_unlock();
    return ret;
}

int udpfs_core_getstat(const char *path, iox_stat_t *stat)
{
    udpfs_msg_getstat_req_t req;
    udpfs_msg_getstat_reply_t reply;
    uint32_t plen, gh;
    int ret;

    if (!udprdma_is_connected(g_socket))
        return g_socket ? -EIO : -ENODEV;
    _buf_lock();
    if ((ret = _path_data(path, &plen)) < 0) {
        _buf_unlock();
        return ret;
    }
    req.msg_type = UDPFS_MSG_GETSTAT_REQ;
    req.reserved[0] = req.reserved[1] = req.reserved[2] = 0;
    ret = _call(&req, sizeof(req), g_path_buf, plen, NULL, 0, &reply, sizeof(reply), 0, &gh);
    _buf_unlock();
    if (ret < 0)
        return ret;
    if (gh < sizeof(reply) || reply.msg_type != UDPFS_MSG_GETSTAT_REPLY)
        return -EIO;
    if (reply.result < 0)
        return reply.result;
    memset(stat, 0, sizeof(iox_stat_t));
    stat->mode = reply.mode;
    stat->attr = reply.attr;
    stat->size = reply.size;
    stat->hisize = reply.hisize;
    memcpy(stat->ctime, reply.ctime, 8);
    memcpy(stat->atime, reply.atime, 8);
    memcpy(stat->mtime, reply.mtime, 8);
    return 0;
}

int udpfs_core_mkdir(const char *path, int mode)
{
    return _path_op(UDPFS_MSG_MKDIR_REQ, path, mode);
}

int udpfs_core_remove(const char *path)
{
    return _path_op(UDPFS_MSG_REMOVE_REQ, path, 0);
}

int udpfs_core_rmdir(const char *path)
{
    return _path_op(UDPFS_MSG_RMDIR_REQ, path, 0);
}

#endif /* FEATURE_UDPFS_IOMAN */

/*
 * Block device operations (BD and FHI)
 */
#if defined(FEATURE_UDPFS_BD) || defined(FEATURE_UDPFS_FHI)

udprdma_socket_t *udpfs_core_socket(void)
{
    return g_socket;
}

int udpfs_core_handle_ok(int32_t handle)
{
    return udprdma_is_connected(g_socket) && _handle_ok(handle);
}

#ifdef FEATURE_UDPFS_BD /* FHI reads through v2/rapath.c */
/* BREAD in UDPFS_MAX_SECTOR_READ chunks, up to UDPRDMA_MAX_POSTED in flight
 * (non-mutating, R13 allows pipelining). Returns count or negative errno. */
int udpfs_core_bread(int32_t handle, uint64_t sector, void *buffer, uint32_t count, uint32_t sector_size)
{
    struct
    {
        uint32_t id, n;
        udpfs_msg_result_reply_t res;
    } q[UDPRDMA_MAX_POSTED];
    uint32_t issued = 0, done = 0, head = 0, nq = 0, good = 0;
    int err = 0, short_read = 0;

    if (!udprdma_is_connected(g_socket))
        return -EIO;
    if (!_handle_ok(handle))
        return -EBADF;

    while (done < count) {
        while (!err && !short_read && nq < UDPRDMA_MAX_POSTED && issued < count) {
            udpfs_msg_bread_req_t req;
            uint32_t k = (head + nq) % UDPRDMA_MAX_POSTED;
            uint32_t n = count - issued > UDPFS_MAX_SECTOR_READ ? UDPFS_MAX_SECTOR_READ : count - issued;
            uint64_t sec = sector + issued;
            req.msg_type = UDPFS_MSG_BREAD_REQ;
            req.reserved = 0;
            req.sector_count = (uint16_t)n;
            req.handle = handle;
            req.sector_nr_lo = (uint32_t)(sec & 0xFFFFFFFF);
            req.sector_nr_hi = (uint32_t)(sec >> 32);
            q[k].n = n;
            /* Post the reply buffer, then send (spec order). */
            if (udprdma_post_recv_wait(g_socket, &q[k].id, (uint8_t *)buffer + issued * sector_size,
                                       n * sector_size, &q[k].res, sizeof(q[k].res), 0) != UDPRDMA_OK) {
                err = -EIO;
                break;
            }
            if (udprdma_send_msg(g_socket, q[k].id, &req, sizeof(req), NULL, 0, 0) != UDPRDMA_OK) {
                udprdma_cancel_recv(g_socket, q[k].id);
                err = -EIO;
                break;
            }
            issued += n;
            nq++;
        }
        if (nq == 0)
            break;
        {
            uint32_t gh = 0;
            int r = udprdma_wait_recv(g_socket, q[head].id, 0, &gh);
            if (r < 0 || gh < 8 || q[head].res.msg_type != UDPFS_MSG_RESULT_REPLY || q[head].res.result < 0) {
                M_DEBUG("udpfs: bread failed: %d\n", r);
                if (!err)
                    err = -EIO;
            } else if (!err && !short_read) {
                uint32_t got = (uint32_t)r / sector_size;
                good += got < q[head].n ? got : q[head].n;
                if ((uint32_t)r < q[head].n * sector_size) {
                    /* Short (end of device): stop issuing and report what was read. */
                    short_read = 1;
                }
            }
            done += q[head].n;
            head = (head + 1) % UDPRDMA_MAX_POSTED;
            nq--;
        }
        if ((err || short_read) && nq == 0)
            break;
    }
    if (err)
        return err;
    return short_read ? (good ? (int)good : -EIO) : (int)count;
}

#endif /* FEATURE_UDPFS_BD */

/* BWRITE in <= 64 KiB messages (WRITE_DONE replies). */
int udpfs_core_bwrite(int32_t handle, uint64_t sector, const void *buffer, uint32_t count, uint32_t sector_size)
{
    uint32_t per = MAX_WRITE_MSG / sector_size, done = 0;

    if (!udprdma_is_connected(g_socket))
        return -EIO;
    if (!_handle_ok(handle))
        return -EBADF;
    if (per == 0)
        per = 1;
    while (done < count) {
        udpfs_msg_bwrite_req_t req;
        udpfs_msg_write_done_t res;
        uint32_t n = count - done > per ? per : count - done, gh;
        uint64_t sec = sector + done;
        int r;
        req.msg_type = UDPFS_MSG_BWRITE_REQ;
        req.reserved = 0;
        req.sector_count = (uint16_t)n;
        req.handle = handle;
        req.sector_nr_lo = (uint32_t)(sec & 0xFFFFFFFF);
        req.sector_nr_hi = (uint32_t)(sec >> 32);
        r = _call(&req, sizeof(req), (const uint8_t *)buffer + done * sector_size, n * sector_size,
                  NULL, 0, &res, sizeof(res), 1, &gh);
        if (r < 0 || gh < sizeof(res) || res.msg_type != UDPFS_MSG_WRITE_DONE || res.result < 0) {
            M_DEBUG("udpfs: bwrite failed: %d\n", r);
            return -EIO;
        }
        done += n;
    }
    return count;
}

#ifdef FEATURE_UDPFS_BD
/* Capacity via GETSTAT with an empty path (512-byte sectors). */
int udpfs_core_get_sector_count(int32_t handle)
{
    udpfs_msg_getstat_req_t req;
    udpfs_msg_getstat_reply_t reply;
    uint64_t total;
    uint32_t gh;
    int ret;

    if (!udprdma_is_connected(g_socket))
        return -EIO;
    if (!_handle_ok(handle))
        return -EBADF;
    req.msg_type = UDPFS_MSG_GETSTAT_REQ;
    req.reserved[0] = req.reserved[1] = req.reserved[2] = 0;
    ret = _call(&req, sizeof(req), NULL, 0, NULL, 0, &reply, sizeof(reply), 0, &gh);
    if (ret < 0)
        return ret;
    if (gh < sizeof(reply) || reply.msg_type != UDPFS_MSG_GETSTAT_REPLY)
        return -EIO;
    if (reply.result < 0)
        return reply.result;
    total = (uint64_t)reply.size | ((uint64_t)reply.hisize << 32);
    return (int)(uint32_t)(total >> 9);
}
#endif /* FEATURE_UDPFS_BD */

#endif /* FEATURE_UDPFS_BD || FEATURE_UDPFS_FHI */
