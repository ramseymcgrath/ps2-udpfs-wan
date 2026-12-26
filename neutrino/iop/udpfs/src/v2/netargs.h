/*
 * Parsers for the udpfs module arguments that name the server and its key
 * (server=, key=). Pure C, no libc, so the host tests build it too.
 */
#ifndef UDPFS_V2_NETARGS_H
#define UDPFS_V2_NETARGS_H

#include <stddef.h>
#include <stdint.h>

#define NA_KEY_LEN 16
#define NA_MAX_HOST 63 /* longest host name taken in server= */

/* "a.b.c.d" or "a.b.c.d:port". *ip is in host byte order. *port is left alone
 * when the string has none. Returns 0, or -1 for anything malformed
 * (0.0.0.0, 255.255.255.255 and port 0 included). */
int na_parse_server(const char *s, uint32_t *ip, uint16_t *port);

/* "host.name" or "host.name:port", for a server= that is not an address:
 * copies the name to host (NA_MAX_HOST + 1 bytes) and sets *port when given.
 * Only the characters and the length are checked here (letters, digits,
 * '-', '_' and '.', at least one letter). ministack checks the rest when it
 * looks the name up. Returns 0, or -1 when s is not such a name. */
int na_parse_host(const char *s, char *host, uint16_t *port);

/* Exactly 2 * NA_KEY_LEN hex digits. Returns 0 or -1. */
int na_parse_key(const char *s, uint8_t key[NA_KEY_LEN]);

/* If a starts with key ("server="), point *val past it and return 1. */
int na_arg_is(const char *a, const char *key, const char **val);

/* Find the next nonempty entry after trimming spaces and tabs. Advances
 * *list and returns the full entry length, or 0 at the end. When cap is
 * nonzero, out gets a NUL-terminated copy that may be truncated. */
size_t na_next_server(const char **list, char *out, size_t cap);

#endif
