#include <errno.h>
#include <io_common.h>
#include <mstack.h>
#include <string.h>
#include <thbase.h>
#include <thsemap.h>

#include "check.h"
#include "udpfs_core.h"
#include "udpfs_packet.h"
#include "udprdma.h"

#define DIR_ENTRIES 40
#define LAYER0_LBAS 1048576

static const int64_t iso_size = 5LL << 30;
static struct udprdma_socket {
    uint32_t gen;
} socket;
static int requests[256], paged_requests, server_pages = 1, malformed;
static int32_t last_handle;
static int dir_cursor[32], locked;

/* A small server for the reopen tests: one file, whose bytes depend on their offset */
static struct {
    int on;
    int64_t size;
    uint8_t *written;  /* what WRITEs put in the file */
    int open_result;   /* < 0: refuse the OPEN with this errno */
    int result_delta, length_delta;
    int lose_session;  /* this many requests find the session lost */
    int restart;       /* handles start at 1 again after a loss */
    int32_t valid_from; /* handles below this are from an older session */
    int32_t open_handles;
    uint16_t open_flags;
    char open_path[UDPFS_MAX_PATH];
} fileserver;

int DelayThread(int usec)
{
#ifdef FEATURE_UDPFS_IOMAN
    (void)usec;
    CHECK(0);
#else
    CHECK(usec > 0);
#endif
    return 0;
}

int ms_dns_resolve(const char *name, uint32_t *ip)
{
    (void)name;
    (void)ip;
    CHECK(0);
    return -1;
}

int CreateSema(iop_sema_t *sem)
{
    CHECK_EQ(sem->initial, 1);
    return 1;
}

int WaitSema(int sem)
{
    CHECK_EQ(sem, 1);
    CHECK_EQ(locked++, 0);
    return 0;
}

int SignalSema(int sem)
{
    CHECK_EQ(sem, 1);
    CHECK_EQ(locked--, 1);
    return 0;
}

udprdma_socket_t *udprdma_create(uint16_t port)
{
    CHECK_EQ(port, UDPFS_PORT);
    return &socket;
}

void udprdma_destroy(udprdma_socket_t *s)
{
    CHECK(s == &socket);
}

void udprdma_config(udprdma_socket_t *s, uint32_t ip, uint16_t port, const uint8_t *key)
{
    CHECK(s == &socket);
    CHECK_EQ(ip, 0);
    CHECK_EQ(port, 0);
    CHECK(key == NULL);
}

int udprdma_connect(udprdma_socket_t *s, uint16_t hint, uint32_t timeout)
{
    (void)hint;
    (void)timeout;
    CHECK(s == &socket);
    return UDPRDMA_OK;
}

int udprdma_is_connected(udprdma_socket_t *s)
{
    return s == &socket;
}

uint32_t udprdma_session_gen(udprdma_socket_t *s)
{
    return s->gen;
}

void udprdma_get_rtt(udprdma_socket_t *s, uint32_t *srtt_ms, uint32_t *retx)
{
    (void)s;
    *srtt_ms = 0;
    *retx = 0;
}

static udpfs_dread_entry_t dir_entry(int i)
{
    udpfs_dread_entry_t entry = {
        .name_len = 7,
        .mode = 0x2000,
        .attr = i + 1,
        .size = i * 2048,
        .hisize = i,
        .ctime = {0, 1, 2, 3, 4, 5, 6, i},
        .atime = {0, 9, 8, 7, 6, 5, 4, i},
        .mtime = {0, 3, 2, 1, 9, 8, 7, i},
    };
    return entry;
}

static void entry_name(char *name, int i)
{
    memcpy(name, "game-00", 8);
    name[5] += i / 10;
    name[6] += i % 10;
}

