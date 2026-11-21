/* RTC Unix conversion self-check. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <dev/rtc.h>

int main(void) {
    rtc_datetime_t d = {1970, 1, 1, 0, 0, 0};
    assert(rtc_to_unix(&d) == 0);
    d = (rtc_datetime_t){2000, 2, 29, 0, 0, 0};
    assert(rtc_to_unix(&d) == 951782400);
    d = (rtc_datetime_t){2100, 2, 29, 0, 0, 0};
    assert(rtc_to_unix(&d) == -1);
    puts("RTC conversion PASS");
    return 0;
}
