/* VoidOS — <unistd.h> for freestanding userland
 *
 * POSIX-shaped wrappers over the <void.h> syscalls.  The implementation
 * lives in userland/libc/posix.c and is shared by osh and the ported
 * utilities; every wrapper turns the kernel's negative -VE_* return into
 * -1 plus `errno`, which is the contract the shell's error reporting
 * (strerror(errno)) expects.
 *
 * Deliberately absent: anything the kernel has no primitive for (chown,
 * link, symlink, fork+pty, *at() variants).  A missing prototype is a
 * compile error rather than a silent lie.
 *
 * Adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only).  See LICENSE.
 */
#ifndef VOID_USERLAND_UNISTD_H
#define VOID_USERLAND_UNISTD_H 1

#include <sys/types.h>
#include <stddef.h>

#define STDIN_FILENO  0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2

/* ── I/O ─────────────────────────────────────────────────────────────── */
ssize_t read(int fd, void *buf, size_t count);
ssize_t write(int fd, const void *buf, size_t count);
int     close(int fd);
off_t   lseek(int fd, off_t offset, int whence);
int     dup(int fd);
int     dup2(int oldfd, int newfd);
int     pipe(int fds[2]);

/* ── process ─────────────────────────────────────────────────────────── */
pid_t fork(void);
int execve(const char *path, char *const argv[], char *const envp[]);
int   execvp(const char *file, char *const argv[]);
void  _exit(int status);
pid_t getpid(void);
pid_t getppid(void);
pid_t getpgrp(void);
pid_t setsid(void);
int   setpgid(pid_t pid, pid_t pgid);
uid_t getuid(void);
uid_t geteuid(void);
gid_t getgid(void);
gid_t getegid(void);
unsigned int sleep(unsigned int seconds);
int   usleep(unsigned int usec);

/* ── filesystem ──────────────────────────────────────────────────────── */
int  unlink(const char *path);
int  rmdir(const char *path);
int  chdir(const char *path);
char *getcwd(char *buf, size_t size);
int  access(const char *path, int mode);
int  gethostname(char *name, size_t len);
int  isatty(int fd);
int sysconf(int name);

#define F_OK 0
#define X_OK 1
#define W_OK 2
#define R_OK 4

#define _SC_CLK_TCK 2

#endif /* VOID_USERLAND_UNISTD_H */
