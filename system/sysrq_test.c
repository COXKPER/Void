/* VoidOS SysRq regression: exercises the writable /proc/sysrq node.
 * 'm' and 't' produce observable serial output, 's' must sync cleanly,
 * and the node must reject unknown commands. The fatal 'c' trigger is
 * driven separately by tools/test_sysrq.py after this test passes. */
#include <void.h>
#include <libc/string.h>

static int fails;
static void check(const char *label, int ok) {
    char line[128]; unsigned long n = 0; const char *p = "[SYSRQ] ";
    while (*p) line[n++] = *p++;
    while (*label && n < 90) line[n++] = *label++;
    p = ok ? ": PASS\n" : ": FAIL\n"; while (*p) line[n++] = *p++;
    sys_write(1, line, n); if (!ok) fails++;
}

int main(void) {
    long fd = sys_open("/proc/sysrq", O_WRONLY);
    check("open /proc/sysrq writable", fd >= 3);
    if (fd >= 0) {
        check("sysrq 'm' memory dump", sys_write((int)fd, "m\n", 2) == 2);
        check("sysrq 't' task dump", sys_write((int)fd, "t", 1) == 1);
        check("sysrq 's' sync", sys_write((int)fd, "s\n", 2) == 2);
        check("sysrq rejects unknown", sys_write((int)fd, "z", 1) == -VE_INVAL);
        check("sysrq ignores whitespace", sys_write((int)fd, "\n", 1) == 1);
        check("sysrq rejects oversize", sys_write((int)fd, "m", 65) == -VE_INVAL);
        sys_close((int)fd);
    }
    /* Read side is defined as empty. */
    char buf[8] = {0};
    fd = sys_open("/proc/sysrq", O_RDONLY);
    long n = fd >= 0 ? sys_read((int)fd, buf, sizeof(buf)) : -1;
    check("sysrq read empty", n == 0);
    if (fd >= 0) sys_close((int)fd);

    fd = sys_open("/proc/sysrq-trigger", O_WRONLY);
    check("open /proc/sysrq-trigger", fd >= 3);
    if (fd >= 0) {
        check("trigger 'm'", sys_write((int)fd, "m", 1) == 1);
        sys_close((int)fd);
    }

    char verdict[32]; unsigned long v = 0;
    const char *tag = fails ? "[SYSRQ] FAIL\n" : "[SYSRQ] PASS\n";
    while (tag[v]) { verdict[v] = tag[v]; v++; }
    sys_write(1, verdict, v);
    return fails ? 1 : 0;
}
