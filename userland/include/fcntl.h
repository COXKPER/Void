/* VoidOS — <fcntl.h> for freestanding userland
 *
 * The O_* values are the Linux x86_64 numbers the kernel already decodes
 * (kernel/include/syscall/syscall.h and system/include/void.h agree on
 * them), so a flag computed here reaches sys_vfs_open unchanged.
 *
 * open() takes three arguments in POSIX but the kernel's SYS_open takes
 * only (path, flags): the mode is not part of the ABI, because VoidOS's
 * VFS has no permission bits.  The variadic prototype keeps the ported
 * sources compiling without inventing a mode argument the kernel ignores.
 *
 * Adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only).  See LICENSE.
 */
#ifndef VOID_USERLAND_FCNTL_H
#define VOID_USERLAND_FCNTL_H 1

#include <sys/types.h>

#define O_RDONLY    0
#define O_WRONLY    1
#define O_RDWR      2
#define O_ACCMODE   3
#define O_CREAT     0x40
#define O_EXCL      0x80
#define O_TRUNC     0x200
#define O_APPEND    0x400
#define O_NONBLOCK  0x800
#define O_DIRECTORY 0x10000

/* Bits the kernel does not decode.  O_NOFOLLOW is honoured by open() in the
 * wrapper only if the path is a link — VoidOS has no symlinks, so it is a
 * no-op that keeps callers honest.  O_CLOEXEC is NOT an open(2) bit in this
 * ABI; the wrapper translates it into fcntl(F_SETFD, FD_CLOEXEC) after the
 * open succeeds, because the kernel only records close-on-exec per slot
 * (fs/bsd_fd.c bsd_fd_setfd). */
#define O_NOFOLLOW  0x20000
#define O_CLOEXEC   0x80000

#define F_DUPFD  0
#define F_GETFD  1
#define F_SETFD  2
#define F_GETFL  3
#define F_SETFL  4

#define FD_CLOEXEC 1

#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

int open(const char *path, int flags, ...);
int fcntl(int fd, int cmd, ...);

#endif /* VOID_USERLAND_FCNTL_H */
