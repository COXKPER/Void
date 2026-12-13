/* VoidOS — Phase 10 VFS test: kernel embedded-tree file/dir services
 *
 * Deterministic checks, in this order:
 *   1. open("/hello.txt", O_RDONLY) → a VFS fd ≥ 3
 *   2. read seq → exact contents "Hello, VoidOS!\n"
 *   3. read past EOF → 0
 *   4. lseek SEEK_SET back to 0 → re-read works
 *   5. lseek SEEK_END → reads nothing (EOF)
 *   6. open("/no/such.txt") → -ENOENT
 *   7. open write-mode → -EACCES
 *   8. open("/etc") → a dir fd (readdir path, permitted)
 *   9. readdir on dir fd → "version.txt" seen; then 0 at end
 *  10. readdir on a regular-file fd → -ENOTDIR
 *  11. close(fd) → 0; then read(fd) → -EBADF
 *  12. invalid fd → -EBADF
 *  13. cwd: getcwd() == "/", then chdir("/etc") → getcwd() == "/etc"
 *  14. relative ".." resolution from /etc → "version.txt" via "etc/../../etc"
 *  15. readdir on exhausted dir (repeat) → 0
 *
 * Every failure bumps `failures`; main() returns 0 iff none.  The kernel
 * harness greps the serial log for the exact `[VFS]` result lines.
 */
#include <void.h>

static int failures;

static void say(const char *s, int n) { sys_write(1, s, n); }

/* Print "<pre><count> fail(s)\n" as ONE sys_write: split writes let other
 * processes' bytes interleave into the shared COM1 between them, tearing the
 * "[VFS test] Done:" line the boot regression greps for. */
static void say_done(const char *pre) {
    char buf[64]; size_t n = 0;
    while (*pre && n < 48) buf[n++] = *pre++;
    char dec[16]; int i = 0;
    if (failures == 0) dec[i++] = '0';
    else { long v = failures; while (v > 0 && i < 14) { dec[i++] = '0' + (char)(v % 10); v /= 10; } }
    while (i > 0 && n < 62) buf[n++] = dec[--i];
    const char *post = " fail(s)\n";
    while (*post && n < 63) buf[n++] = *post++;
    sys_write(1, buf, (long)n);
}

/* check("open exists", 11, fd, -1, fd >= 3)  →  PASS (got 3 expect >=3) */
static void check(const char *name, int len, long got, const char *expect,
                  int pass) {
    (void)len;
    if (!pass) failures++;
    vline_t l;
    vl_init(&l);
    vl_str(&l, "[VFS] ");
    vl_str(&l, name);
    vl_str(&l, pass ? ": PASS (got " : ": FAIL (got ");
    vl_dec(&l, got);
    vl_str(&l, " expect ");
    vl_str(&l, expect);
    vl_str(&l, ")\n");
    vl_emit(&l);
}

