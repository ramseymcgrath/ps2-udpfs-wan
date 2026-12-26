#ifndef UDPFS_V2_SERVERS_H
#define UDPFS_V2_SERVERS_H

#include "ministack_netcfg.h"

#define UDPFS_SERVER_FAST_TIMEOUT_MS 3000

/* Both callbacks return 0 on success. resolve looks a name up once, or until
 * it works when retry is set. Only the last valid entry gets retry, and only
 * without a timeout. */
typedef int (*udpfs_resolve_fn)(void *ctx, const char *name, int retry, uint32_t *ip);
typedef int (*udpfs_connect_fn)(void *ctx, uint32_t ip, uint16_t port, uint32_t timeout_ms);

/* Returns 0 if an entry answered, 1 if broadcast should be used, or -1
 * if valid entries were tried and none answered. */
int udpfs_try_servers(const char *list, uint32_t timeout_ms, udpfs_resolve_fn resolve,
                      udpfs_connect_fn connect, void *ctx, udpfs_servers_report_t *report);

const char *udpfs_server_reason(uint32_t result);

#endif
