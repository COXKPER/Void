/* VoidOS — strtol/exit for ported userland utilities.
 *
 * Adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only).  See LICENSE.
 *
 * strtol follows the C standard contract rather than V7's atoi(): leading
 * whitespace and an optional sign are consumed, `base` 0 auto-detects a
 * 0x/0 prefix, and *end always names the first byte that was not part of the
 * number.  BSD head() depends on that last property to reject `-nabc`.
 */
#include <stdlib.h>
#include <void.h>

long strtol(const char *s, char **end, int base) {
    const char *p = s;
    int neg = 0;
    long v = 0;
    int any = 0;

    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' ||
           *p == '\v' || *p == '\f')
        p++;
    if (*p == '+' || *p == '-') {
        neg = (*p == '-');
        p++;
    }

    if (base == 0) {
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
            base = 16;
            p += 2;
        } else if (p[0] == '0') {
            base = 8;
        } else {
            base = 10;
        }
    } else if (base == 16 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
    }
    if (base < 2 || base > 36) {
        if (end) *end = (char *)s;
        return 0;
    }

    for (;; p++) {
        int d;
        if (*p >= '0' && *p <= '9') d = *p - '0';
        else if (*p >= 'a' && *p <= 'z') d = *p - 'a' + 10;
        else if (*p >= 'A' && *p <= 'Z') d = *p - 'A' + 10;
        else break;
        if (d >= base) break;
        v = v * base + d;
        any = 1;
    }

    if (end) *end = (char *)(any ? p : s);
    return neg ? -v : v;
}

static void (*exit_handlers[32])(void);
static unsigned exit_count;
int atexit(void (*fn)(void)) { if (!fn || exit_count == 32) return -1; exit_handlers[exit_count++] = fn; return 0; }

void exit(int status) {
    while (exit_count) exit_handlers[--exit_count]();
    sys_exit(status);
}
