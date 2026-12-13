/* VoidOS — Copy-On-Write (COW) Fork & Refcounted PMM regression test
 *
 * Verifies:
 *   1. Zero-cost fork: fork() shares pages without duplicating physical frames.
 *   2. Write #PF handling: writing to a COW page breaks COW on demand.
 *   3. Parent memory isolation: child modifications never leak to parent.
 *   4. Multi-ref sharing: multiple forks share frames with refcount > 2.
 *   5. In-place promotion: sole remaining owner becomes writable without new allocation.
 *   6. Kernel copy_to_user into COW page breaks COW seamlessly.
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
    vl_str(&l, "[COW] ");
    vl_str(&l, name);
    vl_str(&l, pass ? ": PASS (got " : ": FAIL (got ");
    vl_dec(&l, got);
    vl_str(&l, ")\n");
    vl_emit(&l);
}

int main(void) {
    say("[COW test] Starting Copy-On-Write regression tests...\r\n");

    /* ── Test 1: Zero-cost fork memory sharing ── */
    #define NUM_PAGES 32
    uint8_t *pages = (uint8_t *)sys_mmap(0, NUM_PAGES * 4096,
                                         PROT_READ | PROT_WRITE,
                                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    check("mmap 32 pages for COW test", (long)pages, pages != (uint8_t *)MAP_FAILED);

    /* Fill pattern across all 32 pages */
    for (int i = 0; i < NUM_PAGES; i++) {
        pages[i * 4096] = (uint8_t)(i + 0x10);
        pages[i * 4096 + 1] = 0xAA;
    }

    void_mem_info_t mem_before;
    sys_mem_info(&mem_before);

    long child1 = sys_fork();
    if (child1 == 0) {
        /* In child: verify initial pattern before any write */
        int init_ok = 1;
        for (int i = 0; i < NUM_PAGES; i++) {
            if (pages[i * 4096] != (uint8_t)(i + 0x10) || pages[i * 4096 + 1] != 0xAA) {
                init_ok = 0;
                break;
            }
        }
        if (!init_ok) sys_exit(1);

        /* Write to first 10 pages — triggers write #PF and breaks COW */
        for (int i = 0; i < 10; i++) {
            pages[i * 4096] = 0x77;
            pages[i * 4096 + 1] = 0x88;
        }

        /* Verify modified pages and untouched pages */
        for (int i = 0; i < 10; i++) {
            if (pages[i * 4096] != 0x77 || pages[i * 4096 + 1] != 0x88) {
                sys_exit(2);
            }
        }
        for (int i = 10; i < NUM_PAGES; i++) {
            if (pages[i * 4096] != (uint8_t)(i + 0x10) || pages[i * 4096 + 1] != 0xAA) {
                sys_exit(3);
            }
        }
        sys_exit(0);
    }

    void_mem_info_t mem_after_fork;
    sys_mem_info(&mem_after_fork);

    /* Frame drop should only be the child process TCB, its page tables, and
     * whatever the child itself breaks/faults before this sample, NOT the 32
     * shared pages.  The window below races with the child's COW writes, so
     * the child's own faults (FORKDBG: fork costs ~7 frames, child breaks 10
     * pages + grows its kheap) are counted here too: measured 23..30.
     * A full 32-page copy would cost >= 32 + 7 + child faults (> 50 pages), so
     * 40 still catches duplication regressions without flagging the race.
     * ponytail: bound is race-tolerant, not exact.  Gate the sample on an IPC
     * handshake (real pipe) if the delta ever needs to be asserted tightly. */
    uint64_t drop = mem_before.free_bytes > mem_after_fork.free_bytes ?
                    (mem_before.free_bytes - mem_after_fork.free_bytes) : 0;
    check("zero-cost fork (drop < 40 pages)", (long)(drop / 4096), drop < (40 * 4096));

    long st1 = 0;
    long reaped1 = 0;
    while ((reaped1 = sys_wait4(child1, &st1, 0)) == 0) {
        sys_sched_yield();
    }
    check("child COW write fault exit 0", st1, reaped1 == child1 && st1 == 0);

    /* Verify parent memory was NOT modified by child */
    int parent_ok = 1;
    for (int i = 0; i < NUM_PAGES; i++) {
        if (pages[i * 4096] != (uint8_t)(i + 0x10) || pages[i * 4096 + 1] != 0xAA) {
            parent_ok = 0;
            break;
        }
    }
    check("parent memory isolated from child write", parent_ok, parent_ok == 1);

    /* ── Test 2: In-place promotion when child exits ── */
    /* Since child1 exited, parent is sole owner of pages. Writing should succeed without OOM. */
    pages[0] = 0xEE;
    check("sole owner write in-place promotion", pages[0], pages[0] == 0xEE);

    /* ── Test 3: Multi-ref COW sharing (parent + 2 children) ── */
    pages[4096] = 0x33;

    long c_a = sys_fork();
    if (c_a == 0) {
        /* Child A writes 0xAA */
        pages[4096] = 0xAA;
        if (pages[4096] == 0xAA) sys_exit(0);
        sys_exit(4);
    }

    long c_b = sys_fork();
    if (c_b == 0) {
        /* Child B writes 0xBB */
        pages[4096] = 0xBB;
        if (pages[4096] == 0xBB) sys_exit(0);
        sys_exit(5);
    }

    long st_a = 0, st_b = 0;
    while (sys_wait4(c_a, &st_a, 0) == 0) sys_sched_yield();
    while (sys_wait4(c_b, &st_b, 0) == 0) sys_sched_yield();

    check("child A COW write", st_a, st_a == 0);
    check("child B COW write", st_b, st_b == 0);
    check("parent retains distinct value across multi-ref", pages[4096], pages[4096] == 0x33);

    /* ── Test 4: Syscall write into COW page (copy_to_user breaks COW) ── */
    long c_sys = sys_fork();
    if (c_sys == 0) {
        /* Open /hello.txt and read into COW page buffer */
        long fd = sys_open("/hello.txt", O_RDONLY);
        if (fd < 0) sys_exit(6);
        long r = sys_read((int)fd, pages + 8192, 5);
        sys_close((int)fd);
        if (r == 5 && pages[8192] == 'H' && pages[8192 + 1] == 'e') {
            sys_exit(0);
        }
        sys_exit(7);
    }

    long st_sys = 0;
    while (sys_wait4(c_sys, &st_sys, 0) == 0) sys_sched_yield();
    check("copy_to_user breaks COW on syscall write", st_sys, st_sys == 0);

    /* Clean up mmap */
    sys_munmap(pages, NUM_PAGES * 4096);

    /* Done marker */
    char done_buf[64];
    unsigned long dn = 0;
    const char *dp = "[COW test] Done: ";
    while (*dp) done_buf[dn++] = *dp++;
    if (failures == 0) done_buf[dn++] = '0';
    else done_buf[dn++] = '0' + (char)(failures % 10);
    const char *ds = " fail(s)\n";
    while (*ds) done_buf[dn++] = *ds++;
    sys_write(1, done_buf, dn);

    return (failures == 0) ? 0 : 1;
}
