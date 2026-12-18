/* VoidOS — syscall MSR setup, user-pointer validation, dispatcher
 *
 * Every pointer arriving from Ring 3 is untrusted.  copy_from_user()
 * walks the caller's own page tables to confirm each page is present and
 * USER-accessible before the kernel dereferences anything, so a bad
 * pointer becomes -EFAULT instead of a kernel page fault or a read of
 * kernel memory through a user-supplied address.
 */
#include <syscall/syscall.h>
#include <arch/x86_64/cpu.h>
#include <arch/x86_64/gdt.h>
#include <proc/process.h>
#include <sched/sched.h>
#include <mm/vmm.h>
#include <mm/kheap.h>
#include <arch/x86_64/cpu.h>
#include <mm/pmm.h>
#include <dev/serial.h>
#include <dev/serial_drv.h>
#include <dev/tty.h>
#include <dev/console.h>
#include <void/fb.h>
#include <void/boot.h>
#include <void/acpi.h>
#include <void/power.h>
#include <void/signal.h>
#include <dev/rtc.h>
#include <void/voidfs.h>
#include <ipc/ipc.h>
#include <svc/svc.h>
#include <mm/user_mem.h>
#include <mm/pmm.h>          /* PAGE_SIZE */
#include <elf/elf.h>         /* elf_nx_enabled() */
#include <fs/ns.h>
#include <fs/bsd_fd.h>       /* BSD dup/dup2/fcntl(F_GETFD/F_DUPFD)      */
#include <proc/cred.h>       /* uid/gid/umask                            */
#include <void/utsname.h>    /* g_utsname: the one identity tuple        */

#ifndef O_NONBLOCK
#define O_NONBLOCK 0x800
#endif

void power_request_init(uint32_t kind);

void pipe_fd_ref(fd_entry_t *fd) {
    if (!fd || fd->type != FD_PIPE || !fd->object) return;
    pipe_object_t *q = fd->object;
    bool irq_was_on = interrupts_enabled(); interrupts_disable();
    while (__atomic_exchange_n(&q->lock, 1, __ATOMIC_ACQUIRE)) __asm__ volatile("pause");
    q->refs++;
    if ((fd->flags & 3) == 0) q->readers++; else q->writers++;
    __atomic_store_n(&q->lock, 0, __ATOMIC_RELEASE);
    if (irq_was_on) interrupts_enable();
}
void pipe_fd_release(fd_entry_t *fd) {
    if (!fd || fd->type != FD_PIPE || !fd->object) return;
    pipe_object_t *q = fd->object;
    bool irq_was_on = interrupts_enabled(); interrupts_disable();
    while (__atomic_exchange_n(&q->lock, 1, __ATOMIC_ACQUIRE)) __asm__ volatile("pause");
    if ((fd->flags & 3) == 0) q->readers--; else q->writers--;
    int free_it = --q->refs == 0;
    __atomic_store_n(&q->lock, 0, __ATOMIC_RELEASE);
    if (irq_was_on) interrupts_enable();
    if (free_it) kfree(q);
    fd->type = FD_NONE; fd->object = NULL; fd->offset = 0; fd->flags = 0;
}

#define PAGE_MASK  (~(PAGE_SIZE - 1))

/* ── sys_brk ─────────────────────────────────────────────────────────────
 * brk(2)/sbrk(2) merged into one syscall, Linux brk semantics: the kernel
 * tracks brk_current and moves it on demand; sbrk(n) is a userspace wrapper
 * that queries then moves.
 *
 *   addr == 0                     → return brk_current (sbrk(0))
 *   addr < heap_start             → return brk_current unchanged
 *   addr in [brk_current, heap]   → grow/shrink, return the NEW break
 *   grow runs out of frames       → return -ENOMEM, break unchanged
 *
 * Shrink is best-effort (release pages where safe); Linux makes brk shrink
 * infallible too (ENOMEM is only possible on grow).  Old break is never
 * returned by the kernel — the sbrk(±n) arithmetic lives in libvoid where
 * the userspace break cache (a process global) can hold it.
 */
int64_t sys_brk(process_t *p, uint64_t addr) {
    if (!p || !p->heap_start) return -VE_INVAL;
    if (addr == 0) return (int64_t)p->brk_current;        /* sbrk(0) */
    if (addr < p->heap_start)  return (int64_t)p->brk_current; /* no-op */

    int r = um_brk_set(p, addr);
    if (r) return (int64_t)r;
    return (int64_t)p->brk_current;
}

/* Flag / prot constants (Linux x86_64 values, mirrored in userland/void.h).
 * The kernel accepts only the anonymous/private subset and rejects anything
 * else loudly rather than silently mis-map. */
#define PROT_NONE  0
#define PROT_READ  1
#define PROT_WRITE 2
#define PROT_EXEC  4
#define MAP_SHARED    0x01
#define MAP_PRIVATE   0x02
#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20

/* ── mmap prot → VMM flags ──────────────────────────────────────────────
 * PROT_READ alone maps a readable (no-write) page.  x86 paging cannot
 * express read-disabled pages, so PROT_NONE still maps the page readable;
 * mmap refuses PROT_NONE rather than pretend.  PROT_EXEC adds nothing to
 * the PTE (the loader only ever clears NX; x86 has no exec-disable missing
 * here), and when the CPU has no NX, PROT_NONE<->EXEC distinctions collapse.
 */
static uint64_t mmap_prot_flags(int prot) {
    uint64_t f = 0;
    if (prot & PROT_WRITE)  f |= VMM_WRITE;
    if (!(prot & PROT_EXEC) && elf_nx_enabled()) f |= VMM_NX;
    return f;
}

/* ── sys_mmap ───────────────────────────────────────────────────────────
 * Anonymous MAP_PRIVATE mapping of `length` bytes.
 *
 *   addr == 0    → reserve top-down below the stack (um_mmap_reserve)
 *   addr != 0    → fixed map; must be page-aligned and land on free pages
 *
 * Pages are allocated eagerly: Void has no on-demand user page-fault
 * handler (a user #PF kills the process), so every mapped page must be
 * present from the start.  PROT_NONE is rejected (x86 can't express it),
 * as are file/offset forms and any flag outside MAP_PRIVATE|ANONYMOUS.
 */
