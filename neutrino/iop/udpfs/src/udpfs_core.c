/*
 * UDPFS Core - File System Protocol over UDPRDMA v2
 *
 * Each request and each reply is one v2 message (spec "UDPFS over v2"):
 * the fixed UDPFS struct in the app header, paths / file bytes / DREAD
 * names in the message data. Offset READ (20 B), BREAD and GETSTAT are
 * non-mutating and may pipeline; everything else is mutating and goes
 * through udprdma_call's R13 serialization.
 */

#include <errno.h>
#include <string.h>
#include <thbase.h>
#include <thsemap.h>
#include <mstack.h> /* ms_dns_resolve */
#include <stdio.h>

#include "udpfs_core.h"
#include "udpfs_packet.h"
#include "udprdma.h"
#include "v2/netargs.h"
#include "main.h"

/*
 * Connect wait (I1). udpfs_fhi is loaded in-game, again after every IOP
 * reboot the game does; giving up there leaves the game with no disc,
 * which is worse than waiting out a WAN gap, so it waits without limit.
 * udpfs_bd (the udpbd alternative) loads with env LE and EE, so the same
 * binary also reloads in-game: no limit either. udpfs_ioman only runs in
 * the loader (env LE), where a bounded wait lets Neutrino report the
 * failure and return instead of hanging on a server that is down; 15 s
 * rides out a short WAN blip at launch.
 */
#if defined(FEATURE_UDPFS_FHI) || defined(FEATURE_UDPFS_BD)
#define CONNECT_TIMEOUT_MS 0 /* no limit */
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
 * hdr/data go out as one message; the reply's app header lands in rhdr and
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
 * Handles. Server handles are server-wide (R11); after a session loss
 * (R14b) every handle of the old session is invalid. Handles this module
 * opened are tracked with their session generation (and, for IOMAN, the
 * file position used for offset READ/WRITE). Handles opened elsewhere (the
 * EE loader, for FHI) are valid only while no session was lost.
 */
#ifdef FEATURE_UDPFS_IOMAN
#define MAX_TRACKED 16
typedef struct
{
    int32_t handle;
    uint32_t gen;
    int64_t pos;
    uint8_t used;
} tracked_t;
static tracked_t g_handles[MAX_TRACKED];

static tracked_t *_track_find(int32_t h)
{
    int i;
    for (i = 0; i < MAX_TRACKED; i++)
        if (g_handles[i].used && g_handles[i].handle == h)
            return &g_handles[i];
    return NULL;
}

static int _handle_ok(int32_t h)
{
    tracked_t *t;
    if (h < 0)
        return 0;
    t = _track_find(h);
    if (t)
        return t->gen == udprdma_session_gen(g_socket);
    return udprdma_session_gen(g_socket) == 0;
}

static void _track_add(int32_t h, int64_t pos)
{
    int i;
    tracked_t *t = _track_find(h);
    for (i = 0; t == NULL && i < MAX_TRACKED; i++)
        if (!g_handles[i].used)
            t = &g_handles[i];
    if (t == NULL)
        t = &g_handles[h % MAX_TRACKED]; /* full: evict (it falls back to gen 0 rules) */
    t->used = 1;
    t->handle = h;
    t->gen = udprdma_session_gen(g_socket);
    t->pos = pos;
}

static void _track_del(int32_t h)
{
    tracked_t *t = _track_find(h);
    if (t)
        t->used = 0;
}
#else
/* BD and FHI open no handles themselves (nothing is tracked): every handle
 * came from elsewhere, valid only while no session was lost. */
static int _handle_ok(int32_t h)
{
    return h >= 0 && udprdma_session_gen(g_socket) == 0;
}
#endif

/*
 * Core UDPFS initialization (socket + v2 HELLO / payload probe)
 */
void udpfs_core_set_payload_hint(uint16_t hint)
{
    g_payload_hint = hint;
}

static uint32_t g_server_ip;   /* server= module arg (0 = broadcast) */
static char g_server_name[NA_MAX_HOST + 1]; /* server= a host name: looked up at init */
static uint16_t g_server_port; /* 0 = default data port */
static uint8_t g_key[NA_KEY_LEN], g_have_key; /* key= module arg */

