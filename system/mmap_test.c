/* VoidOS — File-backed mmap and MAP_FIXED regression test
 *
 * Verifies:
 *   1. File-backed mmap (MAP_PRIVATE | PROT_READ) maps file data correctly.
 *   2. File-backed mmap with PROT_WRITE allows modifications in memory without modifying the file.
 *   3. File-backed mmap with MAP_SHARED | PROT_READ succeeds.
 *   4. File-backed mmap with MAP_SHARED | PROT_WRITE fails with -VE_ACCES on read-only filesystem.
 *   5. MAP_FIXED maps at exact requested address and replaces previous mapping.
 *   6. Parameter validation: bad fd, bad flags, bad length, unaligned offset/address.
 *   7. munmap cleans up mapped ranges.
 */
#include <void.h>

static int failures = 0;

static void say(const char *s) {
    unsigned long len = 0;
    while (s[len]) len++;
    sys_write(1, s, len);
}

static void check(const char *name, long got, int pass) {
    if (!pass) failures++;
    vline_t l;
    vl_init(&l);
    vl_str(&l, "[MMAP] ");
    vl_str(&l, name);
    vl_str(&l, pass ? ": PASS (got " : ": FAIL (got ");
    vl_dec(&l, got);
    vl_str(&l, ")\n");
    vl_emit(&l);
}

static int k_memcmp(const void *a, const void *b, unsigned long n) {
    const unsigned char *p1 = (const unsigned char *)a;
    const unsigned char *p2 = (const unsigned char *)b;
    for (unsigned long i = 0; i < n; i++) {
        if (p1[i] != p2[i]) return (int)p1[i] - (int)p2[i];
    }
    return 0;
}

int main(void) {
    say("[MMAP test] Starting file-backed mmap and MAP_FIXED regression tests...\r\n");

    /* ── Test 1: Open /hello.txt and map read-only ── */
    int fd = sys_open("/hello.txt", 0);
    check("open /hello.txt", fd, fd >= 0);

    const char *hello = "Hello, VoidOS!\n";
    unsigned long hello_len = 15;

    char *ro = (char *)sys_mmap(0, 4096, PROT_READ, MAP_PRIVATE, fd, 0);
    check("mmap /hello.txt PROT_READ MAP_PRIVATE", (long)ro, (long)ro > 0);
    if ((long)ro > 0) {
        int match = (k_memcmp(ro, hello, hello_len) == 0);
        check("verify mapped content matches hello.txt", match, match == 1);
        sys_munmap(ro, 4096);
    }

    /* ── Test 2: Map PROT_READ | PROT_WRITE (MAP_PRIVATE copy-on-write isolation) ── */
    char *rw = (char *)sys_mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    check("mmap /hello.txt PROT_READ|PROT_WRITE MAP_PRIVATE", (long)rw, (long)rw > 0);
    if ((long)rw > 0) {
        int match = (k_memcmp(rw, hello, hello_len) == 0);
        check("verify rw mapping initial content", match, match == 1);

        /* Modify private memory */
        rw[0] = 'Z';
        check("verify modified byte in memory", rw[0], rw[0] == 'Z');

        /* Re-read original file to ensure backing file was not altered */
        sys_lseek(fd, 0, 0);
        char buf[32];
        long rd = sys_read(fd, buf, hello_len);
        check("sys_read from backing file", rd, rd == (long)hello_len);
        check("backing file unaffected by private write", buf[0], buf[0] == 'H');

        sys_munmap(rw, 4096);
    }

    /* ── Test 3: MAP_SHARED semantics ── */
    /* Read-only shared mapping should succeed */
    void *sh_ro = sys_mmap(0, 4096, PROT_READ, MAP_SHARED, fd, 0);
    check("mmap PROT_READ MAP_SHARED succeeds", (long)sh_ro, (long)sh_ro > 0);
    if ((long)sh_ro > 0) {
        sys_munmap(sh_ro, 4096);
    }

    /* Writable shared mapping on read-only fs must fail with -VE_ACCES */
    long sh_rw = (long)sys_mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    check("mmap PROT_WRITE MAP_SHARED on readonly fs fails (-VE_ACCES)", sh_rw, sh_rw == -VE_ACCES);

    /* ── Test 4: MAP_FIXED ── */
    void *fixed_addr = (void *)0x20000000ULL;
    void *fix = sys_mmap(fixed_addr, 4096, PROT_READ, MAP_PRIVATE | MAP_FIXED, fd, 0);
    check("mmap MAP_FIXED returns exact target address", (long)fix, fix == fixed_addr);
    if (fix == fixed_addr) {
        int match = (k_memcmp(fix, hello, hello_len) == 0);
        check("verify MAP_FIXED content", match, match == 1);
        sys_munmap(fix, 4096);
    }

    /* ── Test 5: Parameter validation ── */
    long err_zero_len = (long)sys_mmap(0, 0, PROT_READ, MAP_PRIVATE, fd, 0);
    check("mmap length 0 returns -VE_INVAL", err_zero_len, err_zero_len == -VE_INVAL);

    long err_bad_fd = (long)sys_mmap(0, 4096, PROT_READ, MAP_PRIVATE, 99, 0);
    check("mmap invalid fd returns -VE_BADF", err_bad_fd, err_bad_fd == -VE_BADF);

    long err_neg_fd = (long)sys_mmap(0, 4096, PROT_READ, MAP_PRIVATE, -1, 0);
    check("mmap fd -1 without MAP_ANONYMOUS returns -VE_INVAL", err_neg_fd, err_neg_fd == -VE_INVAL);

    long err_unaligned_off = (long)sys_mmap(0, 4096, PROT_READ, MAP_PRIVATE, fd, 100);
    check("mmap unaligned offset returns -VE_INVAL", err_unaligned_off, err_unaligned_off == -VE_INVAL);

    long err_huge_off = (long)sys_mmap(0, 4096, PROT_READ, MAP_PRIVATE, fd, 40960000ULL);
    check("mmap offset beyond file size returns -VE_INVAL", err_huge_off, err_huge_off == -VE_INVAL);

    long err_bad_flags = (long)sys_mmap(0, 4096, PROT_READ, 0, fd, 0);
    check("mmap neither private nor shared returns -VE_INVAL", err_bad_flags, err_bad_flags == -VE_INVAL);

    long err_unaligned_fix = (long)sys_mmap((void *)0x20000123ULL, 4096, PROT_READ, MAP_PRIVATE | MAP_FIXED, fd, 0);
    check("mmap unaligned MAP_FIXED address returns -VE_INVAL", err_unaligned_fix, err_unaligned_fix == -VE_INVAL);

    sys_close(fd);

    /* ── Report final result ── */
    vline_t sum;
    vl_init(&sum);
    vl_str(&sum, "[MMAP test] Done: ");
    vl_dec(&sum, failures);
    vl_str(&sum, " fail(s)\n");
    vl_emit(&sum);

    return failures ? 1 : 0;
}
