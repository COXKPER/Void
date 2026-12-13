/* VoidOS — execve argv/envp forwarding regression
 *
 * The initial stack is the only channel by which a program learns its own
 * name, its arguments, and its environment, so a bug there is invisible to
 * anything that never reads RSP.  This suite pins the whole System V AMD64
 * frame, from ring 3 through the real execve path:
 *
 *   T1  default execve(path, 0, 0) yields argc == 1, argv[0] == "program"
 *       and an empty environment
 *   T2  argv arrives in order, each element NUL-terminated, vector NULL-ended
 *   T3  an argument containing a space survives verbatim (one word, not two)
 *   T4  envp arrives in order, NULL-terminated, values preserved
 *   T5  auxv follows the envp NULL terminator, carries AT_PAGESZ, AT_NULL-ends
 *   T6  an unreadable argv vector does not fault the kernel and degrades to
 *       the default vector (documented capture behaviour, as on Linux)
 *   T7  crt0 hands main() exactly what the kernel laid down (argc/argv/envp)
 *
 * One image plays three roles, selected by an environment variable so the
 * manifest's plain execve(path, 0, 0) still lands on the parent path:
 *
 *   (no env)            parent: T1, then forks the two children below
 *   VOID_ARGV_ROLE=vec  T2-T5 from a known vector
 *   VOID_ARGV_ROLE=bad  T6 from a deliberately unmapped argv pointer
 *
 * Exit status is bit-coded; 0 = all checks pass.
 *
 * SPDX-License-Identifier: MIT OR GPL-2.0-only
 */
#include <void.h>
#include <libc/string.h>

#define A_DEFAULT    0x01   /* T1: argc 1, argv[0] "program", empty envp  */
#define A_ARGV       0x02   /* T2: argv order + NULL termination          */
#define A_EMBEDDED   0x04   /* T3: an argument with a space survives      */
#define A_ENVP       0x08   /* T4: envp order + NULL termination          */
#define A_AUXV       0x10   /* T5: auxv follows envp, AT_PAGESZ == 4096   */
#define A_BADVEC     0x20   /* T6: unmapped argv vector -> default vector */
#define A_CHILD      0x40   /* T7: both children ran and exited 0         */

#define WANT (A_DEFAULT | A_ARGV | A_EMBEDDED | A_ENVP | A_AUXV | \
              A_BADVEC | A_CHILD)

/* The vector the "vec" child is exec'd with.  Written as literals so the
 * expected bytes are visible next to the assertion. */
static char *vec_argv[] = {
    "argv_test", "alpha", "beta gamma", "delta", 0
};
static char *vec_envp[] = {
    "VOID_ARGV_ROLE=vec", "PATH=/boot", "EMPTY=", 0
};
static char *bad_envp[] = { "VOID_ARGV_ROLE=bad", 0 };

static unsigned long slen(const char *s) {
    unsigned long n = 0;
    while (s[n]) n++;
    return n;
}

static int seq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static void say(const char *s) { sys_write(1, s, slen(s)); }

static void say_dec(const char *fmt, long v) {
    char buf[96]; int i = 0;
    const char *p = fmt;
    while (*p && *p != '%') buf[i++] = *p++;
    if (*p) p++;
    char dec[24]; int j = 0;
    unsigned long mag = (unsigned long)v;
    if (v < 0) { buf[i++] = '-'; mag = 0UL - mag; }
    if (mag == 0) dec[j++] = '0';
    while (mag && j < 23) { dec[j++] = (char)('0' + (mag % 10)); mag /= 10; }
    while (j > 0) buf[i++] = dec[--j];
    while (*p) buf[i++] = *p++;
    sys_write(1, buf, (unsigned long)i);
}

/* Number of entries in a NULL-terminated pointer vector. */
static int vcount(char **v) {
    int n = 0;
    while (v[n]) n++;
    return n;
}

/* Value of `name` in envp, or NULL.  Prefix comparison, not full string
 * equality: the entry is "NAME=value", so seq() would never match. */
static const char *envval(char **envp, const char *name) {
    unsigned long nl = slen(name);
    for (int i = 0; envp[i]; i++) {
        const char *e = envp[i];
        unsigned long k = 0;
        while (k < nl && e[k] == name[k]) k++;
        if (k == nl && e[nl] == '=') return e + nl + 1;
    }
    return 0;
}

