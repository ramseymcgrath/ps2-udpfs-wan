#ifndef MS_XFER_H
#define MS_XFER_H

/*
 * What the DHCP client and the DNS resolver share: one request/reply
 * exchange over UDP from a module start or thread, with the reply read by
 * the port's RX handler in the smap RX thread. Full build only.
 *
 * Message buffers: the first two message bytes ride in udp_packet_t.align,
 * the rest is sent from msg + 2 and read into msg + 2, which must be 4-byte
 * aligned (smap moves data in 32-bit words) and have 3 bytes of slack past
 * the message (smap may touch them).
 */

#include <stdint.h>

#include "ministack_udp.h"

#define MS_XFER_PRE_READ 44 /* bytes smap pre-reads: ETH+IP+UDP + pkt.align */

/* For the tx/rx message buffers: msg + 2 must be 4-byte aligned, so each
 * buffer starts on a 4-byte boundary (whatever the sizes before it). The
 * IOP faults on a misaligned 32-bit store, and the host tests cannot see it. */
#define MS_XFER_BUF __attribute__((aligned(4)))
#define MS_XFER_CHECK(type, field) \
    _Static_assert(__builtin_offsetof(type, field) % 4 == 0, #type "." #field " must be 4-byte aligned")

/* Milliseconds since boot (wraps, so only compare differences) */
uint32_t ms_now_ms(void);

/* Send the n-byte message msg (n >= 2) from sock to ip:port. */
void ms_xfer_send(udp_socket_t *sock, udp_packet_t *pkt, uint32_t ip, uint16_t port, const uint8_t *msg,
                  uint16_t n);

/*
 * In an RX handler: when hdr is a plain IPv4 (no options) UDP datagram from
 * src_port whose payload is at least min bytes, read the payload (cut to
 * max bytes) into msg. The UDP length is bounded by the IP length, which
 * handle_rx_ipv4 has checked against the frame.
 * @return the length read, or 0 when the datagram is not taken
 */
uint16_t ms_xfer_recv(const uint8_t *hdr, uint16_t hdr_len, uint16_t src_port, uint16_t min, uint16_t max,
                      uint8_t *msg);

/* Log "ministack: <a><b><c> a.b.c.d" */
void ms_print_ip(const char *a, const char *b, const char *c, uint32_t ip);

#endif
