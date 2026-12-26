#ifndef PS2SYNC_CLOCK_H
#define PS2SYNC_CLOCK_H

/* Conversions between the udpfs server's time and the PS2 real-time clock.
 *
 * mtime: an iox_stat_t time as udpfsd sends it, {0, sec, min, hour, day,
 *        month, year low byte, year high byte}, in UTC for /.udpfs-now.
 * rtc:   the 8 bytes of sceCdCLOCK, {stat, sec, min, hour, pad, day, month,
 *        year - 2000}, all BCD, in Japan time (UTC+9). ps2sdk's
 *        configConvertToGmtTime() subtracts 540 minutes from it. */

/* Seconds since 1970 for a UTC mtime, or -1 if it isn't a valid date. */
long long clock_mtime_to_unix(const unsigned char mtime[8]);

/* Seconds since 1970 (UTC) for an RTC value, or -1 if it isn't valid BCD. */
long long clock_rtc_to_unix(const unsigned char rtc[8]);

/* Fills rtc (stat and pad zero) for UTC time t. Returns -1 outside 2000-2099. */
int clock_unix_to_rtc(long long t, unsigned char rtc[8]);

#endif