static int dread_reply(const udpfs_msg_dread_req_t *req, uint32_t req_len,
                       udpfs_msg_dread_reply_t *reply, void *buf, uint32_t cap)
{
    const int paged = req_len == 12;
    int *cursor = &dir_cursor[req->handle];
    uint8_t *out = buf;
    int len = 0;

    CHECK_EQ(locked, 1);
    CHECK_EQ(req_len, paged ? 12 : 8);
    CHECK_EQ(req->flags, paged ? UDPFS_DREAD_F_PAGE : 0);
    CHECK_EQ(req->reserved, 0);
    if (paged) {
        paged_requests++;
        CHECK_EQ(req->max_data, 4096);
        CHECK_EQ(cap, req->max_data);
    }
    memset(reply, 0, sizeof(*reply));
    reply->msg_type = UDPFS_MSG_DREAD_REPLY;
    if (paged && server_pages) {
        reply->flags = UDPFS_DREAD_F_PAGE;
        while (reply->result < 32 && *cursor < DIR_ENTRIES) {
            udpfs_dread_entry_t entry = dir_entry(*cursor);
            CHECK((uint32_t)len + sizeof(entry) + 8 <= cap);
            memcpy(out + len, &entry, sizeof(entry));
            entry_name((char *)out + len + sizeof(entry), *cursor);
            len += sizeof(entry) + 8;
            reply->result++;
            (*cursor)++;
        }
        if (*cursor == DIR_ENTRIES)
            reply->flags |= UDPFS_DREAD_F_EOF;
        if (malformed)
            return len - 1;
        return len;
    }
    if (*cursor < DIR_ENTRIES) {
        udpfs_dread_entry_t entry = dir_entry(*cursor);
        reply->result = 1;
        reply->name_len = entry.name_len;
        reply->mode = entry.mode;
        reply->attr = entry.attr;
        reply->size = entry.size;
        reply->hisize = entry.hisize;
        memcpy(reply->ctime, entry.ctime, 8);
        memcpy(reply->atime, entry.atime, 8);
        memcpy(reply->mtime, entry.mtime, 8);
        CHECK(cap >= 8);
        entry_name(buf, *cursor);
        (*cursor)++;
        return 8;
    }
    return 0;
}

static void lose_session(void)
{
    socket.gen++;
    fileserver.open_handles = 0;
    if (fileserver.restart)
        last_handle = 0;
    fileserver.valid_from = last_handle + 1;
}

static int fileserver_call(uint8_t type, const void *hdr, const void *data, void *buf,
                           uint32_t cap, void *reply, uint32_t *reply_len)
{
    if (fileserver.lose_session > 0) {
        fileserver.lose_session--;
        lose_session();
        return UDPRDMA_ERR_SESSION;
    }
    switch (type) {
    case UDPFS_MSG_OPEN_REQ: {
        const udpfs_msg_open_req_t *req = hdr;
        udpfs_msg_open_reply_t res = {
            .msg_type = UDPFS_MSG_OPEN_REPLY,
            .handle = fileserver.open_result < 0 ? fileserver.open_result : ++last_handle,
            .size = (uint32_t)fileserver.size,
            .hisize = (uint32_t)(fileserver.size >> 32),
        };
        CHECK_EQ(locked, 1);
        if (res.handle > 0)
            fileserver.open_handles++;
        fileserver.open_flags = req->flags;
        strcpy(fileserver.open_path, data);
        memcpy(reply, &res, sizeof(res));
        *reply_len = sizeof(res);
        return 0;
    }
    case UDPFS_MSG_CLOSE_REQ: {
        const udpfs_msg_close_req_t *req = hdr;
        udpfs_msg_close_reply_t res = {.msg_type = UDPFS_MSG_CLOSE_REPLY};
        CHECK(req->handle >= fileserver.valid_from && req->handle <= last_handle);
        fileserver.open_handles--;
        memcpy(reply, &res, sizeof(res));
        *reply_len = sizeof(res);
        return 0;
    }
    case UDPFS_MSG_READ_REQ: {
        const udpfs_msg_rw_req_v2_t *req = hdr;
        int64_t offset = (int64_t)(((uint64_t)req->offset_hi << 32) | req->offset_lo);
        udpfs_msg_result_reply_t res = {.msg_type = UDPFS_MSG_RESULT_REPLY, .result = -EBADF};
        CHECK_EQ(cap, req->size);
        if (req->handle >= fileserver.valid_from && req->handle <= last_handle) {
            uint32_t i;
            res.result = offset >= fileserver.size ? 0 : (int)req->size;
            if (offset + res.result > fileserver.size)
                res.result = (int)(fileserver.size - offset);
            for (i = 0; i < (uint32_t)res.result; i++)
                ((uint8_t *)buf)[i] = (uint8_t)((offset + i) * 7 + ((offset + i) >> 16));
        }
        int n = res.result > 0 ? res.result : 0;
        res.result += fileserver.result_delta;
        memcpy(reply, &res, sizeof(res));
        *reply_len = sizeof(res);
        return n + fileserver.length_delta;
    }
    case UDPFS_MSG_WRITE_REQ: {
        const udpfs_msg_rw_req_v2_t *req = hdr;
        udpfs_msg_write_done_t res = {.msg_type = UDPFS_MSG_WRITE_DONE, .result = -EBADF};
        CHECK(fileserver.written != NULL);
        if (req->handle >= fileserver.valid_from && req->handle <= last_handle) {
            CHECK_EQ(fileserver.open_flags & FIO_O_WRONLY, FIO_O_WRONLY);
            CHECK(req->offset_lo + req->size <= fileserver.size);
            memcpy(fileserver.written + req->offset_lo, data, req->size);
            res.result = req->size + fileserver.result_delta;
        }
        memcpy(reply, &res, sizeof(res));
        *reply_len = sizeof(res);
        return 0;
    }
    case UDPFS_MSG_LSEEK_REQ: {
        const udpfs_msg_lseek_req_t *req = hdr;
        udpfs_msg_lseek_reply_t res = {.msg_type = UDPFS_MSG_LSEEK_REPLY};
        CHECK_EQ(req->whence, SEEK_END);
        CHECK(req->handle >= fileserver.valid_from && req->handle <= last_handle);
        res.position_lo = (int32_t)fileserver.size + req->offset_lo;
        memcpy(reply, &res, sizeof(res));
        *reply_len = sizeof(res);
        return 0;
    }
    default:
        CHECK(0);
        return UDPRDMA_ERR_INVAL;
    }
}

