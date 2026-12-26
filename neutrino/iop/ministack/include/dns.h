#ifndef DNS_H
#define DNS_H

#include <stdint.h>

#include "dns_proto.h"

/* Set the DNS server queries go to (0 = none: every lookup fails). */
void dns_set_server(uint32_t server);
uint32_t dns_get_server(void);

/**
 * Look up name's IPv4 address. Blocks for up to about 10 s (4 sends, with
 * waits of 1, 2, 3 and 4 s). Run it from a module's start or a thread,
 * never from an interrupt or the smap RX thread.
 *
 * One lookup at a time: a second caller while one runs gets DNS_FAILED.
 *
 * @param ip set on success
 * @return 0, or one of the DNS_* errors (DNS_NOT_OURS = no reply at all)
 */
int dns_resolve(const char *name, uint32_t *ip);

#endif
