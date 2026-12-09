/* VoidOS — Phase 2 "Unix DNA" regression: BSD fd semantics, Unix
 * credentials, and the ported V7/BSD utilities running as real programs.
 *
 * Every check goes through the real syscall path from ring 3:
 *
 *   fd semantics   1. dup(2) yields the lowest free slot and *shares* the
 *                     file offset with the original descriptor.
 *                  2. dup2(2) installs the file in a caller-chosen slot and
 *                     keeps it readable after the source is closed.
 *                  3. fcntl(F_SETFD/F_GETFD) stores exactly bit 0.
 *                  4. fcntl(F_DUPFD, min) allocates at or above `min`.
 *                  5. FD_CLOEXEC is swept on exec while a neighbour without
 *                     it survives: this very binary re-execs itself in a
 *                     "cloexec-probe" mode that closes the two slots and
 *                     reports what it found.  That is the only way to observe
 *                     a descriptor table from inside a fresh image.
 *
 *   credentials    6. a fresh process is uid/gid 0 with umask 022, and fork
 *                     copies both.
 *                  7. a child may setgid/setuid to a new id while still root,
 *                     and once non-root may not raise back to 0 (BSD
 *                     kern_prot.c's privilege rule) — the parent stays root,
 *                     proving the change was per-process.
 *                  8. umask() returns the previous mask and masks to 0777.
 *
 *   userland       9. cat, wc, echo, basename and head (ported from V7 and
 *                     4.4BSD-Lite2) are exec'd with real argv and their
 *                     stdout redirected to a tmpfs file through dup2, so the
 *                     test asserts the exact byte stream each one produced.
 *
 * Every failure bumps `failures`; main() returns 0 iff none.  The boot
 * regression greps for the exact "[UDNA] " lines.
 */
#include <void.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libc/fmt.h>

static int failures;

static void check(const char *name, int pass, const char *got) {
    if (!pass) failures++;
    printf("[UDNA] %s: %s (%s)\n", name, pass ? "PASS" : "FAIL", got);
}

/* ── tiny file helpers (tmpfs is mounted at /tmp on every boot) ───────── */

static long slurp(const char *path, char *buf, int cap) {
    long fd = sys_open(path, O_RDONLY);
    if (fd < 0) return fd;
    long n = sys_read((int)fd, buf, (size_t)(cap - 1));
    sys_close((int)fd);
    if (n < 0) return n;
    buf[n] = '\0';
    return n;
}

static int write_file(const char *path, const char *data) {
    long fd = sys_open(path, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) return -1;
    size_t n = strlen(data);
    long w = sys_write((int)fd, data, n);
    sys_close((int)fd);
    return w == (long)n ? 0 : -1;
}

/* Run `args` (argv[0] is a bare program name, resolved under /boot) with
 * stdout redirected into `out`, and return its exit status.  Redirecting via
 * dup2 is exactly what a shell does, so this covers dup2 in a load-bearing
 * role rather than only as an assertion target. */
static long run(char *const *args, const char *out) {
    long fd = sys_open(out, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) return fd;
    long pid = sys_fork();
    if (pid == 0) {
        sys_dup2((int)fd, 1);
        sys_close((int)fd);
        sys_execve(args[0], (long)args, 0);
        sys_exit(127);
    }
    sys_close((int)fd);
    if (pid < 0) return pid;
    long st = 0;
    while (sys_wait4(pid, &st, 0) == 0) sys_sched_yield();
    return st;
}

/* ── the re-exec'd probe ──────────────────────────────────────────────── *
 * Reached only through execve of this same image.  By the time it runs, the
 * kernel has already walked the descriptor table: slot 8 carried no
 * FD_CLOEXEC and must be intact, slot 7 carried it and must be gone. */
static int probe_mode(int argc) {
    long close7 = sys_close(7);
    long close8 = sys_close(8);
    int ok = (close7 == -VE_BADF) && (close8 == 0) && (argc == 3);
    printf("[UDNA] cloexec probe: fd7 %s, fd8 %s, argc %d\n",
           close7 == -VE_BADF ? "closed" : "OPEN",
           close8 == 0 ? "open" : "CLOSED", argc);
    return ok ? 0 : 1;
}

