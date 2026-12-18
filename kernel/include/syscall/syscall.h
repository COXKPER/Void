/* VoidOS — syscall ABI
 *
 * ══ Calling convention (x86_64, SYSCALL/SYSRET) ══════════════════════
 *   RAX  syscall number
 *   RDI  arg0     RSI  arg1     RDX  arg2
 *   R10  arg3     R8   arg4     R9   arg5
 *   RAX  return value (negative = -errno, POSIX style)
 *
 * R10 replaces RCX for arg3 because SYSCALL clobbers RCX with the return
 * RIP; R11 is likewise clobbered with RFLAGS.  This matches the Linux
 * x86_64 convention so a future libc port needs no shim.
 *
 * Entry:  SYSCALL   → syscall_entry (IA32_LSTAR)
 * Return: IRETQ     → uniform with the interrupt path, so the scheduler
 *                     may switch threads inside a syscall.
 *
 * Syscall numbers follow Linux x86_64 where an equivalent exists, so
 * userspace built against those numbers keeps working as the surface
 * grows.  This is number compatibility only — not POSIX compliance.
 */
#ifndef VOID_SYSCALL_H
#define VOID_SYSCALL_H 1

#include <void/types.h>
#include <arch/x86_64/idt.h>

/* Forward declarations */
struct process;
typedef struct process process_t;

/* ── syscall numbers (Linux x86_64 compatible) ───────────────────────── */
#define SYS_read                 0
#define SYS_write                1
#define SYS_open                 2    /* Linux x86_64 open(2)           */
#define SYS_close                3
#define SYS_lseek                8
#define SYS_mmap                 9    /* Linux x86_64 mmap(2)           */
#define SYS_munmap              11    /* Linux x86_64 munmap(2)         */
#define SYS_brk                 12    /* Linux x86_64 brk(2)            */
#define SYS_ioctl               16    /* Linux x86_64 ioctl(2) (TTY only) */
#define SYS_sched_yield          24
#define SYS_nanosleep            35    /* Linux x86_64 nanosleep(2)      */
#define SYS_getpid               39
#define SYS_time                201   /* Unix seconds from the CMOS RTC */
#define SYS_exit                 60
#define SYS_wait4                61
#define SYS_execve               59   /* Linux x86_64 number            */
#define SYS_ipc_endpoint_create  62
#define SYS_ipc_send             63
#define SYS_ipc_recv             64
#define SYS_ipc_close            65
#define SYS_fork                 67   /* no Linux index; Void slot      */
#define SYS_fcntl                72   /* Linux x86_64 fcntl(2)          */
#define SYS_dup                  32   /* Linux x86_64 dup(2)            */
#define SYS_dup2                 33   /* Linux x86_64 dup2(2)           */
#define SYS_getuid               102  /* Linux x86_64 getuid(2)         */
#define SYS_getgid               104  /* Linux x86_64 getgid(2)         */
#define SYS_geteuid              107  /* Linux x86_64 geteuid(2)        */
#define SYS_getegid              108  /* Linux x86_64 getegid(2)        */
#define SYS_setuid               105  /* Linux x86_64 setuid(2)         */
#define SYS_setgid               106  /* Linux x86_64 setgid(2)         */
#define SYS_umask                95   /* Linux x86_64 umask(2)          */
#define SYS_getcwd               79   /* Linux x86_64 getcwd(2)         */
#define SYS_chdir                80
#define SYS_readdir              89   /* Void-native (no Linux dirent)  */
#define SYS_stat                318   /* Linux newfstatat shape         */
/* Void-native extension range: intentionally outside Linux syscall IDs. */
#define SYS_void_info           512   /* Returns Void kernel/ABI version */
#define SYS_fb_info             513   /* Validated framebuffer metadata */
#define SYS_fb_fill             514   /* Clipped RGB rectangle */
#define SYS_mem_info            515   /* PMM free/usable/managed bytes */
#define SYS_fs_info             516   /* Read-only VFS/initrd summary */
#define SYS_mkdir               530
#define SYS_unlink              531
#define SYS_rmdir               532
#define SYS_rename              533
#define SYS_mount               534
#define SYS_umount              535
#define SYS_sync                536
#define SYS_mount_info          537
/* uname(2).  Linux uses 63 for it (193 is fgetxattr), but 63 is Void's
 * SYS_ipc_send, so the uname slot is Void-native like the other extensions.
 * The struct is Linux's `struct utsname` shape; only the number differs. */
#define SYS_uname               193

/* Plan 9 namespace: bind(2)/unbind(2) into the per-process union table
 * (fs/ns.h).  Void-native numbers, deliberately outside the Linux range. */
#define SYS_ns_bind              90   /* bind(new, old, flags)           */
#define SYS_ns_unbind            91   /* unbind(old)                     */
#define SYS_pipe                541   /* Void-native pipe(out, flags)    */

#define VOID_ABI_VERSION        1

/* ── fcntl commands ─────────────────────────────────────────────────── */
#define F_DUPFD   0
#define F_GETFD   1
#define F_SETFD   2
#define F_GETFL   3
#define F_SETFL   4

/* ── descriptor flags (fcntl F_GETFD/F_SETFD) ─────────────────────────── */
#define FD_CLOEXEC 1

