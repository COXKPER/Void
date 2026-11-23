/* VoidOS SysRq crash trigger: the final oneshot in the regression manifest.
 * Writes 'c' to /proc/sysrq, which must kpanic with a full register snapshot
 * and stack trace.  The panic halts the machine, so reaching the write at all
 * plus the panic banner on COM1 is the pass condition (checked by the host
 * harness); this program never returns. */
#include <void.h>

int main(void) {
    long fd = sys_open("/proc/sysrq", O_WRONLY);
    if (fd >= 0) {
        sys_write((int)fd, "c", 1);
        sys_close((int)fd);
    }
    /* Panic failed to fire — report loudly and stop. */
    const char *msg = "[SYSRQ-CRASH] FAIL: panic did not fire\n";
    unsigned long n = 0; while (msg[n]) n++;
    sys_write(1, msg, n);
    sys_exit(1);
}
