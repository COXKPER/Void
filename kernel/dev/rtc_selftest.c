/* Gregorian-to-Unix conversion regression checks. */
#include <dev/rtc.h>
#include <dev/console.h>

static int64_t rtc_test_days(int year, unsigned month, unsigned day) {
    year -= month <= 2;
    int era = (year >= 0 ? year : year - 399) / 400;
    unsigned yoe = (unsigned)(year - era * 400);
    unsigned doy = (153 * (month + (month > 2 ? (unsigned)-3 : 9)) + 2) / 5 + day - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

static void rtc_check(const char *label, bool ok) {
    kprintf("[RTC-TEST] %s: %s\n\r", ok ? "PASS" : "FAIL", label);
}

void rtc_selftest(void) {
    rtc_datetime_t dt = {1970, 1, 1, 0, 0, 0};
    rtc_check("Unix epoch", rtc_to_unix(&dt) == 0);
    dt = (rtc_datetime_t){2000, 2, 29, 12, 34, 56};
    rtc_check("leap day", rtc_to_unix(&dt) == (int64_t)rtc_test_days(2000, 2, 29) * 86400 + 45296);
    dt = (rtc_datetime_t){2024, 12, 31, 23, 59, 59};
    rtc_check("year boundary", rtc_to_unix(&dt) == (int64_t)rtc_test_days(2024, 12, 31) * 86400 + 86399);
    dt = (rtc_datetime_t){1900, 2, 29, 0, 0, 0};
    rtc_check("reject invalid Gregorian date", rtc_to_unix(&dt) == -1);
    rtc_check("reject null", rtc_to_unix(NULL) == -1);
}