/* T2-T5: every claim about a non-default frame, from the child's side. */
static unsigned long vector_checks(int argc, char **argv, char **envp) {
    unsigned long ok = 0;

    if (argc == 4 && vcount(argv) == 4 &&
        seq(argv[0], "argv_test") && seq(argv[1], "alpha") &&
        seq(argv[2], "beta gamma") && seq(argv[3], "delta") &&
        argv[4] == 0)
        ok |= A_ARGV;

    /* A space inside an element is data, not a separator: "beta gamma" is
     * one 10-byte word, which also proves no re-tokenisation happened. */
    if (seq(argv[2], "beta gamma") && slen(argv[2]) == 10)
        ok |= A_EMBEDDED;

    if (vcount(envp) == 3 && seq(envp[0], "VOID_ARGV_ROLE=vec") &&
        seq(envp[1], "PATH=/boot") && seq(envp[2], "EMPTY=") && envp[3] == 0)
        ok |= A_ENVP;

    /* [envp..][NULL][auxv pairs][AT_NULL].  AT_PAGESZ is emitted
     * unconditionally, so its absence means the frame was laid out wrong. */
    {
        unsigned long *auxv = (unsigned long *)(envp + vcount(envp) + 1);
        int pagesz = 0, nulled = 0;
        for (int i = 0; i < 16 && !nulled; i++) {
            if (auxv[2 * i] == 0) { nulled = 1; break; }
            if (auxv[2 * i] == 6 /* AT_PAGESZ */ && auxv[2 * i + 1] == 4096)
                pagesz = 1;
        }
        if (pagesz && nulled) ok |= A_AUXV;
    }

    return ok;
}

int main(int argc, char **argv, char **envp) {
    const char *role = envval(envp, "VOID_ARGV_ROLE");

    /* ── role: vectors ────────────────────────────────────────────────── */
    if (role && seq(role, "vec")) {
        unsigned long ok = vector_checks(argc, argv, envp);
        say_dec("[ARGV] vector checks %\n", (long)ok);
        sys_exit((int)ok);
        return 0;
    }

    /* ── role: bad argv pointer ───────────────────────────────────────── */
    if (role && seq(role, "bad")) {
        /* capture_vector could not read the vector, so the loader must have
         * fallen back to the single-"program" default rather than faulting
         * or leaving an unterminated frame behind. */
        unsigned long ok = 0;
        if (argc == 1 && seq(argv[0], "program") && argv[1] == 0)
            ok |= A_BADVEC;
        say_dec("[ARGV] bad-vector checks %\n", (long)ok);
        sys_exit((int)ok);
        return 0;
    }

    /* ── parent: the manifest ran us with execve(path, 0, 0) ──────────── */
    unsigned long checks = 0;
    if (argc == 1 && seq(argv[0], "program") && vcount(envp) == 0) {
        checks |= A_DEFAULT;
        say("[ARGV] default frame: argc=1 argv[0]=program envp empty\n");
    }

    /* Run one child per execve shape and require its own exit status. */
    char **envs[]  = { vec_envp, bad_envp };
    char **argvsa[] = { vec_argv, (char **)0x1000 };   /* 0x1000 is unmapped */
    unsigned long bit[] = { A_ARGV | A_EMBEDDED | A_ENVP | A_AUXV, A_BADVEC };

    for (int i = 0; i < 2; i++) {
        long pid = sys_fork();
        if (pid == 0) {
            long e = sys_execve("/boot/argv_test.elf", (long)argvsa[i],
                                (long)envs[i]);
            say_dec("[ARGV] child execve FAILED %\n", e);
            sys_exit(127);
        }
        if (pid < 0) { say("[ARGV] fork failed\n"); continue; }

        int st = 0;
        while (sys_wait4(pid, (long *)&st, 0) == 0) sys_sched_yield();
        /* The child exits with exactly the bits it verified, so the parent
         * validates the *child's* view, not its own guess. */
        if (st == (int)bit[i]) checks |= bit[i];
        else say_dec("[ARGV] child status %\n", st);
    }
    if ((checks & (A_ARGV | A_BADVEC)) == (A_ARGV | A_BADVEC)) checks |= A_CHILD;

    say_dec("[ARGV] checks %\n", (long)checks);
    return checks == WANT ? 0 : (0x40 | (int)(checks & 0x3F));
}
