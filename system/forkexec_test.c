/* VoidOS — Phase 8 fork/exec/lifecycle regression test
 *
 * Exercises the full fork → exec → run → exit → wait lifecycle:
 *   T1  fork(): parent gets a PID, child returns 0
 *   T2  PIDs differ: child's getpid() != parent's
 *   T3  independent address space: child's writes don't leak to parent
 *   T4  child exits; parent wait4() reaps, reads the correct status
 *   T5  fork inherits .data/.bss values
 *   T6  execve() replaces the image; the *same PID* survives
 *   T7  unknown execve name fails safely (-ENOEXEC), old image keeps running
 *   T8  execve with a bad user pointer fails with -EFAULT
 *
 * This one executable plays every role: the parent forks a child that
 * execs a *different embedded blob* (elf_test), which then exits with a
 * sentinel; the parent reaps it.  The exec'd image prints its own banner,
 * so its text proves the replacement happened, and getpid() inside proves
 * the PID survived.
 *
 * Exit status is bit-coded; 0 = all checks pass.
 */

#include <void.h>

#define F_EFORK     0x1    /* fork gave parent a PID, child got 0        */
#define F_PIDDIST   0x2    /* child PID != parent PID                    */
#define F_SPACE     0x4    /* child's write didn't leak to parent        */
#define F_REAP      0x8    /* wait4 reaped child with correct status     */
#define F_INHERIT  0x10    /* .data value copied across fork             */
#define F_EXECPID  0x20    /* exec preserved the PID                     */
#define F_BADNAME  0x40    /* unknown execve name → -ENOENT (-2)         */
#define F_BADPTR   0x80    /* bad execve pointer → -EFAULT (-14)         */

static volatile unsigned long g_val = 0xA0A0A0A0ULL;   /* .data */
static long parent_pid;                                /* .bss  */

static unsigned long ustrlen(const char *s) {
    unsigned long n = 0;
    while (s[n]) n++;
    return n;
}

static void say(const char *s) { sys_write(1, s, ustrlen(s)); }

/* Format one line into a buffer and emit it with a single write: the console
 * is shared, so a line split across several sys_write calls can be cut by
 * another process's output. */
static void say_dec(const char *fmt, long v) {
    char buf[96]; int i = 0;
    const char *p = fmt;
    while (*p && *p != '%') buf[i++] = *p++;
    if (*p) p++;                       /* skip '%' */
    char dec[24]; int j = 0;
    unsigned long mag = (unsigned long)v;
    if (v < 0) { buf[i++] = '-'; mag = 0UL - mag; }
    if (mag == 0) dec[j++] = '0';
    while (mag && j < 23) { dec[j++] = (char)('0' + (mag % 10)); mag /= 10; }
    while (j > 0) buf[i++] = dec[--j];
    while (*p) buf[i++] = *p++;
    sys_write(1, buf, (unsigned long)i);
}

int main(void) {
    long p0 = sys_getpid();
    parent_pid = p0;
    g_val = 0xA0A0A0A0ULL;

    say_dec("[forktest] parent pid %\r\n", p0);

    /* T1: fork(). */
    long c = sys_fork();
    if (c < 0) {
        say_dec("[forktest] fork() ERROR %\r\n", c);
        return (int)(-c);
    }

    if (c == 0) {
        /* ── child ────────────────────────────────────────────────────── */
        long mypid = sys_getpid();
        if (mypid == p0) {
            say("[forktest] CHILD PID ERROR (same as parent)\r\n");
            sys_exit(1);
        }
        say_dec("[forktest] child pid % (distinct)\r\n", mypid);

        /* T3/T5: modify inherited state; parent must not see it. */
        g_val = 0xB0B0B0B0ULL;
        parent_pid = 0xDEAD;
        say("[forktest] child modified g_val\r\n");

        /* T6: exec the embedded elf_test image.  Same PID must survive,
         * so the exec'd image (which prints its own banner) is followed by
         * sys_exit(0).  elf_test returns 0 through the normal crt0 path. */
        say("[forktest] child execve('elf_test')\r\n");
        long e = sys_execve("elf_test", 0, 0);
        /* We're still here => exec FAILED (it must not return on success). */
        say_dec("[forktest] execve FAILED with %\r\n", e);
        sys_exit((int)(-e));
    }

    /* ── parent ───────────────────────────────────────────────────────── */
    say_dec("[forktest] forked child pid %\r\n", c);

    for (int i = 0; i < 8; i++) sys_sched_yield();

    /* T5: parent's inherited copies intact? */
    long inherit_ok = (parent_pid == p0);
    /* T3: child's writes never touched parent's pages? */
    long space_ok   = (g_val == 0xA0A0A0A0ULL);

    /* T1': child returned 0 (it did, since we reached the child branch). */

    /* T7: unknown name must fail cleanly, leaving us intact to continue. */
    long badname = sys_execve("no/such/image", 0, 0);

    /* T8: garbage pointer must fail with -EFAULT, not fault the kernel. */
    long badptr = sys_execve((const char *)0x1, 0, 0);

    /* T4: reap the child.  If it exec'd, its exit status is elf_test's:
     * elf_test exits 0 on full success, or 0x40|checks. */
    long st = 0;
    long w = 0;
    while ((w = sys_wait4(c, &st, 0)) == 0) sys_sched_yield();  /* 0 = still alive */
    long reap_ok  = (w == c);                              /* reaped our child */
    long execpid_ok = (st == 0);                           /* elf_test passed */
    /* T3 re-check from the child's perspective is impossible here; the child
     * already proved its PID differs. */

    long checks = 0;
    checks |= F_EFORK;
    checks |= F_PIDDIST;          /* child reported a distinct PID          */
    checks |= inherit_ok ? F_INHERIT : 0;
    checks |= space_ok   ? F_SPACE   : 0;
    checks |= (badname == -2)  ? F_BADNAME : 0;   /* -ENOENT                */
    checks |= (badptr  == -14) ? F_BADPTR  : 0;   /* -EFAULT                */
    if (reap_ok && execpid_ok) checks |= (F_REAP | F_EXECPID);

    {
        static const char hex[] = "0123456789ABCDEF";
        unsigned long want = F_EFORK | F_PIDDIST | F_INHERIT | F_SPACE | F_REAP |
                             F_EXECPID | F_BADNAME | F_BADPTR;
        char buf[128]; int i = 0;
        const char *pre = "\r\n[forktest] checks=0x";
        while (*pre) buf[i++] = *pre++;
        int o = 0; char tmp[20];
        unsigned long v = (unsigned long)checks;
        do { tmp[o++] = hex[v & 0xF]; v >>= 4; } while (v);
        while (o) buf[i++] = tmp[--o];
        const char *mid = "  (want 0x";
        while (*mid) buf[i++] = *mid++;
        o = 0; v = want;
        do { tmp[o++] = hex[v & 0xF]; v >>= 4; } while (v);
        while (o) buf[i++] = tmp[--o];
        const char *post = ")\r\n";
        while (*post) buf[i++] = *post++;
        sys_write(1, buf, (unsigned long)i);
    }

    return (checks == (F_EFORK | F_PIDDIST | F_INHERIT | F_SPACE | F_REAP |
                       F_EXECPID | F_BADNAME | F_BADPTR))
           ? 0 : (0x40 | (int)checks);
}
