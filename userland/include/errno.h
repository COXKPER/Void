/* VoidOS — <errno.h> for freestanding userland
 *
 * The kernel returns negative -VE_* codes from every syscall (see
 * <void.h>); the wrappers in libc/posix.c negate them into `errno`, so the
 * numeric values here are deliberately identical to the VE_* constants.
 * Only one thread runs shell code at a time in practice, so a single
 * process-wide integer is the honest storage (ponytail: swap for
 * __thread storage when userland threads exist).
 *
 * Adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only).  See LICENSE.
 */
#ifndef VOID_USERLAND_ERRNO_H
#define VOID_USERLAND_ERRNO_H 1

int *__errno_location(void);
#define errno (*__errno_location())

#define EPERM    1
#define ENOENT   2
#define ESRCH    3
#define EINTR    4
#define EIO      5
#define ENXIO    6
#define E2BIG    7
#define ENOEXEC  8
#define EBADF    9
#define ECHILD  10
#define EAGAIN  11
#define ENOMEM  12
#define EACCES  13
#define EFAULT  14
#define EBUSY   16
#define EEXIST  17
#define EXDEV   18
#define ENODEV  19
#define ENOTDIR 20
#define EISDIR  21
#define EINVAL  22
#define ENFILE  23
#define EMFILE  24
#define ENOTTY  25
#define EFBIG   27
#define ENOSPC  28
#define ESPIPE  29
#define EROFS   30
#define EPIPE   32
#define ERANGE  34
#define ENAMETOOLONG 36
#define ENOSYS  38
#define ENOTEMPTY 39
#define ELOOP   40
#define EWOULDBLOCK EAGAIN

#endif /* VOID_USERLAND_ERRNO_H */
