/* libvoid — minimal userland ABI for Ring 3
 *
 * Syscall wrappers matching Linux x86_64 ABI:
 * - Args: RDI, RSI, RDX, RCX, R8, R9
 * - Syscall number in RAX
 * - Return: RAX (or RAX:RDX for 128-bit)
 * - SYSCALL clobbers RCX, R11; caller saves all other regs
 */
#ifndef LIBVOID_VOID_H
#define LIBVOID_VOID_H 1

#include <stdint.h>
#include <stddef.h>
#include <void/signal.h>

/* ── syscall numbers (Linux x86_64 compatible) ─────────────────────── */
#define SYS_read        0
#define SYS_write       1
#define SYS_open        2
#define SYS_close       3
#define SYS_lseek       8
#define SYS_mmap        9
#define SYS_munmap      11
#define SYS_brk         12
#define SYS_sched_yield 24
#define SYS_nanosleep   35
#define SYS_getpid      39
#define SYS_time       201
#define SYS_poweroff 518
#define SYS_shutdown 519
#define SYS_reboot 517
#define SYS_execve      59
#define SYS_exit        60
#define SYS_wait4       61
#define SYS_fork        67      /* Void slot (no Linux index)          */
#define SYS_fcntl       72      /* Linux x86_64 fcntl(2)               */
#define SYS_dup         32      /* Linux x86_64 dup(2)                 */
#define SYS_dup2        33      /* Linux x86_64 dup2(2)                */
#define SYS_getuid      102
#define SYS_geteuid     107
#define SYS_getgid      104
#define SYS_getegid     108
#define SYS_setuid      105
#define SYS_setgid      106
#define SYS_umask       95
#define SYS_getcwd      79
#define SYS_chdir       80
#define SYS_readdir     89
#define SYS_ioctl       16      /* Linux x86_64 ioctl(2) number          */
#define SYS_void_info   512     /* Void-native: returns version and ABI */
#define SYS_mem_info    515
#define SYS_fs_info     516
#define SYS_mkdir       530
#define SYS_unlink      531
#define SYS_rmdir       532
#define SYS_rename      533
#define SYS_mount       534
#define SYS_umount      535
#define SYS_sync        536
#define SYS_mount_info  537
#define SYS_uname       193     /* Void slot: Linux uses 63 for uname */

/* Plan 9 namespace: bind(2)/unbind(2) into the per-process union table
 * (kernel fs/ns.h).  Void-native numbers. */
#define SYS_ns_bind     90
#define SYS_ns_unbind   91
#define SYS_pipe       541 /* Void pipe(out, flags) syscall */

#define VOID_ABI_VERSION 1

/* ── open(2) flags ──────────────────────────────────────────────────── */
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR   2
#define O_NONBLOCK 0x800
#define O_CREAT 0x40
#define O_EXCL 0x80
#define O_TRUNC 0x200
#define O_APPEND 0x400
#define O_DIRECTORY 0x10000

/* ── fcntl commands ─────────────────────────────────────────────────── */
#define F_DUPFD   0
#define F_GETFD   1
#define F_SETFD   2
#define F_GETFL   3
#define F_SETFL   4

/* ── descriptor flags ───────────────────────────────────────────────── */
#define FD_CLOEXEC 1

/* ── struct timespec ─────────────────────────────────────────────────── */
struct timespec {
    int64_t tv_sec;
    int64_t tv_nsec;
};

/* ── mmap(2) prot/flags (Linux x86_64 values) ───────────────────────── */
#define PROT_NONE  0
#define PROT_READ  1
#define PROT_WRITE 2
#define PROT_EXEC  4

#define MAP_SHARED    0x01
#define MAP_PRIVATE   0x02
#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20    /* == MAP_ANON */
#define MAP_FAILED    ((void *)-1)

/* Standard errno values */
#define VE_PERM    1
#define VE_NOENT   2
#define VE_IO      5
#define VE_NOEXEC  8
#define VE_BADF    9
#define VE_CHILD   10
#define VE_AGAIN   11
#define VE_NOMEM   12
#define VE_ACCES   13
#define VE_FAULT   14
#define VE_BUSY    16
#define VE_EXIST   17
#define VE_NOTDIR  20
#define VE_ISDIR   21
#define VE_INVAL   22
#define VE_SPACE   28
#define VE_NAMETOOLONG 36
#define VE_NOSYS   38
#define VE_NOTEMPTY 39
#define VE_XDEV    18