int main(int argc, char **argv) {
    char buf[512], expect[512];
    long st;

    if (argc > 1 && strcmp(argv[1], "cloexec-probe") == 0)
        return probe_mode(argc);

    /* ── 1. default credentials ──────────────────────────────────────── */
    check("default credentials are root",
          sys_getuid() == 0 && sys_geteuid() == 0 &&
          sys_getgid() == 0 && sys_getegid() == 0,
          "uid/gid should be 0");

    /* ── 2. umask round trip ─────────────────────────────────────────── */
    long old = sys_umask(0777);
    long mid = sys_umask(022);
    long masked = sys_umask(0777);
    check("umask returns previous value",
          old == 022 && mid == 0777, "want 022 then 0777");
    check("umask keeps only 0777", masked == 022, "want 022");
    sys_umask(022);

    /* ── 3. dup shares the file offset ───────────────────────────────── */
    long a = sys_open("/hello.txt", O_RDONLY);
    long b = a >= 0 ? sys_dup((int)a) : -1;
    check("dup returns a new descriptor",
          a >= 3 && b >= 3 && b != a, "want two distinct slots");
    if (a >= 0 && b >= 0) {
        char x[8] = {0}, y[8] = {0};
        long nx = sys_read((int)a, x, 2);
        long ny = sys_read((int)b, y, 5);
        check("dup shares the file offset",
              nx == 2 && ny == 5 && memcmp(x, "He", 2) == 0 &&
              memcmp(y, "llo, ", 5) == 0,
              nx == 2 && ny == 5 ? y : "short read");
    }
    if (a >= 0) sys_close((int)a);
    if (b >= 0) sys_close((int)b);

    /* ── 4. dup2 into a chosen slot ──────────────────────────────────── */
    a = sys_open("/etc/version.txt", O_RDONLY);
    long d2 = a >= 0 ? sys_dup2((int)a, 7) : -1;
    check("dup2 returns the target slot", d2 == 7, "want 7");
    if (a >= 0) sys_close((int)a);          /* slot 7 must stay alive */
    if (d2 == 7) {
        long n = sys_read(7, buf, sizeof(buf) - 1);
        if (n > 0) buf[n] = '\0';
        check("dup2 keeps the file readable after a close",
              n > 0 && strcmp(buf, "Phase 10\n") == 0,
              n > 0 ? buf : "read failed");
    }
    check("dup2 clears FD_CLOEXEC on the new slot",
          sys_fcntl(7, F_GETFD, 0) == 0, "want 0");

    /* ── 5. fcntl F_SETFD / F_GETFD ──────────────────────────────────── */
    check("F_SETFD stores bit 0",
          sys_fcntl(7, F_SETFD, FD_CLOEXEC) == 0 &&
          sys_fcntl(7, F_GETFD, 0) == FD_CLOEXEC, "want 1");
    check("F_SETFD ignores higher bits",
          sys_fcntl(7, F_SETFD, 0x100) == 0 &&
          sys_fcntl(7, F_GETFD, 0) == 0, "want 0");
    check("F_GETFD on a dead slot is EBADF",
          sys_fcntl(15, F_GETFD, 0) == -VE_BADF, "want -EBADF");

    /* ── 6. fcntl F_DUPFD respects `min` ─────────────────────────────── */
    long fdmin = sys_fcntl(7, F_DUPFD, 10);
    check("F_DUPFD allocates at or above min", fdmin >= 10, "want >= 10");
    if (fdmin >= 10) sys_close((int)fdmin);
    sys_close(7);

    /* ── 7. FD_CLOEXEC is swept on exec, non-CLOEXEC is not ──────────── */
    long c1 = sys_open("/hello.txt", O_RDONLY);
    long c2 = sys_open("/hello.txt", O_RDONLY);
    if (c1 >= 3 && c2 >= 3) {
        sys_dup2((int)c1, 7);
        sys_dup2((int)c2, 8);
        sys_fcntl(7, F_SETFD, FD_CLOEXEC);
        sys_close((int)c1);
        sys_close((int)c2);

        write_file("/tmp/cloexec.txt", "");
        long fd = sys_open("/tmp/cloexec.txt", O_WRONLY | O_CREAT | O_TRUNC);
        if (fd >= 0) {
            long pid = sys_fork();
            if (pid == 0) {
                char *args[] = { "unix_dna_test", "cloexec-probe", "present", 0 };
                sys_dup2((int)fd, 1);
                sys_close((int)fd);
                sys_execve("unix_dna_test", (long)args, 0);
                sys_exit(127);
            }
            sys_close((int)fd);
            st = 0;
            if (pid > 0)
                while (sys_wait4(pid, &st, 0) == 0) sys_sched_yield();
            long n = slurp("/tmp/cloexec.txt", buf, sizeof buf);
            check("exec sweeps FD_CLOEXEC only",
                  st == 0 && n > 0 &&
                  strcmp(buf,
                         "[UDNA] cloexec probe: fd7 closed, fd8 open, argc 3\n") == 0,
                  n > 0 ? buf : "no output");
        } else {
            check("exec sweeps FD_CLOEXEC only", 0, "open out failed");
        }
    } else {
        check("exec sweeps FD_CLOEXEC only", 0, "open hello.txt failed");
    }
    sys_close(7);
    sys_close(8);

    /* ── 8. credentials: fork copies, child may drop, parent stays root ─ */
    long pid = sys_fork();
    if (pid == 0) {
        int ok = 1;
        if (sys_umask(0077) != 022) ok = 0;              /* inherited mask */
        if (sys_getuid() != 0 || sys_geteuid() != 0) ok = 0;
        if (sys_setgid(1000) != 0) ok = 0;               /* root may drop   */
        if (sys_getgid() != 1000 || sys_getegid() != 1000) ok = 0;
        if (sys_setuid(1000) != 0) ok = 0;
        if (sys_getuid() != 1000 || sys_geteuid() != 1000) ok = 0;
        if (sys_setuid(0) != -VE_PERM) ok = 0;           /* cannot raise    */
        if (sys_setgid(0) != -VE_PERM) ok = 0;
        if (sys_umask(022) != 0077) ok = 0;
        printf("[UDNA] credential drop in child: %s\n", ok ? "PASS" : "FAIL");
        sys_exit(ok ? 0 : 1);
    }
    st = 0;
    if (pid > 0)
        while (sys_wait4(pid, &st, 0) == 0) sys_sched_yield();
    check("setuid/setgid follow the BSD privilege rule", st == 0,
          "child should have dropped and come back denied");
    check("parent credentials unaffected by the child",
          sys_getuid() == 0 && sys_geteuid() == 0 && sys_getgid() == 0,
          "want root");

    /* ── 9. ported utilities, end to end ─────────────────────────────── */
    if (write_file("/tmp/in.txt", "alpha beta\n") != 0) {
        check("write /tmp/in.txt", 0, "tmpfs write failed");
    } else {
        /* cat */
        char *cat_args[] = { "cat", "/tmp/in.txt", 0 };
        st = run(cat_args, "/tmp/cat.out");
        long n = slurp("/tmp/cat.out", buf, sizeof buf);
        check("V7 cat copies a file",
              st == 0 && n == 11 && strcmp(buf, "alpha beta\n") == 0,
              n > 0 ? buf : "no output");

        /* wc -lwc: 1 line, 2 words, 11 bytes, then the file name */
        char *wc_args[] = { "wc", "-lwc", "/tmp/in.txt", 0 };
        st = run(wc_args, "/tmp/wc.out");
        n = slurp("/tmp/wc.out", buf, sizeof buf);
        snprint(expect, (int)sizeof expect, "%7ld%7ld %7ld %s\n",
                1L, 2L, 11L, "/tmp/in.txt");
        check("V7 wc -lwc counts lines/words/bytes",
              st == 0 && strcmp(buf, expect) == 0, n > 0 ? buf : "no output");

        /* echo */
        char *echo_args[] = { "echo", "hello", "world", 0 };
        st = run(echo_args, "/tmp/echo.out");
        n = slurp("/tmp/echo.out", buf, sizeof buf);
        check("V7 echo joins arguments",
              st == 0 && strcmp(buf, "hello world\n") == 0,
              n > 0 ? buf : "no output");

        char *echo_n_args[] = { "echo", "-n", "ab", 0 };
        st = run(echo_n_args, "/tmp/echo_n.out");
        n = slurp("/tmp/echo_n.out", buf, sizeof buf);
        check("V7 echo -n suppresses the newline",
              st == 0 && strcmp(buf, "ab") == 0, n > 0 ? buf : "no output");

        /* basename */
        char *bn_args[] = { "basename", "/usr/src/foo.c", ".c", 0 };
        st = run(bn_args, "/tmp/bn.out");
        n = slurp("/tmp/bn.out", buf, sizeof buf);
        check("V7 basename strips dir and suffix",
              st == 0 && strcmp(buf, "foo\n") == 0, n > 0 ? buf : "no output");

        /* head -n 3 over a 12-line file */
        if (write_file("/tmp/lines.txt",
                       "l1\nl2\nl3\nl4\nl5\nl6\nl7\nl8\nl9\nl10\nl11\nl12\n") != 0) {
            check("BSD head -n honours the count", 0, "tmpfs write failed");
        } else {
            char *head_args[] = { "head", "-n", "3", "/tmp/lines.txt", 0 };
            st = run(head_args, "/tmp/head.out");
            n = slurp("/tmp/head.out", buf, sizeof buf);
            check("BSD head -n honours the count",
                  st == 0 && strcmp(buf, "l1\nl2\nl3\n") == 0,
                  n > 0 ? buf : "no output");

            /* obsolete `-NUM` form */
            char *head_old[] = { "head", "-2", "/tmp/lines.txt", 0 };
            st = run(head_old, "/tmp/head2.out");
            n = slurp("/tmp/head2.out", buf, sizeof buf);
            check("BSD head -NUM (obsolete form) still works",
                  st == 0 && strcmp(buf, "l1\nl2\n") == 0,
                  n > 0 ? buf : "no output");

            /* a bad count must be rejected, not silently treated as 0 */
            char *head_bad[] = { "head", "-n", "abc", "/tmp/lines.txt", 0 };
            st = run(head_bad, "/tmp/headbad.out");
            check("BSD head rejects a non-numeric count", st != 0,
                  "want a non-zero exit status");
        }

        /* echo/cat must survive being handed a missing file: cat reports it
         * and keeps going with the next argument (exit status stays 0). */
        char *cat_mix[] = { "cat", "/tmp/nope.txt", "/tmp/in.txt", 0 };
        st = run(cat_mix, "/tmp/catmix.out");
        n = slurp("/tmp/catmix.out", buf, sizeof buf);
        check("V7 cat continues past a missing file",
              st == 0 && strcmp(buf, "alpha beta\n") == 0,
              n > 0 ? buf : "no output");
    }

    printf("[UDNA] done: %d fail(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
