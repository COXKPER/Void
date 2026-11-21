/* CMOS real-time clock calendar access. */
#ifndef DEV_RTC_H
#define DEV_RTC_H 1

#include <void/types.h>

typedef struct {
    uint16_t year;
    uint8_t month, day, hour, minute, second;
} rtc_datetime_t;

/* Read a stable snapshot. Returns 0 on success, -1 if the RTC is unusable. */
int rtc_read(rtc_datetime_t *out);

/* Convert a Gregorian UTC date to Unix seconds; returns -1 for invalid input. */
int64_t rtc_to_unix(const rtc_datetime_t *dt);

#endif
