/* VoidOS — <time.h> for freestanding userland
 *
 * SYS_time returns whole seconds from the CMOS RTC, so time() is exact to
 * the second and there is no sub-second clock or timezone database.  The
 * kernel calendar is UTC, so localtime_r() == gmtime_r() and the shell's
 * prompt clock reads UTC.  strftime() implements the conversion specifiers
 * osh's prompt and the `date`-ish builtins use.
 *
 * Adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only).  See LICENSE.
 */
#ifndef VOID_USERLAND_TIME_H
#define VOID_USERLAND_TIME_H 1

#include <sys/types.h>

#define CLOCKS_PER_SEC 100

struct tm {
    int tm_sec;
    int tm_min;
    int tm_hour;
    int tm_mday;
    int tm_mon;     /* 0-11 */
    int tm_year;    /* years since 1900 */
    int tm_wday;    /* 0-6, Sunday = 0 */
    int tm_yday;    /* 0-365 */
    int tm_isdst;   /* always 0: no DST without a timezone database */
};

time_t time(time_t *out);
clock_t clock(void);
double difftime(time_t a, time_t b);
struct tm *gmtime(const time_t *t);
struct tm *gmtime_r(const time_t *t, struct tm *out);
struct tm *localtime(const time_t *t);
struct tm *localtime_r(const time_t *t, struct tm *out);
time_t mktime(struct tm *tm);
size_t strftime(char *buf, size_t cap, const char *fmt, const struct tm *tm);

#endif /* VOID_USERLAND_TIME_H */