void udpfs_core_parse_args(int argc, char *argv[])
{
    int i;
    for (i = 1; i < argc; i++) {
        const char *v;
        if (na_arg_is(argv[i], "server=", &v)) {
            /* The last server= wins, whole: no port left over from an
             * earlier one, and a bad one means broadcast, as logged. */
            uint32_t ip = 0;
            uint16_t port = 0;
            g_server_name[0] = 0;
            if (na_parse_server(v, &ip, &port) != 0) {
                ip = 0;
                port = 0;
                if (na_parse_host(v, g_server_name, &port) != 0) {
                    printf("UDPFS: bad %s, finding the server by broadcast\n", argv[i]);
                    g_server_name[0] = 0;
                    port = 0;
                }
            }
            g_server_ip = ip;
            g_server_port = port;
        } else if (na_arg_is(argv[i], "key=", &v)) {
            g_have_key = na_parse_key(v, g_key) == 0;
            if (!g_have_key) /* the key itself is never printed */
                printf("UDPFS: bad key= (want %d hex digits), not signing\n", 2 * NA_KEY_LEN);
        }
    }
}

int udpfs_core_init(void)
{
    int ret;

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
    if (g_server_name[0] != 0) {
        /* Looked up at every load, in-game too: the name is what is
         * configured, so a changed address is picked up at the next boot */
        uint32_t ip = 0;
        int r;
        printf("UDPFS: looking up %s\n", g_server_name);
        while ((r = ms_dns_resolve(g_server_name, &ip)) != 0) {
            if (CONNECT_TIMEOUT_MS != 0) {
                printf("UDPFS: cannot look up %s (%d)\n", g_server_name, r);
                return -1;
            }
            /* No limit here, as for the connect (I1): keep trying */
            DelayThread(1000 * 1000);
        }
        g_server_ip = ip;
    }
    g_socket = udprdma_create(UDPFS_PORT);
    if (g_socket == NULL) {
        M_DEBUG("UDPFS: failed to create socket\n");
        return -1;
    }
    udprdma_config(g_socket, g_server_ip, g_server_port, g_have_key ? g_key : NULL);
    ret = udprdma_connect(g_socket, g_payload_hint, CONNECT_TIMEOUT_MS);
    if (ret != UDPRDMA_OK) {
        M_DEBUG("UDPFS: server not found\n");
        udprdma_destroy(g_socket);
        g_socket = NULL;
        return -1;
    }
    M_DEBUG("UDPFS: connected to %d.%d.%d.%d, payload %d\n",
        (udprdma_get_peer_ip(g_socket) >> 24) & 0xFF,
        (udprdma_get_peer_ip(g_socket) >> 16) & 0xFF,
        (udprdma_get_peer_ip(g_socket) >>  8) & 0xFF,
        (udprdma_get_peer_ip(g_socket) >>  0) & 0xFF,
        udprdma_get_payload(g_socket));
    return 0;
}

#if defined(FEATURE_UDPFS_BD) || defined(FEATURE_UDPFS_IOMAN) /* not used by FHI */
void udpfs_core_exit(void)
{
    if (g_socket != NULL) {
        udprdma_destroy(g_socket);
        g_socket = NULL;
    }
}

