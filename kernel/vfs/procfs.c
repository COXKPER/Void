/* VoidOS — procfs: the kernel's own state as files.
 *
 * A real filesystem, mounted at /proc, built on genfs.  Every file is
 * generated on read from live kernel state, so it can never go stale and
 * nothing needs a refresh path:
 *
 *   /proc/meminfo      physical + heap accounting
 *   /proc/uptime       timer ticks, in seconds
 *   /proc/cmdline      the boot loader's command line
 *   /proc/cpuinfo      one stanza per online CPU
 *   /proc/version      the utsname tuple as prose
 *   /proc/mounts       the mount table (fstype, path, rw/ro)
 *   /proc/1/status     pid 1's state and VmSize
 *   /proc/sysrq        writable: single-letter SysRq commands
 *   /proc/sysrq-trigger  alias of sysrq
 *
 * ponytail: /proc has exactly the files above, and the only per-pid entry is
 * pid 1's.  A pid directory per live process needs a node whose identity is
 * resolved per open (a `resolve` hook in genfs); add that when something
 * needs to enumerate processes through /proc rather than sys_void_info.
 */
#include <void/genfs.h>
#include <void/pseudo_fs.h>
#include <void/vfs_internal.h>
#include <void/utsname.h>
#include <void/boot.h>
#include <void/acpi.h>
#include <void/power.h>
#include <void/kpanic.h>
#include <void/fb.h>
#include <proc/process.h>
#include <sched/sched.h>
#include <arch/x86_64/cpu.h>
#include <arch/x86_64/idt.h>
#include <syscall/syscall.h>
#include <mm/pmm.h>
#include <mm/kheap.h>
#include <dev/virtio_blk.h>
#include <dev/console.h>

/* ── text helpers ──────────────────────────────────────────────────────── */
static void put(char *b, uint64_t cap, uint64_t *n, const char *s) {
    while (*s && *n + 1 < cap) b[(*n)++] = *s++;
}
static void putd(char *b, uint64_t cap, uint64_t *n, uint64_t v) {
    char t[24]; uint32_t m = 0;
    do { t[m++] = (char)('0' + v % 10); v /= 10; } while (v && m < sizeof(t));
    while (m && *n + 1 < cap) b[(*n)++] = t[--m];
}

/* ── SysRq ─────────────────────────────────────────────────────────────── */
static NO_RETURN void sysrq_crash(void) {
    panic_regs_t r = {0};
    __asm__ volatile("mov %%rax,%0; mov %%rbx,%1; mov %%rcx,%2; mov %%rdx,%3; mov %%rsi,%4; mov %%rdi,%5; mov %%rbp,%6; mov %%rsp,%7; mov %%r8,%8; mov %%r9,%9; mov %%r10,%10; mov %%r11,%11; mov %%r12,%12; mov %%r13,%13; mov %%r14,%14; mov %%r15,%15"
        : "=m"(r.rax),"=m"(r.rbx),"=m"(r.rcx),"=m"(r.rdx),"=m"(r.rsi),"=m"(r.rdi),"=m"(r.rbp),"=m"(r.rsp),"=m"(r.r8),"=m"(r.r9),"=m"(r.r10),"=m"(r.r11),"=m"(r.r12),"=m"(r.r13),"=m"(r.r14),"=m"(r.r15));
    __asm__ volatile("leaq 0(%%rip),%0" : "=r"(r.rip));
    __asm__ volatile("mov %%cr2,%0" : "=r"(r.cr2));
    __asm__ volatile("mov %%cr3,%0" : "=r"(r.cr3));
    __asm__ volatile("pushfq; pop %0" : "=r"(r.rflags));
    kpanic_regs(&r, "SysRq: Triggering a crash");
}
static void sysrq_memory(void) {
    kprintf("[SysRq] MemTotal=%u KiB MemFree=%u KiB HeapUsed=%u bytes\n\r",
        g_boot.total_usable_memory / 1024, pmm_free_count() * PAGE_SIZE / 1024, kheap_used());
}
static void sysrq_tasks(void) {
    process_t *items[MAX_PROCESSES];
    uint32_t n = process_snapshot(items, MAX_PROCESSES);
    for (uint32_t i = 0; i < n; i++) {
        process_t *p = items[i];
        thread_t *t = p->thread;
        uint64_t rip = 0;
        if (t && t->rsp) rip = ((isr_frame_t *)(uintptr_t)t->rsp)->rip;
        kprintf("[SysRq] PID=%d PPID=%d state=%u RIP=0x%016x\n\r", p->pid, p->ppid, p->state, rip);
    }
}
static int64_t sysrq_write(void *ctx, const void *buf, uint64_t n) {
    (void)ctx;
    if (!buf || !n || n > 64) return -VE_INVAL;
    const char *s = buf;
    for (uint64_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '\n' || c == '\r' || c == ' ') continue;
        if (c == 'c') sysrq_crash();
        if (c == 's') { int e = vfs_sync_all(); kprintf("[SysRq] sync %s (%d)\n\r", e ? "failed" : "complete", e); }
        else if (c == 'b') x86_reboot();
        else if (c == 'o') acpi_poweroff();
        else if (c == 'm') sysrq_memory();
        else if (c == 't') sysrq_tasks();
        else return -VE_INVAL;
    }
    return (int64_t)n;
}

