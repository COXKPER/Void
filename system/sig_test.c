/* VoidOS — Signal subsystem regression test
 *
 * Verifies:
 *   1. Catching SIGILL (ud2) via sigaction + sigreturn, advancing RIP past ud2.
 *   2. Uncaught SIGILL terminating child with status 132 (128 + 4).
 *   3. kill(pid, SIGTERM) delivery terminating child with status 143 (128 + 15).
 */
#include <void.h>

static volatile int g_sigill_caught = 0;

static void sigill_handler(int sig, void_ucontext_t *ctx) {
    if (sig == SIGILL && ctx) {
        g_sigill_caught = 1;
        ctx->rip += 2; /* advance past 2-byte ud2 instruction */
        sys_sigreturn();
    }
    sys_exit(99);
}

static unsigned long ustrlen(const char *s) {
    unsigned long n = 0;
    while (s[n]) n++;
    return n;
}

static void say(const char *s) {
    sys_write(1, s, ustrlen(s));
}

int main(void) {
    say("[sigtest] Starting signal regression tests...\r\n");

    /* ── Test 1: Catching SIGILL (ud2) via sigaction + sigreturn ── */
    struct void_sigaction sa = {
        .handler = (unsigned long)sigill_handler,
        .mask = 0,
        .flags = 0
    };
    long r = sys_sigaction(SIGILL, &sa, 0);
    if (r < 0) {
        say("[sigtest] FAIL: sys_sigaction(SIGILL) failed\r\n");
        return 1;
    }

    g_sigill_caught = 0;
    __asm__ volatile ("ud2");

    if (g_sigill_caught != 1) {
        say("[sigtest] FAIL: SIGILL handler was not invoked\r\n");
        return 1;
    }
    say("[sigtest] PASS: caught SIGILL via sigaction + sigreturn\r\n");

    /* Reset handler to default */
    struct void_sigaction sa_dfl = {
        .handler = SIG_DFL,
        .mask = 0,
        .flags = 0
    };
    sys_sigaction(SIGILL, &sa_dfl, 0);

    /* ── Test 2: Uncaught SIGILL terminating child with status 132 (128 + 4) ── */
    long child1 = sys_fork();
    if (child1 < 0) {
        say("[sigtest] FAIL: fork for test 2 failed\r\n");
        return 1;
    }
    if (child1 == 0) {
        /* Child executes ud2 with default handler */
        __asm__ volatile ("ud2");
        sys_exit(0);
    }

    long st1 = 0;
    long reaped1 = 0;
    while ((reaped1 = sys_wait4(child1, &st1, 0)) == 0) {
        sys_sched_yield();
    }
    if (reaped1 != child1 || st1 != 132) {
        say("[sigtest] FAIL: uncaught SIGILL expected status 132\r\n");
        return 1;
    }
    say("[sigtest] PASS: uncaught SIGILL exited with status 132\r\n");

    /* ── Test 3: kill(pid, SIGTERM) delivery ── */
    long child2 = sys_fork();
    if (child2 < 0) {
        say("[sigtest] FAIL: fork for test 3 failed\r\n");
        return 1;
    }
    if (child2 == 0) {
        for (;;) {
            sys_sched_yield();
        }
        sys_exit(0);
    }

    for (int i = 0; i < 5; i++) sys_sched_yield();

    long k = sys_kill(child2, SIGTERM);
    if (k < 0) {
        say("[sigtest] FAIL: sys_kill(child2, SIGTERM) failed\r\n");
        return 1;
    }

    long st2 = 0;
    long reaped2 = 0;
    while ((reaped2 = sys_wait4(child2, &st2, 0)) == 0) {
        sys_sched_yield();
    }
    if (reaped2 != child2 || st2 != (128 + SIGTERM)) {
        say("[sigtest] FAIL: kill SIGTERM expected status 143\r\n");
        return 1;
    }
    say("[sigtest] PASS: kill(pid, SIGTERM) delivered and exited with status 143\r\n");

    say("[sigtest] ALL TESTS PASSED\r\n");
    return 0;
}
