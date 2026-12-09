#include "dns_proto.h"

#define TYPE_A     1
#define TYPE_CNAME 5
#define CLASS_IN   1

#define FLAG_QR     0x8000
#define FLAG_OPCODE 0x7800
#define FLAG_TC     0x0200
#define FLAG_RD     0x0100
#define RCODE_MASK  0x000f
#define RCODE_NXDOMAIN 3

/* More CNAME links than any real chain, so a looping reply ends */
#define MAX_CNAMES 8
/* Compression pointers followed in one name, so a pointer loop ends */
#define MAX_HOPS 16

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static uint32_t get32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint8_t lower(uint8_t c)
{
    return (c >= 'A' && c <= 'Z') ? (uint8_t)(c + ('a' - 'A')) : c;
}

int dns_name_ok(const char *name)
{
    int len = 0, label = 0, digits_only = 1;

    for (;; name++, len++) {
        char c = *name;
        if (c == '.' || c == 0) {
            if (label == 0 || label > 63)
                return 0;
            if (c == 0)
                return len <= DNS_MAX_NAME && !digits_only;
            label = 0;
            digits_only = 1;
            continue;
        }
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_')
            digits_only = 0;
        else if (c < '0' || c > '9')
            return 0;
        label++;
    }
}

int dns_build_query(uint8_t *buf, size_t cap, uint16_t id, const char *name)
{
    size_t n = 12, len_at;
    const char *s;

    if (!dns_name_ok(name) || cap < DNS_MAX_QUERY)
        return -1;
    buf[0] = (uint8_t)(id >> 8);
    buf[1] = (uint8_t)id;
    buf[2] = FLAG_RD >> 8; /* standard query, recursion desired */
    buf[3] = 0;
    buf[4] = 0; buf[5] = 1; /* QDCOUNT */
    buf[6] = 0; buf[7] = 0;
    buf[8] = 0; buf[9] = 0;
    buf[10] = 0; buf[11] = 0;

    /* "a.bc" -> 1 'a' 2 'b' 'c' 0 */
    len_at = n++;
    buf[len_at] = 0;
    for (s = name; *s; s++) {
        if (*s == '.') {
            len_at = n++;
            buf[len_at] = 0;
        } else {
            buf[n++] = (uint8_t)*s;
            buf[len_at]++;
        }
    }
    buf[n++] = 0;
    buf[n++] = 0; buf[n++] = TYPE_A;
    buf[n++] = 0; buf[n++] = CLASS_IN;
    return (int)n;
}

/* Walks a name's labels, following compression pointers. */
typedef struct
{
    const uint8_t *b;
    size_t n;
    size_t off;
    int hops;
    int total; /* wire length so far, at most 255 */
} name_it_t;

static void it_init(name_it_t *it, const uint8_t *b, size_t n, size_t off)
{
    it->b = b;
    it->n = n;
    it->off = off;
    it->hops = 0;
    it->total = 0;
}

/* Next label: its length (0 = end of the name), or -1 when malformed. */
static int it_next(name_it_t *it, const uint8_t **label)
{
    for (;;) {
        uint8_t c;
        if (it->off >= it->n)
            return -1;
        c = it->b[it->off];
        if ((c & 0xC0) == 0xC0) {
            if (it->off + 1 >= it->n || ++it->hops > MAX_HOPS)
                return -1;
            it->off = ((size_t)(c & 0x3F) << 8) | it->b[it->off + 1];
            continue;
        }
        if (c & 0xC0)
            return -1; /* the reserved label types */
        it->total += 1 + c;
        if (it->total > 255 || it->off + 1 + c > it->n)
            return -1;
        *label = &it->b[it->off + 1];
        it->off += 1 + c;
        return c;
    }
}

/* Offset just past the name at off (a pointer ends it), or 0 when malformed. */
static size_t skip_name(const uint8_t *b, size_t n, size_t off)
{
    int total = 0;

    for (;;) {
        uint8_t c;
        if (off >= n)
            return 0;
        c = b[off];
        if ((c & 0xC0) == 0xC0)
            return off + 2 <= n ? off + 2 : 0;
        if (c & 0xC0)
            return 0;
        if (c == 0)
            return off + 1;
        total += 1 + c;
        if (total > 255)
            return 0;
        off += 1 + c;
    }
}

/* Whether the names at offsets a and b are the same, ignoring case:
 * 1, 0, or -1 when either is malformed. */