int udprdma_call(udprdma_socket_t *s, const void *hdr, uint32_t hdr_len,
                 const void *data, uint32_t data_len, void *buf, uint32_t cap,
                 void *reply, uint32_t reply_cap, uint32_t flags, uint32_t *reply_len)
{
    const uint8_t type = *(const uint8_t *)hdr;

    CHECK(s == &socket);
    CHECK_EQ(flags, type == UDPFS_MSG_READ_REQ ? 0 : UDPRDMA_F_MUTATING);
    requests[type]++;
    if (fileserver.on)
        return fileserver_call(type, hdr, data, buf, cap, reply, reply_len);
    switch (type) {
    case UDPFS_MSG_OPEN_REQ: {
        const udpfs_msg_open_req_t *req = hdr;
        udpfs_msg_open_reply_t result = {
            .msg_type = UDPFS_MSG_OPEN_REPLY,
            .handle = ++last_handle,
            .size = req->is_dir ? 0 : (uint32_t)iso_size,
            .hisize = req->is_dir ? 0 : (uint32_t)(iso_size >> 32),
        };
        CHECK_EQ(hdr_len, sizeof(*req));
        CHECK(data != NULL && data_len > 0);
        CHECK_EQ(locked, 1);
        CHECK((unsigned int)result.handle < sizeof(dir_cursor) / sizeof(dir_cursor[0]));
        CHECK(reply_cap >= sizeof(result));
        memcpy(reply, &result, sizeof(result));
        *reply_len = sizeof(result);
        return 0;
    }
    case UDPFS_MSG_DREAD_REQ:
        *reply_len = sizeof(udpfs_msg_dread_reply_t);
        CHECK(reply_cap >= *reply_len);
        return dread_reply(hdr, hdr_len, reply, buf, cap);
    case UDPFS_MSG_CLOSE_REQ: {
        udpfs_msg_close_reply_t result = {.msg_type = UDPFS_MSG_CLOSE_REPLY};
        CHECK_EQ(locked, 0);
        CHECK(reply_cap >= sizeof(result));
        memcpy(reply, &result, sizeof(result));
        *reply_len = sizeof(result);
        return 0;
    }
    case UDPFS_MSG_READ_REQ: {
        const udpfs_msg_rw_req_v2_t *req = hdr;
        udpfs_msg_result_reply_t result = {
            .msg_type = UDPFS_MSG_RESULT_REPLY,
            .result = req->size,
        };
        const uint32_t layer0 = LAYER0_LBAS;
        const uint64_t offset = ((uint64_t)req->offset_hi << 32) | req->offset_lo;

        CHECK_EQ(hdr_len, sizeof(*req));
        CHECK_EQ(cap, req->size);
        CHECK(cap >= 6 && cap <= 84);
        memset(buf, 0, cap);
        memcpy(buf, "\001CD001", 6);
        if (requests[type] == 1) {
            CHECK_EQ(offset, 16 * 2048);
            CHECK_EQ(req->size, 84);
            memcpy((uint8_t *)buf + 80, &layer0, sizeof(layer0));
        } else {
            CHECK_EQ(offset, (uint64_t)layer0 * 2048);
            CHECK_EQ(req->size, 6);
        }
        CHECK(reply_cap >= sizeof(result));
        memcpy(reply, &result, sizeof(result));
        *reply_len = sizeof(result);
        return cap;
    }
    case UDPFS_MSG_LSEEK_REQ: {
        const udpfs_msg_lseek_req_t *req = hdr;
        udpfs_msg_lseek_reply_t result = {
            .msg_type = UDPFS_MSG_LSEEK_REPLY,
            .position_lo = (uint32_t)(iso_size + 16),
            .position_hi = (uint32_t)((iso_size + 16) >> 32),
        };
        CHECK_EQ(hdr_len, sizeof(*req));
        CHECK_EQ(req->whence, SEEK_END);
        CHECK_EQ(req->offset_lo, 16);
        CHECK_EQ(req->offset_hi, 0);
        CHECK(reply_cap >= sizeof(result));
        memcpy(reply, &result, sizeof(result));
        *reply_len = sizeof(result);
        return 0;
    }
    default:
        CHECK(0);
        return UDPRDMA_ERR_INVAL;
    }
}

