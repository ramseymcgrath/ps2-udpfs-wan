#include <string.h>

#include "loglines.h"

static int starts(const char *s, const char *with)
{
    return strncmp(s, with, strlen(with)) == 0;
}

static int is_error(const char *s)
{
    return starts(s, "FAIL") || starts(s, "ERROR") || starts(s, "FATAL") || starts(s, "UNDO") || strstr(s, "FAILED");
}

static int is_warning(const char *s)
{
    return starts(s, "WARNING") || starts(s, "Nothing") || starts(s, "Old set kept") || starts(s, "No controller") ||
           starts(s, "Boot mode needs") || starts(s, "UDPFS: no server") || strstr(s, "NOT RESIDENT");
}

static void end_line(loglines_t *l)
{
    const char *s = l->part + strspn(l->part, " ");
    int error = is_error(s);

    if (*s) {
        strcpy(l->last, s);
        if (error || is_warning(s)) {
            if (l->problems == LOGLINES_PROBLEMS)
                memmove(&l->problem[0], &l->problem[1], --l->problems * sizeof(l->problem[0]));
            strcpy(l->problem[l->problems].text, s);
            l->problem[l->problems++].is_error = error;
        }
    }
    l->part[0] = '\0';
}

void loglines_add(loglines_t *l, const char *text)
{
    for (;;) {
        size_t n = strcspn(text, "\n"), have = strlen(l->part), room = sizeof(l->part) - 1 - have;
        strncat(l->part, text, n < room ? n : room);
        if (!text[n])
            return;
        end_line(l);
        text += n + 1;
    }
}
