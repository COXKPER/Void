/* VoidOS — kernel C entry point
 * Called from entry.asm after BSS zero and stack setup.
 * Orchestrates early init in strict dependency order.
 */
#include <void/types.h>
#include <void/boot.h>
#include <dev/console.h>
#include <dev/gop.h>
#include <dev/serial.h>
#include <arch/x86_64/idt.h>
#include <arch/x86_64/cpu.h>
#include <dev/lapic.h>
#include <mm/vmm.h>
#include <sched/sched.h>
#include <proc/process.h>
#include <syscall/syscall.h>
#include <void/voidfs.h>
#include <void/device.h>
#include <void/acpi.h>
#include <dev/serial_drv.h>
#include <dev/pci.h>
#include <dev/display_sync.h>
#include <fs/9p.h>
#include <fs/ns.h>
#include <dev/virtio_blk.h>
#include <dev/befs.h>
#include <dev/tty.h>
#include <dev/kbd.h>
#include <void/power.h>
#include <void/pseudo_fs.h>
#include <void/signal.h>
#include <elf/elf.h>

/* Forward declarations for subsystems */
extern void gdt_init(void);
extern void idt_init(void);
extern void pmm_init(void);
extern void vmm_init(void);
extern void kheap_init(void);

extern const uint8_t elf_ld_void_so_start[], elf_ld_void_so_end[];

static pid_t_v spawn_boot_elf(const char *name, pid_t_v parent) {
    char path[64] = "/boot/";
    /* Bare names get .elf appended; an explicit extension (e.g. rhgdrv.dv)
     * is used as-is.  Only the last path component counts, so a dot in a
     * directory part does not suppress the suffix. */
    const char *base = name;
    for (const char *p = name; *p; p++) if (*p == '/') base = p + 1;
    int has_ext = 0;
    for (const char *p = base; *p; p++) if (*p == '.') { has_ext = 1; break; }
    uint64_t n = 6;
    while (*name && n < sizeof(path) - 1) path[n++] = *name++;
    if (!has_ext) {
        if (n >= sizeof(path) - 4) return -VE_NAMETOOLONG;
        path[n++] = '.'; path[n++] = 'e'; path[n++] = 'l'; path[n++] = 'f';
    }
    path[n] = '\0';
    const void *image = NULL;
    uint64_t size = 0;
    if (!voidfs_find_file(path, &image, &size)) return -VE_NOENT;
    return process_spawn_elf(image, size, parent);
}
/* ELF self-check (kernel/elf/elf_selftest.c) */
uint32_t elf_selftest(const void *image, uint64_t size);
void rtc_selftest(void);
void gop_selftest(void);

/* ── timer IRQ → scheduler ───────────────────────────────────────────── */
static isr_frame_t *timer_handler(isr_frame_t *frame) {
    ktime_tick();
    kbd_poll();
    if (tty_has_waiters()) {
        tty_poll();
    }
    return sched_tick(frame);
}

/* ── address-space isolation self-test (kernel side) ─────────────────────
 * Maps the same user VA in two processes, writes a distinct value through
 * each, then re-reads under each CR3.  Shared page tables would make both
 * reads return the same value. */
static void test_address_space_isolation(void) {
    const uint64_t probe = 0x0000000000401000ULL;
    uint64_t saved_cr3 = vmm_get_cr3();

    process_t *a = process_alloc(0);
    process_t *b = process_alloc(0);
    if (!a || !b) {
        kprintf("[REGRESS] FAIL: could not allocate two processes\n\r");
        return;
    }

    if (process_alloc_user_page(a, probe, VMM_WRITE) != VOID_OK ||
        process_alloc_user_page(b, probe, VMM_WRITE) != VOID_OK) {
        kprintf("[REGRESS] FAIL: could not map user probe page\n\r");
        return;
    }

    __asm__ volatile ("mov %0, %%cr3" : : "r"(a->cr3) : "memory");
    *(volatile uint64_t *)probe = 0xAAAAAAAAAAAAAAAAULL;
    __asm__ volatile ("mov %0, %%cr3" : : "r"(b->cr3) : "memory");
    *(volatile uint64_t *)probe = 0xBBBBBBBBBBBBBBBBULL;

    __asm__ volatile ("mov %0, %%cr3" : : "r"(a->cr3) : "memory");
    uint64_t va = *(volatile uint64_t *)probe;
    __asm__ volatile ("mov %0, %%cr3" : : "r"(b->cr3) : "memory");
    uint64_t vb = *(volatile uint64_t *)probe;
    __asm__ volatile ("mov %0, %%cr3" : : "r"(saved_cr3) : "memory");

    kprintf("[REGRESS] %s: address-space isolation (same VA has distinct values)\n\r",
            (va == 0xAAAAAAAAAAAAAAAAULL && vb == 0xBBBBBBBBBBBBBBBBULL)
                ? "PASS" : "FAIL");

    uint64_t kprobe = vmm_virt_to_phys((uint64_t *)a->cr3, (uint64_t)&saved_cr3);
    kprintf("[REGRESS] %s: kernel mappings shared (reachable from user process)\n\r",
            kprobe ? "PASS" : "FAIL");

    process_destroy(a);
    process_destroy(b);
}