long sys_mmap(process_t *p, uint64_t addr, uint64_t length, int prot,
              int flags, int fd, uint64_t offset) {
    if (!p || !p->cr3) return -VE_PERM;

    /* ── argument checks ───────────────────────────────────────────── */
    if (length == 0) return -VE_INVAL;
    if (length >= USER_MMAP_TOP || length > UINT64_MAX-(PAGE_SIZE-1)) return -VE_NOMEM;

    int map_type = flags & (MAP_PRIVATE | MAP_SHARED);
    if (map_type != MAP_PRIVATE && map_type != MAP_SHARED)
        return -VE_INVAL;                              /* must have exactly one */
    if (prot == PROT_NONE) return -VE_INVAL;

    if (flags & ~(MAP_PRIVATE | MAP_SHARED | MAP_ANONYMOUS | MAP_FIXED))
        return -VE_INVAL;                              /* unsupported flag bits */
    if ((flags & MAP_FIXED) && (addr == 0 || (addr & (PAGE_SIZE - 1)) != 0)) return -VE_INVAL;
    if ((flags & MAP_FIXED) && addr >= USER_MMAP_TOP) return -VE_INVAL;
    if ((flags & MAP_FIXED) && addr > UINT64_MAX-length) return -VE_INVAL;
    if ((flags & MAP_FIXED) && addr + length > USER_MMAP_TOP) return -VE_INVAL;

    bool is_anon = (flags & MAP_ANONYMOUS) != 0;
    const char *file_data = NULL;
    uint64_t file_size = 0;

    if (is_anon) {
        if (fd != -1 || offset != 0) return -VE_INVAL;
    } else {
        /* File-backed mapping */
        if (fd == -1) return -VE_INVAL;
        if (fd < 0 || fd >= MAX_FDS) return -VE_BADF;
        if (p->fds[fd].type != FD_VFS) return -VE_BADF;
        int kind = -1;
        int r = vfs_get_file_info(p->fds[fd].object, &file_data, &file_size, &kind);
        if (r < 0) return r;
        if (kind != VFS_KIND_REG) { vfs_put_file_data(file_data); return -VE_ACCES; }
        if ((offset & (PAGE_SIZE - 1)) != 0) { vfs_put_file_data(file_data); return -VE_INVAL; }
        if (offset > file_size) { vfs_put_file_data(file_data); return -VE_INVAL; }
        if ((flags & MAP_SHARED) && (prot & PROT_WRITE)) { vfs_put_file_data(file_data); return -VE_ACCES; }
        if(file_size&&!file_data)return -VE_NOMEM;
    }

    uint64_t n = (length + PAGE_SIZE - 1) & PAGE_MASK; /* page align    */

    /* ── choose base ──────────────────────────────────────────────── */
    uint64_t base;
    if (flags & MAP_FIXED) {
        if (addr >= USER_MMAP_TOP || addr + n < addr || addr + n > USER_MMAP_TOP) { vfs_put_file_data(file_data); return -VE_INVAL; }
        /* Unmap existing pages in [addr, addr + n) */
        for (uint64_t va = addr; va < addr + n; va += PAGE_SIZE) {
            uint64_t pte = vmm_get_pte((uint64_t *)p->cr3, va);
            if (pte & VMM_PRESENT) {
                uint64_t phys = vmm_unmap_page((uint64_t *)p->cr3, va);
                if (phys) pmm_free_frame(phys);
                for (uint32_t i = 0; i < p->umap_count; i++) {
                    if (p->umap[i].virt == va) {
                        p->umap[i] = p->umap[p->umap_count - 1];
                        p->umap_count--;
                        break;
                    }
                }
            }
        }
        base = addr;
    } else if (addr == 0) {
        int r = um_mmap_reserve(p, n, &base);
        if (r) { vfs_put_file_data(file_data); return r; }
    } else {
        if ((addr & (PAGE_SIZE - 1)) != 0) { vfs_put_file_data(file_data); return -VE_INVAL; }  /* aligned */
        if (addr >= USER_MMAP_TOP) { vfs_put_file_data(file_data); return -VE_INVAL; }  /* stack   */
        if (addr + n < addr) { vfs_put_file_data(file_data); return -VE_NOMEM; }  /* wrap    */
        if (!um_range_clear(p, addr, addr + n)) { vfs_put_file_data(file_data); return -VE_INVAL; } /* overlap */
        base = addr;
    }

    /* ── eager page allocation & population ─────────────────────────── */
    uint64_t f = mmap_prot_flags(prot);
    for (uint64_t va = base; va < base + n; va += PAGE_SIZE) {
        if (process_alloc_user_page(p, va, f) != VOID_OK) {
            /* Partial mapping: release what we mapped and fail. */
            for (uint64_t v = base; v < va; v += PAGE_SIZE) {
                uint64_t phys = vmm_unmap_page((uint64_t *)p->cr3, v);
                if (phys) pmm_free_frame(phys);
                for (uint32_t i = 0; i < p->umap_count; i++) {
                    if (p->umap[i].virt == v) {
                        p->umap[i] = p->umap[p->umap_count - 1];
                        p->umap_count--;
                        break;
                    }
                }
            }
            vfs_put_file_data(file_data);
            return -VE_NOMEM;
        }

        if (file_data) {
            uint64_t file_off = offset + (va - base);
            if (file_off < file_size) {
                uint64_t chunk = file_size - file_off;
                if (chunk > PAGE_SIZE) chunk = PAGE_SIZE;

                uint64_t phys = vmm_virt_to_phys((uint64_t *)p->cr3, va);
                if (phys) {
                    uint8_t *dst = (uint8_t *)(phys + g_boot.hhdm_offset);
                    const uint8_t *src = (const uint8_t *)file_data + file_off;
                    for (uint64_t b = 0; b < chunk; b++) {
                        dst[b] = src[b];
                    }
                }
            }
        }
    }
    vfs_put_file_data(file_data);
    return (long)base;
}

/* ── sys_munmap ─────────────────────────────────────────────────────────
 * Release a page-aligned [addr, addr+length) range.  Only pages inside that
 * range are unmapped and freed, so releasing a low mapping leaves mappings
 * above it intact (the anonymous region grows down, so this matters).  The
 * range may span partly-mapped spans; the page walk finds what is there.
 * A range is refused only when it would touch the user stack, which no
 * process may unmap.  Linux keeps the code/data image mapped; an exec'd
 * new image re-maps it rather than munmap'ing.
 */
