#include <string.h>

#include "check.h"
#include "servers.h"
#include "wire2.h"

typedef char report_size_check[sizeof(udpfs_servers_report_t) < 512 ? 1 : -1];

#define FIRST_IP 0xc0a8010au
#define SECOND_IP 0xcb007107u
#define USUAL_TIMEOUT_MS 15000

typedef struct
{
    uint32_t ip;
    uint16_t port;
    uint32_t timeout;
} attempt_t;

typedef struct
{
    uint32_t answer_ip;
    int resolve_error;
    int lookups, retry, connects;
    char name[64];
    attempt_t attempts[UDPFS_SERVERS_MAX];
} fake_t;

static int resolve(void *ctx, const char *name, int retry, uint32_t *ip)
{
    fake_t *fake = ctx;
    fake->lookups++;
    fake->retry = retry;
    snprintf(fake->name, sizeof(fake->name), "%s", name);
    if (fake->resolve_error)
        return fake->resolve_error;
    *ip = SECOND_IP;
    return 0;
}

static int connect_to(void *ctx, uint32_t ip, uint16_t port, uint32_t timeout)
{
    fake_t *fake = ctx;
    CHECK(fake->connects < UDPFS_SERVERS_MAX);
    if (fake->connects < UDPFS_SERVERS_MAX)
        fake->attempts[fake->connects++] = (attempt_t){ip, port, timeout};
    return ip == fake->answer_ip ? 0 : -7;
}

static void test_single_address(void)
{
    udpfs_servers_report_t report;
    fake_t fake = {.answer_ip = FIRST_IP};

    CHECK_EQ(udpfs_try_servers("192.168.1.10", USUAL_TIMEOUT_MS, resolve, connect_to, &fake, &report), 0);
    CHECK_EQ(report.count, 1);
    CHECK_EQ(report.chosen, 0);
    CHECK_EQ(report.entries[0].result, UDPFS_SERVER_ANSWERED);
    CHECK_EQ(report.entries[0].ip, FIRST_IP);
    CHECK_EQ(report.entries[0].port, W2_DATA_PORT);
    CHECK_EQ(fake.lookups, 0);
    CHECK_EQ(fake.connects, 1);
    CHECK_EQ(fake.attempts[0].timeout, USUAL_TIMEOUT_MS);
}

static void test_single_name(void)
{
    static const char name[] = "abcdefghijklmnopqrstuvwxyz.abcdefghijklmnopqrstuvwxyz.abcdefghi";
    static const char suffix[] = ":65535";
    char endpoint[sizeof(name) + sizeof(suffix) - 1];
    udpfs_servers_report_t report;
    fake_t fake = {.answer_ip = SECOND_IP};

    snprintf(endpoint, sizeof(endpoint), "%s%s", name, suffix);
    CHECK_EQ(strlen(name), 63);
    CHECK_EQ(udpfs_try_servers(endpoint, 0, resolve, connect_to, &fake, &report), 0);
    CHECK_EQ(report.chosen, 0);
    CHECK_EQ(report.entries[0].result, UDPFS_SERVER_ANSWERED);
    CHECK(!strcmp(report.entries[0].text, endpoint));
    CHECK(!strcmp(fake.name, name));
    CHECK_EQ(fake.lookups, 1);
    CHECK_EQ(fake.retry, 1);
    CHECK_EQ(fake.connects, 1);
    CHECK_EQ(fake.attempts[0].ip, SECOND_IP);
    CHECK_EQ(fake.attempts[0].port, 65535);
    CHECK_EQ(fake.attempts[0].timeout, 0);
}

static void test_first_answers(void)
{
    udpfs_servers_report_t report;
    fake_t fake = {.answer_ip = FIRST_IP};

    CHECK_EQ(udpfs_try_servers("192.168.1.10:123,ps2.example.com", USUAL_TIMEOUT_MS,
                               resolve, connect_to, &fake, &report), 0);
    CHECK_EQ(report.count, 2);
    CHECK_EQ(report.chosen, 0);
    CHECK_EQ(report.entries[0].result, UDPFS_SERVER_ANSWERED);
    CHECK_EQ(report.entries[1].result, UDPFS_SERVER_NOT_TRIED);
    CHECK_EQ(fake.lookups, 0);
    CHECK_EQ(fake.connects, 1);
    CHECK_EQ(fake.attempts[0].port, 123);
    CHECK_EQ(fake.attempts[0].timeout, 3000);
}

static void test_second_answers(void)
{
    udpfs_servers_report_t report;
    fake_t fake = {.answer_ip = SECOND_IP};

    CHECK_EQ(udpfs_try_servers(", 192.168.1.10:123 , ,\tps2.example.com:456\t, ",
                               USUAL_TIMEOUT_MS, resolve, connect_to, &fake, &report), 0);
    CHECK_EQ(report.count, 2);
    CHECK_EQ(report.chosen, 1);
    CHECK_EQ(report.entries[0].result, UDPFS_SERVER_NO_ANSWER);
    CHECK_EQ(report.entries[0].detail, -7);
    CHECK_EQ(report.entries[1].result, UDPFS_SERVER_ANSWERED);
    CHECK(!strcmp(report.entries[1].text, "ps2.example.com:456"));
    CHECK(!strcmp(fake.name, "ps2.example.com"));
    CHECK_EQ(fake.lookups, 1);
    CHECK_EQ(fake.retry, 0);
    CHECK_EQ(fake.connects, 2);
    CHECK_EQ(fake.attempts[0].ip, FIRST_IP);
    CHECK_EQ(fake.attempts[0].port, 123);
    CHECK_EQ(fake.attempts[0].timeout, 3000);
    CHECK_EQ(fake.attempts[1].ip, SECOND_IP);
    CHECK_EQ(fake.attempts[1].port, 456);
    CHECK_EQ(fake.attempts[1].timeout, USUAL_TIMEOUT_MS);
}

