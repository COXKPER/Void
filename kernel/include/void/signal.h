/* VoidOS POSIX-ish signal ABI: numbers retain Linux/POSIX values. */
#ifndef VOID_SIGNAL_H
#define VOID_SIGNAL_H 1

#define SIGHUP 1
#define SIGINT 2
#define SIGQUIT 3
#define SIGILL 4
#define SIGTRAP 5
#define SIGABRT 6
#define SIGBUS 7
#define SIGFPE 8
#define SIGKILL 9
#define SIGUSR1 10
#define SIGSEGV 11
#define SIGUSR2 12
#define SIGPIPE 13
#define SIGALRM 14
#define SIGTERM 15
#define SIGCHLD 17

#define SYS_kill 520
#define SYS_sigaction 521
#define SYS_sigprocmask 522
#define SYS_sigreturn 523

#define SIG_BLOCK 0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2
#define SIG_DFL 0UL
#define SIG_IGN 1UL

struct void_sigaction { unsigned long handler, mask; unsigned flags; };

#endif
