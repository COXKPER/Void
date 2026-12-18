/* VoidOS — <signal.h> for freestanding userland
 *
 * osh wants POSIX job-control signals (SIGCHLD, SIGTSTP, SIGTTIN, SIGTTOU)
 * and the `struct sigaction`/`sigset_t` vocabulary.  The kernel's signal
 * ABI (system/include/void/signal.h) is a 31-signal bitmap with
 * `struct void_sigaction { handler, mask, flags }`, so the POSIX shapes
 * here map onto it directly: `sa_handler` is the handler word and
 * `sa_mask` is a 64-bit bitmap.
 *
 * Deliberately absent: sigprocmask() blocking, SA_SIGINFO/siginfo and
 * sigaltstack.  The kernel has no siginfo, so a handle that claimed to
 * deliver one would be a lie.  `sa_flags` is accepted and ignored (the
 * kernel has no SA_RESTART behaviour to honour).
 *
 * Adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only).  See LICENSE.
 */
#ifndef VOID_USERLAND_SIGNAL_H
#define VOID_USERLAND_SIGNAL_H 1

#include <stdint.h>
#include <sys/types.h>

/* The signal bitmap is 64 bits wide (kernel signal_pending/signal_mask);
 * the kernel defines handlers for 1..31, so NSIG is the first unused bit. */
#define NSIG 32

/* signal handlers may only touch variables of this type: a plain int, which
 * the compiler reloads rather than caching across the handler call. */
typedef int sig_atomic_t;

#define SIGHUP   1
#define SIGINT   2
#define SIGQUIT  3
#define SIGILL   4
#define SIGTRAP  5
#define SIGABRT  6
#define SIGBUS   7
#define SIGFPE   8
#define SIGKILL  9
#define SIGUSR1  10
#define SIGSEGV  11
#define SIGUSR2  12
#define SIGPIPE  13
#define SIGALRM  14
#define SIGTERM  15
#define SIGSTKFLT 16
#define SIGCHLD  17
#define SIGCONT  18
#define SIGSTOP  19
#define SIGTSTP  20
#define SIGTTIN  21
#define SIGTTOU  22
#define SIGURG   23
#define SIGXCPU  24
#define SIGXFSZ  25
#define SIGVTALRM 26
#define SIGPROF  27

#ifndef SIG_DFL
#define SIG_DFL ((void (*)(int))0)
#endif
#ifndef SIG_IGN
#define SIG_IGN ((void (*)(int))1)
#endif
#define SIG_ERR ((void (*)(int))-1)

#define SIG_BLOCK   0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2

/* Accepted, ignored: the kernel has no restarted-syscall semantics. */
#define SA_RESTART    0x10000000
#define SA_NOCLDSTOP  0x00000001
#define SA_NOCLDWAIT  0x00000002
#define SA_SIGINFO    0x00000004

typedef uint64_t sigset_t;

struct sigaction {
    void (*sa_handler)(int);
    sigset_t sa_mask;
    int sa_flags;
};

void (*signal(int sig, void (*handler)(int)))(int);
int sigaction(int sig, const struct sigaction *act, struct sigaction *old);
int sigemptyset(sigset_t *set);
int sigfillset(sigset_t *set);
int sigaddset(sigset_t *set, int sig);
int sigdelset(sigset_t *set, int sig);
int sigismember(const sigset_t *set, int sig);
int sigprocmask(int how, const sigset_t *set, sigset_t *oldset);
int kill(pid_t pid, int sig);

#endif /* VOID_USERLAND_SIGNAL_H */