/* ── init thread: spawns the init process, reaps it, then hands over to the
 * shell once the boot regression suites have finished.
 * Runs as a kernel thread owned by pid 0. */
static volatile bool g_power_request_pending;
static volatile uint32_t g_power_request_kind;

void power_request_init(uint32_t kind) {
    g_power_request_kind = kind;
    g_power_request_pending = true;
}

static void init_thread(void *arg) {
    (void)arg;

    kprintf("[init] Spawning first userland process...\n\r");
    pid_t_v init_pid = spawn_boot_elf("init", 0);
    if (init_pid < 0) {
        kprintf("[init] ERROR: process_spawn_elf failed (%d)\n\r", (int)init_pid);
        return;
    }
    kprintf("[init] Userland process pid %u running.\n\r", (uint64_t)init_pid);

    for (;;) {
        if (g_power_request_pending) {
            kprintf("[init] Power request received; terminating interactive children.\n\r");
            process_kill_all_user(SIGTERM);
            for (int i = 0; i < 32; i++) {
                int32_t status = 0;
                if (process_try_reap(0, -1, &status) == -VE_CHILD) break;
                sched_yield();
            }
            process_kill_all_user(SIGKILL);
            for (int i = 0; i < 16; i++) {
                int32_t status = 0;
                process_try_reap(0, -1, &status);
                sched_yield();
            }
            if (g_power_request_kind == 1) x86_reboot();
            acpi_poweroff();
        }
        int32_t status = 0;
        pid_t_v r = process_try_reap(0, init_pid, &status);
        if (r > 0) {
            kprintf("[init] init process pid %u exited with status %u.\n\r",
                    (uint64_t)init_pid, (uint64_t)(uint32_t)status);
            init_pid = spawn_boot_elf("init", 0);
            if (init_pid < 0) return;
            kprintf("[init] init restarted, pid %u.\n\r", (uint64_t)init_pid);
            continue;
        }
        sched_yield();
    }
}

/* ════════════════════════════════════════════════════════════════════════
 *  kernel_main — called once from entry.asm, never returns
 * ════════════════════════════════════════════════════════════════════════ */
