/* VoidOS — Wait Queue, Interruptible Sleep & Blocking IPC/TTY regression test
 *
 * Verifies:
 *   1. sys_nanosleep success, zero duration, and parameter validation.
 *   2. sys_nanosleep interrupted by signal returns -EINTR and updates rem.
 *   3. Blocking ipc_recv sleeps on wait queue and wakes on ipc_send.
 *   4. TTY non-blocking O_NONBLOCK read and sys_fcntl flag manipulation.
 */
#include <void.h>
#include <ipc.h>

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
    vl_str(&l, "[WQ] ");
    vl_str(&l, name);
    vl_str(&l, pass ? ": PASS (got " : ": FAIL (got ");
    vl_dec(&l, got);
    vl_str(&l, ")\n");
    vl_emit(&l);
}

static volatile int g_sigusr1_caught = 0;

static void sigusr1_handler(int sig, void_ucontext_t *ctx) {
    (void)ctx;
    if (sig == SIGUSR1) {
        g_sigusr1_caught = 1;
        sys_sigreturn();
    }
    sys_exit(99);
}

int main(void) {
    say("[WQ test] Starting wait queue regression tests...\r\n");

    /* ── 1. nanosleep parameter validation ── */
    struct timespec ts_zero = { .tv_sec = 0, .tv_nsec = 0 };
    long r_zero = sys_nanosleep(&ts_zero, 0);
    check("nanosleep zero duration", r_zero, r_zero == 0);

    struct timespec ts_bad_sec = { .tv_sec = -1, .tv_nsec = 0 };
    long r_bad_sec = sys_nanosleep(&ts_bad_sec, 0);
    check("nanosleep negative sec -EINVAL", r_bad_sec, r_bad_sec == -22);

    struct timespec ts_bad_nsec = { .tv_sec = 0, .tv_nsec = 1000000000LL };
    long r_bad_nsec = sys_nanosleep(&ts_bad_nsec, 0);
    check("nanosleep overflow nsec -EINVAL", r_bad_nsec, r_bad_nsec == -22);

    long r_null = sys_nanosleep(0, 0);
    check("nanosleep NULL req -EFAULT", r_null, r_null == -14);

    /* ── 2. nanosleep timed sleep (50 ms = 5 ticks) ── */
    struct timespec ts_50ms = { .tv_sec = 0, .tv_nsec = 50000000LL };
    long r_50ms = sys_nanosleep(&ts_50ms, 0);
    check("nanosleep 50ms ok", r_50ms, r_50ms == 0);

    /* ── 3. nanosleep interrupted by signal (-EINTR) ── */
    long child_sig = sys_fork();
    if (child_sig == 0) {
        struct void_sigaction sa = {
            .handler = (unsigned long)sigusr1_handler,
            .mask = 0,
            .flags = 0
        };
        if (sys_sigaction(SIGUSR1, &sa, 0) < 0) sys_exit(1);

        struct timespec req = { .tv_sec = 5, .tv_nsec = 0 };
        struct timespec rem = { .tv_sec = 0, .tv_nsec = 0 };
        long r = sys_nanosleep(&req, &rem);

        if (r == -4 && g_sigusr1_caught == 1 && rem.tv_sec > 0) {
            sys_exit(0);
        }
        sys_exit(2);
    }

    /* Parent waits 50 ms so child is inside nanosleep */
    struct timespec ts_pause = { .tv_sec = 0, .tv_nsec = 50000000LL };
    sys_nanosleep(&ts_pause, 0);
    sys_kill(child_sig, SIGUSR1);

    long st_sig = 0;
    long reaped_sig = 0;
    while ((reaped_sig = sys_wait4(child_sig, &st_sig, 0)) == 0) {
        sys_sched_yield();
    }
    check("nanosleep signal interrupt -EINTR", st_sig, reaped_sig == child_sig && st_sig == 0);

    /* ── 4. Blocking IPC wait queue & wakeup ── */
    long ep = ipc_endpoint_create();
    check("ipc endpoint create", ep, ep >= 0);

    long child_ipc = sys_fork();
    if (child_ipc == 0) {
        /* Child blocks on ipc_recv */
        uint32_t tag = 0;
        char buf[32] = {0};
        long n = ipc_recv((int)ep, &tag, buf, sizeof(buf));
        if (n == 6 && tag == 42 && buf[0] == 'W' && buf[5] == 'P') {
            sys_exit(0);
        }
        sys_exit(3);
    }

    /* Parent sleeps 50 ms so child blocks on ipc wait queue */
    sys_nanosleep(&ts_pause, 0);

    /* Parent wakes child with ipc_send */
    long s_res = ipc_send((int)ep, 42, "WAKEUP", 6);
    check("ipc send to sleeping child", s_res, s_res == 0);

    long st_ipc = 0;
    long reaped_ipc = 0;
    while ((reaped_ipc = sys_wait4(child_ipc, &st_ipc, 0)) == 0) {
        sys_sched_yield();
    }
    check("ipc wait queue wakeup", st_ipc, reaped_ipc == child_ipc && st_ipc == 0);
    ipc_close((int)ep);

    /* ── 5. TTY non-blocking and fcntl flag manipulation ── */
    long tty_fd = sys_open("/dev/tty", O_RDONLY | O_NONBLOCK);
    check("open /dev/tty O_NONBLOCK", tty_fd, tty_fd >= 3);
    if (tty_fd >= 3) {
        char tbuf[16];
        long r_tty = sys_read((int)tty_fd, tbuf, sizeof(tbuf));
        check("read /dev/tty nonblock empty", r_tty, r_tty == 0);
        sys_close((int)tty_fd);
    }

    long fl_init = sys_fcntl(0, F_GETFL, 0);
    check("fcntl F_GETFL initial", fl_init, fl_init == 0);

    long fl_set = sys_fcntl(0, F_SETFL, O_NONBLOCK);
    check("fcntl F_SETFL O_NONBLOCK", fl_set, fl_set == 0);

    long fl_check = sys_fcntl(0, F_GETFL, 0);
    check("fcntl F_GETFL verify", fl_check, fl_check == O_NONBLOCK);

    sys_fcntl(0, F_SETFL, 0);
    long fl_restored = sys_fcntl(0, F_GETFL, 0);
    check("fcntl F_SETFL restore 0", fl_restored, fl_restored == 0);

    /* Done marker */
    char done_buf[64];
    unsigned long dn = 0;
    const char *dp = "[WQ test] Done: ";
    while (*dp) done_buf[dn++] = *dp++;
    if (failures == 0) done_buf[dn++] = '0';
    else done_buf[dn++] = '0' + (char)(failures % 10);
    const char *ds = " fail(s)\n";
    while (*ds) done_buf[dn++] = *ds++;
    sys_write(1, done_buf, dn);

    return (failures == 0) ? 0 : 1;
}
