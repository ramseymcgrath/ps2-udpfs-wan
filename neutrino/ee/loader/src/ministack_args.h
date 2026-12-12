#ifndef MINISTACK_ARGS_H
#define MINISTACK_ARGS_H

#include <stdint.h>

/**
 * Rewrite ministack's module arguments (NUL-separated strings, arg_len bytes
 * in total) that ask for DHCP (ip=dhcp) to use a fixed address instead:
 * "ip=<addr>" first, then every other argument except ip=, dhcp_prev=, mask=,
 * gw= and dns=.
 *
 * addr is "a.b.c.d", optionally followed by the rest of a lease:
 * "a.b.c.d,mask=a.b.c.d,gw=a.b.c.d,dns=a.b.c.d" (any of them, each becoming
 * its own argument). Without the router ministack cannot reach a server
 * outside its subnet, and without the DNS server it cannot look up a server
 * given by name, so pass them on whenever the lease had them.
 *
 * @return new length written to out (> 0);
 *         0 when args do not ask for DHCP (static ip= or none: left alone,
 *         out untouched);
 *         -1 when addr is malformed (every address in it must be a full
 *         dotted quad) or the result does not fit in out
 */
int ministack_args_set_ip(const char *args, int arg_len, const char *addr, char *out, int out_size);

/**
 * Set one "name=value" argument in a module's arguments (NUL-separated
 * strings, arg_len bytes in total; args may be NULL when arg_len is 0):
 * every argument that starts with prefix ("server=") is dropped and
 * prefix + value is appended.
 *
 * @return new length written to out, or -1 when value is empty or the
 *         result does not fit in out
 */
int modargs_set(const char *args, int arg_len, const char *prefix, const char *value, char *out, int out_size);

/**
 * Whether ministack started with these arguments runs DHCP: the last ip= is
 * "dhcp" or not an address ministack takes. No ip= = its default address.
 * Errs towards 1 for an address in an unusual form.
 */
int ministack_args_dhcp(const char *args, int arg_len);

/**
 * The value of the last argument that starts with prefix ("server="), or
 * NULL when there is none. args may be NULL when arg_len is 0.
 */
const char *modargs_get(const char *args, int arg_len, const char *prefix);

/**
 * The first entry of a server= list, read as udpfs_ioman reads it: entries
 * are split on ',', blanks around them are trimmed and empty ones skipped.
 * A value with a ',' counts as a list even when only one entry is left.
 *
 * @return length written to out (> 0, out NUL-terminated) for a list;
 *         0 for a value with no ',' (out untouched);
 *         -1 when there is no entry or the first one does not fit in out
 */
int udpfs_server_first(const char *value, char *out, int out_size);

/**
 * Whether udpfs would look a server= value up in DNS: its host part (before
 * ':') has a letter. An address never has one.
 */
int udpfs_server_is_name(const char *value);

/**
 * Pin a server= host name to the address it was looked up as: when value
 * names the same host as looked_up (ignoring case and either one's :port),
 * write "a.b.c.d" plus value's own ":port", if any, to out.
 *
 * @return length written (> 0, out NUL-terminated); 0 when value is not a
 *         name, names another host, or ip is 0 or broadcast (out
 *         untouched); -1 when it does not fit in out
 */
int udpfs_server_pin(const char *value, const char *looked_up, uint32_t ip, char *out, int out_size);

#endif