void NO_RETURN kernel_main(void) {
    serial_init();
    boot_init();
    if (!g_boot.fb) console_init();
    kprintf("[VoidOS] Bootstrapping...\n\r");

    gdt_init();
    idt_init();

    /* Debug: early boot parameters */
    kprintf("[DEBUG] HHDM offset:    0x%016x\n\r", g_boot.hhdm_offset);
    if (g_boot.fb)
        kprintf("[DEBUG] Framebuffer:    %ux%u @ %ubpp\n\r",
                g_boot.fb->width, g_boot.fb->height, (uint64_t)g_boot.fb->bpp);
    kprintf("[DEBUG] Usable memory:  %u KiB\n\r", g_boot.total_usable_memory / 1024);

    pmm_init();
    vmm_init();
    kheap_init();
    if (gop_available() && gop_enable_backbuffer()) {
        gop_present();
        kprintf("[GOP] RAM backbuffer enabled; presentation uses dirty-region blits\n\r");
    } else {
        kprintf("[GOP] backbuffer allocation unavailable; using direct framebuffer\n\r");
    }
    gop_selftest();
    elf_init();   /* enables NX so user pages (heap/mmap/ELF) can be NX */

    acpi_init();  /* optional: no RSDP → reports and disables cleanly */
    acpi_selftest();

    voidfs_init();
    for (uint64_t i = 0; i < g_boot.module_count; i++) {
        const char *tag = g_boot.modules[i].cmdline;
        if (!tag) continue;
        if (tag[0] == 't' && tag[1] == 'y' && tag[2] == 'p' && tag[3] == 'e' && tag[4] == '=') {
            tag += 5;
            if (tag[0] == 'i' && tag[1] == 'n' && tag[2] == 'i' && tag[3] == 't' &&
                tag[4] == 'r' && tag[5] == 'd' && tag[6] == '\0') {
                if (!voidfs_mount_initrd(g_boot.modules[i].base, g_boot.modules[i].length))
                    kprintf("[initrd] invalid archive; continuing with embedded VFS\n\r");
                break;
            }
        }
    }
    vfs_init_defaults();
    dev_init();
    pci_init();
    /* /sys describes what the scan just found, so it mounts only after PCI. */
    { int se = sysfs_mount("/sys");
      if (se) kprintf("[VFS] sysfs mount failed (%d); using embedded /sys\n\r", (uint64_t)(int64_t)se); }
    display_sync_init();   /* Bochs DISPI flip or virtio-gpu, else RAM blit */
    /* The GPU path can only be probed once PCI is up, so adopt its surface
     * here too; gop_init() re-runs against the new base and keeps the RAM
     * backbuffer the console has been drawing into. */
    if (!g_boot.fb && display_sync_framebuffer()) {
        g_boot.fb = display_sync_framebuffer();
        gop_init(g_boot.fb);
        console_init();
        gop_present();
        kprintf("[GOP] GPU scanout adopted as framebuffer: %ux%u, pitch %u\n\r",
                g_boot.fb->width, g_boot.fb->height, g_boot.fb->pitch);
    }
    display_sync_selftest();
    virtio_blk_init();
    befs_init();   /* BFS1 volume on /dev/vda, mounted at /mnt/befs */
    serial_drv_register();
    /* /dev is built from the registry now, so every device that should own a
     * node (vda, serial) must be registered first. */
    { int de = devfs_mount("/dev");
      if (de) kprintf("[VFS] devfs mount failed (%d); using empty /dev\n\r", (uint64_t)(int64_t)de); }
    tty_init();    /* line discipline on top of the serial console */
    kbd_init();    /* PS/2 keyboard so the framebuffer console can be typed on */

    /* Phase 11 device registry regression: deterministic [DEV] checks,
     * no interrupts, runs before the scheduler exists. */
    dev_self_test();

    /* Phase 14 TTY line-discipline self-check (synthetic bytes → tty_feed) */
    tty_selftest();
    rtc_selftest();

    /* 9P2000 + namespace: the wire codec and the bind/union table are pure
     * data structures, so their regressions run here, before the scheduler
     * exists.  A failure prints one line per check and the boot summary at
     * the end counts it. */
    p9_selftest();
    ns_selftest();

    idt_register_irq(0, timer_handler);
    lapic_init(100);
    cpu_init_bsp(lapic_read(LAPIC_ID) >> 24);

    sched_init();
    process_init();
    syscall_init();
    smp_init();

    const char *cmdline = g_boot.cmdline;
    bool run_tests = false;
    if (cmdline) {
        for (const char *s=cmdline; *s;) {
            while (*s==' ' || *s=='\t') s++;
            const char *t=s;
            while (*s && *s!=' ' && *s!='\t') s++;
            if ((s-t)==6 && t[0]=='t' && t[1]=='e' && t[2]=='s' && t[3]=='t' && t[4]=='=' && t[5]=='1')
                run_tests = true;
        }
    }
    if (run_tests) test_address_space_isolation();

    sched_create_kthread(init_thread, NULL);
    sched_start();
    interrupts_enable();
    kprintf("[VoidOS] Ready.\n\r");

    /* Kernel idle loop.  pid 0 is immortal, so no process that gets its
     * parent reparented to 0 (orphans, boot-test children) can ever be reaped
     * by a living process — reap them here, cheaply, whenever one exits. */
    for (;;) {
        __asm__ volatile ("hlt");
        int32_t st = 0;
        for (int i = 0; i < MAX_PROCESSES; i++)
            if (process_try_reap(0, -1, &st) <= 0) break;
    }

    __builtin_unreachable();
}
