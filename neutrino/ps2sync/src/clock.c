#include "clock.h"

#define JST_OFFSET (9 * 3600)

/* Days since 1970-01-01 for a proleptic Gregorian date (Howard Hinnant's
 * days_from_civil) */
static long long days_from_civil(int y, int m, int d)
{
    int era, yoe, doy, doe;
    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = y - era * 400;
    doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (long long)era * 146097 + doe - 719468;
}

static void civil_from_days(long long z, int *y, int *m, int *d)
{
    long long era;
    int doe, yoe, doy, mp;
    z += 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = (int)(z - era * 146097);
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp + (mp < 10 ? 3 : -9);
    *y = (int)(yoe + era * 400) + (*m <= 2);
}

static int days_in_month(int y, int m)
{
    static const unsigned char n[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0))
        return 29;
    return n[m - 1];
}

static long long to_unix(int y, int mo, int d, int h, int mi, int s)
{
    if (mo < 1 || mo > 12 || d < 1 || d > days_in_month(y, mo) || h > 23 || mi > 59 || s > 59)
        return -1;
    return days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + s;
}

long long clock_mtime_to_unix(const unsigned char mtime[8])
{
    return to_unix(mtime[6] | (mtime[7] << 8), mtime[5], mtime[4], mtime[3], mtime[2], mtime[1]);
}

static int from_bcd(unsigned char b)
{
    if ((b & 0x0f) > 9 || (b >> 4) > 9)
        return 100; /* out of range for every field */
    return (b >> 4) * 10 + (b & 0x0f);
}

static unsigned char to_bcd(int v)
{
    return (unsigned char)(((v / 10) << 4) | (v % 10));
}

long long clock_rtc_to_unix(const unsigned char rtc[8])
{
    int y = from_bcd(rtc[7]);
    long long t;
    if (y > 99)
        return -1;
    t = to_unix(2000 + y, from_bcd(rtc[6]), from_bcd(rtc[5]), from_bcd(rtc[3]), from_bcd(rtc[2]), from_bcd(rtc[1]));
    return t < 0 ? -1 : t - JST_OFFSET;
}

int clock_unix_to_rtc(long long t, unsigned char rtc[8])
{
    long long jst = t + JST_OFFSET, days = jst / 86400;
    int secs = (int)(jst % 86400), y, m, d;
    if (jst < 0)
        return -1;
    civil_from_days(days, &y, &m, &d);
    if (y < 2000 || y > 2099)
        return -1;
    rtc[0] = 0;
    rtc[1] = to_bcd(secs % 60);
    rtc[2] = to_bcd(secs / 60 % 60);
    rtc[3] = to_bcd(secs / 3600);
    rtc[4] = 0;
    rtc[5] = to_bcd(d);
    rtc[6] = to_bcd(m);
    rtc[7] = to_bcd(y - 2000);
    return 0;
}
