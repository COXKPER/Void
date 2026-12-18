/* VoidOS — <sys/wait.h> for freestanding userland
 *
 * The kernel's wait4 (SYS_wait4) reports a POSIX-shaped status: the exit
 * code is `status >> 8` and the low byte carries the termination signal.
 * That is exactly what the existing callers read (system/simshell.c:289,
 * system/init/main.c, system/forkexec_test.c:122), so the classic WIF*
 * macros decompose the same word.
 *
 * wait4() polls: the kernel's process_try_reap returns 0 while the child
 * runs rather than blocking, so waitpid() spins with sched_yield() — the
 * same shape the existing callers already use.
 *
 * Adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only).  See LICENSE.
 */
#ifndef VOID_USERLAND_SYS_WAIT_H
#define VOID_USERLAND_SYS_WAIT_H 1

#include <sys/types.h>

#define WNOHANG    1
#define WUNTRACED  2

#define WIFEXITED(s)    (((s) & 0x7f) == 0)
#define WEXITSTATUS(s)  (((s) >> 8) & 0xff)
#define WIFSIGNALED(s)  (((s) & 0x7f) != 0 && ((s) & 0x7f) != 0x7f)
#define WTERMSIG(s)     ((s) & 0x7f)
#define WIFSTOPPED(s)   (((s) & 0xff) == 0x7f)
#define WSTOPSIG(s)     WEXITSTATUS(s)

pid_t wait(int *status);
pid_t waitpid(pid_t pid, int *status, int options);

#endif /* VOID_USERLAND_SYS_WAIT_H */
