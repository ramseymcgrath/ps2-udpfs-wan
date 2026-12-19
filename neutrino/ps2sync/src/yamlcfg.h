/* Reads single settings out of nhddl.yaml ("name: value" lines). Pure C. */
#ifndef YAMLCFG_H
#define YAMLCFG_H

#include <stdint.h>

/*
 * Find "name: value" in text (len bytes, not NUL-terminated) and copy the
 * value to out (n bytes, NUL-terminated). Leading blanks, a trailing
 * "# comment", trailing blanks and one pair of matching quotes are dropped. Lines that are commented out
 * ("#name: ...") or disabled the NHDDL way ("$name: ...") do not count, nor
 * does an empty value. The last match wins.
 *
 * Returns 1 if found, 0 if not, -1 if the value does not fit in out.
 */
int yamlcfg_get(const char *text, uint32_t len, const char *name, char *out, uint32_t n);

/*
 * The udpfs servers to try: udpfs_servers if it is set, otherwise
 * udpfs_server. Older ps2sync and NHDDL builds read only udpfs_server, and
 * those builds can't parse a list. A PS2 that still boots one of them keeps
 * a single entry there and puts its list in udpfs_servers.
 *
 * An empty or overlong udpfs_servers falls back to udpfs_server.
 * Returns 1 if either was found, otherwise what yamlcfg_get returned
 * (-1 if a value was too long).
 */
int yamlcfg_server(const char *text, uint32_t len, char *out, uint32_t n);

#endif
