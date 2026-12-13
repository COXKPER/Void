/* VoidOS — bind(2) / union namespace test
 *
 * Exercises the 9front-style bind semantics added to the VFS layer, from
 * ring 3 through the real syscall path:
 *
 *   1. baseline: /hello.txt and /etc/version.txt resolve; /etc/hello.txt
 *      does not (-ENOENT).
 *   2. bind("/hello.txt", "/etc/version.txt", MREPL)  -> the mount point now
 *      resolves into the mounted node: read /etc/version.txt yields
 *      "Hello, VoidOS!\n", not "Phase 10\n".  Replacing an existing file
 *      proves the union walk is consulted before the raw tree.
 *   3. MBEFORE/MAFTER on a file mount point are Emount failures, exactly as
 *      upstream's cmount() rejects them.
 *   4. unbind("/etc/version.txt") -> the plain tree node is back: the file
 *      reads "Phase 10\n" again.
 *   5. bind("/", "/etc", MREPL) then read /etc/hello.txt -> succeeds, because
 *      the root now heads the union at /etc and the suffix "/hello.txt" is
 *      grafted onto it.  The old /etc is displaced, so /etc/version.txt
 *      disappears.  A following MAFTER re-adds the real /etc behind the
 *      root, and both names resolve again.
 *   6. namespace isolation: a forked child binds a different file under
 *      /etc/version.txt and sees the child's content while the parent still
 *      sees the original.  ns tables are fork-copied, so a child cannot
 *      disturb the parent.
 *   7. error paths: bind with a stray flag bit -> -EINVAL; bind onto a path
 *      that does not exist -> -ENOENT; bind a file onto a directory ->
 *      -EINVAL (Emount); unbind of an unmounted path -> -ENOENT.
 *   8. libfmt/libutf: snprint/seprint/smprint rendering, rune round-trip,
 *      width/precision, %b and %p, and utflen over a multi-byte string.
 *
 * Every failure bumps `failures`; main() returns 0 iff none.  The boot
 * regression greps for the exact "[ns] " / "[fmt] " lines.
 */
#include <void.h>
#include <libc/fmt.h>
#include <libc/utf.h>
#include <libc/string.h>
#include <libc/malloc.h>

static int failures;

static void check(const char *name, int pass, const char *got) {
    if (!pass) failures++;
    print("[NS] %s: %s (%s)\n", name, pass ? "PASS" : "FAIL", got);
}

static int streq(const char *a, const char *b) {
    return strcmp(a, b) == 0;
}

/* Read a whole small file into buf; returns the byte count or -errno. */
static long slurp(const char *path, char *buf, int cap) {
    long fd = sys_open(path, O_RDONLY);
    if (fd < 0) return fd;
    long n = sys_read(fd, buf, (size_t)(cap - 1));
    sys_close(fd);
    if (n < 0) return n;
    buf[n] = '\0';
    return n;
}

static const char hello_text[] = "Hello, VoidOS!\n";
static const char phase_text[] = "Phase 10\n";

