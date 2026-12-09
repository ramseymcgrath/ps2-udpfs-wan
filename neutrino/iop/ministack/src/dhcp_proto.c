#include "dhcp_proto.h"

#ifdef _IOP
#include <sysclib.h>
#else
#include <string.h>
#endif

#define BOOTREQUEST 1
#define BOOTREPLY   2

#define OPT_PAD        0
#define OPT_MASK       1
#define OPT_ROUTER     3
#define OPT_DNS        6
#define OPT_HOSTNAME   12
#define OPT_REQ_IP     50
#define OPT_LEASE      51
#define OPT_OVERLOAD   52
#define OPT_MSG_TYPE   53
#define OPT_SERVER_ID  54
#define OPT_PARAM_LIST 55
#define OPT_CLIENT_ID  61
#define OPT_END        255

static const uint8_t magic_cookie[4] = {99, 130, 83, 99};

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint32_t get32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

int dhcp_build(uint8_t *buf, size_t cap, uint8_t type, uint32_t xid, uint16_t secs,
               const uint8_t mac[6], uint32_t req_ip, uint32_t server_id)
{
    static const uint8_t params[] = {OPT_MASK, OPT_ROUTER, OPT_DNS, OPT_LEASE, OPT_SERVER_ID};
    static const char hostname[] = "ps2";
    uint8_t *o;

    if (cap < DHCP_MIN_MSG)
        return -1;
    memset(buf, 0, DHCP_MIN_MSG);

    buf[0] = BOOTREQUEST;
    buf[1] = 1; /* htype: ethernet */
    buf[2] = 6; /* hlen */
    put32(&buf[4], xid);
    buf[8] = (uint8_t)(secs >> 8);
    buf[9] = (uint8_t)secs;
    /* flags 0: ministack takes unicast frames to our MAC before it has an IP */
    memcpy(&buf[28], mac, 6); /* chaddr */
    memcpy(&buf[DHCP_FIXED_LEN], magic_cookie, 4);

    /* Options use at most 3+9+6+6+6+5+1 = 36 bytes, so they always fit in
     * DHCP_MIN_MSG - DHCP_OPTS_OFF = 60. */
    o = &buf[DHCP_OPTS_OFF];
    *o++ = OPT_MSG_TYPE;
    *o++ = 1;
    *o++ = type;

    /* Client id: lets the server hand the same address back after a reboot */
    *o++ = OPT_CLIENT_ID;
    *o++ = 7;
    *o++ = 1; /* type: ethernet */
    memcpy(o, mac, 6);
    o += 6;

    if (req_ip != 0) {
        *o++ = OPT_REQ_IP;
        *o++ = 4;
        put32(o, req_ip);
        o += 4;
    }
    if (server_id != 0) {
        *o++ = OPT_SERVER_ID;
        *o++ = 4;
        put32(o, server_id);
        o += 4;
    }

    *o++ = OPT_PARAM_LIST;
    *o++ = sizeof(params);
    memcpy(o, params, sizeof(params));
    o += sizeof(params);

    *o++ = OPT_HOSTNAME;
    *o++ = sizeof(hostname) - 1;
    memcpy(o, hostname, sizeof(hostname) - 1);
    o += sizeof(hostname) - 1;

    *o++ = OPT_END;

    return DHCP_MIN_MSG;
}

int dhcp_parse(const uint8_t *buf, size_t len, uint32_t xid, const uint8_t mac[6],
               dhcp_reply_t *out)
{
    size_t i;

    if (len < DHCP_OPTS_OFF)
        return -1;
    if (buf[0] != BOOTREPLY || buf[1] != 1 || buf[2] != 6)
        return -1;
    if (get32(&buf[4]) != xid)
        return -1;
    if (memcmp(&buf[28], mac, 6) != 0)
        return -1;
    if (memcmp(&buf[DHCP_FIXED_LEN], magic_cookie, 4) != 0)
        return -1;

    memset(out, 0, sizeof(*out));
    out->yiaddr = get32(&buf[16]);

    /* Option 52 (overload into sname/file) is not supported: the options we
     * need are always small enough for the options field. */
    i = DHCP_OPTS_OFF;
    while (i < len) {
        uint8_t code = buf[i];
        uint8_t olen;
        const uint8_t *v;

        if (code == OPT_PAD) {
            i++;
            continue;
        }
        if (code == OPT_END)
            break; /* a reply without END is tolerated, as most clients do */
        if (i + 2 > len)
            return -1;
        olen = buf[i + 1];
        if (i + 2 + olen > len)
            return -1;
        v = &buf[i + 2];

        switch (code) {
            case OPT_MSG_TYPE:
                if (olen == 1)
                    out->type = v[0];
                break;
            case OPT_SERVER_ID:
                if (olen == 4)
                    out->server_id = get32(v);
                break;
            case OPT_LEASE:
                if (olen == 4)
                    out->lease_s = get32(v);
                break;
            case OPT_MASK:
                if (olen == 4)
                    out->mask = get32(v);
                break;
            case OPT_ROUTER:
                if (olen >= 4)
                    out->router = get32(v);
                break;
            case OPT_DNS:
                if (olen >= 4)
                    out->dns = get32(v);
                break;
            default:
                break;
        }
        i += 2 + olen;
    }
    switch (out->type) {
        case DHCPOFFER:
            /* RFC 2131: an OFFER must name its server, which REQUEST echoes */
            if (out->yiaddr == 0 || out->server_id == 0)
                return -1;
            return 0;
        case DHCPACK:
            return out->yiaddr == 0 ? -1 : 0;
        case DHCPNAK:
            return 0;
        default:
            return -1;
    }
}
