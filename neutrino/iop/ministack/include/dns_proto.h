#ifndef DNS_PROTO_H
#define DNS_PROTO_H

/*
 * DNS (RFC 1035) A-record query building and reply parsing. Pure logic, no
 * IOP dependencies, so it is host-tested (ministack/tests/host).
 *
 * Addresses are host byte order (192.168.1.2 == 0xC0A80102).
 */

#include <stddef.h>
#include <stdint.h>

#define DNS_PORT     53
#define DNS_MAX_NAME 253 /* "host.example.com", without a trailing dot */
/* A query: header, the name as labels (one byte more than the dotted
 * form, plus the root label), type and class */
#define DNS_MAX_QUERY (12 + DNS_MAX_NAME + 2 + 4)
/* Largest reply taken: plain UDP DNS without EDNS (we send no OPT record,
 * so a server must not send more; it truncates instead) */
#define DNS_MAX_MSG 512

/* dns_parse results */
#define DNS_OK        0
#define DNS_NOT_OURS  -1 /* malformed, or not the reply to our query: keep waiting */
#define DNS_NO_ADDR   -2 /* the name does not exist or has no IPv4 address */
#define DNS_FAILED    -3 /* the server could not answer (SERVFAIL, REFUSED, truncated...) */

/**
 * Whether name can be looked up: 1 to DNS_MAX_NAME characters, labels of
 * 1 to 63 letters, digits, '-' or '_' separated by single dots, and a last
 * label that is not all digits (so a mistyped address such as "192.168.1"
 * is never sent to DNS).
 * @return 1 or 0
 */
int dns_name_ok(const char *name);

/**
 * Build a recursive query for name's A record.
 * @return message length, or -1 when name is not dns_name_ok or cap is
 *         too small
 */
int dns_build_query(uint8_t *buf, size_t cap, uint16_t id, const char *name);

/**
 * Parse a reply to the query dns_build_query made for id and name. Follows
 * CNAMEs within the answer section.
 * @param ip set to the first address on DNS_OK
 * @return DNS_OK, DNS_NOT_OURS, DNS_NO_ADDR or DNS_FAILED
 */
int dns_parse(const uint8_t *buf, size_t len, uint16_t id, const char *name, uint32_t *ip);

#endif