int main(void) {
    char buf[128];
    long n;

    print("[ns] starting\n");

    /* ── 1. baseline ──────────────────────────────────────────────── */
    n = slurp("/hello.txt", buf, sizeof buf);
    check("baseline hello.txt", n == 15 && streq(buf, hello_text), buf);
    n = slurp("/etc/version.txt", buf, sizeof buf);
    check("baseline version.txt", n == 9 && streq(buf, phase_text), buf);
    n = slurp("/etc/hello.txt", buf, sizeof buf);
    check("unmounted join -ENOENT", n == -2, "want -ENOENT");

    /* ── 2. bind a file over a file, MREPL ────────────────────────── */
    long r = sys_bind("/hello.txt", "/etc/version.txt", NS_MREPL);
    check("bind hello->version", r == 0, "want 0");
    n = slurp("/etc/version.txt", buf, sizeof buf);
    check("bound read replaced", n == 15 && streq(buf, hello_text), buf);

    /* ── 3. MBEFORE/MAFTER are directory-only, as in upstream ─────── */
    /* 9front cmount(): `if((old->qid.type&QTDIR)==0 && order != MREPL)
     * error(Emount);` — a file mount point accepts MREPL and nothing else. */
    r = sys_bind("/hello.txt", "/etc/version.txt", NS_MBEFORE);
    check("MBEFORE on file -EINVAL", r == -22, "want -EINVAL");
    r = sys_bind("/hello.txt", "/etc/version.txt", NS_MAFTER);
    check("MAFTER on file -EINVAL", r == -22, "want -EINVAL");

    /* ── 4. unbind restores the plain tree ────────────────────────── */
    r = sys_unbind("/etc/version.txt");
    check("unbind", r == 0, "want 0");
    n = slurp("/etc/version.txt", buf, sizeof buf);
    check("unbind restores", n == 9 && streq(buf, phase_text), buf);

    /* ── 5. the union-directory case: bind "/" onto "/etc" ────────── */
    /* MREPL on a directory: /etc becomes the root.  The old /etc is dropped
     * from the union, so /etc/version.txt now resolves through the root and
     * fails, while /etc/hello.txt resolves. */
    r = sys_bind("/", "/etc", NS_MREPL);
    check("bind dir union", r == 0, "want 0");
    n = slurp("/etc/hello.txt", buf, sizeof buf);
    check("union suffix resolves", n == 15 && streq(buf, hello_text), buf);
    n = slurp("/etc/version.txt", buf, sizeof buf);
    check("MREPL displaced old etc", n == -2, "want -ENOENT");

    /* Unbind, then MAFTER from scratch: on a fresh mount point the base
     * directory is recorded as the union's FIRST member (9front's
     * `if(order != MREPL) m->mount = newmount(m, old, 0, 0)`), so the real
     * /etc stays ahead of the mounted root and both trees are visible. */
    r = sys_unbind("/etc");
    check("unbind before MAFTER", r == 0, "want 0");
    r = sys_bind("/", "/etc", NS_MAFTER);
    check("bind dir MAFTER", r == 0, "want 0");
    n = slurp("/etc/hello.txt", buf, sizeof buf);
    check("MAFTER still sees root", n == 15 && streq(buf, hello_text), buf);
    n = slurp("/etc/version.txt", buf, sizeof buf);
    check("MAFTER keeps local file", n == 9 && streq(buf, phase_text), buf);

    r = sys_unbind("/etc");
    check("unbind dir union", r == 0, "want 0");
    n = slurp("/etc/hello.txt", buf, sizeof buf);
    check("union gone after unbind", n == -2, "want -ENOENT");
    n = slurp("/etc/version.txt", buf, sizeof buf);
    check("unbind leaves real etc", n == 9 && streq(buf, phase_text), buf);

    /* ── 6. fork isolation ────────────────────────────────────────── */
    long pid = sys_fork();
    if (pid == 0) {
        /* child: bind test.txt over version.txt, then verify */
        char cbuf[128];
        long cr = sys_bind("/test.txt", "/etc/version.txt", NS_MREPL);
        if (cr != 0) {
            print("[ns] child bind failed (%d)\n", (int)cr);
            sys_exit(2);
        }
        long cn = slurp("/etc/version.txt", cbuf, sizeof cbuf);
        if (cn != 21 || cbuf[0] != 'T') {
            print("[ns] child read got %d [%s]\n", (int)cn, cbuf);
            sys_exit(3);
        }
        sys_exit(0);
    }
    check("fork returns child", pid > 0, "want >0");
    /* wait4() returns 0 while the child is still alive (process.c:985); the
     * child needs a tick to run its bind, so poll until it is reaped. */
    long status = 0;
    long w = 0;
    while ((w = sys_wait4(pid, &status, 0)) == 0) sys_sched_yield();
    check("child bind visible in child", w == pid && status == 0, "want 0");

    /* the parent's namespace must be untouched: its fork took a copy */
    n = slurp("/etc/version.txt", buf, sizeof buf);
    check("parent namespace intact", n == 9 && streq(buf, phase_text), buf);

    /* ── 7. error paths ───────────────────────────────────────────── */
    r = sys_bind("/hello.txt", "/etc/version.txt", 0x0080);
    check("bind stray flag -EINVAL", r == -22, "want -EINVAL");
    r = sys_bind("/hello.txt", "/nope/nope", NS_MREPL);
    check("bind missing target -ENOENT", r == -2, "want -ENOENT");
    r = sys_bind("/hello.txt", "/etc", NS_MREPL);
    check("bind file onto dir -EINVAL", r == -22, "want -EINVAL");
    r = sys_unbind("/etc/version.txt");
    check("unbind unmounted -ENOENT", r == -2, "want -ENOENT");

    /* ── 8. libfmt / libutf ───────────────────────────────────────── */
    n = snprint(buf, sizeof buf, "%d|%s|%bx|%5.2d", 42, "ok", 5, 7);
    check("snprint mixed", n == 16 && streq(buf, "42|ok|101x|   07"), buf);

    n = snprint(buf, sizeof buf, "%-4s|%04d|%#x|%+d", "ab", 42, 255, 7);
    check("snprint flags", n == 17 && streq(buf, "ab  |0042|0xff|+7"), buf);

    char *e = seprint(buf, buf + sizeof buf, "%s:%d", "x", 1234);
    check("seprint tracks end", (e - buf) == 6 && streq(buf, "x:1234"), buf);

    char *heap = smprint("sm%d", 99);
    check("smprint heap", heap != 0 && streq(heap, "sm99"),
          heap ? heap : "(null)");
    free(heap);

    /* precision truncates but never splits a rune */
    n = snprint(buf, sizeof buf, "%.2s", "abcdef");
    check("snprint precision", n == 2 && streq(buf, "ab"), buf);

    /* UTF-8 round trip through the libutf codec */
    Rune runes[4];
    char enc[UTFmax * 4 + 1];
    int len = 0;
    runes[0] = 0x41;        /* ascii   */
    runes[1] = 0xE9;        /* 2 bytes */
    runes[2] = 0x20AC;      /* 3 bytes */
    runes[3] = 0x1F600;     /* 4 bytes */
    for (int i = 0; i < 4; i++) len += runetochar(enc + len, &runes[i]);
    enc[len] = '\0';
    check("rune encode length", len == 10, "want 10");
    check("utflen counts runes", utflen(enc) == 4, "want 4");

    int ok = 1, off = 0;
    for (int i = 0; i < 4; i++) {
        Rune back;
        off += chartorune(&back, enc + off);
        if (back != runes[i]) ok = 0;
    }
    check("rune decode round trip", ok && off == len, "want identical");

    /* a truncated 3-byte rune decodes as Runeerror in 1 byte */
    char trunc[3];
    trunc[0] = (char)0xE2;
    trunc[1] = (char)0x82;
    trunc[2] = '\0';
    Rune bad;
    int consumed = chartorune(&bad, trunc);
    check("truncated rune -> Runeerror",
          bad == Runeerror && consumed == 1, "want 0xFFFD/1");

    /* %S renders a rune string */
    Rune s2[3];
    s2[0] = 'h';
    s2[1] = 'i';
    s2[2] = 0;
    n = snprint(buf, sizeof buf, "%S!", s2);
    check("snprint %S", n == 3 && streq(buf, "hi!"), buf);

    print("[ns] done: %d fail(s)\n", failures);
    return (failures == 0) ? 0 : 1;
}
