/* VoidOS POSIX-ish signal ABI */
#ifndef LIBVOID_SIGNAL_H
#define LIBVOID_SIGNAL_H 1

#include <stdint.h>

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

struct void_sigaction {
    unsigned long handler;
    unsigned long mask;
    unsigned flags;
};

/* Matches kernel isr_frame_t for signal handler frame context */
typedef struct {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t vector, error_code;
    uint64_t rip, cs, rflags, rsp, ss;
} void_ucontext_t;

#endif