long sys_munmap(process_t *p, uint64_t addr, uint64_t length) {
    if (!p || !p->cr3) return -VE_PERM;
    if (length == 0) return -VE_INVAL;
    if ((addr & (PAGE_SIZE - 1)) != 0) return -VE_INVAL;

    uint64_t n = (length + PAGE_SIZE - 1) & PAGE_MASK;
    if (addr + n < addr || addr + n > USER_MMAP_TOP) return -VE_INVAL; /* stack */

    um_release_range(p, addr, addr + n);
    return 0;
}

/* ── MSRs ────────────────────────────────────────────────────────────── */
#define IA32_EFER   0xC0000080
#define IA32_STAR   0xC0000081
#define IA32_LSTAR  0xC0000082
#define IA32_FMASK  0xC0000084

#define EFER_SCE    (1ULL << 0)     /* System Call Extensions enable */

extern void syscall_entry(void);
extern uint64_t syscall_kernel_rsp;   /* in syscall_entry.asm */

static inline uint64_t rdmsr(uint32_t msr) {
    uint32_t lo, hi;
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}
static inline void wrmsr(uint32_t msr, uint64_t v) {
    __asm__ volatile ("wrmsr" : : "c"(msr), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)));
}

/* ── syscall_init ────────────────────────────────────────────────────── */
void syscall_init(void) {
    wrmsr(IA32_EFER, rdmsr(IA32_EFER) | EFER_SCE);

    /* STAR[47:32] = kernel CS for SYSCALL (SS = that + 8).
     * STAR[63:48] = base for SYSRET: CS = base + 16, SS = base + 8.
     * With base 0x13: SYSRET CS = 0x23 (UCODE|3), SS = 0x1B (UDATA|3). */
    wrmsr(IA32_STAR, ((uint64_t)0x13 << 48) | ((uint64_t)GDT_SEL_KCODE << 32));

    wrmsr(IA32_LSTAR, (uint64_t)syscall_entry);

    /* Clear IF on entry so a syscall cannot be interrupted before it has
     * finished switching to the kernel stack.  Also clear TF and DF. */
    wrmsr(IA32_FMASK, 0x700);

    kprintf("[SYSCALL] SYSCALL/SYSRET armed, entry @ %p\n\r", (void *)syscall_entry);
    {
        uint32_t lo = 0, hi = 0;
        __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000102u));
        kprintf("[SYSCALL] KERNEL_GS_BASE = 0x%08x%08x\n\r", (uint64_t)hi, (uint64_t)lo);
    }
}

void syscall_set_kernel_stack(uint64_t rsp) {
    syscall_kernel_rsp = rsp;
    cpu_local_t *cpu = this_cpu();
    if (cpu) cpu->kernel_rsp = rsp;
}

/* ── user pointer validation ─────────────────────────────────────────────
 * A user buffer is acceptable only if every byte lies in the lower half
 * AND every page backing it is present with the USER bit set in the
 * caller's address space.  Checking USER (not just present) is what stops
 * a process from naming a kernel page it happens to know about. */
#define USER_LIMIT 0x0000800000000000ULL

bool user_range_ok(process_t *p, uint64_t base, uint64_t len, bool need_write) {
    if (!p || len == 0) return false;
    if (base >= USER_LIMIT) return false;
    if (len > USER_LIMIT) return false;
    if (base + len < base) return false;          /* wrap */
    if (base + len > USER_LIMIT) return false;

    uint64_t first = base & ~(PAGE_SIZE - 1);
    uint64_t last  = (base + len - 1) & ~(PAGE_SIZE - 1);

    for (uint64_t v = first; v <= last; v += PAGE_SIZE) {
        uint64_t pte = vmm_get_pte((uint64_t *)p->cr3, v);
        if (!(pte & VMM_PRESENT)) return false;
        if (!(pte & VMM_USER))    return false;
        if (need_write && !(pte & VMM_WRITE)) {
            if (pte & VMM_COW) {
                if (!vmm_handle_cow(p, v)) return false;
            } else {
                return false;
            }
        }
    }
    return true;
}

/* Copy from user space into a kernel buffer through the HHDM, one page at
 * a time.  Reading through the HHDM rather than the user virtual address
 * means the copy cannot be redirected by a concurrent remap. */
bool copy_from_user(process_t *p, void *dst, uint64_t usrc, uint64_t len) {
    if (!user_range_ok(p, usrc, len, false)) return false;

    uint8_t *out = (uint8_t *)dst;
    uint64_t done = 0;
    while (done < len) {
        uint64_t va     = usrc + done;
        uint64_t page   = va & ~(PAGE_SIZE - 1);
        uint64_t offset = va - page;
        uint64_t chunk  = PAGE_SIZE - offset;
        if (chunk > len - done) chunk = len - done;

        uint64_t phys = vmm_virt_to_phys((uint64_t *)p->cr3, va);
        if (!phys) return false;

        const uint8_t *src = (const uint8_t *)(phys + g_boot.hhdm_offset);
        for (uint64_t i = 0; i < chunk; i++) out[done + i] = src[i];
        done += chunk;
    }
    return true;
}

/* ── copy_to_user ────────────────────────────────────────────────────────
 * Write to user space via HHDM, one page at a time. Validates every page
 * in the range before writing. */
bool copy_to_user(process_t *p, uint64_t udst, const void *src, uint64_t len) {
    if (!user_range_ok(p, udst, len, true)) return false;

    const uint8_t *in = (const uint8_t *)src;
    uint64_t done = 0;
    while (done < len) {
        uint64_t va     = udst + done;
        uint64_t page   = va & ~(PAGE_SIZE - 1);
        uint64_t offset = va - page;
        uint64_t chunk  = PAGE_SIZE - offset;
        if (chunk > len - done) chunk = len - done;

        uint64_t phys = vmm_virt_to_phys((uint64_t *)p->cr3, va);
        if (!phys) return false;

        uint8_t *dst = (uint8_t *)(phys + g_boot.hhdm_offset);
        for (uint64_t i = 0; i < chunk; i++) dst[i] = in[done + i];
        done += chunk;
    }
    return true;
}

/* ── sys_uname ───────────────────────────────────────────────────────────
 * The tuple is constant and lives in .rodata, so this is a plain copy with
 * the usual writable-user-range gate.  A NULL pointer is not "query the
 * size" — Linux returns EFAULT too.
 */
int64_t sys_uname(process_t *p, uint64_t u) {
    if (!p) return -VE_PERM;
    if (!user_range_ok(p, u, sizeof(g_utsname), true)) return -VE_FAULT;
    return copy_to_user(p, u, &g_utsname, sizeof(g_utsname)) ? 0 : -VE_FAULT;
}