#ifdef FEATURE_UDPFS_IOMAN
static void reset_requests(void)
{
    memset(requests, 0, sizeof(requests));
    paged_requests = 0;
}

static int request_total(void)
{
    int total = 0;
    unsigned int i;
    for (i = 0; i < sizeof(requests) / sizeof(requests[0]); i++)
        total += requests[i];
    return total;
}

static int32_t open_dir(void)
{
    int32_t handle = -1;
    CHECK_EQ(udpfs_core_open("/", 0, 0, 1, &handle), 0);
    return handle;
}

static void expect_entry(int32_t handle, int i)
{
    iox_stat_t st = {0};
    char name[32] = {0}, want[8];
    udpfs_dread_entry_t entry = dir_entry(i);

    entry_name(want, i);
    CHECK_EQ(udpfs_core_dread(handle, &st, name, sizeof(name)), 1);
    CHECK(strcmp(name, want) == 0);
    CHECK_EQ(st.mode, entry.mode);
    CHECK_EQ(st.attr, entry.attr);
    CHECK_EQ(st.size, entry.size);
    CHECK_EQ(st.hisize, entry.hisize);
    CHECK(memcmp(st.ctime, entry.ctime, 8) == 0);
    CHECK(memcmp(st.atime, entry.atime, 8) == 0);
    CHECK(memcmp(st.mtime, entry.mtime, 8) == 0);
}

static int dread_status(int32_t handle)
{
    iox_stat_t st;
    char name[32];
    return udpfs_core_dread(handle, &st, name, sizeof(name));
}

static void list_dir(int pages)
{
    int32_t handle;
    int i;

    server_pages = pages;
    reset_requests();
    handle = open_dir();
    for (i = 0; i < DIR_ENTRIES; i++)
        expect_entry(handle, i);
    CHECK_EQ(dread_status(handle), 0);
    CHECK_EQ(udpfs_core_close(handle), 0);
    CHECK_EQ(requests[UDPFS_MSG_DREAD_REQ], pages ? 2 : 41);
    CHECK_EQ(paged_requests, pages ? 2 : 41);
    CHECK_EQ(request_total(), pages ? 4 : 43);
    server_pages = 1;
}

static void test_paged(void)
{
    list_dir(1);
}

static void test_old_server(void)
{
    list_dir(0);
}

static void test_slots(void)
{
    int32_t handles[6];
    int i;

    reset_requests();
    for (i = 0; i < 5; i++)
        handles[i] = open_dir();
    for (i = 0; i < 5; i++)
        expect_entry(handles[i], 0);
    CHECK_EQ(paged_requests, 4);
    CHECK_EQ(requests[UDPFS_MSG_DREAD_REQ], 5);
    expect_entry(handles[4], 1);
    CHECK_EQ(paged_requests, 4);
    CHECK_EQ(requests[UDPFS_MSG_DREAD_REQ], 6);

    CHECK_EQ(udpfs_core_close(handles[0]), 0);
    for (i = 2; i < DIR_ENTRIES; i++)
        expect_entry(handles[4], i);
    CHECK_EQ(dread_status(handles[4]), 0);
    CHECK_EQ(paged_requests, 6);
    CHECK_EQ(requests[UDPFS_MSG_DREAD_REQ], 8);

    socket.gen++;
    CHECK_EQ(dread_status(handles[1]), -EBADF);
    handles[5] = open_dir();
    expect_entry(handles[5], 0);
    CHECK_EQ(paged_requests, 7);
    for (i = 1; i < 5; i++)
        CHECK_EQ(udpfs_core_close(handles[i]), -EBADF);
    CHECK_EQ(udpfs_core_close(handles[5]), 0);
}

