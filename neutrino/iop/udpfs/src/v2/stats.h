/*
 * NSTAT client statistics (Task 12, R15): the counters struct and the pure
 * formatter of the `NSTAT k=v ...\n` line the PS2 sends unicast to the
 * session server, UDP port 18194, for the v2 server (udpfsd/internal/metrics/nstat.go), which
 * forwards each key as the gauge ps2.client.<key>. Pure C, no libc
 * formatting: the same code runs on the IOP and in the host tests.
 */
#ifndef UDPFS_V2_STATS_H
#define UDPFS_V2_STATS_H

#include <stdint.h>

#define NSTAT_MAX_LINE 512u /* server limit per line (incl. the terminator) */

/* Only uint32_t fields, in the order of the line: stats_format walks them
 * as an array, with the keys in stats.c (nstat_keys). */
typedef struct
{
    uint32_t up_s;        /* up: seconds since the session came up */
    uint32_t rd;          /* rd: demand reads */
    uint32_t rd_kb;       /* rdkb: KiB read by demand reads */
    uint32_t hit;         /* hit: demand reads served immediately from the ring */
    uint32_t miss;        /* miss: demand reads sent to the server */
    uint32_t pf;          /* pf: prefetch requests issued */
    uint32_t retx;        /* retx: retransmitted packets */
    uint32_t sack;        /* sack: retransmits triggered by SACK holes */
    uint32_t to;          /* to: RTO timeouts */
    uint32_t reconn;      /* reconn: completed resumes */
    uint32_t srtt_ms;     /* srtt: smoothed RTT */
    uint32_t stallmax_ms; /* stallmax: longest demand read since the last line */
    uint32_t ring_kb;     /* ring: KiB of the read-ahead ring in use */
    uint32_t ringsz_kb;   /* ringsz: read-ahead ring size */
    uint32_t mem_kb;      /* mem: IOP free KiB at module start */
    uint32_t pl;          /* pl: current max payload (bytes after the DATA header; M3) */
    uint32_t sum;         /* sum: read-ahead fills whose checksum was checked */
    uint32_t sumbad;      /* sumbad: of those, fills dropped for a wrong checksum */
    uint32_t raoff;       /* raoff: 1 once read-ahead turned itself off (bad checksums) */
    uint32_t rxovr;       /* rxovr: adapter RX overruns (BD overrun + EMAC3 overrun + no free descriptor) */
    uint32_t rxerr;       /* rxerr: received frames dropped for an error bit */
    uint32_t rxq;         /* rxq: most frames ever queued in the adapter's RX FIFO */
    uint32_t whit;        /* whit: full ring hits after a fill wait */
    uint32_t rthru;       /* rthru: demand read-throughs served */
    uint32_t phit;        /* phit: partial ring hits */
    uint32_t stall;       /* stall: demand reads that waited for a fill */
    uint32_t stallfill;   /* stallfill: longest total fill wait in ms since the last line */
    uint32_t rawin;       /* rawin: read-ahead start window in slots */
    uint32_t ddepth;      /* ddepth: direct reads in flight */
} nstat_t;

/*
 * Formats "NSTAT up=.. rd=.. ... ddepth=..\n" into buf (len bytes). Returns the
 * line length including the '\n' (not NUL terminated by count; a NUL
 * follows when there is room), or 0 when the whole line does not fit in
 * len or in NSTAT_MAX_LINE: then buf holds the empty string (when len > 0)
 * and nothing partial is ever left behind.
 */
int stats_format(char *buf, uint32_t len, const nstat_t *s);

/*
 * Uptime in whole seconds from a free-running 32-bit microsecond clock that
 * wraps every 71.6 minutes: each tick adds the wrap-safe delta since the
 * previous tick (valid while ticks are less than one wrap apart), keeping
 * the sub-second remainder, so the seconds count never wraps.
 */
typedef struct
{
    uint32_t last_us, rem_us, secs;
    uint8_t set; /* explicit flag: no clock value is special */
} stats_up_t;

void stats_up_start(stats_up_t *u, uint32_t now_us); /* first call only; later calls are no-ops */
uint32_t stats_up_tick(stats_up_t *u, uint32_t now_us); /* seconds up (0 before start) */

/*
 * One-line event log "udprdma: <name> n=<a> lost=<b>\n" with the same
 * contract (0 = does not fit, buf empty). The server ignores it (no
 * NSTAT marker); it is for the udptty monitor.
 */
int stats_format_event(char *buf, uint32_t len, const char *name, uint32_t a, uint32_t b);

#endif