/* ── sys_read ────────────────────────────────────────────────────────────
 * Dispatch on the fd type. FD_TTY (the console) reads staged input from the
 * line discipline — echo/canonical/backspace/EOF handled in tty.c — which
 * splices on top of the serial device. Non-blocking: 0 means nothing ready,
 * exactly as the old FD_SERIAL read behaved. FD_VFS serves from the embedded
 * tree via the VFS layer. Returns byte count, 0 (no data / EOF), or -error. */
static int64_t sys_read(process_t *p, int32_t fd, uint64_t ubuf, uint64_t count) {
    if (!p) return -VE_PERM;
    if (fd < 0 || fd >= MAX_FDS)        return -VE_BADF;
    if (count == 0)                     return 0;

    if (p->fds[fd].type == FD_VFS)
        return sys_vfs_read(p, fd, ubuf, count);

    if (p->fds[fd].type == FD_PIPE) {
        for (;;) {
            if (p->fds[fd].type != FD_PIPE) return -VE_BADF;
            pipe_object_t *q = p->fds[fd].object;
            if (!q || (p->fds[fd].flags & 3) != 0) return -VE_BADF;
            uint64_t probe = count > sizeof(q->data) ? sizeof(q->data) : count;
            if (!user_range_ok(p, ubuf, probe, true)) return -VE_FAULT;
            bool irq_was_on = interrupts_enabled();
            interrupts_disable();
            while (__atomic_exchange_n(&q->lock, 1, __ATOMIC_ACQUIRE)) __asm__ volatile("pause");
            uint64_t n = count < q->used ? count : q->used;
            if (!n) {
                int eof = q->writers == 0;
                uint32_t nb = p->fds[fd].flags & O_NONBLOCK;
                __atomic_store_n(&q->lock, 0, __ATOMIC_RELEASE);
                if (irq_was_on) interrupts_enable();
                if (eof) return 0;
                if (nb) return -VE_AGAIN;
                if (wq_sleep_timeout(NULL, 1) == -VE_INTR) return -VE_INTR;
                continue;
            }
            uint32_t pos = q->head % sizeof(q->data);
            uint64_t first = n < sizeof(q->data) - pos ? n : sizeof(q->data) - pos;
            if (!copy_to_user(p, ubuf, q->data + pos, first) ||
                (first < n && !copy_to_user(p, ubuf + first, q->data, n - first))) {
                __atomic_store_n(&q->lock, 0, __ATOMIC_RELEASE);
                if (irq_was_on) interrupts_enable();
                return -VE_FAULT;
            }
            q->head = (q->head + (uint32_t)n) % sizeof(q->data);
            q->used -= (uint32_t)n;
            __atomic_store_n(&q->lock, 0, __ATOMIC_RELEASE);
            if (irq_was_on) interrupts_enable();
            return (int64_t)n;
        }
    }

    if (p->fds[fd].type != FD_TTY && p->fds[fd].type != FD_SERIAL)
        return -VE_BADF;

    char buf[256];
    uint64_t to_read = count > sizeof(buf) ? sizeof(buf) : count;
    int nread;
    if (p->fds[fd].type == FD_TTY)
        nread = tty_read((uint64_t)(uintptr_t)buf, to_read, p->fds[fd].flags);
    else
        nread = dev_read(serial_drv_instance(), (uint64_t)(uintptr_t)buf, to_read);
    if (nread < 0) return (int64_t)nread;

    if (nread > 0) {
        if (!copy_to_user(p, ubuf, buf, (uint64_t)nread))
            return -VE_FAULT;
    }
    return (int64_t)nread;
}

int64_t sys_nanosleep(process_t *p, const struct timespec *req, struct timespec *rem) {
    if (!p) return -VE_PERM;
    if (!req) return -VE_FAULT;

    struct timespec ts;
    if (!copy_from_user(p, &ts, (uint64_t)req, sizeof(struct timespec))) {
        return -VE_FAULT;
    }

    if (ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000LL) {
        return -VE_INVAL;
    }

    if (ts.tv_sec == 0 && ts.tv_nsec == 0) {
        return 0;
    }

    /* Convert to timer ticks (100 Hz = 10ms per tick) */
    uint64_t ticks = (uint64_t)ts.tv_sec * 100ULL + ((uint64_t)ts.tv_nsec + 9999999ULL) / 10000000ULL;
    if (ticks == 0 && (ts.tv_sec > 0 || ts.tv_nsec > 0)) {
        ticks = 1;
    }

    uint64_t start_tick = ktime_ticks();
    int r = wq_sleep_timeout(NULL, ticks);

    if (r == -VE_INTR) {
        if (rem) {
            uint64_t elapsed_ticks = ktime_ticks() - start_tick;
            struct timespec rem_ts = {0, 0};
            if (elapsed_ticks < ticks) {
                uint64_t remaining_ticks = ticks - elapsed_ticks;
                rem_ts.tv_sec = (int64_t)(remaining_ticks / 100ULL);
                rem_ts.tv_nsec = (int64_t)((remaining_ticks % 100ULL) * 10000000ULL);
            }
            (void)copy_to_user(p, (uint64_t)rem, &rem_ts, sizeof(struct timespec));
        }
        return -VE_INTR;
    }

    return 0;
}

/* ── sys_write ───────────────────────────────────────────────────────────
 * Dispatch on the fd type. FD_TTY/FD_SERIAL write to the console; FD_VFS
 * goes to the VFS layer (which currently rejects writes — the tree is
 * readonly). Returns byte count, or -error. */