int main(void) {
    say("[VFS test] Starting...\n", 22);

    long fd = sys_open("/hello.txt", O_RDONLY);
    check("open hello", 11, fd, ">=3", fd >= 3);
    if (fd < 3) { sys_exit(1); }

    char buf[64];
    long n = sys_read(fd, buf, sizeof(buf));
    check("read hello", 10, n, "15", n == 15);
    if (n == 15) {
        int ok = 1;
        const char *want = "Hello, VoidOS!\n";
        for (long i = 0; i < n; i++) if (buf[i] != want[i]) ok = 0;
        if (!ok) { failures++; say("[VFS] read hello: FAIL (contents)\n", 34); }
    }

    /* read past EOF → 0 */
    long eof = sys_read(fd, buf, sizeof(buf));
    check("read eof", 8, eof, "0", eof == 0);

    /* lseek SEEK_SET(0) back to start, re-read */
    long se = sys_lseek(fd, 0, 0);
    check("lseek set", 9, se, "0", se == 0);
    long n2 = sys_read(fd, buf, sizeof(buf));
    check("re-read", 7, n2, "15", n2 == 15);

    /* lseek SEEK_END(2) → reads nothing */
    long se2 = sys_lseek(fd, 0, 2);
    check("lseek end", 9, se2, "15", se2 == 15);
    long ne = sys_read(fd, buf, 1);
    check("read end", 8, ne, "0", ne == 0);

    sys_close(fd);

    /* nonexistent path → -ENOENT (-2) */
    long missing = sys_open("/no/such.txt", O_RDONLY);
    check("open missing", 12, missing, "-2", missing == -2);

    /* write-mode open of an existing file → -EACCES (-13) */
    long wro = sys_open("/hello.txt", O_WRONLY);
    check("open write", 10, wro, "-13", wro == -13);

    /* directory opens read-only → a dir fd sits at ≥ 3 and readdir works */
    long dfd = sys_open("/etc", O_RDONLY);
    check("open dir", 8, dfd, ">=3", dfd >= 3);
    if (dfd >= 3) {
        char entry[64];
        /* etc/ exposes exactly one name: version.txt (11 chars).  The boot
         * manifests are deliberately hidden from readdir, so a second entry
         * here means an internal file leaked into the user-visible tree. */
        long r1 = sys_readdir(dfd, entry);
        long r2 = sys_readdir(dfd, entry);
        check("readdir etc", 11, r1, "11", r1 == 11);
        check("readdir end", 11, r2, "0", r2 == 0);
    }

    /* readdir on a regular-file fd → -ENOTDIR (-20) */
    long rfd = sys_open("/hello.txt", O_RDONLY);
    long rd_reg = (rfd >= 3) ? sys_readdir(rfd, buf) : 12345;
    check("readdir reg", 11, rd_reg, "-20", rd_reg == -20);
    if (rfd >= 3) sys_close(rfd);

    /* close(fd) → 0; then read → -EBADF (-9) */
    long cl = sys_close(dfd);
    check("close dir", 9, cl, "0", cl == 0);
    long br = sys_read(dfd, buf, 1);
    check("read closed", 11, br, "-9", br == -9);

    /* invalid fd → -EBADF */
    long bad = sys_read(999, buf, 1);
    check("invalid fd", 10, bad, "-9", bad == -9);

    /* cwd flow: getcwd() == "/", chdir("/etc") → getcwd() == "/etc" */
    char cwd[64];
    long g0 = sys_getcwd(cwd, sizeof(cwd));
    check("getcwd root", 11, g0, "1", g0 == 1 && cwd[0] == '/' && cwd[1] == '\0');
    long cd = sys_chdir("/etc");
    check("chdir etc", 9, cd, "0", cd == 0);
    long g1 = sys_getcwd(cwd, sizeof(cwd));
    check("getcwd etc", 10, g1, "4", g1 == 4 &&
          cwd[0] == '/' && cwd[1] == 'e' && cwd[2] == 't' && cwd[3] == 'c' &&
          cwd[4] == '\0');

    long devcd = sys_chdir("/Devices");
    check("chdir Devices alias", 18, devcd, "0", devcd == 0);
    long devcwd = sys_getcwd(cwd, sizeof(cwd));
    check("Devices canonical cwd", 21, devcwd, "/dev", devcwd == 4 &&
          cwd[0] == '/' && cwd[1] == 'd' && cwd[2] == 'e' && cwd[3] == 'v' &&
          cwd[4] == '\0');
    /* /dev is devfs now: it holds the registry's own names, so an unknown
     * one still has to come back -ENOENT through the alias. */
    long missing_dev = sys_open("/Devices/nonexistent", O_RDONLY);
    check("Devices unknown node", 21, missing_dev, "-2", missing_dev == -2);

    /* The initrd is a real tree: /lib holds the shared objects and /boot the
     * programs.  A flattening parser would put every file in one directory,
     * so checking that a /lib entry is absent from /boot pins the descend. */
    long libfd = sys_open("/lib", O_RDONLY | O_DIRECTORY);
    check("open /lib dir", 13, libfd, ">=3", libfd >= 3);
    int lib_has_so = 0, boot_has_so = 0;
    if (libfd >= 3) {
        char entry[64];
        long r;
        while ((r = sys_readdir(libfd, entry)) > 0) {
            unsigned long k = 0;
            while (entry[k]) k++;
            if (k > 3 && entry[k - 3] == '.' && entry[k - 2] == 's' &&
                entry[k - 1] == 'o') lib_has_so = 1;
        }
        sys_close(libfd);
    }
    long bootfd = sys_open("/boot", O_RDONLY | O_DIRECTORY);
    check("open /boot dir", 14, bootfd, ">=3", bootfd >= 3);
    if (bootfd >= 3) {
        char entry[64];
        long r;
        while ((r = sys_readdir(bootfd, entry)) > 0) {
            unsigned long k = 0;
            while (entry[k]) k++;
            if (k > 3 && entry[k - 3] == '.' && entry[k - 2] == 's' &&
                entry[k - 1] == 'o') boot_has_so = 1;
        }
        sys_close(bootfd);
    }
    check("initrd /lib has .so", 19, lib_has_so, "1", lib_has_so);
    check("initrd /boot no .so", 20, boot_has_so, "0", !boot_has_so);

    /* /sys exposes the PCI functions the scan found, one directory each. */
    long pcidir = sys_open("/sys/bus/pci/devices", O_RDONLY | O_DIRECTORY);
    check("open /sys pci devices", 22, pcidir, ">=3", pcidir >= 3);
    if (pcidir >= 3) {
        char entry[64];
        long r = sys_readdir(pcidir, entry);
        check("sysfs lists a pci device", 25, r, ">0", r > 0);
        if (r > 0) {
            char attr[96];
            unsigned long n = 0;
            const char *pre = "/sys/bus/pci/devices/";
            while (*pre) attr[n++] = *pre++;
            for (unsigned long i = 0; entry[i]; i++) attr[n++] = entry[i];
            const char *post = "/vendor";
            while (*post) attr[n++] = *post++;
            attr[n] = '\0';
            long vfd2 = sys_open(attr, O_RDONLY);
            check("sysfs vendor readable", 23, vfd2, ">=3", vfd2 >= 3);
            if (vfd2 >= 3) sys_close(vfd2);
        }
        sys_close(pcidir);
    }

    long restore_cwd = sys_chdir("/etc");
    check("restore cwd", 11, restore_cwd, "0", restore_cwd == 0);

    /* relative resolution against cwd: open "version.txt" from /etc */
    long vfd = sys_open("version.txt", O_RDONLY);
    check("open rel", 8, vfd, ">=3", vfd >= 3);
    if (vfd >= 3) {
        long vn = sys_read(vfd, buf, sizeof(buf));
        check("read version", 12, vn, "9", vn == 9 &&
              buf[0] == 'P' && buf[5] == ' ' &&
              buf[7] == '0' && buf[8] == '\n');
        sys_close(vfd);
    }

    /* ".." resolution: from /etc, ".." = /, then down into etc again */
    vfd = sys_open("../etc/../etc/version.txt", O_RDONLY);
    check("dotdot path", 11, vfd, ">=3", vfd >= 3);
    if (vfd >= 3) sys_close(vfd);

    /* trailing slash on a file → -ENOTDIR (-20) */
    long ts = sys_open("/hello.txt/", O_RDONLY);
    check("file slash", 10, ts, "-20", ts == -20);

    /* exec resolves through the mount table, not the voidfs tree: copy a
     * real ELF into /tmp (tmpfs) and run it from there.  A static-tree-only
     * exec would report -ENOENT for a path that open() can clearly read. */
    long src = sys_open("/boot/elf_test.elf", O_RDONLY);
    long dst = src >= 3
        ? sys_open("/tmp/vfs_exec_probe.elf", O_WRONLY | O_CREAT | O_TRUNC) : -1;
    long copied = -1;
    check("tmpfs create exec copy", 24, dst, ">=3", dst >= 3);
    if (src >= 3 && dst >= 3) {
        char block[512];
        copied = 0;
        for (;;) {
            long r = sys_read(src, block, sizeof(block));
            if (r <= 0) break;
            if (sys_write(dst, block, (size_t)r) != r) { copied = -1; break; }
            copied += r;
        }
    }
    if (src >= 3) sys_close(src);
    if (dst >= 3) sys_close(dst);
    check("tmpfs exec image bytes", 24, copied, ">0", copied > 0);

    if (copied > 0) {
        long pid = sys_fork();
        if (pid == 0) {
            long e = sys_execve("/tmp/vfs_exec_probe.elf", 0, 0);
            /* exec only returns on failure; report the errno and leave */
            check("tmpfs execve", 14, e, "0", 0);
            sys_exit(127);
        }
        check("exec probe fork", 16, pid, ">=0", pid >= 0);
        /* wait4 writes a 32-bit status into the low half of the long, so a
         * pre-set -1 would keep 0xffffffff in the upper half. */
        long status = 0;
        if (pid > 0) {
            long w;
            do { w = sys_wait4(pid, &status, 0); } while (w == 0);
            check("tmpfs exec child", 18, status, "0", w == pid && status == 0);
        }
    }

    say_done("[VFS test] Done: ");
    return (failures == 0) ? 0 : 1;
}