static void test_malformed(void)
{
    int32_t handle = open_dir();
    malformed = 1;
    CHECK_EQ(dread_status(handle), -EIO);
    malformed = 0;
    CHECK_EQ(udpfs_core_close(handle), 0);
}

static void test_iso_boot(void)
{
    uint32_t layer0;
    uint8_t pvd[84] = {0};
    int32_t handle = -1;

    reset_requests();
    CHECK_EQ(udpfs_core_open("game.iso", FIO_O_RDONLY, 0, 0, &handle), 0);
    CHECK_EQ(udpfs_core_lseek(handle, 0, SEEK_END), iso_size);
    CHECK_EQ(udpfs_core_lseek(handle, 16 * 2048, SEEK_SET), 16 * 2048);
    CHECK_EQ(udpfs_core_read(handle, pvd, sizeof(pvd)), sizeof(pvd));
    CHECK(memcmp(pvd, "\001CD001", 6) == 0);
    memcpy(&layer0, pvd + 80, sizeof(layer0));
    CHECK_EQ(layer0, LAYER0_LBAS);
    CHECK_EQ(udpfs_core_lseek(handle, (int64_t)layer0 * 2048, SEEK_SET), (int64_t)layer0 * 2048);
    CHECK_EQ(udpfs_core_read(handle, pvd, 6), 6);
    CHECK(memcmp(pvd, "\001CD001", 6) == 0);
    CHECK_EQ(udpfs_core_lseek(handle, 0, SEEK_END), iso_size);
    CHECK_EQ(requests[UDPFS_MSG_OPEN_REQ], 1);
    CHECK_EQ(requests[UDPFS_MSG_READ_REQ], 2);
    CHECK_EQ(requests[UDPFS_MSG_LSEEK_REQ], 0);
    CHECK_EQ(request_total(), 3);
    CHECK_EQ(udpfs_core_lseek(handle, -1, SEEK_END), iso_size - 1);
    CHECK_EQ(udpfs_core_lseek(handle, -iso_size - 1, SEEK_END), -EINVAL);
    CHECK_EQ(udpfs_core_lseek(handle, INT64_MAX, SEEK_END), -EOVERFLOW);
    CHECK_EQ(request_total(), 3);
    CHECK_EQ(udpfs_core_close(handle), 0);

    CHECK_EQ(udpfs_core_open("game.iso", 0, 0, 0, &handle), 0);
    CHECK_EQ(udpfs_core_lseek(handle, 0, SEEK_END), iso_size);
    CHECK_EQ(requests[UDPFS_MSG_LSEEK_REQ], 0);
    CHECK_EQ(udpfs_core_close(handle), 0);

    CHECK_EQ(udpfs_core_open("game.iso", FIO_O_RDWR, 0, 0, &handle), 0);
    CHECK_EQ(udpfs_core_lseek(handle, 16, SEEK_END), iso_size + 16);
    CHECK_EQ(requests[UDPFS_MSG_LSEEK_REQ], 1);
    CHECK_EQ(udpfs_core_close(handle), 0);
}

static void fileserver_start(int64_t size)
{
    memset(&fileserver, 0, sizeof(fileserver));
    fileserver.on = 1;
    fileserver.size = size;
    last_handle = 0;
    fileserver.valid_from = 1;
    reset_requests();
}

static int32_t open_file(const char *path, int flags)
{
    int32_t handle = -1;
    CHECK_EQ(udpfs_core_open(path, flags, 0, 0, &handle), 0);
    return handle;
}

/* Read size bytes and compare them with the file's content at offset */
static void expect_read(int32_t handle, int64_t offset, int size)
{
    static uint8_t buf[200000];
    int i, wrong = 0;

    CHECK(size <= (int)sizeof(buf));
    memset(buf, 0, sizeof(buf));
    CHECK_EQ(udpfs_core_read(handle, buf, size), size);
    for (i = 0; i < size; i++)
        wrong += buf[i] != (uint8_t)((offset + i) * 7 + ((offset + i) >> 16));
    CHECK_EQ(wrong, 0);
}

static void test_invalid_transfer_counts(void)
{
    uint8_t buf[16] = {0}, file[16];
    int32_t h;
    fileserver_start(sizeof(file));
    fileserver.written = file;
    h = open_file("a.bin", FIO_O_RDWR);
    fileserver.length_delta = -1;
    CHECK_EQ(udpfs_core_read(h, buf, 8), -EIO);
    fileserver.length_delta = 0;
    fileserver.result_delta = -8;
    CHECK_EQ(udpfs_core_read(h, buf, 8), -EIO);
    fileserver.result_delta = 1;
    fileserver.length_delta = 1;
    CHECK_EQ(udpfs_core_read(h, buf, 8), -EIO);
    CHECK_EQ(udpfs_core_lseek(h, 0, SEEK_CUR), 0);
    CHECK_EQ(udpfs_core_lseek(h, 0, SEEK_SET), 0);
    CHECK_EQ(udpfs_core_write(h, buf, 8), -EIO);
    CHECK_EQ(udpfs_core_lseek(h, 0, SEEK_CUR), 0);
    CHECK_EQ(udpfs_core_close(h), 0);
}

