#include <string.h>

#include "yamlcfg.h"

static int blank(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

int yamlcfg_get(const char *text, uint32_t len, const char *name, char *out, uint32_t n)
{
    uint32_t nlen = strlen(name), i = 0;
    int found = 0;

    while (i < len) {
        uint32_t s = i, e, v;
        while (i < len && text[i] != '\n')
            i++;
        e = i++; /* line is text[s..e) */
        while (s < e && blank(text[s]))
            s++;
        if (e - s <= nlen || memcmp(&text[s], name, nlen) != 0 || text[s + nlen] != ':')
            continue;
        v = s + nlen + 1;
        for (s = v; s < e; s++) /* comment: '#' at the start or after a blank */
            if (text[s] == '#' && (s == v || blank(text[s - 1])))
                e = s;
        while (v < e && blank(text[v]))
            v++;
        while (e > v && blank(text[e - 1]))
            e--;
        /* a quoted value: 'x' or "x" */
        if (e - v >= 2 && (text[v] == '"' || text[v] == '\'') && text[e - 1] == text[v]) {
            v++;
            e--;
        }
        if (e == v)
            continue;
        if (e - v + 1 > n)
            return -1;
        memcpy(out, &text[v], e - v);
        out[e - v] = 0;
        found = 1;
    }
    return found;
}

int yamlcfg_server(const char *text, uint32_t len, char *out, uint32_t n)
{
    int r = yamlcfg_get(text, len, "udpfs_servers", out, n), r2;

    if (r == 1)
        return 1;
    /* An empty or overlong list leaves udpfs_server in use. */
    r2 = yamlcfg_get(text, len, "udpfs_server", out, n);
    return r2 != 0 ? r2 : r;
}