/* ── struct timespec ─────────────────────────────────────────────────── */
struct timespec {
    int64_t tv_sec;
    int64_t tv_nsec;
};

/* ── errno values (negated on return, POSIX names) ───────────────────── */
#define VE_PERM     1    /* EPERM  */
#define VE_NOENT    2    /* ENOENT */
#define VE_INTR     4    /* EINTR  */
#define VE_IO       5    /* EIO    */
#define VE_NOEXEC   8    /* ENOEXEC */
#define VE_BADF     9    /* EBADF  */
#define VE_CHILD   10    /* ECHILD */
#define VE_AGAIN   11    /* EAGAIN */
#define VE_NOMEM   12    /* ENOMEM */
#define VE_FAULT   14    /* EFAULT */
#define VE_INVAL   22    /* EINVAL */
#define VE_NOSYS   38    /* ENOSYS */
#define VE_NAMETOOLONG 36 /* ENAMETOOLONG */
#define VE_ISDIR  21    /* EISDIR */
#define VE_NOTDIR 20    /* ENOTDIR */
#define VE_ACCES  13    /* EACCES */
#define VE_SPACE  28    /* ENOSPC  */
#define VE_EXIST  17    /* EEXIST  */
#define VE_BUSY   16    /* EBUSY   */
#define VE_NOTEMPTY 39 /* ENOTEMPTY */
#define VE_XDEV   18    /* EXDEV   */
#define VE_RANGE  34    /* ERANGE  */

/* Marker placed in isr_frame_t.vector for frames built by syscall_entry,
 * so the scheduler and fault handlers can tell a syscall frame from a
 * real interrupt frame. */
#define SYSCALL_FRAME_VECTOR 0x80

/* ── API ──────────────────────────────────────────────────────────────── */

/* Program IA32_EFER.SCE, STAR, LSTAR and FMASK. Call once per CPU,
 * after gdt_init(). */
void syscall_init(void);

/* Point syscall entry at this thread's kernel stack.  Called by the
 * scheduler on every switch, so a syscall from Ring 3 always lands on
 * the kernel stack belonging to the thread that made it. */
void syscall_set_kernel_stack(uint64_t rsp);

/* C dispatcher, called from syscall_entry. Returns the frame to restore
 * (differs from the input frame when the call caused a context switch). */
isr_frame_t *syscall_dispatch(isr_frame_t *frame);

int64_t sys_nanosleep(process_t *p, const struct timespec *req, struct timespec *rem);

/* ── User pointer validation and copy (shared by syscalls) ────────── */
bool user_range_ok(struct process *p, uint64_t base, uint64_t len, bool need_write);
bool copy_from_user(struct process *p, void *dst, uint64_t usrc, uint64_t len);
bool copy_to_user(struct process *p, uint64_t udst, const void *src, uint64_t len);

/* ── IPC syscall handlers (Phase 7) ───────────────────────────────── */
int32_t sys_ipc_endpoint_create(void);
int32_t sys_ipc_send(int32_t dest_handle, uint32_t tag,
                     const void *data, uint32_t data_len);
int32_t sys_ipc_recv(int32_t handle, uint32_t *tag_out,
                     void *data_out, uint32_t max_len, uint32_t flags);
int32_t sys_ipc_close(int32_t handle);
int32_t sys_ipc_connect(int32_t target_pid, uint32_t serv_endpoint_id);

/* ── Service registry syscall handlers (Phase 9) ──────────────────── */
int32_t sys_sr_register(const char *name, int32_t handle);
int32_t sys_sr_unregister(const char *name, int32_t handle);
int32_t sys_sr_lookup(const char *name);

/* ── Memory syscall handlers (Phase 12) ───────────────────────────── */
/* brk/sbrk.  `addr` is the new break.  addr == 0 queries the current
 * break (sbrk(0)); anything below p->heap_start returns the current
 * break unchanged (POSIX brk()); successful grow/shrink returns the new
 * break.  Returns positive break addresses on success, -errno on
 * failure. */
int64_t sys_brk(struct process *p, uint64_t addr);

/* uname: copy the identity tuple (void/utsname.h) to userspace.  Returns 0
 * or -VE_FAULT when `u` is not a writable user buffer. */
int64_t sys_uname(struct process *p, uint64_t u);

/* ── syscall table (syscall_table.c) ───────────────────────────────────
 * The single list of what the ABI contains; the dispatcher has the same set
 * as switch cases.  Adding a syscall: SYS_x in this header, one SY(x) row
 * there, one case in syscall.c. */
uint32_t syscall_count(void);
const char *syscall_name(uint32_t nr);

/* mmap/munmap (Phase 12).  mmap: anonymous private mapping only today —
 * addr==0 picks an address, fd/offset must be -1/0 (rejected otherwise).
 * Returns the mapped address (page-aligned), or -errno.  munmap: releases
 * a page-aligned [addr, addr+length) range. */
long sys_mmap(struct process *p, uint64_t addr, uint64_t length, int prot,
              int flags, int fd, uint64_t offset);
long sys_munmap(struct process *p, uint64_t addr, uint64_t length);

#endif /* VOID_SYSCALL_H */