/* The session is lost while the file is idle: the next read goes on */
static void test_reopen_idle(void)
{
    int32_t h;

    fileserver_start(6LL << 30);
    h = open_file("/DVD/Games/Game/Game.iso", FIO_O_RDONLY);
    CHECK_EQ(udpfs_core_lseek(h, (5LL << 30) + 3, SEEK_SET), (5LL << 30) + 3);
    expect_read(h, (5LL << 30) + 3, 2352);
    lose_session();
    expect_read(h, (5LL << 30) + 3 + 2352, 2352);
    CHECK_EQ(requests[UDPFS_MSG_OPEN_REQ], 2);
    CHECK(strcmp(fileserver.open_path, "DVD/Games/Game/Game.iso") == 0);
    expect_read(h, (5LL << 30) + 3 + 2 * 2352, 2352);
    CHECK_EQ(requests[UDPFS_MSG_OPEN_REQ], 2);
    lose_session();
    CHECK_EQ(udpfs_core_lseek(h, -10, SEEK_END), (6LL << 30) - 10);
    expect_read(h, (6LL << 30) - 10, 10);
    CHECK_EQ(udpfs_core_close(h), 0);
    CHECK_EQ(fileserver.open_handles, 0);
}

/* The session is lost under a read, also in the middle of a long one */
static void test_reopen_during_read(void)
{
    int32_t h;

    fileserver_start(1 << 20);
    h = open_file("a.bin", FIO_O_RDONLY);
    expect_read(h, 0, 1000);
    fileserver.lose_session = 1;
    expect_read(h, 1000, 150000);
    CHECK_EQ(requests[UDPFS_MSG_OPEN_REQ], 2);
    CHECK_EQ(requests[UDPFS_MSG_READ_REQ], 1 + 1 + 3);
    expect_read(h, 151000, 1000);

    /* Lost again under the reopen: that read fails, the next one works.
     * PS1 games have no way to try again, so for them it is reopened again */
    fileserver.lose_session = 2;
#ifdef FEATURE_UDPFS_POPS
    expect_read(h, 152000, 1000);
    CHECK_EQ(udpfs_core_lseek(h, 152000, SEEK_SET), 152000);
#else
    {
        uint8_t b[16];
        CHECK_EQ(udpfs_core_read(h, b, sizeof(b)), -EIO);
    }
#endif
    expect_read(h, 152000, 1000);
    CHECK_EQ(udpfs_core_close(h), 0);
}

/* A restarted server hands out the same handle numbers again. A new file
 * must not take over the place of one that was open before. */
static void test_reopen_reused_handles(void)
{
    int32_t a, b, c;

    fileserver_start(1 << 20);
    fileserver.restart = 1;
    a = open_file("a.bin", FIO_O_RDONLY);
    b = open_file("b.bin", FIO_O_RDONLY);
    expect_read(a, 0, 100);
    expect_read(b, 0, 200);
    lose_session();
    c = open_file("c.bin", FIO_O_RDONLY);
    CHECK(c != a && c != b);
    expect_read(c, 0, 300);
    expect_read(b, 200, 100);
    CHECK(strcmp(fileserver.open_path, "b.bin") == 0);
    expect_read(a, 100, 100);
    CHECK(strcmp(fileserver.open_path, "a.bin") == 0);
    expect_read(c, 300, 100);
    CHECK_EQ(fileserver.open_handles, 3);
    CHECK_EQ(udpfs_core_close(a), 0);
    CHECK_EQ(udpfs_core_close(b), 0);
    CHECK_EQ(udpfs_core_close(c), 0);
    CHECK_EQ(fileserver.open_handles, 0);
}

