/* NSTAT line formatter. See stats.h. */
#include "stats.h"

typedef struct
{
    char *p;
    uint32_t cap, n;
    int over;
} wr_t;

static void put_c(wr_t *w, char c)
{
    if (w->n + 1 > w->cap)
        w->over = 1;
    else
        w->p[w->n++] = c;
}

/* Returns the end of s (its NUL). */
static const char *put_s(wr_t *w, const char *s)
{
    while (*s)
        put_c(w, *s++);
    return s;
}

static void put_u(wr_t *w, uint32_t v)
{
    char t[10];
    int i = 0;
    do {
        t[i++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v);
    while (i)
        put_c(w, t[--i]);
}

/* " k=v". Returns the end of k (its NUL). */
static const char *put_kv(wr_t *w, const char *k, uint32_t v)
{
    put_c(w, ' ');
    k = put_s(w, k);
    put_c(w, '=');
    put_u(w, v);
    return k;
}

/* Terminator + commit: a line that overflowed leaves an empty string. */
static int finish(wr_t *w, char *buf, uint32_t len)
{
    put_c(w, '\n');
    if (w->over || w->n > NSTAT_MAX_LINE) {
        if (len)
            buf[0] = '\0';
        return 0;
    }
    if (w->n < len)
        buf[w->n] = '\0';
    return (int)w->n;
}

/* The NSTAT keys in nstat_t field order, each NUL-terminated. An empty
 * key ends the list. */
static const char nstat_keys[] = "up\0rd\0rdkb\0hit\0miss\0pf\0retx\0sack\0to\0reconn\0srtt\0"
                                 "stallmax\0ring\0ringsz\0mem\0pl\0sum\0sumbad\0raoff\0rxovr\0"
                                 "rxerr\0rxq\0whit\0rthru\0phit\0stall\0stallfill\0rawin\0ddepth\0";

/* stats_format reads nstat_t as an array of its uint32_t fields. */
typedef char nstat_layout_check[(sizeof(nstat_t) == 29 * sizeof(uint32_t)) ? 1 : -1];

int stats_format(char *buf, uint32_t len, const nstat_t *s)
{
    const uint32_t *v = (const uint32_t *)(const void *)s;
    const char *k;
    wr_t w;
    w.p = buf;
    w.cap = len;
    w.n = 0;
    w.over = 0;
    put_s(&w, "NSTAT");
    for (k = nstat_keys; *k; k++)
        k = put_kv(&w, k, *v++);
    return finish(&w, buf, len);
}

int stats_format_event(char *buf, uint32_t len, const char *name, uint32_t a, uint32_t b)
{
    wr_t w;
    w.p = buf;
    w.cap = len;
    w.n = 0;
    w.over = 0;
    put_s(&w, "udprdma: ");
    put_s(&w, name);
    put_kv(&w, "n", a);
    put_kv(&w, "lost", b);
    return finish(&w, buf, len);
}

void stats_up_start(stats_up_t *u, uint32_t now_us)
{
    if (u->set)
        return;
    u->set = 1;
    u->last_us = now_us;
    u->rem_us = 0;
    u->secs = 0;
}

uint32_t stats_up_tick(stats_up_t *u, uint32_t now_us)
{
    uint32_t d;
    if (!u->set)
        return 0;
    d = now_us - u->last_us; /* modulo 2^32: wrap-safe */
    u->last_us = now_us;
    u->secs += d / 1000000u;
    u->rem_us += d % 1000000u;
    if (u->rem_us >= 1000000u) {
        u->rem_us -= 1000000u;
        u->secs++;
    }
    return u->secs;
}
