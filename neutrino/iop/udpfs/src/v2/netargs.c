#include "netargs.h"

int na_arg_is(const char *a, const char *key, const char **val)
{
    while (*key && *a == *key) {
        a++;
        key++;
    }
    if (*key)
        return 0;
    *val = a;
    return 1;
}

int na_parse_server(const char *s, uint32_t *ip, uint16_t *port)
{
    uint32_t v = 0, part = 0, p = 0;
    int dots = 0, digits = 0;

    for (;; s++) {
        if (*s >= '0' && *s <= '9') {
            part = part * 10 + (uint32_t)(*s - '0');
            if (part > 255 || ++digits > 3)
                return -1;
        } else if (*s == '.' || *s == ':' || *s == 0) {
            if (digits == 0)
                return -1;
            v = (v << 8) | part;
            part = 0;
            digits = 0;
            if (*s != '.')
                break;
            if (++dots > 3)
                return -1;
        } else {
            return -1;
        }
    }
    if (dots != 3 || v == 0 || v == 0xFFFFFFFF)
        return -1;
    if (*s == ':') {
        for (s++, digits = 0; *s >= '0' && *s <= '9'; s++) {
            p = p * 10 + (uint32_t)(*s - '0');
            if (p > 65535 || ++digits > 5)
                return -1;
        }
        if (*s != 0 || digits == 0 || p == 0)
            return -1;
        *port = (uint16_t)p;
    }
    *ip = v;
    return 0;
}

static int parse_port(const char *s, uint16_t *port)
{
    uint32_t p = 0;
    int digits = 0;

    for (; *s >= '0' && *s <= '9'; s++) {
        p = p * 10 + (uint32_t)(*s - '0');
        if (p > 65535 || ++digits > 5)
            return -1;
    }
    if (*s != 0 || digits == 0 || p == 0)
        return -1;
    *port = (uint16_t)p;
    return 0;
}

int na_parse_host(const char *s, char *host, uint16_t *port)
{
    int n = 0, letters = 0;

    for (; *s && *s != ':'; s++, n++) {
        char c = *s;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))
            letters = 1;
        else if (!((c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.'))
            return -1;
        if (n >= NA_MAX_HOST)
            return -1;
        host[n] = c;
    }
    if (n == 0 || !letters)
        return -1;
    if (*s == ':' && parse_port(s + 1, port) != 0)
        return -1;
    host[n] = 0;
    return 0;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

int na_parse_key(const char *s, uint8_t key[NA_KEY_LEN])
{
    int i;
    for (i = 0; i < NA_KEY_LEN; i++) {
        int hi = hexval(s[2 * i]), lo;
        if (hi < 0)
            return -1;
        lo = hexval(s[2 * i + 1]);
        if (lo < 0)
            return -1;
        key[i] = (uint8_t)((hi << 4) | lo);
    }
    return s[2 * NA_KEY_LEN] == 0 ? 0 : -1;
}

static int blank(char c)
{
    return c == ' ' || c == '\t';
}

size_t na_next_server(const char **list, char *out, size_t cap)
{
    const char *p = *list;
    const char *start, *end;
    size_t i, len;

    do {
        while (blank(*p))
            p++;
        start = p;
        while (*p && *p != ',')
            p++;
        end = p;
        while (end > start && blank(end[-1]))
            end--;
        if (*p == ',')
            p++;
    } while (end == start && *p);

    *list = p;
    len = end - start;
    if (cap) {
        for (i = 0; i < len && i < cap - 1; i++)
            out[i] = start[i];
        out[i] = 0;
    }
    return len;
}
