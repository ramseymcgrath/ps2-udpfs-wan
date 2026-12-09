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

#endif
