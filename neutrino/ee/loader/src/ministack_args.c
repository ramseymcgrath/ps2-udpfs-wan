#include <stdio.h>
#include <string.h>

#include "ministack_args.h"

#define MAX_ADDR_LEN 15 /* "255.255.255.255" */
/* "<addr>,mask=<addr>,gw=<addr>,dns=<addr>" */
#define MAX_SPEC_LEN (MAX_ADDR_LEN + 1 + 5 + MAX_ADDR_LEN + 1 + 3 + MAX_ADDR_LEN + 1 + 4 + MAX_ADDR_LEN)

/* "a.b.c.d": four parts of one to three digits, each at most 255 */
static int is_addr(const char *s)
{
    int parts = 0, digits = 0, v = 0;

    for (;; s++) {
        if (*s >= '0' && *s <= '9') {
            v = v * 10 + (*s - '0');
            if (++digits > 3 || v > 255)
                return 0;
        } else if (*s == '.' || *s == 0) {
            if (digits == 0)
                return 0;
            parts++;
            digits = 0;
            v = 0;
            if (*s == 0)
                return parts == 4;
        } else {
            return 0;
        }
    }
}

int ministack_args_set_ip(const char *args, int arg_len, const char *addr, char *out, int out_size)
{
    int i, n, alen, dhcp = 0;

    for (i = 0; i < arg_len; i += strlen(&args[i]) + 1) {
        const char *a = &args[i];
        if (!strncmp(a, "ip=", 3))
            dhcp = !strcmp(a + 3, "dhcp"); /* the last ip= wins, as in ministack */
    }
    if (!dhcp)
        return 0; /* static or default address configured */

    alen = strlen(addr);
    if (alen == 0 || alen > MAX_SPEC_LEN || addr[0] == ',' || 3 + alen + 1 > out_size)
        return -1;
    /* "ip=" + addr, each comma becoming an argument separator */
    memcpy(out, "ip=", 3);
    memcpy(&out[3], addr, alen + 1);
    n = 3 + alen + 1;
    for (i = 3; i < n - 1; i++)
        if (out[i] == ',')
            out[i] = 0;
    /* Every piece must be a well-formed address. ministack would quietly turn
     * a bad one into something else (DHCP, or a guessed mask). */
    for (i = 0; i < n; i += strlen(&out[i]) + 1) {
        const char *a = &out[i];
        if (i == 0)
            a += 3;
        else if (!strncmp(a, "mask=", 5))
            a += 5;
        else if (!strncmp(a, "gw=", 3))
            a += 3;
        else if (!strncmp(a, "dns=", 4))
            a += 4;
        else
            return -1;
        if (!is_addr(a))
            return -1;
    }

    for (i = 0; i < arg_len; i += strlen(&args[i]) + 1) {
        const char *a = &args[i];
        int len = strlen(a) + 1;
        if (!strncmp(a, "ip=", 3) || !strncmp(a, "dhcp_prev=", 10) || !strncmp(a, "mask=", 5) ||
            !strncmp(a, "gw=", 3) || !strncmp(a, "dns=", 4))
            continue;
        if (n + len > out_size)
            return -1;
        memcpy(&out[n], a, len);
        n += len;
    }
    return n;
}

int modargs_set(const char *args, int arg_len, const char *prefix, const char *value, char *out, int out_size)
{
    int i, n = 0, plen = strlen(prefix), vlen = strlen(value);

    if (vlen == 0)
        return -1;
    for (i = 0; i < arg_len; i += strlen(&args[i]) + 1) {
        const char *a = &args[i];
        int len = strlen(a) + 1;
        if (!strncmp(a, prefix, plen))
            continue;
        if (n + len > out_size)
            return -1;
        memcpy(&out[n], a, len);
        n += len;
    }
    if (n + plen + vlen + 1 > out_size)
        return -1;
    memcpy(&out[n], prefix, plen);
    memcpy(&out[n + plen], value, vlen + 1);
    return n + plen + vlen + 1;
}

int ministack_args_dhcp(const char *args, int arg_len)
{
    int i, dhcp = 0;

    /* As in ministack's _start, the last ip= wins, and "dhcp" and anything it
     * can't parse mean DHCP. is_addr is stricter than ministack's parser, so a
     * doubtful address counts as DHCP (the full build is the safe choice).
     * ministack's parser returns 0.0.0.0 for an invalid address. */
    for (i = 0; i < arg_len; i += strlen(&args[i]) + 1) {
        const char *a = &args[i];
        if (!strncmp(a, "ip=", 3))
            dhcp = !is_addr(a + 3) || strspn(a + 3, "0.") == strlen(a + 3);
    }
    return dhcp;
}

const char *modargs_get(const char *args, int arg_len, const char *prefix)
{
    const char *v = NULL;
    int i, plen = strlen(prefix);

    for (i = 0; i < arg_len; i += strlen(&args[i]) + 1)
        if (!strncmp(&args[i], prefix, plen))
            v = &args[i + plen]; /* the last one wins, as in the modules */
    return v;
}

int udpfs_server_first(const char *value, char *out, int out_size)
{
    const char *start = value + strspn(value, ", \t");
    size_t len;

    if (!*start)
        return -1;
    if (strchr(value, ',') == NULL)
        return 0;
    len = strcspn(start, ",");
    while (len && (start[len - 1] == ' ' || start[len - 1] == '\t'))
        len--;
    if (out_size <= 0 || len >= (size_t)out_size)
        return -1;
    memcpy(out, start, len);
    out[len] = 0;
    return (int)len;
}

/* Length of the host part of a server= value (up to ':' or the end) */
static int host_len(const char *v)
{
    const char *c = strchr(v, ':');
    return c != NULL ? (int)(c - v) : (int)strlen(v);
}

int udpfs_server_is_name(const char *value)
{
    int i, n = host_len(value);

    /* udpfs only looks a server= up when it is not an address and has a
     * letter (na_parse_host). An address has none. */
    for (i = 0; i < n; i++) {
        char c = value[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))
            return 1;
    }
    return 0;
}

int udpfs_server_pin(const char *value, const char *looked_up, uint32_t ip, char *out, int out_size)
{
    int i, n = host_len(value), port_len, alen;
    char addr[16];

    if (!udpfs_server_is_name(value) || ip == 0 || ip == 0xFFFFFFFF || n != host_len(looked_up))
        return 0;
    for (i = 0; i < n; i++) {
        char a = value[i], b = looked_up[i];
        if (a >= 'A' && a <= 'Z')
            a += 'a' - 'A';
        if (b >= 'A' && b <= 'Z')
            b += 'a' - 'A';
        if (a != b)
            return 0;
    }
    alen = snprintf(addr, sizeof(addr), "%u.%u.%u.%u", (unsigned)(ip >> 24), (unsigned)(ip >> 16) & 0xff,
                    (unsigned)(ip >> 8) & 0xff, (unsigned)ip & 0xff);
    port_len = strlen(&value[n]); /* ":port", or nothing */
    if (alen + port_len + 1 > out_size)
        return -1;
    memcpy(out, addr, alen);
    memcpy(&out[alen], &value[n], port_len + 1);
    return alen + port_len;
}