/* ── syscall wrappers ───────────────────────────────────────────────── */

/* long syscall0(long num) */
static inline long syscall0(long num) {
    long ret;
    __asm__ volatile ("syscall"
                     : "=a"(ret)
                     : "a"(num)
                     : "rcx", "r11", "memory");
    return ret;
}

/* long syscall1(long num, long arg0) */
static inline long syscall1(long num, long arg0) {
    long ret;
    __asm__ volatile ("syscall"
                     : "=a"(ret)
                     : "a"(num), "D"(arg0)
                     : "rcx", "r11", "memory");
    return ret;
}

/* long syscall2(long num, long arg0, long arg1) */
static inline long syscall2(long num, long arg0, long arg1) {
    long ret;
    __asm__ volatile ("syscall"
                     : "=a"(ret)
                     : "a"(num), "D"(arg0), "S"(arg1)
                     : "rcx", "r11", "memory");
    return ret;
}

/* long syscall3(long num, long arg0, long arg1, long arg2) */
static inline long syscall3(long num, long arg0, long arg1, long arg2) {
    long ret;
    __asm__ volatile ("syscall"
                     : "=a"(ret)
                     : "a"(num), "D"(arg0), "S"(arg1), "d"(arg2)
                     : "rcx", "r11", "memory");
    return ret;
}

/* long syscall4(long num, long a0..a3) */
static inline long syscall4(long num, long a0, long a1, long a2, long a3) {
    long ret;
    register long r10 __asm__("r10") = a3;
    __asm__ volatile ("syscall" : "=a"(ret) : "a"(num), "D"(a0), "S"(a1), "d"(a2), "r"(r10) : "rcx", "r11", "memory");
    return ret;
}