/* Another size: another file. Don't read from it, and don't keep it open */
static void test_reopen_size_changed(void)
{
    uint8_t b[16];
    int32_t h;

    fileserver_start(1 << 20);
    h = open_file("a.bin", FIO_O_RDONLY);
    expect_read(h, 0, 100);
    lose_session();
    fileserver.size = (1 << 20) + 2352;
    CHECK_EQ(udpfs_core_read(h, b, sizeof(b)), -EIO);
    CHECK_EQ(udpfs_core_lseek(h, 0, SEEK_SET), -EIO);
    CHECK_EQ(requests[UDPFS_MSG_READ_REQ], 1);
    CHECK_EQ(fileserver.open_handles, 0);
    fileserver.size = (1LL << 32) + (1 << 20); /* same low 32 bits */
    CHECK_EQ(udpfs_core_read(h, b, sizeof(b)), -EIO);
    CHECK_EQ(fileserver.open_handles, 0);

    /* Gone, then back */
    fileserver.open_result = -ENOENT;
    CHECK_EQ(udpfs_core_read(h, b, sizeof(b)), -ENOENT);
    fileserver.open_result = 0;
    fileserver.size = 1 << 20;
    expect_read(h, 100, 100);
    CHECK_EQ(udpfs_core_close(h), 0);
    CHECK_EQ(fileserver.open_handles, 0);
}

#ifdef FEATURE_UDPFS_POPS
/* A PS1 memory card open for writing: a save goes on where it was, without
 * creating or emptying the card */
static void test_reopen_writable(void)
{
    static uint8_t file[1 << 17], data[100000];
    uint8_t b[16];
    unsigned int i;
    int32_t h;

    for (i = 0; i < sizeof(data); i++)
        data[i] = (uint8_t)(i * 5 + (i >> 8) + 1);
    fileserver_start(sizeof(file));
    fileserver.written = file;
    h = open_file("/POPS/Game/SLOT0.VMC", FIO_O_RDWR | FIO_O_CREAT | FIO_O_TRUNC);
    CHECK_EQ(udpfs_core_lseek(h, 8192, SEEK_SET), 8192);
    CHECK_EQ(udpfs_core_write(h, data, 100), 100);

    /* Between two writes */
    lose_session();
    CHECK_EQ(udpfs_core_write(h, data + 100, 100), 100);
    CHECK_EQ(fileserver.open_flags, FIO_O_RDWR);
    CHECK(strcmp(fileserver.open_path, "POPS/Game/SLOT0.VMC") == 0);

    /* Under a write, and again under the reopen */
    fileserver.lose_session = 2;
    CHECK_EQ(udpfs_core_write(h, data + 200, sizeof(data) - 200), (int)sizeof(data) - 200);
    CHECK(memcmp(file + 8192, data, sizeof(data)) == 0);
    for (i = 0; i < 8192; i++)
        CHECK_EQ(file[i], 0);

    /* The card may have another size now: it is still the same card */
    lose_session();
    fileserver.size -= 4096;
    expect_read(h, 8192 + (int)sizeof(data), 1000);
    fileserver.lose_session = 1;
    CHECK_EQ(udpfs_core_lseek(h, -16, SEEK_END), fileserver.size - 16);
    expect_read(h, fileserver.size - 16, 16);

    /* It gives up when the server doesn't have the card */
    lose_session();
    fileserver.open_result = -ENOENT;
    CHECK_EQ(udpfs_core_read(h, b, sizeof(b)), -ENOENT);
    CHECK_EQ(udpfs_core_write(h, b, sizeof(b)), -ENOENT);
    fileserver.open_result = 0;
    CHECK_EQ(udpfs_core_lseek(h, 0, SEEK_SET), 0);
    CHECK_EQ(udpfs_core_close(h), 0);
    CHECK_EQ(fileserver.open_handles, 0);
}
#else
/* A file open for writing isn't reopened: what it had written may be lost */
static void test_reopen_not_writable(void)
{
    static const int modes[] = {FIO_O_WRONLY, FIO_O_RDWR};
    uint8_t b[16] = {0};
    unsigned int i;

    for (i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
        int32_t h;
        fileserver_start(1 << 20);
        h = open_file("MC1.vmc", modes[i]);
        lose_session();
        CHECK_EQ(udpfs_core_read(h, b, sizeof(b)), -EBADF);
        CHECK_EQ(udpfs_core_write(h, b, sizeof(b)), -EBADF);
        CHECK_EQ(udpfs_core_lseek(h, 0, SEEK_SET), -EBADF);
        CHECK_EQ(requests[UDPFS_MSG_OPEN_REQ], 1);
        CHECK_EQ(udpfs_core_close(h), -EBADF);
    }
}
#endif