/* ── generators ────────────────────────────────────────────────────────── */
static uint64_t gen_meminfo(void *ctx, char *b, uint64_t cap) {
    (void)ctx;
    uint64_t n = 0;
    put(b, cap, &n, "MemTotal: "); putd(b, cap, &n, g_boot.total_usable_memory / 1024);
    put(b, cap, &n, " kB\nMemFree: "); putd(b, cap, &n, pmm_free_count() * PAGE_SIZE / 1024);
    put(b, cap, &n, " kB\nMemAvailable: "); putd(b, cap, &n, pmm_free_count() * PAGE_SIZE / 1024);
    put(b, cap, &n, " kB\nKernelHeap: "); putd(b, cap, &n, kheap_used());
    put(b, cap, &n, " bytes\n");
    if (n < cap) b[n] = 0;
    return n;
}

static uint64_t gen_uptime(void *ctx, char *b, uint64_t cap) {
    (void)ctx;
    uint64_t n = 0, ticks = ktime_ticks(), frac = ticks % 100;
    putd(b, cap, &n, ticks / 100); put(b, cap, &n, ".");
    if (frac < 10) put(b, cap, &n, "0");
    putd(b, cap, &n, frac);
    put(b, cap, &n, " "); putd(b, cap, &n, ticks / 100);
    put(b, cap, &n, "."); if (frac < 10) put(b, cap, &n, "0");
    putd(b, cap, &n, frac); put(b, cap, &n, "\n");
    if (n < cap) b[n] = 0;
    return n;
}

static uint64_t gen_cmdline(void *ctx, char *b, uint64_t cap) {
    (void)ctx;
    uint64_t n = 0;
    put(b, cap, &n, g_boot.cmdline ? g_boot.cmdline : "");
    put(b, cap, &n, "\n");
    if (n < cap) b[n] = 0;
    return n;
}

static uint64_t gen_cpuinfo(void *ctx, char *b, uint64_t cap) {
    (void)ctx;
    uint64_t n = 0;
    uint32_t count = cpu_online_count();
    if (count > MAX_CPUS) count = MAX_CPUS;
    for (uint32_t i = 0; i < count; i++) {
        cpu_local_t *cpu = cpu_local_get(i);
        put(b, cap, &n, "processor: "); putd(b, cap, &n, i);
        put(b, cap, &n, "\nLAPIC ID: "); putd(b, cap, &n, cpu ? cpu->lapic_id : 0);
        put(b, cap, &n, "\narchitecture: x86_64\n");
    }
    put(b, cap, &n, "cores: "); putd(b, cap, &n, count); put(b, cap, &n, "\n");
    if (n < cap) b[n] = 0;
    return n;
}