static inline long syscall6(long num, long a0, long a1, long a2,
                            long a3, long a4, long a5) {
    long ret;
    register long r10 __asm__("r10") = a3;
    register long r8  __asm__("r8")  = a4;
    register long r9  __asm__("r9")  = a5;
    __asm__ volatile ("syscall"
                     : "=a"(ret)
                     : "a"(num), "D"(a0), "S"(a1), "d"(a2),
                       "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return ret;
}

static inline long sys_reboot(void) { return syscall0(SYS_reboot); }
static inline long sys_poweroff(void) { return syscall0(SYS_poweroff); }
static inline long sys_shutdown(void) { return syscall0(SYS_shutdown); }

static inline long sys_void_info(void) {
    return syscall0(SYS_void_info);
}

typedef struct {
    uint64_t usable_bytes, free_bytes, managed_bytes;
} void_mem_info_t;
typedef struct {
    uint64_t initrd_archive_bytes, vfs_file_bytes;
    uint32_t flags, reserved;
} void_fs_info_t;
typedef struct {
    char path[512];
    char fstype[16];
    uint32_t flags, reserved;
    uint64_t capacity_bytes, used_bytes;
} void_mount_info_t;

static inline long sys_mem_info(void_mem_info_t *out) {
    return syscall1(SYS_mem_info, (long)out);
}
static inline long sys_fs_info(void_fs_info_t *out) {
    return syscall1(SYS_fs_info, (long)out);
}
static inline long sys_mkdir(const char *path) { return syscall1(SYS_mkdir, (long)path); }
static inline long sys_unlink(const char *path) { return syscall1(SYS_unlink, (long)path); }
static inline long sys_rmdir(const char *path) { return syscall1(SYS_rmdir, (long)path); }
static inline long sys_rename(const char *oldpath, const char *newpath) { return syscall2(SYS_rename, (long)oldpath, (long)newpath); }
static inline long sys_mount(const char *source, const char *target, const char *fstype, unsigned long flags) { return syscall4(SYS_mount, (long)source, (long)target, (long)fstype, (long)flags); }
static inline long sys_umount(const char *target) { return syscall1(SYS_umount, (long)target); }
static inline long sys_sync(void) { return syscall0(SYS_sync); }
static inline long sys_mount_info(void_mount_info_t *out, size_t cap) { return syscall2(SYS_mount_info, (long)out, (long)cap); }

/* ── uname(2) ───────────────────────────────────────────────────────────
 * Linux `struct utsname` layout: six NUL-terminated 65-byte fields.  The
 * kernel fills the whole struct, so no field needs pre-clearing. */
struct utsname {
    char sysname[65];
    char nodename[65];
    char release[65];
    char version[65];
    char machine[65];
    char domainname[65];
};

static inline long sys_uname(struct utsname *out) { return syscall1(SYS_uname, (long)out); }

/* ── Plan 9 bind(2) ─────────────────────────────────────────────────────
 * 9front bind flags (kernel fs/ns.h).  MORDER is the low two bits; MCREATE
 * rides alongside.  Anything outside 0x17 is -VE_INVAL. */
#define NS_MREPL   0x0000
#define NS_MBEFORE 0x0001
#define NS_MAFTER  0x0002
#define NS_MCREATE 0x0004

/* bind(new, old, flags): make `old` in this process's namespace resolve into
 * the union that `new` heads.  Returns 0 or -errno. */
static inline long sys_bind(const char *newpath, const char *oldpath, int flags) {
    return syscall3(SYS_ns_bind, (long)newpath, (long)oldpath, flags);
}

/* unbind(old): drop every mount on `old`, back to the plain mount point. */
static inline long sys_unbind(const char *oldpath) {
    return syscall1(SYS_ns_unbind, (long)oldpath);
}



static inline long sys_read(int fd, void *buf, size_t count) {
    return syscall3(SYS_read, fd, (long)buf, count);
}

static inline long sys_nanosleep(const struct timespec *req, struct timespec *rem) {
    return syscall2(SYS_nanosleep, (long)req, (long)rem);
}

static inline long sys_fcntl(int fd, int cmd, long arg) {
    return syscall3(SYS_fcntl, fd, cmd, arg);
}

static inline long sys_dup(int fd) { return syscall1(SYS_dup, fd); }
static inline long sys_dup2(int from, int to) { return syscall2(SYS_dup2, from, to); }
static inline long sys_pipe(int fds[2], int flags) { return syscall2(SYS_pipe, (long)fds, flags); }

static inline long sys_getuid(void)  { return syscall0(SYS_getuid); }
static inline long sys_geteuid(void) { return syscall0(SYS_geteuid); }
static inline long sys_getgid(void)  { return syscall0(SYS_getgid); }
static inline long sys_getegid(void) { return syscall0(SYS_getegid); }
static inline long sys_setuid(unsigned long uid) { return syscall1(SYS_setuid, (long)uid); }
static inline long sys_setgid(unsigned long gid) { return syscall1(SYS_setgid, (long)gid); }
static inline long sys_umask(unsigned long mask) { return syscall1(SYS_umask, (long)mask); }

static inline long sys_write(int fd, const void *buf, size_t count) {
    return syscall3(SYS_write, fd, (long)buf, count);
}

/* ── one-write line builder ──────────────────────────────────────────────
 * The console is shared, so a result line assembled from several sys_write
 * calls can be split by another process's output.  Build the whole line and
 * emit it with a single write. */
typedef struct { char buf[192]; unsigned long n; } vline_t;

static inline void vl_init(vline_t *l) { l->n = 0; }

static inline void vl_str(vline_t *l, const char *s) {
    while (*s && l->n < sizeof(l->buf)) l->buf[l->n++] = *s++;
}

static inline void vl_dec(vline_t *l, long v) {
    char tmp[24];
    unsigned long i = 0;
    unsigned long mag = (unsigned long)v;
    if (v < 0) { vl_str(l, "-"); mag = 0UL - mag; }
    if (mag == 0) tmp[i++] = '0';
    while (mag && i < sizeof(tmp)) { tmp[i++] = (char)('0' + (mag % 10)); mag /= 10; }
    while (i > 0 && l->n < sizeof(l->buf)) l->buf[l->n++] = tmp[--i];
}

static inline void vl_emit(vline_t *l) { sys_write(1, l->buf, l->n); }

static inline long sys_sched_yield(void) {
    return syscall0(SYS_sched_yield);
}

static inline long sys_getpid(void) {
    return syscall0(SYS_getpid);
}

static inline long sys_time(int64_t *seconds) {
    return syscall1(SYS_time, (long)seconds);
}

static inline long sys_fork(void) {
    return syscall0(SYS_fork);
}

static inline long sys_wait4(long pid, long *ustatus, long options) {
    return syscall3(SYS_wait4, pid, (long)ustatus, options);
}

static inline long sys_execve(const char *path, long argv, long envp) {
    return syscall3(SYS_execve, (long)path, argv, envp);
}

static inline long sys_open(const char *path, int flags) {
    return syscall2(SYS_open, (long)path, flags);
}

static inline long sys_close(int fd) {
    return syscall1(SYS_close, fd);
}

static inline long sys_lseek(int fd, long offset, int whence) {
    return syscall3(SYS_lseek, fd, offset, whence);
}

static inline long sys_getcwd(char *buf, size_t size) {
    return syscall2(SYS_getcwd, (long)buf, size);
}

static inline long sys_chdir(const char *path) {
    return syscall1(SYS_chdir, (long)path);
}

/* mmap(2): length bytes of anonymous private memory.  addr==0 picks an
 * address (top-down, below the stack); addr!=0 maps fixed.  Returns the
 * mapping or MAP_FAILED (-1).  */
static inline void *sys_mmap(void *addr, size_t length, int prot, int flags,
                             int fd, long offset) {
    long ret = syscall6(SYS_mmap, (long)addr, (long)length, prot, flags,
                        fd, offset);
    return (ret == -1) ? MAP_FAILED : (void *)ret;
}

static inline long sys_munmap(void *addr, size_t length) {
    return syscall2(SYS_munmap, (long)addr, (long)length);
}

/* brk: set the break to `addr` and return the new break (or the current one
 * on query/no-op), positive, or -errno.  sys_brk returns the NEW break, not
 * the old one, so sbrk() keeps its own break cache in userspace. */
static inline long sys_brk(void *addr) {
    return syscall1(SYS_brk, (long)addr);
}

/* sbrk: increment the break by `inc` (negatives allowed) and return the OLD
 * break — the classic sbrk contract.  A pure query (inc == 0) reads the
 * kernel break directly and never moves it: passing a cached value back into
 * sys_brk would shrink the break to the stale cache.  All other calls use a
 * userspace break cache initialised on first move via sbrk(0).
 * Returns (void*)-1 on error.  */
static inline void *sys_sbrk(long inc) {
    if (inc == 0)
        return (void *)sys_brk(0);        /* read-only: never touches the break */

    static long brk_cache;                /* process-global userspace break (BSS) */
    if (!brk_cache) {
        long zero = sys_brk(0);
        if (zero <= 0) return (void *)-1;
        brk_cache = zero;
    }
    long old = brk_cache;
    long nb  = old + inc;                 /* overflow checked by the kernel below */
    if (nb < 0 || sys_brk((void *)nb) != nb) return (void *)-1;
    brk_cache = nb;
    return (void *)old;
}

static inline long sys_readdir(int fd, char *name) {
    return syscall2(SYS_readdir, fd, (long)name);
}

/* TTY control requests (Phase 14).  Mirrors kernel/include/dev/tty.h.
 * Echo on/off are the canonical testable toggles. */
#define VOID_TTY_ECHO_ON  0x545401
#define VOID_TTY_ECHO_OFF 0x545402

/* ioctl(2): Linux number 16; only the TTY requests above exist.  A
 * non-TTY fd (or an unknown request) is -VE_INVAL/-VE_BADF. */
static inline long sys_ioctl(int fd, unsigned long req, void *arg) {
    return syscall3(SYS_ioctl, fd, req, (long)arg);
}

static inline long sys_kill(long pid, int sig) {
    return syscall2(SYS_kill, pid, sig);
}

static inline long sys_sigaction(int sig, const struct void_sigaction *act, struct void_sigaction *oldact) {
    return syscall3(SYS_sigaction, sig, (long)act, (long)oldact);
}

static inline long sys_sigprocmask(int how, const uint64_t *set, uint64_t *oldset) {
    return syscall3(SYS_sigprocmask, how, (long)set, (long)oldset);
}

static inline void sys_sigreturn(void) {
    syscall0(SYS_sigreturn);
}

static inline void sys_exit(int status) {
    syscall1(SYS_exit, status);
    __builtin_unreachable();
}

#endif /* LIBVOID_VOID_H */