/* A reopen must not create or truncate, whatever the first open's flags */
static void test_reopen_flags(void)
{
    int32_t h;

    fileserver_start(1 << 20);
    h = open_file("a.bin", FIO_O_RDONLY | FIO_O_CREAT | FIO_O_TRUNC);
    lose_session();
    expect_read(h, 0, 16);
    CHECK_EQ(fileserver.open_flags, FIO_O_RDONLY);
    CHECK_EQ(udpfs_core_close(h), 0);
}

/* Closing a file from a lost session frees its place without a request */
static void test_reopen_close(void)
{
    int i;

    fileserver_start(1 << 20);
    for (i = 0; i < 64; i++) {
        int32_t h = open_file("a.bin", FIO_O_RDONLY);
        lose_session();
        CHECK_EQ(udpfs_core_close(h), -EBADF);
    }
    CHECK_EQ(requests[UDPFS_MSG_CLOSE_REQ], 0);
}

int main(void)
{
    CHECK_EQ(sizeof(udpfs_msg_dread_req_t), 12);
    CHECK_EQ(sizeof(udpfs_msg_dread_reply_t), 48);
    CHECK_EQ(sizeof(udpfs_dread_entry_t), 44);
    CHECK_EQ(udpfs_core_init(), 0);
    RUN(test_paged);
    RUN(test_old_server);
    RUN(test_slots);
    RUN(test_malformed);
    RUN(test_iso_boot);
    RUN(test_invalid_transfer_counts);
    RUN(test_reopen_idle);
    RUN(test_reopen_during_read);
    RUN(test_reopen_reused_handles);
    RUN(test_reopen_size_changed);
#ifdef FEATURE_UDPFS_POPS
    RUN(test_reopen_writable);
#else
    RUN(test_reopen_not_writable);
#endif
    RUN(test_reopen_flags);
    RUN(test_reopen_close);
    udpfs_core_exit();
    return DONE("core");
}
#else
static udpfs_msg_result_reply_t *posted;
static uint32_t posts, waits;

int udprdma_post_recv_wait(udprdma_socket_t *s, uint32_t *id, void *buf, uint32_t size,
                           void *hdr, uint32_t hsize, uint32_t timeout_ms)
{
    CHECK(s == &socket);
    if (buf) {
        CHECK_EQ(size, 1024);
    } else {
        CHECK(!size && timeout_ms > 0);
    }
    CHECK_EQ(hsize, sizeof(*posted));
    posted = hdr;
    *id = ++posts;
    return UDPRDMA_OK;
}

int udprdma_send_msg(udprdma_socket_t *s, uint32_t id, const void *hdr, uint32_t hsize,
                     const void *data, uint32_t size, uint32_t flags)
{
    const udpfs_msg_bread_req_t *req = hdr;
    CHECK(s == &socket && id == posts && !data && !size && !flags);
    CHECK_EQ(hsize, sizeof(*req));
    CHECK_EQ(req->msg_type, UDPFS_MSG_BREAD_REQ);
    CHECK_EQ(req->handle, posts > 2 ? 0 : -1);
    CHECK_EQ(req->sector_count, posts > 2 ? 2 : 0);
    return UDPRDMA_OK;
}

int udprdma_wait_recv(udprdma_socket_t *s, uint32_t id, uint32_t timeout_ms, uint32_t *len)
{
    CHECK(s == &socket && id == posts);
    if (posts <= 2)
        CHECK(timeout_ms > 0);
    if (++waits == 1)
        return UDPRDMA_ERR_TIMEOUT;
    if (waits == 2) {
        CHECK_EQ(id, 1);
        lose_session();
        return UDPRDMA_ERR_SESSION;
    }
    posted->msg_type = UDPFS_MSG_RESULT_REPLY;
    posted->result = posts > 2 ? 512 : -EBADF;
    *len = sizeof(*posted);
    return posts > 2 ? 512 : 0;
}

int udprdma_cancel_recv(udprdma_socket_t *s, uint32_t id)
{
    (void)s;
    (void)id;
    CHECK(0);
    return 0;
}

int main(void)
{
    CHECK_EQ(udpfs_core_init(), 0);
    CHECK_EQ(posts, 2);
    CHECK_EQ(socket.gen, 1);
    CHECK(udpfs_core_handle_ok(0));
    CHECK(udpfs_core_handle_ok(7));
    CHECK(!udpfs_core_handle_ok(-1));
#ifdef FEATURE_UDPFS_BD
    {
        uint8_t buf[1024];
        CHECK_EQ(udpfs_core_bread(0, 0, buf, 2, 512), 1);
    }
#endif
    lose_session();
    CHECK(!udpfs_core_handle_ok(0));
    CHECK(!udpfs_core_handle_ok(7));
    return DONE("in-game core");
}
#endif
