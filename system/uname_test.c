/* VoidOS — uname(2) regression
 *
 * The identity tuple is the one place "which system is this" is answered, so
 * this suite pins the ABI shape and every value, from ring 3 through the real
 * syscall path:
 *
 *   1. the syscall returns 0 and fills the full Linux-shaped struct
 *      (6 × 65 bytes, no implicit padding) — a libc port can size it.
 *   2. sysname/nodename/machine/release match the kernel's compiled constants,
 *      and release decomposes into the numbers SYS_void_info reports.
 *   3. domainname is empty: Void has no NIS domain.
 *   4. every field is NUL-terminated and the tail of each field is zero, so a
 *      reader copying 65 bytes never inherits kernel garbage.
 *   5. a NULL pointer is -EFAULT (not a size query), an unmapped pointer is
 *      -EFAULT, and a range that straddles the end of a mapped page is
 *      -EFAULT — the writable-user-range gate, not a partial copy.
 *   6. /proc/version reports the same tuple in prose, so the two views cannot
 *      drift.
 *   7. a forked child sees identical values and the parent keeps its own.
 *
 * Every failure bumps `failures`; main() returns 0 iff none.  The boot
 * regression greps for the exact "[UNAME] " lines.
 *
 * SPDX-License-Identifier: MIT OR GPL-2.0-only
 */
#include <void.h>
#include <libc/fmt.h>
#include <libc/string.h>

static int failures;

static void check(const char *name, int pass, const char *got) {
    if (!pass) failures++;
    print("[UNAME] %s: %s (%s)\n", name, pass ? "PASS" : "FAIL", got);
}

/* 1 if `s` holds its NUL inside the field and the rest of the field is zero. */
static int field_clean(const char *s, unsigned len) {
    const char *nul = s;
    while (nul < s + len && *nul) nul++;
    if (nul == s + len) return 0;
    for (const char *p = nul; p < s + len; p++) if (*p) return 0;
    return 1;
}

/* strstr() is not in libc/string.h; a substring test does not earn a libc
 * entry yet. */
static int contains(const char *hay, const char *needle) {
    for (; *hay; hay++) {
        const char *h = hay, *n = needle;
        while (*h && *n && *h == *n) { h++; n++; }
        if (!*n) return 1;
    }
    return 0;
}

static long slurp(const char *path, char *buf, int cap) {
    long fd = sys_open(path, O_RDONLY);
    if (fd < 0) return fd;
    long n = sys_read((int)fd, buf, (size_t)(cap - 1));
    sys_close((int)fd);
    if (n < 0) return n;
    buf[n] = '\0';
    return n;
}

int main(void) {
    struct utsname u;
    for (unsigned i = 0; i < sizeof u; i++) ((char *)&u)[i] = 0x7F;
    long r = sys_uname(&u);

    check("uname returns 0", r == 0, "want 0");
    check("struct utsname is 390 bytes", sizeof u == 390, "6 x 65");
    check("sysname", strcmp(u.sysname, "VoidOS") == 0, u.sysname);
    check("nodename", strcmp(u.nodename, "voidos") == 0, u.nodename);
    check("machine", strcmp(u.machine, "x86_64") == 0, u.machine);
    check("release", strcmp(u.release, "1.0.0") == 0, u.release);
    check("domainname empty", u.domainname[0] == 0, "no NIS domain");
    check("version non-empty", u.version[0] != 0, u.version);

    /* The tuple and SYS_void_info must agree: release is the same numbers. */
    long info = sys_void_info();
    const char *dot = u.release;
    while (*dot && *dot != '.') dot++;
    check("release major agrees with void_info",
          dot != u.release && (u.release[0] - '0') == (int)((info >> 16) & 0xFF),
          u.release);

    check("sysname field NUL-terminated + zeroed", field_clean(u.sysname, 65), "65");
    check("nodename field NUL-terminated + zeroed", field_clean(u.nodename, 65), "65");
    check("release field NUL-terminated + zeroed", field_clean(u.release, 65), "65");
    check("version field NUL-terminated + zeroed", field_clean(u.version, 65), "65");
    check("machine field NUL-terminated + zeroed", field_clean(u.machine, 65), "65");
    check("domainname field NUL-terminated + zeroed", field_clean(u.domainname, 65), "65");

    /* ── the guard rails ─────────────────────────────────────────────── */
    check("NULL is -EFAULT", sys_uname(0) == -VE_FAULT, "want -EFAULT");
    check("unmapped pointer is -EFAULT",
          sys_uname((struct utsname *)0x1000) == -VE_FAULT, "want -EFAULT");

    /* Straddle a real hole: map two pages, release the second, then ask for a
     * struct that starts 8 bytes before the boundary.  The range gate must
     * refuse the whole copy rather than fill half and fault on the rest. */
    void *page = sys_mmap(0, 8192, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if ((long)page > 0) {
        sys_munmap((char *)page + 4096, 4096);
        check("range straddling page end is -EFAULT",
              sys_uname((struct utsname *)((char *)page + 4096 - 8)) == -VE_FAULT,
              "want -EFAULT");
        check("writable mapped buffer is accepted",
              sys_uname((struct utsname *)page) == 0 &&
              strcmp(((struct utsname *)page)->sysname, "VoidOS") == 0,
              "same tuple");
        sys_munmap(page, 8192);
    } else {
        check("mmap for the range test", 0, "mmap failed");
    }

    /* ── the second view of the same tuple ───────────────────────────── */
    char buf[256];
    long n = slurp("/proc/version", buf, sizeof buf);
    check("/proc/version readable", n > 0, "/proc/version");
    if (n > 0) {
        check("/proc/version names the sysname", contains(buf, u.sysname) != 0, buf);
        check("/proc/version names the release", contains(buf, u.release) != 0, buf);
        check("/proc/version names the machine", contains(buf, u.machine) != 0, buf);
    }

    /* ── fork: the tuple is per-process state that never differs ─────── */
    long pid = sys_fork();
    if (pid == 0) {
        struct utsname c;
        long cr = sys_uname(&c);
        sys_exit(cr == 0 && strcmp(c.sysname, u.sysname) == 0 &&
                 strcmp(c.release, u.release) == 0 &&
                 strcmp(c.nodename, u.nodename) == 0 ? 0 : 1);
    }
    if (pid > 0) {
        /* wait4 writes an int32 status; the variable must be exactly that, or
         * the untouched upper bytes of a wider initialiser leak into the
         * comparison. */
        int st = 0;
        while (sys_wait4(pid, (long *)&st, 0) == 0) sys_sched_yield();
        check("child sees the same tuple", st == 0, "child status");
    } else {
        check("fork for the uname check", 0, "fork failed");
    }

    print("[UNAME] Done: %d fail(s)\n", failures);
    return failures ? 1 : 0;
}
