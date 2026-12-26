/*
 * The driver for PS1 games (iop/pops: its "mass" device on udpfs_core)
 * against the Go v2 server, used the way POPStarter and POPS use it.
 *   popsharness <server ip:port> <local copy of the game> <command that restarts the server> <local copy of the save>
 * The server has POPS/Game.VCD, and lets clients write POPS/<folder>/<name>.VMC.
 */
#define _GNU_SOURCE
#include <iomanX.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <thbase.h>
#include <thsemap.h>
#include <unistd.h>

#include "hostconn.h"
#include "mass.h"
#include "udpfs_core.h"
#include "udprdma.h"

#define CARD_SIZE (128 * 1024)

#define EXPECT(got, want)                                                                 \
    do {                                                                                  \
        long long g_ = (got), w_ = (want);                                                \
        if (g_ != w_) {                                                                   \
            printf("%s:%d: %s is %lld, not %lld\n", __FILE__, __LINE__, #got, g_, w_);    \
            exit(1);                                                                      \
        }                                                                                 \
    } while (0)

/* The IOP kernel */
static sem_t semas[8];
static int sema_count;
static iomanX_iop_device_t *mass;

int CreateSema(iop_sema_t *sem)
{
    sem_init(&semas[sema_count], 0, sem->initial);
    return sema_count++;
}

int WaitSema(int sem)
{
    return sem_wait(&semas[sem]);
}

int SignalSema(int sem)
{
    return sem_post(&semas[sem]);
}

int DelayThread(int usec)
{
    return usleep(usec);
}

int DelDrv(const char *name)
{
    (void)name;
    return 0;
}

int AddDrv(iomanX_iop_device_t *device)
{
    mass = device;
    return device->ops->init(device) < 0 ? -1 : 0;
}

int ms_dns_resolve(const char *name, uint32_t *ip)
{
    (void)name;
    (void)ip;
    return -1;
}

/* The transport: src/udprdma.c on the IOP, hostconn here. Both run conn.c */
struct udprdma_socket {
    hostconn_t h;
    uint32_t ip;
    uint16_t port;
};
static struct udprdma_socket g_sock;

udprdma_socket_t *udprdma_create(uint16_t port)
{
    (void)port;
    return &g_sock;
}

void udprdma_destroy(udprdma_socket_t *s)
{
    (void)s;
}

void udprdma_config(udprdma_socket_t *s, uint32_t ip, uint16_t port, const uint8_t *key)
{
    (void)key;
    s->ip = ip;
    s->port = port;
}

int udprdma_connect(udprdma_socket_t *s, uint16_t hint, uint32_t timeout_ms)
{
    return hc_open(&s->h, s->ip, s->port, hint, timeout_ms) == 0 ? UDPRDMA_OK : UDPRDMA_ERR_TIMEOUT;
}

int udprdma_is_connected(udprdma_socket_t *s)
{
    int state = s != NULL ? conn_state(&s->h.c) : 0;
    return s != NULL && (state == CONN_S_UP || state == CONN_S_RESUMING);
}

uint32_t udprdma_get_peer_ip(udprdma_socket_t *s)
{
    return s->ip;
}

uint16_t udprdma_get_payload(udprdma_socket_t *s)
{
    return s->h.c.payload;
}

uint32_t udprdma_session_gen(udprdma_socket_t *s)
{
    return conn_session_gen(&s->h.c);
}

void udprdma_get_rtt(udprdma_socket_t *s, uint32_t *srtt_ms, uint32_t *retx)
{
    (void)s;
    *srtt_ms = *retx = 0;
}

static int map_err(int r)
{
    return r == CONN_ESESSION ? UDPRDMA_ERR_SESSION : r < 0 ? UDPRDMA_ERR_INVAL : r;
}

int udprdma_post_recv_wait(udprdma_socket_t *s, uint32_t *id, void *buf, uint32_t size, void *hdr, uint32_t hdr_size, uint32_t timeout_ms)
{
    int r = hc_post_wait(&s->h, buf, size, hdr, hdr_size, id, timeout_ms);
    return r < 0 ? map_err(r) : UDPRDMA_OK;
}

int udprdma_send_msg(udprdma_socket_t *s, uint32_t id, const void *hdr, uint32_t hdr_size, const void *data, uint32_t size, uint32_t flags)
{
    int r = conn_send(&s->h.c, id, hdr, hdr_size, data, size, flags & UDPRDMA_F_MUTATING);
    return r < 0 ? map_err(r) : UDPRDMA_OK;
}

int udprdma_wait_recv(udprdma_socket_t *s, uint32_t id, uint32_t timeout_ms, uint32_t *hdr_len)
{
    return map_err(hc_wait_timeout(&s->h, id, timeout_ms, hdr_len));
}

int udprdma_cancel_recv(udprdma_socket_t *s, uint32_t id)
{
    return map_err(hc_cancel(&s->h, id));
}

int udprdma_call(udprdma_socket_t *s, const void *hdr, uint32_t hdr_size, const void *data, uint32_t size, void *rbuf, uint32_t rbuf_size,
                 void *rhdr, uint32_t rhdr_size, uint32_t flags, uint32_t *rhdr_len)
{
    return map_err(hc_call(&s->h, hdr, hdr_size, data, size, rbuf, rbuf_size, rhdr, rhdr_size, flags & UDPRDMA_F_MUTATING, rhdr_len));
}

/* As the driver's network thread, which is slower than the first request */
static void *start_net(void *arg)
{
    char server[64];
    char *argv[] = {NULL, server};
    snprintf(server, sizeof(server), "server=%s", (char *)arg);
    usleep(300 * 1000);
    udpfs_core_parse_args(2, argv);
    EXPECT(udpfs_core_init(), 0);
    mass_ready();
    return NULL;
}

static uint8_t *load(const char *path, int *size)
{
    FILE *f = fopen(path, "rb");
    uint8_t *data;
    EXPECT(f != NULL, 1);
    fseek(f, 0, SEEK_END);
    *size = (int)ftell(f);
    rewind(f);
    data = malloc(*size);
    EXPECT(fread(data, 1, *size, f), *size);
    fclose(f);
    return data;
}

static void read_sectors(iomanX_iop_file_t *game, const uint8_t *want, int size, int count)
{
    static uint8_t buf[32 * 1024 + 3];
    while (count-- > 0) {
        int length = 512 << (rand() % 7), at = (rand() % ((size - length) / 512)) * 512;
        uint8_t *to = buf + rand() % 4; /* POPS' buffers needn't be aligned */
        EXPECT(mass->ops->lseek(game, at, SEEK_SET), at);
        EXPECT(mass->ops->read(game, to, length), length);
        EXPECT(memcmp(to, want + at, length), 0);
    }
}

static void write_sectors(iomanX_iop_file_t *card, uint8_t *want, int count)
{
    uint8_t sector[512];
    while (count-- > 0) {
        int at = (rand() % (CARD_SIZE / 512)) * 512;
        memset(want + at, rand(), 512);
        EXPECT(mass->ops->lseek(card, at, SEEK_SET), at);
        EXPECT(mass->ops->write(card, want + at, 512), 512);
        at = (rand() % (CARD_SIZE / 512)) * 512;
        EXPECT(mass->ops->lseek(card, at, SEEK_SET), at);
        EXPECT(mass->ops->read(card, sector, 512), 512);
        EXPECT(memcmp(sector, want + at, 512), 0);
    }
}

int main(int argc, char *argv[])
{
    static uint8_t card_data[CARD_SIZE];
    iomanX_iop_file_t dir = {0}, game = {0}, card = {0}, other = {0};
    iox_dirent_t entry;
    iox_stat_t stat;
    pthread_t thread;
    uint8_t *want;
    FILE *out;
    int i, size, found = 0;

    if (argc != 5)
        return 2;
    want = load(argv[2], &size);
    EXPECT(mass_init(), 0);
    pthread_create(&thread, NULL, start_net, argv[1]);

    /* Finds the game */
    EXPECT(mass->ops->getstat(&other, "/POPS/Game.VCD", &stat), 0);
    EXPECT(stat.size, size);
    EXPECT(stat.mode & FIO_S_IFMT, FIO_S_IFREG);
    EXPECT(mass->ops->dopen(&dir, "/POPS"), 0);
    while ((i = mass->ops->dread(&dir, &entry)) > 0)
        found += strcmp(entry.name, "Game.VCD") == 0;
    EXPECT(i, 0);
    EXPECT(found, 1);
    EXPECT(mass->ops->dclose(&dir), 0);
    EXPECT(mass->ops->open(&game, "/POPS/Game.VCD", FIO_O_RDONLY, 0), 1);
    EXPECT(mass->ops->lseek(&game, 0, SEEK_END), size);
    read_sectors(&game, want, size, 60);

    /* Makes its folder and memory card */
    EXPECT(mass->ops->open(&card, "/POPS/Game/SLOT0.VMC", FIO_O_RDWR, 0), -4);
    EXPECT(mass->ops->mkdir(&other, "/POPS/Game", 0), 0);
    EXPECT(mass->ops->mkdir(&other, "/POPS/Game", 0), 0); /* the server takes an existing folder */
    EXPECT(mass->ops->open(&card, "/POPS/Game/SLOT0.VMC", FIO_O_RDWR | FIO_O_CREAT, 0), 1);
    for (i = 0; i < CARD_SIZE; i += 8192)
        EXPECT(mass->ops->write(&card, card_data + i, 8192), 8192);
    EXPECT(mass->ops->close(&card), 0);

    /* Plays and saves, also over a restart of the server */
    EXPECT(mass->ops->open(&card, "/POPS/Game/SLOT0.VMC", FIO_O_RDWR, 0), 1);
    for (i = 0; i < 6; i++) {
        if (i == 2 || i == 4)
            EXPECT(system(argv[3]), 0);
        if (i == 4)
            write_sectors(&card, card_data, 20); /* the card is the first to notice */
        read_sectors(&game, want, size, 20);
        write_sectors(&card, card_data, 20);
    }
    EXPECT(conn_session_gen(&g_sock.h.c) >= 2, 1);

    /* Nothing else can be written */
    EXPECT(mass->ops->open(&other, "/POPS/Game.VCD", FIO_O_RDWR, 0), -7);
    EXPECT(mass->ops->remove(&other, "/POPS/Game.VCD"), -7);
    EXPECT(mass->ops->mkdir(&other, "/Other", 0), -7);
    EXPECT(mass->ops->close(&card), 0);
    EXPECT(mass->ops->close(&game), 0);

    out = fopen(argv[4], "wb");
    EXPECT(out != NULL, 1);
    EXPECT(fwrite(card_data, 1, CARD_SIZE, out), CARD_SIZE);
    fclose(out);
    free(want);
    hc_close(&g_sock.h);
    printf("pops: %u session changes\n", (unsigned)conn_session_gen(&g_sock.h.c));
    return 0;
}