static int64_t sys_write(process_t *p, int32_t fd, uint64_t ubuf, uint64_t count) {
    if (!p) return -VE_PERM;
    if (fd < 0 || fd >= MAX_FDS)        return -VE_BADF;
    if (count == 0)                     return 0;

    if (p->fds[fd].type == FD_VFS)
        return sys_vfs_write(p, fd, ubuf, count);

    if (p->fds[fd].type == FD_PIPE) {
        for (;;) {
            if (p->fds[fd].type != FD_PIPE) return -VE_BADF;
            pipe_object_t *q = p->fds[fd].object;
            if (!q || (p->fds[fd].flags & 3) != 1) return -VE_BADF;
            uint64_t probe = count > sizeof(q->data) ? sizeof(q->data) : count;
            if (!user_range_ok(p, ubuf, probe, false)) return -VE_FAULT;
            bool irq_was_on = interrupts_enabled();
            interrupts_disable();
            while (__atomic_exchange_n(&q->lock, 1, __ATOMIC_ACQUIRE)) __asm__ volatile("pause");
            if (!q->readers) { __atomic_store_n(&q->lock, 0, __ATOMIC_RELEASE); if (irq_was_on) interrupts_enable(); return -VE_IO; }
            uint64_t room = sizeof(q->data) - q->used;
            uint64_t n = count < room ? count : room;
            if (!n) {
                uint32_t nb = p->fds[fd].flags & O_NONBLOCK;
                __atomic_store_n(&q->lock, 0, __ATOMIC_RELEASE);
                if (irq_was_on) interrupts_enable();
                if (nb) return -VE_AGAIN;
                if (wq_sleep_timeout(NULL, 1) == -VE_INTR) return -VE_INTR;
                continue;
            }
            uint32_t pos = (q->head + q->used) % sizeof(q->data);
            uint64_t first = n < sizeof(q->data) - pos ? n : sizeof(q->data) - pos;
            if (!copy_from_user(p, q->data + pos, ubuf, first) ||
                (first < n && !copy_from_user(p, q->data, ubuf + first, n - first))) {
                __atomic_store_n(&q->lock, 0, __ATOMIC_RELEASE);
                if (irq_was_on) interrupts_enable();
                return -VE_FAULT;
            }
            q->used += (uint32_t)n;
            __atomic_store_n(&q->lock, 0, __ATOMIC_RELEASE);
            if (irq_was_on) interrupts_enable();
            return (int64_t)n;
        }
    }

    if (p->fds[fd].type != FD_TTY && p->fds[fd].type != FD_SERIAL)
        return -VE_BADF;

    void *inst = serial_drv_instance();
    if (!inst) return -VE_IO;            /* console not up (boot-order bug) */

    /* Bounded staging buffer: a huge count becomes several iterations
     * rather than a huge kernel stack frame. */
    char buf[256];
    uint64_t written = 0;
    while (written < count) {
        uint64_t chunk = count - written;
        if (chunk > sizeof(buf)) chunk = sizeof(buf);

        if (!copy_from_user(p, buf, ubuf + written, chunk))
            return written ? (int64_t)written : -VE_FAULT;

        int w;
        if (p->fds[fd].type == FD_TTY)
            w = tty_write(buf, chunk);
        else
            w = dev_write(inst, buf, chunk);
        if (w < 0) return written ? (int64_t)written : (int64_t)w;
        written += (uint64_t)w;
    }
    return (int64_t)written;
}