static void test_all_fail(void)
{
    udpfs_servers_report_t report;
    fake_t fake = {.resolve_error = -8};

    CHECK_EQ(udpfs_try_servers("bad entry, ps2.example.com, 192.168.1.10, 0.0.0.0",
                               0, resolve, connect_to, &fake, &report), -1);
    CHECK_EQ(report.count, 4);
    CHECK_EQ(report.chosen, -1);
    CHECK(!strcmp(report.entries[0].text, "bad entry"));
    CHECK_EQ(report.entries[0].result, UDPFS_SERVER_BAD_ENTRY);
    CHECK(!strcmp(report.entries[1].text, "ps2.example.com"));
    CHECK_EQ(report.entries[1].result, UDPFS_SERVER_LOOKUP_FAILED);
    CHECK_EQ(report.entries[1].detail, -8);
    CHECK(!strcmp(report.entries[2].text, "192.168.1.10"));
    CHECK_EQ(report.entries[2].result, UDPFS_SERVER_NO_ANSWER);
    CHECK(!strcmp(report.entries[3].text, "0.0.0.0"));
    CHECK_EQ(report.entries[3].result, UDPFS_SERVER_BAD_ENTRY);
    CHECK_EQ(fake.lookups, 1);
    CHECK_EQ(fake.retry, 0);
    CHECK_EQ(fake.connects, 1);
    CHECK_EQ(fake.attempts[0].timeout, 0);
}

static void test_too_many(void)
{
    udpfs_servers_report_t report;
    fake_t fake = {.answer_ip = FIRST_IP};

    CHECK_EQ(udpfs_try_servers("1.1.1.1,2.2.2.2, ,3.3.3.3,4.4.4.4,192.168.1.10, ,5.5.5.5",
                               USUAL_TIMEOUT_MS, resolve, connect_to, &fake, &report), -1);
    CHECK_EQ(report.count, UDPFS_SERVERS_MAX);
    CHECK_EQ(report.ignored, 2);
    CHECK_EQ(report.chosen, -1);
    CHECK_EQ(fake.connects, UDPFS_SERVERS_MAX);
    for (int i = 0; i < UDPFS_SERVERS_MAX - 1; i++)
        CHECK_EQ(fake.attempts[i].timeout, 3000);
    CHECK_EQ(fake.attempts[3].timeout, USUAL_TIMEOUT_MS);
}

static void test_long_entry(void)
{
    udpfs_servers_report_t report;
    fake_t fake = {.answer_ip = FIRST_IP};
    const char *list = "abcdefghijklmnopqrstuvwxyz.abcdefghijklmnopqrstuvwxyz.abcdefghijklmnopqr,192.168.1.10";

    CHECK_EQ(udpfs_try_servers(list, USUAL_TIMEOUT_MS, resolve, connect_to, &fake, &report), 0);
    CHECK_EQ(report.chosen, 1);
    CHECK_EQ(report.entries[0].result, UDPFS_SERVER_BAD_ENTRY);
    CHECK_EQ(strlen(report.entries[0].text), 71);
    CHECK(!strncmp(report.entries[0].text, list, 68));
    CHECK(!strcmp(report.entries[0].text + 68, "..."));
    CHECK_EQ(fake.lookups, 0);
    CHECK_EQ(fake.connects, 1);
}

static void test_broadcast(void)
{
    udpfs_servers_report_t report;
    fake_t fake = {0};

    CHECK_EQ(udpfs_try_servers(" ,,\t ,", USUAL_TIMEOUT_MS, resolve, connect_to, &fake, &report), 1);
    CHECK_EQ(report.count, 0);
    CHECK_EQ(report.chosen, -1);
    CHECK_EQ(udpfs_try_servers("bad entry, 0.0.0.0", USUAL_TIMEOUT_MS, resolve, connect_to, &fake, &report), 1);
    CHECK_EQ(report.count, 2);
    CHECK_EQ(report.chosen, -1);
    CHECK_EQ(report.entries[0].result, UDPFS_SERVER_BAD_ENTRY);
    CHECK_EQ(report.entries[1].result, UDPFS_SERVER_BAD_ENTRY);
    CHECK_EQ(fake.lookups, 0);
    CHECK_EQ(fake.connects, 0);
}

int main(void)
{
    RUN(test_single_address);
    RUN(test_single_name);
    RUN(test_first_answers);
    RUN(test_second_answers);
    RUN(test_all_fail);
    RUN(test_too_many);
    RUN(test_long_entry);
    RUN(test_broadcast);
    return DONE("test_servers");
}
