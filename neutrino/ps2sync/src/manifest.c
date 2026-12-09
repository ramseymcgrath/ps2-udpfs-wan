#include "manifest.h"
#include "sha256.h"

#include <stdio.h>
#include <string.h>

static int same_nocase(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
        char y = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
        if (x != y)
            return 0;
    }
    return *a == *b;
}

int manifest_path_ok(const char *p)
{
    const char *s = p;
    size_t len = strlen(p);
    if (len == 0 || p[0] == '/' || p[len - 1] == '/')
        return -1;
    if (strchr(p, '\\') || strchr(p, ':'))
        return -1;
    while (*s) {
        const char *e = strchr(s, '/');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        if (n == 0)
            return -1; /* "a//b" or trailing '/' */
        if ((n == 1 && s[0] == '.') || (n == 2 && s[0] == '.' && s[1] == '.'))
            return -1;
        if (!e)
            break;
        s = e + 1;
    }
    return 0;
}

int manifest_parse(const char *text, size_t len, manifest_t *m, char *err, size_t errlen)
{
    size_t pos = 0;
    int line = 0;

    m->count = 0;
    m->has_serial = 0;
    m->serial = 0;
    while (pos < len) {
        size_t start = pos, end, n;
        const char *l;
        manifest_entry_t *ent;
        int i;

        while (pos < len && text[pos] != '\n')
            pos++;
        end = pos;
        if (pos < len)
            pos++; /* skip '\n' */
        line++;
        if (end > start && text[end - 1] == '\r')
            end--;
        l = text + start;
        n = end - start;
        if (n > 9 && memcmp(l, "# serial ", 9) == 0) {
            uint32_t v = 0;
            size_t k;
            for (k = 9; k < n && l[k] >= '0' && l[k] <= '9' && v < 429496729u; k++)
                v = v * 10 + (uint32_t)(l[k] - '0');
            if (k != n || k == 9 || m->has_serial) {
                snprintf(err, errlen, "line %d: bad or repeated '# serial'", line);
                return -1;
            }
            m->has_serial = 1;
            m->serial = v;
            continue;
        }
        if (n == 0 || l[0] == '#')
            continue;
        for (i = 0; i < (int)n; i++)
            if (l[i] == '\0') {
                snprintf(err, errlen, "line %d: NUL byte", line);
                return -1;
            }
        if (m->count >= MANIFEST_MAX_ENTRIES) {
            snprintf(err, errlen, "line %d: more than %d entries", line, MANIFEST_MAX_ENTRIES);
            return -1;
        }
        ent = &m->e[m->count];
        if (n < 67 || sha256_parse_hex(l, ent->sha) < 0 || l[64] != ' ' || (l[65] != ' ' && l[65] != '*')) {
            snprintf(err, errlen, "line %d: not '<sha256>  <path>'", line);
            return -1;
        }
        if (n - 66 >= MANIFEST_MAX_PATH) {
            snprintf(err, errlen, "line %d: path too long", line);
            return -1;
        }
        memcpy(ent->path, l + 66, n - 66);
        ent->path[n - 66] = '\0';
        if (ent->path[0] == '.' && ent->path[1] == '/')
            memmove(ent->path, ent->path + 2, strlen(ent->path + 2) + 1);
        if (manifest_path_ok(ent->path) < 0) {
            snprintf(err, errlen, "line %d: unsafe path '%s'", line, ent->path);
            return -1;
        }
        if (strlen(ent->path) >= 9 && strcmp(ent->path + strlen(ent->path) - 9, ".sync-tmp") == 0) {
            snprintf(err, errlen, "line %d: reserved name '%s'", line, ent->path);
            return -1;
        }
        for (i = 0; i < m->count; i++)
            if (same_nocase(m->e[i].path, ent->path)) {
                snprintf(err, errlen, "line %d: duplicate path '%s'", line, ent->path);
                return -1;
            }
        m->count++;
    }
    if (m->count == 0) {
        snprintf(err, errlen, "no entries");
        return -1;
    }
    return m->count;
}

int manifest_parse_sumfile(const char *text, size_t len, uint8_t out[32])
{
    if (len < 64)
        return -1;
    if (sha256_parse_hex(text, out) < 0)
        return -1;
    if (len > 64 && text[64] != ' ' && text[64] != '\n' && text[64] != '\r')
        return -1;
    return 0;
}