static int names_equal(const uint8_t *buf, size_t n, size_t a, size_t b)
{
    name_it_t ia, ib;

    it_init(&ia, buf, n, a);
    it_init(&ib, buf, n, b);
    for (;;) {
        const uint8_t *la, *lb;
        int na = it_next(&ia, &la), nb = it_next(&ib, &lb), i;
        if (na < 0 || nb < 0)
            return -1;
        if (na != nb)
            return 0;
        if (na == 0)
            return 1;
        for (i = 0; i < na; i++)
            if (lower(la[i]) != lower(lb[i]))
                return 0;
    }
}

/* Whether the name at off is the dotted name, ignoring case (1, 0 or -1). */
static int name_is(const uint8_t *buf, size_t n, size_t off, const char *name)
{
    name_it_t it;

    it_init(&it, buf, n, off);
    for (;;) {
        const uint8_t *l;
        int len = it_next(&it, &l), i;
        if (len < 0)
            return -1;
        if (len == 0)
            return *name == 0;
        for (i = 0; i < len; i++, name++)
            if (*name == 0 || *name == '.' || lower(l[i]) != lower((uint8_t)*name))
                return 0;
        if (*name == '.')
            name++;
        else if (*name != 0)
            return 0;
        else {
            /* the dotted name ended: the wire name must end here too */
            const uint8_t *dummy;
            return it_next(&it, &dummy) == 0;
        }
    }
}

int dns_parse(const uint8_t *buf, size_t len, uint16_t id, const char *name, uint32_t *ip)
{
    uint16_t flags, qd, an, i;
    size_t off, ans, target;
    int links, progress;

    if (len < 12 || get16(&buf[0]) != id)
        return DNS_NOT_OURS;
    flags = get16(&buf[2]);
    if (!(flags & FLAG_QR) || (flags & FLAG_OPCODE))
        return DNS_NOT_OURS;
    qd = get16(&buf[4]);
    an = get16(&buf[6]);

    /* The question must be ours: a reply for another name with a guessed
     * id is not taken */
    if (qd != 1 || name_is(buf, len, 12, name) != 1)
        return DNS_NOT_OURS;
    off = skip_name(buf, len, 12);
    if (off == 0 || off + 4 > len || get16(&buf[off]) != TYPE_A || get16(&buf[off + 2]) != CLASS_IN)
        return DNS_NOT_OURS;
    off += 4;

    if ((flags & RCODE_MASK) == RCODE_NXDOMAIN)
        return DNS_NO_ADDR;
    if ((flags & RCODE_MASK) != 0)
        return DNS_FAILED;

    /* Walk the answers for the name we are after: first the question's
     * name, then whatever a CNAME for it points to. Servers list the chain
     * in order, but nothing requires it, so each link rescans. */
    ans = off;
    target = 12;
    for (links = 0; links <= MAX_CNAMES; links++) {
        progress = 0;
        off = ans;
        for (i = 0; i < an; i++) {
            size_t owner = off, rd;
            uint16_t type, class, rdlen;
            int eq;

            off = skip_name(buf, len, off);
            if (off == 0 || off + 10 > len)
                return DNS_NOT_OURS;
            type = get16(&buf[off]);
            class = get16(&buf[off + 2]);
            rdlen = get16(&buf[off + 8]);
            rd = off + 10;
            if (rd + rdlen > len)
                return DNS_NOT_OURS;
            off = rd + rdlen;
            if (class != CLASS_IN || (type != TYPE_A && type != TYPE_CNAME))
                continue;
            eq = names_equal(buf, len, owner, target);
            if (eq < 0)
                return DNS_NOT_OURS;
            if (!eq)
                continue;
            if (type == TYPE_A) {
                uint32_t a;
                if (rdlen != 4)
                    return DNS_NOT_OURS;
                a = get32(&buf[rd]);
                if (a == 0 || a == 0xFFFFFFFF)
                    return DNS_NO_ADDR;
                *ip = a;
                return DNS_OK;
            }
            /* CNAME: follow it (the target must itself be a valid name) */
            if (skip_name(buf, len, rd) == 0 || skip_name(buf, len, rd) > rd + rdlen)
                return DNS_NOT_OURS;
            target = rd;
            progress = 1;
            break;
        }
        if (!progress)
            break;
    }
    /* A truncated reply may have lost the address; a full one has none */
    return (flags & FLAG_TC) ? DNS_FAILED : DNS_NO_ADDR;
}
