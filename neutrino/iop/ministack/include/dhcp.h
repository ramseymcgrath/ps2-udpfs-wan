#ifndef DHCP_H
#define DHCP_H

#include "dhcp_proto.h"

/* Leases shorter than this get a warning: they are not renewed */
#define DHCP_SHORT_LEASE_S (4 * 3600)

/**
 * Acquire a lease and set it as ministack's IP address. Blocks: run it from
 * _start, before anything builds packets with our address (udptty, udpfs).
 *
 * The lease is held for the boot only and is never renewed: ministack keeps
 * the address until the next IOP reboot. Renewal (T1/T2) would need a thread
 * or timer, and udpfs caches our address in prebuilt headers, so a changed
 * address would not reach them anyway.
 *
 * A lease shorter than DHCP_SHORT_LEASE_S is logged as a warning.
 *
 * @param prev_ip address from an earlier lease to confirm first (RFC 2131
 *                INIT-REBOOT), 0 = start with DISCOVER
 * @param lease   filled on success, may be NULL
 * @return 0 on success; -1 when no lease was obtained, in which case the
 *         address ministack had before the call is restored
 */
int dhcp_acquire(uint32_t prev_ip, dhcp_reply_t *lease);

#endif
