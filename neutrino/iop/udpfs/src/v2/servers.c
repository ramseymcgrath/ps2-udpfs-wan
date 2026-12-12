#include "servers.h"
#include "netargs.h"
#include "wire2.h"

int udpfs_try_servers(const char *list, uint32_t timeout_ms, udpfs_resolve_fn resolve,
                      udpfs_connect_fn connect, void *ctx, udpfs_servers_report_t *report)
{
    char names[UDPFS_SERVERS_MAX][NA_MAX_HOST + 1];
    int i, last = -1;

    /* Clear the entire devctl payload, including padding. */
    for (i = 0; i < (int)sizeof(*report); i++)
        ((unsigned char *)report)[i] = 0;
    report->chosen = -1;

    while (report->count < UDPFS_SERVERS_MAX) {
        udpfs_server_entry_t *entry = &report->entries[report->count];
        size_t len = na_next_server(&list, entry->text, sizeof(entry->text));
        if (!len)
            break;
        i = report->count++;
        if (len >= sizeof(entry->text)) {
            entry->text[sizeof(entry->text) - 4] = '.';
            entry->text[sizeof(entry->text) - 3] = '.';
            entry->text[sizeof(entry->text) - 2] = '.';
            entry->result = UDPFS_SERVER_BAD_ENTRY;
            continue;
        }

        names[i][0] = 0;
        entry->port = W2_DATA_PORT;
        if (na_parse_server(entry->text, &entry->ip, &entry->port) != 0 &&
            na_parse_host(entry->text, names[i], &entry->port) != 0) {
            entry->result = UDPFS_SERVER_BAD_ENTRY;
            continue;
        }
        last = i;
    }
    while (na_next_server(&list, NULL, 0))
        report->ignored++;
    if (last < 0)
        return 1;

    for (i = 0; i <= last; i++) {
        udpfs_server_entry_t *entry = &report->entries[i];
        uint32_t wait_ms = i < last ? UDPFS_SERVER_FAST_TIMEOUT_MS : timeout_ms;
        if (entry->result == UDPFS_SERVER_BAD_ENTRY)
            continue;
        if (names[i][0]) {
            entry->detail = resolve(ctx, names[i], wait_ms == 0, &entry->ip);
            if (entry->detail) {
                entry->result = UDPFS_SERVER_LOOKUP_FAILED;
                continue;
            }
        }
        entry->detail = connect(ctx, entry->ip, entry->port, wait_ms);
        if (!entry->detail) {
            entry->result = UDPFS_SERVER_ANSWERED;
            report->chosen = i;
            return 0;
        }
        entry->result = UDPFS_SERVER_NO_ANSWER;
    }
    return -1;
}

const char *udpfs_server_reason(uint32_t result)
{
    switch (result) {
        case UDPFS_SERVER_BAD_ENTRY:
            return "bad entry";
        case UDPFS_SERVER_LOOKUP_FAILED:
            return "lookup failed";
        case UDPFS_SERVER_NO_ANSWER:
            return "no answer";
        default:
            return 0;
    }
}
