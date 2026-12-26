#include "coverpack.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INDEX_TOP "# covers "
#define ID_LEN    32

/* n lowercase hex digits. out gets n / 2 bytes, unless it is NULL. */
static int unhex(const char *s, int n, uint8_t *out)
{
    int i;
    for (i = 0; i < n; i++) {
        char c = s[i];
        int v = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
        if (v < 0)
            return -1;
        if (out)
            out[i / 2] = (uint8_t)(i & 1 ? out[i / 2] | v : v << 4);
    }
    return 0;
}

/* A number and the space after it. Returns what follows, or NULL. */
static char *number(char *s, uint32_t *out)
{
    uint32_t v = 0;
    char *start = s;
    for (; *s >= '0' && *s <= '9'; s++) {
        if (v > 0x7fffffff / 10 - 1) /* the PS2's file calls stop at 2 GB */
            return NULL;
        v = v * 10 + (uint32_t)(*s - '0');
    }
    if (s == start || *s != ' ')
        return NULL;
    *out = v;
    return s + 1;
}

static int name_ok(const char *s)
{
    size_t n = strlen(s);
    if (n == 0 || n >= COVERPACK_NAME_MAX || s[0] == '.')
        return 0;
    for (; *s; s++)
        if ((unsigned char)*s < ' ' || *s == 0x7f || *s == '/' || *s == '\\')
            return 0;
    return 1;
}

static int parse_line(char *line, uint32_t end, cover_t *c)
{
    char *s;
    if (strlen(line) < 65 || unhex(line, 64, c->sha) < 0 || line[64] != ' ')
        return -1;
    if (!(s = number(line + 65, &c->offset)) || !(s = number(s, &c->length)) || !name_ok(s))
        return -1;
    c->name = s;
    return c->offset < end || c->offset % COVERPACK_ALIGN || !c->length || c->length > COVERPACK_MAX ? -1 : 0;
}

int coverpack_parse(char *text, coverpack_t *pack)
{
    uint32_t end = COVERPACK_HEADER;
    char *line, *next;
    int lines = 0;

    memset(pack, 0, sizeof(*pack));
    for (line = text; *line; line++)
        lines += *line == '\n';
    if (strncmp(text, INDEX_TOP, strlen(INDEX_TOP)) != 0)
        return -1;
    text += strlen(INDEX_TOP);
    if (strlen(text) < ID_LEN || unhex(text, ID_LEN, NULL) < 0 || (text[ID_LEN] != '\n' && text[ID_LEN] != '\r'))
        return -1;
    memcpy(pack->id, text, ID_LEN);
    pack->covers = malloc((size_t)(lines + 1) * sizeof(cover_t));
    if (!pack->covers)
        return -1;
    for (line = strchr(text, '\n') ? strchr(text, '\n') + 1 : text + strlen(text); *line; line = next) {
        cover_t *c = &pack->covers[pack->count];
        next = line + strcspn(line, "\n");
        if (*next)
            *next++ = '\0';
        line[strcspn(line, "\r")] = '\0';
        if (parse_line(line, end, c) < 0) {
            coverpack_free(pack);
            return -1;
        }
        end = c->offset + c->length;
        pack->count++;
    }
    return 0;
}

void coverpack_free(coverpack_t *pack)
{
    free(pack->covers);
    memset(pack, 0, sizeof(*pack));
}

int coverpack_is(const coverpack_t *pack, const uint8_t header[COVERPACK_HEADER])
{
    char want[64];
    int n = snprintf(want, sizeof(want), "nhddl covers %s\n", pack->id);
    return memcmp(header, want, (size_t)n) == 0;
}
