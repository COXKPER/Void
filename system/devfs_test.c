/* VoidOS — devfs regression: /dev is the live device registry
 *
 * The static /dev subtree used to mint its own null/zero/tty/kbd/fb0/vda
 * nodes.  /dev is now a genfs tree built from the device layer at mount time,
 * so this suite pins both halves of that claim from ring 3:
 *
 *   1. /dev opens as a directory and readdir lists the registry's own devices
 *      (vda from virtio-blk, serial from the console driver) alongside the
 *      console nodes the kernel names (tty, kbd, fb0) and the anonymous pair
 *      (null, zero).
 *   2. the tree is a snapshot: dev_self_test's throwaway devices are
 *      registered after the mount and must not appear.
 *   3. null swallows writes and reads EOF; zero produces zeros; a block node
 *      reports geometry from its own get-info ioctl (read-only mount, so a
 *      write to it is -EACCES); fb0 answers VOID_FB_GET_INFO through
 *      sys_vfs_ioctl, which is why it must stay VFS_KIND_SPECIAL.
 *   4. /dev/tty reads non-blocking (0 with no input) and an unknown name is
 *      -ENOENT.
 *
 * Every failure bumps `failures`; main() returns 0 iff none.  The boot
 * regression greps for the exact "[DEVFS] " lines.
 *
 * SPDX-License-Identifier: MIT OR GPL-2.0-only
 */
#include <void.h>
#include <void/fb.h>

static int failures;

static void check(const char *name, long got, const char *expect, int pass) {
    if (!pass) failures++;
    vline_t l;
    vl_init(&l);
    vl_str(&l, "[DEVFS] ");
    vl_str(&l, name);
    vl_str(&l, pass ? ": PASS (got " : ": FAIL (got ");
    vl_dec(&l, got);
    vl_str(&l, " expect ");
    vl_str(&l, expect);
    vl_str(&l, ")\n");
    vl_emit(&l);
}

static int same(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

/* 1 if /dev holds `want`, 0 if not, -1 if /dev itself will not open. */
static int has_name(const char *want) {
    long fd = sys_open("/dev", O_RDONLY);
    if (fd < 3) return -1;
    char name[96];
    long n;
    int found = 0;
    while ((n = sys_readdir((int)fd, name)) > 0)
        if (same(name, want)) found = 1;
    sys_close((int)fd);
    return found;
}

/* 1 if `hay` (n bytes) contains `needle`. */
static int contains(const char *hay, long n, const char *needle) {
    for (long i = 0; i + 1 < n; i++) {
        long j = 0;
        while (needle[j] && i + j < n && hay[i + j] == needle[j]) j++;
        if (!needle[j]) return 1;
    }
    return 0;
}

int main(void) {
    /* ── 1. the directory itself ── */
    long dir = sys_open("/dev", O_RDONLY);
    check("open /dev dir", dir, ">=3", dir >= 3);
    if (dir >= 3) {
        char name[96];
        long entries = 0, n;
        while ((n = sys_readdir((int)dir, name)) > 0) entries++;
        check("readdir /dev ends", n, "0", n == 0);
        check("/dev not empty", entries, ">0", entries > 0);
        sys_close((int)dir);
    }

    /* ── 2. one node per live registry device + the named console nodes ── */
    static const char *const want[] = {
        "vda", "serial", "tty", "kbd", "fb0", "null", "zero",
    };
    for (unsigned i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
        long e = has_name(want[i]);
        check(want[i], e, "1", e == 1);
    }
    /* built at mount time, so a device registered afterwards is not a node */
    check("no post-mount device", has_name("devc"), "0", has_name("devc") == 0);

    long noent = sys_open("/dev/nonexistent", O_RDONLY);
    check("open /dev/nonexistent", noent, "-2", noent == -VE_NOENT);

    /* ── 3. null: EOF on read, swallows on write ── */
    long nfd = sys_open("/dev/null", O_RDWR);
    check("open /dev/null", nfd, ">=3", nfd >= 3);
    if (nfd >= 3) {
        char b[8];
        long r = sys_read((int)nfd, b, sizeof(b));
        long w = sys_write((int)nfd, "12345678", 8);
        check("read /dev/null", r, "0", r == 0);
        check("write /dev/null", w, "8", w == 8);
        sys_close((int)nfd);
    }

    /* ── 4. zero: produces zeros, refuses writes ── */
    long zfd = sys_open("/dev/zero", O_RDONLY);
    check("open /dev/zero", zfd, ">=3", zfd >= 3);
    if (zfd >= 3) {
        char z[16];
        long r = sys_read((int)zfd, z, sizeof(z));
        int zeros = 1;
        for (long i = 0; i < r; i++) if (z[i]) zeros = 0;
        check("read /dev/zero", r, "16", r == 16);
        check("/dev/zero is zeros", zeros, "1", zeros == 1);
        sys_close((int)zfd);
    }
    long zwfd = sys_open("/dev/zero", O_WRONLY);
    check("open /dev/zero O_WRONLY", zwfd, ">=3", zwfd >= 3);
    if (zwfd >= 3) {
        long w = sys_write((int)zwfd, "x", 1);
        check("write /dev/zero", w, "-13", w == -VE_ACCES);
        sys_close((int)zwfd);
    }

    /* ── 5. block node: geometry text, read-only mount ── */
    long vfd = sys_open("/dev/vda", O_RDONLY);
    check("open /dev/vda", vfd, ">=3", vfd >= 3);
    if (vfd >= 3) {
        char t[64];
        long n = sys_read((int)vfd, t, sizeof(t) - 1);
        check("read /dev/vda", n, ">0", n > 0);
        long geo = contains(t, n, " sectors");
        check("/dev/vda reports sectors", geo, "1", geo == 1);
        sys_close((int)vfd);
    }
    /* A VFS_KIND_REG node on a read-only mount is refused at open, so the
     * write never reaches genfs. */
    long vwfd = sys_open("/dev/vda", O_WRONLY);
    check("open /dev/vda O_WRONLY is -EACCES", vwfd, "-13", vwfd == -VE_ACCES);

    /* ── 6. fb0: the ioctl gate is the reason it stays SPECIAL ── */
    long ffd = sys_open("/dev/fb0", O_RDONLY);
    check("open /dev/fb0", ffd, ">=3", ffd >= 3);
    if (ffd >= 3) {
        void_fb_info_t fi;
        long e = sys_ioctl((int)ffd, VOID_FB_GET_INFO, &fi);
        check("fb0 VOID_FB_GET_INFO", e, "0", e == 0);
        check("fb0 available", fi.available, "1", e == 0 && fi.available == 1);
        check("fb0 has geometry", fi.width, ">0", e == 0 && fi.width > 0);
        sys_close((int)ffd);
    }

    /* ── 7. tty: non-blocking read of an empty line ── */
    long tfd = sys_open("/dev/tty", O_RDONLY | O_NONBLOCK);
    check("open /dev/tty", tfd, ">=3", tfd >= 3);
    if (tfd >= 3) {
        char tb[16];
        long r = sys_read((int)tfd, tb, sizeof(tb));
        check("read /dev/tty empty", r, "0", r == 0);
        sys_close((int)tfd);
    }

    vline_t done;
    vl_init(&done);
    vl_str(&done, "[DEVFS] Done: ");
    vl_dec(&done, failures);
    vl_str(&done, " fail(s)\n");
    vl_emit(&done);
    return failures ? 1 : 0;
}
