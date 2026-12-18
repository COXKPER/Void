/* VoidOS — <sys/times.h> for freestanding userland
 *
 * The kernel keeps no per-process CPU accounting (there is no tick counter
 * per process in kernel/include/proc/process.h), so times() reports zeros
 * and returns the current kernel tick count.  That is honest: `times`
 * prints "0m 0s" instead of fabricated numbers.  sysconf(_SC_CLK_TCK)
 * returns 1 so the divisions in b_times() stay finite.
 *
 * ponytail: fill tms_utime/tms_stime from a per-process tick counter in
 * process_t once the scheduler tracks it.
 *
 * Adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only).  See LICENSE.
 */
#ifndef VOID_USERLAND_SYS_TIMES_H
#define VOID_USERLAND_SYS_TIMES_H 1

#include <sys/types.h>

struct tms {
    clock_t tms_utime;
    clock_t tms_stime;
    clock_t tms_cutime;
    clock_t tms_cstime;
};

clock_t times(struct tms *buf);

#endif /* VOID_USERLAND_SYS_TIMES_H */
