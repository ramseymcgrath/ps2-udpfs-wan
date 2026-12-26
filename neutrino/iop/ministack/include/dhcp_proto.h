#ifndef DHCP_PROTO_H
#define DHCP_PROTO_H

/*
 * DHCP (RFC 2131/2132) message building and parsing. Pure logic, no IOP
 * dependencies, so it is host-tested (ministack/tests/host).
 *
 * All IPv4 addresses are host byte order (192.168.1.2 == 0xC0A80102).
 */

#include <stddef.h>
#include <stdint.h>

#define DHCP_SERVER_PORT 67
#define DHCP_CLIENT_PORT 68

/* Largest message we accept: the RFC 2131 minimum every client must take
 * (576-byte IP datagram minus IP and UDP headers). We send no option 57,
 * so a server must not send more. */
#define DHCP_MAX_MSG 548
/* Built messages are padded to the BOOTP minimum. Some servers drop shorter ones. */
#define DHCP_MIN_MSG 300

#define DHCP_FIXED_LEN 236 /* op .. file */
#define DHCP_OPTS_OFF  240 /* after the magic cookie */

enum {
    DHCPDISCOVER = 1,
    DHCPOFFER    = 2,
    DHCPREQUEST  = 3,
    DHCPDECLINE  = 4,
    DHCPACK      = 5,
    DHCPNAK      = 6,
};

typedef struct
{
    uint8_t  type;      /* DHCPOFFER, DHCPACK or DHCPNAK */
    uint32_t yiaddr;    /* offered/assigned address */
    uint32_t server_id; /* option 54, 0 if absent */
    uint32_t lease_s;   /* option 51, 0 if absent */
    uint32_t mask;      /* option 1, 0 if absent */
    uint32_t router;    /* first address of option 3, 0 if absent */
    uint32_t dns;       /* first address of option 6, 0 if absent */
} dhcp_reply_t;

/**
 * Build a client message into buf.
 * @param type      DHCPDISCOVER or DHCPREQUEST
 * @param xid       transaction id
 * @param secs      seconds since the client began acquiring
 * @param mac       client hardware address
 * @param req_ip    option 50 (requested address), 0 = omit
 * @param server_id option 54 (selected server), 0 = omit
 * @return message length (>= DHCP_MIN_MSG), or -1 if cap is too small
 *
 * REQUEST forms (RFC 2131 4.3.2): SELECTING = req_ip + server_id,
 * INIT-REBOOT = req_ip only.
 */
int dhcp_build(uint8_t *buf, size_t cap, uint8_t type, uint32_t xid, uint16_t secs,
               const uint8_t mac[6], uint32_t req_ip, uint32_t server_id);

/**
 * Parse a server reply for our transaction.
 * @return 0 when buf is a well-formed OFFER, ACK or NAK for xid/mac
 *         (OFFER and ACK also carry a non-zero yiaddr), else -1.
 */
int dhcp_parse(const uint8_t *buf, size_t len, uint32_t xid, const uint8_t mac[6],
               dhcp_reply_t *out);

#endif