void udpfs_core_get_rtt(uint32_t *srtt_ms, uint32_t *retx)
{
    udprdma_get_rtt(g_socket, srtt_ms, retx);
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
 * (DREAD): one buffer, as every user holds _buf_lock from request to
 * reply. */
static uint8_t g_path_buf[UDPFS_MAX_PATH + 4] __attribute__((aligned(4)));
/* Guards g_path_buf from request to reply: request data is
 * not copied by the transport (and a re-issue must be byte-identical), so
 * a concurrent GETSTAT must not overwrite a pending OPEN's path.
 * Note: it is held for the whole request, so across a network outage
 * (stall/resume can last indefinitely) every other path op (OPEN, GETSTAT,
 * DREAD, MKDIR/REMOVE/RMDIR) blocks behind it. READ/WRITE do not take it. */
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
        return -EIO;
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

int udpfs_core_open(const char *path, int flags, int mode, int is_dir, int32_t *handle_out)
{
    udpfs_msg_open_req_t req;
    uint8_t rbuf[60] __attribute__((aligned(4)));
    udpfs_msg_open_reply_t *reply = (udpfs_msg_open_reply_t *)rbuf;
    uint32_t plen, gh;
    int64_t pos = 0;
    int ret;

    M_DEBUG("udpfs_core_open(%s, is_dir=%d)\n", path, is_dir);
    if (!udprdma_is_connected(g_socket))
        return -EIO;
    _buf_lock();
    if ((ret = _path_data(path, &plen)) < 0) {
        _buf_unlock();
        return ret;
    }
    req.msg_type = UDPFS_MSG_OPEN_REQ;
    req.is_dir = is_dir ? 1 : 0;
    req.flags = flags;
    req.mode = mode;
    ret = _call(&req, sizeof(req), g_path_buf, plen, NULL, 0, rbuf, sizeof(rbuf), 1, &gh);
    _buf_unlock();
    if (ret < 0)
        return ret;
    if (gh < 20 || reply->msg_type != UDPFS_MSG_OPEN_REPLY)
        return -EIO;
    if (reply->handle < 0)
        return reply->handle;
    if (flags & 0x0100) /* O_APPEND: offset writes start at the end */
        pos = (int64_t)(((uint64_t)reply->hisize << 32) | reply->size);
    _track_add(reply->handle, pos);
    *handle_out = reply->handle;
    return 0;
}

int udpfs_core_close(int32_t handle)
{
    udpfs_msg_close_req_t req;
    udpfs_msg_close_reply_t reply;

    if (!udprdma_is_connected(g_socket))
        return -EIO;
    if (!_handle_ok(handle)) {
        _track_del(handle);
        return -EBADF;
    }
    req.msg_type = UDPFS_MSG_CLOSE_REQ;
    req.reserved[0] = req.reserved[1] = req.reserved[2] = 0;
    req.handle = handle;
    _call(&req, sizeof(req), NULL, 0, NULL, 0, &reply, sizeof(reply), 1, NULL);
    _track_del(handle);
    return 0;
}

/* Offset READ at the tracked position (64 KiB per request, sequential). */
int udpfs_core_read(int32_t handle, void *buffer, int size)
{
    tracked_t *t;
    int total = 0;

    if (!udprdma_is_connected(g_socket))
        return -EIO;
    if (!_handle_ok(handle) || (t = _track_find(handle)) == NULL)
        return -EBADF;
    while (size > 0) {
        udpfs_msg_rw_req_v2_t req;
        udpfs_msg_result_reply_t res;
        uint32_t gh;
        int chunk = size > UDPFS_MAX_READ ? UDPFS_MAX_READ : size, ret;

        req.msg_type = UDPFS_MSG_READ_REQ;
        req.reserved[0] = req.reserved[1] = req.reserved[2] = 0;
        req.handle = handle;
        req.size = chunk;
        req.offset_lo = (uint32_t)t->pos;
        req.offset_hi = (uint32_t)((uint64_t)t->pos >> 32);
        ret = _call(&req, sizeof(req), NULL, 0, buffer, chunk, &res, sizeof(res), 0, &gh);
        if (ret < 0 || gh < sizeof(res) || res.msg_type != UDPFS_MSG_RESULT_REPLY)
            return total > 0 ? total : -EIO;
        if (res.result < 0)
            return total > 0 ? total : res.result;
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
    int total = 0;

    if (!udprdma_is_connected(g_socket))
        return -EIO;
    if (!_handle_ok(handle) || (t = _track_find(handle)) == NULL)
        return -EBADF;
    while (size > 0) {
        udpfs_msg_rw_req_v2_t req;
        udpfs_msg_write_done_t done;
        uint32_t gh;
        int chunk = size > MAX_WRITE_MSG ? MAX_WRITE_MSG : size, ret;

        req.msg_type = UDPFS_MSG_WRITE_REQ;
        req.reserved[0] = req.reserved[1] = req.reserved[2] = 0;
        req.handle = handle;
        req.size = chunk;
        req.offset_lo = (uint32_t)t->pos;
        req.offset_hi = (uint32_t)((uint64_t)t->pos >> 32);
        ret = _call(&req, sizeof(req), buffer, chunk, NULL, 0, &done, sizeof(done), 1, &gh);
        if (ret < 0 || gh < sizeof(done) || done.msg_type != UDPFS_MSG_WRITE_DONE)
            return total > 0 ? total : -EIO;
        if (done.result < 0)
            return total > 0 ? total : done.result;
        t->pos += done.result;
        total += done.result;
        if (done.result < chunk)
            break;
        buffer = (const uint8_t *)buffer + chunk;
        size -= chunk;
    }
    return total;
}

/* SEEK_SET/SEEK_CUR are local (offset I/O never moves the server position);
 * SEEK_END asks the server for the size. */
int64_t udpfs_core_lseek(int32_t handle, int64_t offset, int whence)
{
    udpfs_msg_lseek_req_t req;
    udpfs_msg_lseek_reply_t reply;
    tracked_t *t;
    int64_t pos;
    uint32_t gh;
    int ret;

    if (!udprdma_is_connected(g_socket))
        return -EIO;
    if (!_handle_ok(handle) || (t = _track_find(handle)) == NULL)
        return -EBADF;
    if (whence == 0 || whence == 1) {
        pos = (whence == 0 ? 0 : t->pos) + offset;
        if (pos < 0)
            return -EINVAL;
        t->pos = pos;
        return pos;
    }
    req.msg_type = UDPFS_MSG_LSEEK_REQ;
    req.whence = whence;
    req.reserved = 0;
    req.handle = handle;
    req.offset_lo = (int32_t)(offset & 0xFFFFFFFF);
    req.offset_hi = (int32_t)(offset >> 32);
    ret = _call(&req, sizeof(req), NULL, 0, NULL, 0, &reply, sizeof(reply), 1, &gh);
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

int udpfs_core_dread(int32_t handle, iox_stat_t *stat, char *name, int name_max)
{
    udpfs_msg_dread_req_t req;
    udpfs_msg_dread_reply_t reply;
    uint32_t gh;
    int ret, n;

    if (!udprdma_is_connected(g_socket))
        return -EIO;
    if (!_handle_ok(handle))
        return -EBADF;
    req.msg_type = UDPFS_MSG_DREAD_REQ;
    req.reserved[0] = req.reserved[1] = req.reserved[2] = 0;
    req.handle = handle;
    /* v2: 48-byte fixed part in the app header, the name in the data. */
    _buf_lock();
    ret = _call(&req, sizeof(req), NULL, 0, g_path_buf, sizeof(g_path_buf), &reply, sizeof(reply), 1, &gh);
    if (ret < 0 || gh < sizeof(reply) || reply.msg_type != UDPFS_MSG_DREAD_REPLY || reply.result <= 0) {
        _buf_unlock();
        if (ret < 0)
            return ret;
        if (gh < sizeof(reply) || reply.msg_type != UDPFS_MSG_DREAD_REPLY)
            return -EIO;
        return reply.result;
    }
    memset(stat, 0, sizeof(iox_stat_t));
    stat->mode = reply.mode;
    stat->attr = reply.attr;
    stat->size = reply.size;
    stat->hisize = reply.hisize;
    memcpy(stat->ctime, reply.ctime, 8);
    memcpy(stat->atime, reply.atime, 8);
    memcpy(stat->mtime, reply.mtime, 8);
    n = reply.name_len;
    if (n > ret)
        n = ret;
    if (n > 0 && n < name_max) {
        memcpy(name, g_path_buf, n);
        name[n] = '\0';
    } else if (name_max > 0) {
        name[0] = '\0';
    }
    _buf_unlock();
    return 1;
}

int udpfs_core_getstat(const char *path, iox_stat_t *stat)
{
    udpfs_msg_getstat_req_t req;
    udpfs_msg_getstat_reply_t reply;
    uint32_t plen, gh;
    int ret;

    if (!udprdma_is_connected(g_socket))
        return -EIO;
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
            /* post the reply buffer, then send (spec order) */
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
                    /* Short (end of device): stop issuing; report what was read. */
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