static uint64_t gen_version(void *ctx, char *b, uint64_t cap) {
    (void)ctx;
    uint64_t n = 0;
    put(b, cap, &n, g_utsname.sysname); put(b, cap, &n, " version ");
    put(b, cap, &n, g_utsname.release); put(b, cap, &n, " (");
    put(b, cap, &n, g_utsname.version); put(b, cap, &n, ") ");
    put(b, cap, &n, g_utsname.machine); put(b, cap, &n, "\n");
    if (n < cap) b[n] = 0;
    return n;
}

static uint64_t gen_mounts(void *ctx, char *b, uint64_t cap) {
    (void)ctx;
    uint64_t n = 0;
    void_mount_info_t mounts[VFS_MAX_MOUNTS];
    uint32_t count = vfs_mount_snapshot(mounts, VFS_MAX_MOUNTS);
    for (uint32_t i = 0; i < count; i++) {
        put(b, cap, &n, mounts[i].fstype);
        put(b, cap, &n, " ");
        put(b, cap, &n, mounts[i].path);
        put(b, cap, &n, (mounts[i].flags & VFS_MNT_RO) ? " ro\n" : " rw\n");
    }
    if (n < cap) b[n] = 0;
    return n;
}

static uint64_t gen_pid1_status(void *ctx, char *b, uint64_t cap) {
    (void)ctx;
    uint64_t n = 0;
    process_t *p = process_get(1);
    put(b, cap, &n, "Name: simshell\nState: ");
    if (!p) { put(b, cap, &n, "exited\nPid: 1\nPPid: 0\nVmSize: 0 kB\n"); }
    else {
        const char *st = p->state == PROC_RUNNING ? "running\n" :
                         p->state == PROC_READY   ? "ready\n" :
                         p->state == PROC_BLOCKED ? "blocked\n" :
                         p->state == PROC_ZOMBIE  ? "zombie\n" : "unknown\n";
        put(b, cap, &n, st);
        put(b, cap, &n, "Pid: 1\nPPid: 0\nVmSize: ");
        putd(b, cap, &n, (uint64_t)p->umap_count * PAGE_SIZE / 1024);
        put(b, cap, &n, " kB\n");
    }
    if (n < cap) b[n] = 0;
    return n;
}

/* ── tree ──────────────────────────────────────────────────────────────── */
int procfs_mount(const char *target) {
    genfs_node_t *root = genfs_new_dir("");
    if (!root) return -VE_NOMEM;

    static const struct { const char *name; genfs_gen_fn gen; } files[] = {
        { "meminfo",  gen_meminfo  },
        { "uptime",   gen_uptime   },
        { "cmdline",  gen_cmdline  },
        { "cpuinfo",  gen_cpuinfo  },
        { "version",  gen_version  },
        { "mounts",   gen_mounts   },
    };
    for (uint64_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        genfs_node_t *f = genfs_new_file(files[i].name, VFS_KIND_REG, files[i].gen, NULL, NULL);
        if (!f || genfs_add(root, f)) return -VE_NOMEM;
    }

    /* The SysRq nodes are the one writable surface: VFS_KIND_SPECIAL so the
     * read-only mount and sys_open's write gate both let them through, with
     * the write callback as the actor. */
    genfs_node_t *a = genfs_new_file("sysrq", VFS_KIND_SPECIAL, NULL, sysrq_write, NULL);
    genfs_node_t *c = genfs_new_file("sysrq-trigger", VFS_KIND_SPECIAL, NULL, sysrq_write, NULL);
    if (!a || !c || genfs_add(root, a) || genfs_add(root, c)) return -VE_NOMEM;

    genfs_node_t *pid1 = genfs_new_dir("1");
    if (!pid1) return -VE_NOMEM;
    genfs_node_t *st = genfs_new_file("status", VFS_KIND_REG, gen_pid1_status, NULL, NULL);
    if (!st || genfs_add(pid1, st) || genfs_add(root, pid1)) return -VE_NOMEM;

    return genfs_mount(target, "procfs", root);
}
