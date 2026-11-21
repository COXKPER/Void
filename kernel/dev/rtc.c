/* VoidOS CMOS RTC driver. */
#include <dev/rtc.h>

#define CMOS_INDEX 0x70
#define CMOS_DATA  0x71
#define RTC_SECONDS 0x00
#define RTC_MINUTES 0x02
#define RTC_HOURS   0x04
#define RTC_DAY     0x07
#define RTC_MONTH   0x08
#define RTC_YEAR    0x09
#define RTC_STATUS_A 0x0A
#define RTC_STATUS_B 0x0B
#define RTC_CENTURY 0x32

static uint8_t cmos_read(uint8_t reg) {
    outb(CMOS_INDEX, reg);
    io_delay();
    return inb(CMOS_DATA);
}

static bool wait_update(void) {
    for (uint32_t i = 0; i < 100000; ++i)
        if (!(cmos_read(RTC_STATUS_A) & 0x80)) return true;
    return false;
}

static void read_fields(rtc_datetime_t *d, uint8_t *status_b, uint8_t *century) {
    d->second = cmos_read(RTC_SECONDS);
    d->minute = cmos_read(RTC_MINUTES);
    d->hour = cmos_read(RTC_HOURS);
    d->day = cmos_read(RTC_DAY);
    d->month = cmos_read(RTC_MONTH);
    d->year = cmos_read(RTC_YEAR);
    *century = cmos_read(RTC_CENTURY);
    *status_b = cmos_read(RTC_STATUS_B);
}

static bool same(const rtc_datetime_t *a, const rtc_datetime_t *b) {
    return a->second == b->second && a->minute == b->minute && a->hour == b->hour &&
        a->day == b->day && a->month == b->month && a->year == b->year;
}

static uint8_t bcd(uint8_t v) { return (uint8_t)((v & 0x0F) + ((v >> 4) * 10)); }

int rtc_read(rtc_datetime_t *out) {
    if (!out) return -1;
    bool enable_irqs = interrupts_enabled();
    interrupts_disable();
    rtc_datetime_t prev, cur;
    uint8_t status_b, century, prev_b, prev_century;
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        if (!wait_update()) goto failed;
        read_fields(&prev, &prev_b, &prev_century);
        if (!wait_update()) goto failed;
        read_fields(&cur, &status_b, &century);
        if (same(&prev, &cur) && prev_b == status_b && prev_century == century) break;
        if (attempt == 7) goto failed;
    }

    bool binary = (status_b & 0x04) != 0;
    bool mode24 = (status_b & 0x02) != 0;
    uint8_t pm = cur.hour & 0x80;
    cur.hour &= 0x7F;
    if (!binary) {
        cur.second = bcd(cur.second); cur.minute = bcd(cur.minute);
        cur.hour = bcd(cur.hour); cur.day = bcd(cur.day); cur.month = bcd(cur.month);
        cur.year = bcd(cur.year); century = bcd(century);
    }
    if (!mode24) cur.hour = (uint8_t)((cur.hour % 12) + (pm ? 12 : 0));

    if (century >= 19 && century <= 99) cur.year = (uint16_t)century * 100 + cur.year;
    else cur.year = (cur.year < 70) ? (uint16_t)(2000 + cur.year) : (uint16_t)(1900 + cur.year);

    if (cur.second > 59 || cur.minute > 59 || cur.hour > 23 || cur.month < 1 || cur.month > 12 || cur.day < 1 || cur.day > 31)
        goto failed;
    *out = cur;
    if (enable_irqs) interrupts_enable();
    return 0;

failed:
    if (enable_irqs) interrupts_enable();
    return -1;
}

static bool rtc_leap(uint16_t year) {
    return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

int64_t rtc_to_unix(const rtc_datetime_t *dt) {
    static const uint8_t month_days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (!dt || dt->year < 1970 || dt->month < 1 || dt->month > 12 ||
        dt->hour > 23 || dt->minute > 59 || dt->second > 59) return -1;
    uint8_t max_day = month_days[dt->month - 1] + (dt->month == 2 && rtc_leap(dt->year));
    if (dt->day < 1 || dt->day > max_day) return -1;

    int64_t year = dt->year;
    year -= dt->month <= 2;
    int64_t era = year / 400;
    uint32_t year_of_era = (uint32_t)(year - era * 400);
    uint32_t month = dt->month > 2 ? (uint32_t)dt->month - 3 : (uint32_t)dt->month + 9;
    uint32_t day_of_year = (153 * month + 2) / 5 + dt->day - 1;
    int64_t days = era * 146097 + (int64_t)(year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year) - 719468;
    return days * 86400 + (int64_t)dt->hour * 3600 + (int64_t)dt->minute * 60 + dt->second;
}