static isr_frame_t *syscall_dispatch_impl(isr_frame_t *frame) {
    process_t *p = process_current();
    uint64_t nr  = frame->rax;

    if (nr == SYS_sigreturn) {
        /* Syscall arguments no longer contain the signum. The kernel has an
         * authenticated in-flight frame and restores it in process_sigreturn. */
        return process_sigreturn(frame);
    }

    switch (nr) {
    case SYS_kill: {
        if (!p || p->pid == 0) { frame->rax = (uint64_t)(int64_t)-VE_PERM; return frame; }
        pid_t_v target = (pid_t_v)frame->rdi;
        int sig = (int)frame->rsi;
        if (sig < 0 || sig > 31) { frame->rax = (uint64_t)(int64_t)-VE_INVAL; return frame; }
        if (target <= 0) { frame->rax = (uint64_t)(int64_t)-VE_INVAL; return frame; }
        process_t *dest = process_get(target);
        if (!dest || dest->state == PROC_UNUSED || dest->state == PROC_ZOMBIE) {
            frame->rax = (uint64_t)(int64_t)-VE_NOENT;
            return frame;
        }
        if (p->pid != 1 && target != p->pid && dest->ppid != p->pid) {
            frame->rax = (uint64_t)(int64_t)-VE_PERM;
            return frame;
        }
        if (sig == 0) { frame->rax = 0; return frame; }
        frame->rax = (uint64_t)process_queue_signal(target, sig);
        return frame;
    }
    case SYS_sigaction: {
        int sig = (int)frame->rdi;
        if (!p || sig < 1 || sig > 31 || sig == SIGKILL) {
            frame->rax = (uint64_t)(int64_t)-VE_INVAL;
            return frame;
        }
        if (frame->rdx) {
            if (!user_range_ok(p, frame->rdx, sizeof(struct void_sigaction), true)) {
                frame->rax = (uint64_t)(int64_t)-VE_FAULT;
                return frame;
            }
            struct void_sigaction old = {
                .handler = p->signal_handlers[sig],
                .mask = p->signal_action_masks[sig],
                .flags = 0
            };
            if (!copy_to_user(p, frame->rdx, &old, sizeof(old))) {
                frame->rax = (uint64_t)(int64_t)-VE_FAULT;
                return frame;
            }
        }
        if (frame->rsi) {
            if (!user_range_ok(p, frame->rsi, sizeof(struct void_sigaction), false)) {
                frame->rax = (uint64_t)(int64_t)-VE_FAULT;
                return frame;
            }
            struct void_sigaction act;
            if (!copy_from_user(p, &act, frame->rsi, sizeof(act)) ||
                (act.handler > SIG_IGN && !user_range_ok(p, act.handler, 1, false))) {
                frame->rax = (uint64_t)(int64_t)-VE_FAULT;
                return frame;
            }
            p->signal_handlers[sig] = act.handler;
            p->signal_action_masks[sig] = act.mask & ~(1ULL << SIGKILL);
        }
        frame->rax = 0;
        return frame;
    }
    case SYS_sigprocmask: {
        if (!p || frame->rdi > 2) { frame->rax = (uint64_t)(int64_t)-VE_INVAL; return frame; }
        if (frame->rsi && !user_range_ok(p, frame->rsi, sizeof(uint64_t), false)) {
            frame->rax = (uint64_t)(int64_t)-VE_FAULT;
            return frame;
        }
        if (frame->rdx && !user_range_ok(p, frame->rdx, sizeof(uint64_t), true)) {
            frame->rax = (uint64_t)(int64_t)-VE_FAULT;
            return frame;
        }
        uint64_t old = p->signal_mask;
        if (frame->rsi) {
            uint64_t set = 0;
            if (!copy_from_user(p, &set, frame->rsi, sizeof(set))) {
                frame->rax = (uint64_t)(int64_t)-VE_FAULT;
                return frame;
            }
            if (frame->rdi == SIG_BLOCK) p->signal_mask |= set;
            else if (frame->rdi == SIG_UNBLOCK) p->signal_mask &= ~set;
            else if (frame->rdi == SIG_SETMASK) p->signal_mask = set;
            p->signal_mask &= ~(1ULL << SIGKILL);
        }
        if (frame->rdx) {
            if (!copy_to_user(p, frame->rdx, &old, sizeof(old))) {
                frame->rax = (uint64_t)(int64_t)-VE_FAULT;
                return frame;
            }
        }
        frame->rax = 0;
        return frame;
    }
    case SYS_reboot:
    case SYS_poweroff:
    case SYS_shutdown:
        if (!p || p->pid == 0) { frame->rax = (uint64_t)(int64_t)-VE_PERM; return frame; }
        power_request_init(nr == SYS_reboot ? 1 : 2);
        frame->rax = 0;
        return frame;

    case SYS_read:
        frame->rax = (uint64_t)sys_read(p, (int32_t)frame->rdi,
                                       frame->rsi, frame->rdx);
        return frame;

    case SYS_write:
        frame->rax = (uint64_t)sys_write(p, (int32_t)frame->rdi,
                                        frame->rsi, frame->rdx);
        return frame;

    case SYS_brk:
        frame->rax = (uint64_t)sys_brk(p, frame->rdi);
        return frame;

    case SYS_mmap:
        /* args: addr(RDI) length(RSI) prot(RDX) flags(R10) fd(R8) offset(R9).
         * SYSCALL clobbers RCX, so arg3 rides in R10 exactly like IPC. */
        frame->rax = (uint64_t)sys_mmap(p, frame->rdi, frame->rsi,
                                        (int)frame->rdx, (int)frame->r10,
                                        (int)frame->r8, frame->r9);
        return frame;

    case SYS_munmap:
        frame->rax = (uint64_t)sys_munmap(p, frame->rdi, frame->rsi);
        return frame;

    case SYS_getpid:
        frame->rax = p ? (uint64_t)(int64_t)p->pid : (uint64_t)(int64_t)-VE_PERM;
        return frame;

    case SYS_time: {
        rtc_datetime_t dt;
        int64_t now = rtc_read(&dt) == 0 ? rtc_to_unix(&dt) : -1;
        if (now < 0) { frame->rax = (uint64_t)(int64_t)-VE_IO; return frame; }
        if (frame->rdi) {
            if (!p || !user_range_ok(p, frame->rdi, sizeof(int64_t), true) ||
                !copy_to_user(p, frame->rdi, &now, sizeof(now))) {
                frame->rax = (uint64_t)(int64_t)-VE_FAULT;
                return frame;
            }
        }
        frame->rax = (uint64_t)now;
        return frame;
    }

    case SYS_void_info:
        /* Pack kernel major/minor in low 32 bits and ABI version high. */
        frame->rax = ((uint64_t)VOID_ABI_VERSION << 32) |
                     ((uint64_t)VOID_KERNEL_MAJOR << 16) |
                     (uint64_t)VOID_KERNEL_MINOR;
        return frame;

    case SYS_uname:
        frame->rax = (uint64_t)sys_uname(p, frame->rdi);
        return frame;

    case SYS_mem_info: {
        if (!p) { frame->rax = (uint64_t)(int64_t)-VE_PERM; return frame; }
        void_mem_info_t info = {0};
        for (uint64_t i = 0; i < g_boot.mmap_count; ++i) {
            if (g_boot.mmap[i].type != BOOT_MEM_USABLE) continue;
            uint64_t base = g_boot.mmap[i].base;
            uint64_t length = g_boot.mmap[i].length;
            uint64_t start = (base + PAGE_SIZE - 1) & PAGE_MASK;
            uint64_t end = base + length;
            if (end < base) end = UINT64_MAX & PAGE_MASK;
            else end &= PAGE_MASK;
            if (end > start) info.usable_bytes += end - start;
        }
        info.free_bytes = pmm_free_count() * PAGE_SIZE;
        info.managed_bytes = pmm_total_count() * PAGE_SIZE;
        if (!user_range_ok(p, frame->rdi, sizeof(info), true) ||
            !copy_to_user(p, frame->rdi, &info, sizeof(info)))
            frame->rax = (uint64_t)(int64_t)-VE_FAULT;
        else frame->rax = 0;
        return frame;
    }

    case SYS_fs_info: {
        if (!p) { frame->rax = (uint64_t)(int64_t)-VE_PERM; return frame; }
        void_fs_info_t info = {
            .initrd_archive_bytes = voidfs_initrd_bytes(),
            .vfs_file_bytes = voidfs_file_bytes(),
            .flags = (voidfs_is_mounted() ? 1u : 0u) |
                     (voidfs_is_initrd_mounted() ? 2u : 0u),
            .reserved = 0,
        };
        if (!user_range_ok(p, frame->rdi, sizeof(info), true) ||
            !copy_to_user(p, frame->rdi, &info, sizeof(info)))
            frame->rax = (uint64_t)(int64_t)-VE_FAULT;
        else frame->rax = 0;
        return frame;
    }

    case SYS_fb_info: {
        if (!p) { frame->rax = (uint64_t)(int64_t)-VE_PERM; return frame; }
        if (!user_range_ok(p, frame->rdi, sizeof(void_fb_info_t), true)) {
            frame->rax = (uint64_t)(int64_t)-VE_FAULT;
            return frame;
        }
        void_fb_info_t info = {0};
        if (g_boot.fb) {
            boot_fb_t *fb = g_boot.fb;
            info.width = fb->width;
            info.height = fb->height;
            info.pitch = fb->pitch;
            info.bpp = fb->bpp;
            info.red_mask_size = fb->red_mask_size;
            info.red_mask_shift = fb->red_mask_shift;
            info.green_mask_size = fb->green_mask_size;
            info.green_mask_shift = fb->green_mask_shift;
            info.blue_mask_size = fb->blue_mask_size;
            info.blue_mask_shift = fb->blue_mask_shift;
            info.available = 1;
        }
        frame->rax = copy_to_user(p, frame->rdi, &info, sizeof(info))
                   ? 0 : (uint64_t)(int64_t)-VE_FAULT;
        return frame;
    }

    case SYS_fb_fill: {
        if (!p) { frame->rax = (uint64_t)(int64_t)-VE_PERM; return frame; }
        uint32_t rect[5];
        if (!copy_from_user(p, rect, frame->rdi, sizeof(rect))) {
            frame->rax = (uint64_t)(int64_t)-VE_FAULT;
            return frame;
        }
        frame->rax = (uint64_t)(int64_t)console_fb_fill_rect(
            rect[0], rect[1], rect[2], rect[3], rect[4]);
        return frame;
    }

    case SYS_nanosleep:
        frame->rax = (uint64_t)sys_nanosleep(p, (const struct timespec *)frame->rdi,
                                            (struct timespec *)frame->rsi);
        return frame;

    case SYS_sched_yield:
        frame->rax = 0;
        /* Reuse the scheduler's switch path: it saves this frame and hands
         * back the next thread's, which syscall_entry then restores. */
        return sched_tick(frame);

    case SYS_exit:
        return process_exit_current(frame, (int32_t)frame->rdi);

    case SYS_fork:
        return process_fork_current(frame);

    case SYS_execve:
        return process_execve_current(frame, frame->rdi, frame->rsi, frame->rdx);

    case SYS_wait4:
        return process_wait_current(frame, (pid_t_v)(int32_t)frame->rdi, frame->rsi);

    case SYS_ipc_endpoint_create:
        frame->rax = (uint64_t)(int64_t)sys_ipc_endpoint_create();
        return frame;

    case SYS_ipc_send:
        frame->rax = (uint64_t)(int64_t)sys_ipc_send(
            (int32_t)frame->rdi, (uint32_t)frame->rsi,
            (const void *)frame->rdx, (uint32_t)frame->r10
        );
        return frame;

    case SYS_ipc_recv:
        frame->rax = (uint64_t)(int64_t)sys_ipc_recv(
            (int32_t)frame->rdi, (uint32_t *)frame->rsi,
            (void *)frame->rdx, (uint32_t)frame->r10, (uint32_t)frame->r8
        );
        return frame;

    case SYS_ipc_close:
        frame->rax = (uint64_t)(int64_t)sys_ipc_close((int32_t)frame->rdi);
        return frame;

    case SYS_ipc_connect:
        frame->rax = (uint64_t)(int64_t)sys_ipc_connect(
            (pid_t_v)(int32_t)frame->rdi, (uint32_t)frame->rsi);
        return frame;

    case SYS_svc_name_register:
        frame->rax = (uint64_t)(int64_t)sys_sr_register(
            (const char *)frame->rdi, (int32_t)frame->rsi);
        return frame;

    case SYS_svc_name_unregister:
        frame->rax = (uint64_t)(int64_t)sys_sr_unregister(
            (const char *)frame->rdi, (int32_t)frame->rsi);
        return frame;

    case SYS_svc_lookup:
        frame->rax = (uint64_t)(int64_t)sys_sr_lookup((const char *)frame->rdi);
        return frame;

    case SYS_ioctl: {
        int32_t f = (int32_t)frame->rdi;
        /* Only the console fds route to tty_ioctl; a non-TTY fd is -VE_BADF. */
        if (f < 0 || f >= MAX_FDS) { frame->rax = (uint64_t)(-VE_BADF); }
        else if (p && p->fds[f].type == FD_TTY)
            frame->rax = (uint64_t)(int64_t)tty_ioctl(frame->rsi, (void *)frame->rdx);
        else if (p && p->fds[f].type == FD_VFS)
            frame->rax = (uint64_t)(int64_t)sys_vfs_ioctl(p,f,frame->rsi,frame->rdx);
        else
            frame->rax = (uint64_t)(int64_t)-VE_BADF;
        return frame;
    }

    case SYS_open:
        frame->rax = (uint64_t)sys_vfs_open(p, frame->rdi, (int)frame->rsi);
        return frame;

    case SYS_pipe: {
        if (!p) { frame->rax = (uint64_t)(int64_t)-VE_PERM; return frame; }
        if (frame->rsi & ~(uint64_t)0x800) { frame->rax = (uint64_t)(int64_t)-VE_INVAL; return frame; }
        int user_fds[2];
        if (!user_range_ok(p, frame->rdi, sizeof(user_fds), true)) { frame->rax = (uint64_t)(int64_t)-VE_FAULT; return frame; }
        int a = -1, b = -1;
        for (int i = 3; i < MAX_FDS; i++) if (p->fds[i].type == FD_NONE) { if (a < 0) a = i; else { b = i; break; } }
        if (b < 0) { frame->rax = (uint64_t)(int64_t)-VE_NOMEM; return frame; }
        pipe_object_t *q = kmalloc(sizeof(*q));
        if (!q) { frame->rax = (uint64_t)(int64_t)-VE_NOMEM; return frame; }
        *q = (pipe_object_t){.refs=2,.readers=1,.writers=1,.lock=0,.head=0,.used=0};
        p->fds[a] = (fd_entry_t){.type=FD_PIPE,.object=q,.flags=(uint32_t)frame->rsi};
        p->fds[b] = (fd_entry_t){.type=FD_PIPE,.object=q,.flags=1|(uint32_t)frame->rsi};
        user_fds[0] = a; user_fds[1] = b;
        if (!copy_to_user(p, frame->rdi, user_fds, sizeof(user_fds))) {
            pipe_fd_release(&p->fds[a]);
            pipe_fd_release(&p->fds[b]);
            frame->rax = (uint64_t)(int64_t)-VE_FAULT;
        } else frame->rax = 0;
        return frame;
    }

    case SYS_close: {
        int fd = (int32_t)frame->rdi;
        if (!p || fd < 0 || fd >= MAX_FDS || p->fds[fd].type == FD_NONE) {
            frame->rax = (uint64_t)(int64_t)-VE_BADF;
        } else if (p->fds[fd].type == FD_PIPE) {
            pipe_fd_release(&p->fds[fd]);
            frame->rax = 0;
        } else if (p->fds[fd].type == FD_VFS) {
            frame->rax = (uint64_t)sys_vfs_close(p, fd);
            if ((int64_t)frame->rax == 0) {
                p->fds[fd].flags = 0;
                p->fds[fd].fdflags = 0;
            }
        } else {
            p->fds[fd] = (fd_entry_t){0};
            frame->rax = 0;
        }
        return frame;
    }

    case SYS_fcntl: {
        int32_t fd = (int32_t)frame->rdi;
        int cmd = (int)frame->rsi;
        uint64_t arg = frame->rdx;
        if (!p) { frame->rax = (uint64_t)(-VE_BADF); return frame; }
        switch (cmd) {
        case F_DUPFD:
            frame->rax = (uint64_t)(int64_t)bsd_fddup(p, fd, (int)arg);
            break;
        case F_GETFD:
            frame->rax = (uint64_t)(int64_t)bsd_fd_getfd(p, fd);
            break;
        case F_SETFD:
            frame->rax = (uint64_t)(int64_t)bsd_fd_setfd(p, fd, arg);
            break;
        case F_GETFL: {
            /* Open-file status flags belong to the shared file, so a dup'd
             * descriptor reports the same value (BSD OFLAGS(fp->f_flag)). */
            if (fd < 0 || fd >= MAX_FDS || p->fds[fd].type == FD_NONE)
                frame->rax = (uint64_t)(-VE_BADF);
            else
                frame->rax = (uint64_t)p->fds[fd].flags;
            break;
        }
        case F_SETFL:
            if (fd < 0 || fd >= MAX_FDS || p->fds[fd].type == FD_NONE)
                frame->rax = (uint64_t)(-VE_BADF);
            else {
                p->fds[fd].flags = (uint32_t)arg;
                frame->rax = 0;
            }
            break;
        default:
            frame->rax = (uint64_t)(-VE_INVAL);
            break;
        }
        return frame;
    }

    /* ── dup/dup2 (BSD kern_descrip.c via fs/bsd_fd.c) ─────────────────── */
    case SYS_dup:
        frame->rax = (uint64_t)(int64_t)bsd_dup(p, (int32_t)frame->rdi);
        return frame;

    case SYS_dup2:
        frame->rax = (uint64_t)(int64_t)bsd_dup2(p, (int32_t)frame->rdi,
                                                 (int32_t)frame->rsi);
        return frame;

    /* ── credentials (BSD kern_prot.c via proc/cred.c) ─────────────────── */
    case SYS_getuid:
        frame->rax = p ? (uint64_t)p->cred.ruid : (uint64_t)(-VE_PERM);
        return frame;

    case SYS_geteuid:
        frame->rax = p ? (uint64_t)p->cred.euid : (uint64_t)(-VE_PERM);
        return frame;

    case SYS_getgid:
        frame->rax = p ? (uint64_t)p->cred.rgid : (uint64_t)(-VE_PERM);
        return frame;

    case SYS_getegid:
        frame->rax = p ? (uint64_t)p->cred.egid : (uint64_t)(-VE_PERM);
        return frame;

    case SYS_setuid:
        frame->rax = (uint64_t)(int64_t)sys_setuid(p, (uid_t_v)frame->rdi);
        return frame;

    case SYS_setgid:
        frame->rax = (uint64_t)(int64_t)sys_setgid(p, (gid_t_v)frame->rdi);
        return frame;

    case SYS_umask:
        frame->rax = (uint64_t)sys_umask(p, (uint32_t)frame->rdi);
        return frame;

    case SYS_lseek:
        frame->rax = (uint64_t)sys_vfs_lseek(p, (int32_t)frame->rdi,
                                             (int64_t)frame->rsi,
                                             (int)frame->rdx);
        return frame;

    case SYS_getcwd:
        frame->rax = (uint64_t)sys_vfs_getcwd(p, frame->rdi, frame->rsi);
        return frame;

    case SYS_chdir:
        frame->rax = (uint64_t)sys_vfs_chdir(p, frame->rdi);
        return frame;

    case SYS_readdir:
        frame->rax = (uint64_t)sys_vfs_readdir(p, (int32_t)frame->rdi,
                                               frame->rsi);
        return frame;

    case SYS_ns_bind:
        frame->rax = (uint64_t)sys_ns_bind(p, frame->rdi, frame->rsi,
                                           (int)frame->rdx);
        return frame;

    case SYS_ns_unbind:
        frame->rax = (uint64_t)sys_ns_unbind(p, frame->rdi);
        return frame;

    case SYS_mkdir:
        frame->rax = (uint64_t)sys_vfs_mkdir(p, frame->rdi);
        return frame;

    case SYS_unlink:
        frame->rax = (uint64_t)sys_vfs_unlink(p, frame->rdi);
        return frame;

    case SYS_rmdir:
        frame->rax = (uint64_t)sys_vfs_rmdir(p, frame->rdi);
        return frame;

    case SYS_rename:
        frame->rax = (uint64_t)sys_vfs_rename(p, frame->rdi, frame->rsi);
        return frame;

    case SYS_mount:
        frame->rax = (uint64_t)sys_vfs_mount(p, frame->rdi, frame->rsi,
                                               frame->rdx, frame->r10);
        return frame;

    case SYS_umount:
        frame->rax = (uint64_t)sys_vfs_umount(p, frame->rdi);
        return frame;

    case SYS_sync:
        frame->rax = (uint64_t)sys_vfs_sync(p);
        return frame;

    case SYS_mount_info: {
        if (!p) { frame->rax = (uint64_t)(int64_t)-VE_PERM; return frame; }
        uint64_t cap = frame->rsi;
        if (!cap || cap > VFS_MAX_MOUNTS) { frame->rax = (uint64_t)(int64_t)-VE_INVAL; return frame; }
        uint64_t bytes = cap * sizeof(void_mount_info_t);
        if (!user_range_ok(p, frame->rdi, bytes, true)) { frame->rax = (uint64_t)(int64_t)-VE_FAULT; return frame; }
        void_mount_info_t mounts[VFS_MAX_MOUNTS];
        uint32_t n = vfs_mount_snapshot(mounts, (uint32_t)cap);
        frame->rax = copy_to_user(p, frame->rdi, mounts, (uint64_t)n * sizeof(mounts[0])) ? n : (uint64_t)(int64_t)-VE_FAULT;
        return frame;
    }

    default:
        kprintf("[SYSCALL] pid %u: unknown syscall %u%s%s\n\r",
                p ? (uint64_t)p->pid : (uint64_t)-1, nr,
                syscall_name((uint32_t)nr) ? " " : "",
                syscall_name((uint32_t)nr) ? syscall_name((uint32_t)nr) : "");
        frame->rax = (uint64_t)(int64_t)(-VE_NOSYS);
        return frame;
    }
}

isr_frame_t *syscall_dispatch(isr_frame_t *frame) {
    isr_frame_t *out=syscall_dispatch_impl(frame);
    return process_signal_deliver_pending(out);
}
