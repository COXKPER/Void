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
#include <dev/lapic.h>
#include <mm/vmm.h>
#include <sched/sched.h>
#include <proc/process.h>
#include <syscall/syscall.h>
#include <void/voidfs.h>
#include <void/device.h>
#include <void/acpi.h>
#include <dev/serial_drv.h>
#include <dev/tty.h>
#include <dev/kbd.h>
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
#define BOOT_MAX_CHILDREN 16
static pid_t_v boot_children[BOOT_MAX_CHILDREN];
static int     boot_child_count;

static void track_boot_child(pid_t_v pid) {
    if (pid > 0 && boot_child_count < BOOT_MAX_CHILDREN)
        boot_children[boot_child_count++] = pid;
}

/* True once every tracked suite has exited AND been reaped (its slot is
 * free again).  pid 0's idle loop does the reaping, so disappearance from
 * the process table is the signal. */
static bool boot_suites_done(void) {
    for (int i = 0; i < boot_child_count; i++)
        if (process_get(boot_children[i])) return false;
    return true;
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
    track_boot_child(init_pid);

    /* Reap init process. process_try_reap returns 0 while the child is still
     * running, so yield and retry rather than spinning on the CPU.
     * -VE_CHILD means the pid-0 idle reaper already reclaimed it — a normal
     * completion, not an error, so treat it as success. */
    while (1) {
        int32_t status = 0;
        pid_t_v r = process_try_reap(0, init_pid, &status);
        if (r > 0) {
            kprintf("[init] Process exited with status %u.\n\r",
                    (uint64_t)(uint32_t)status);
            break;
        } else if (r < 0) {
            if (r == -VE_CHILD) {
                kprintf("[init] Init process already reaped by idle loop.\n\r");
            } else {
                kprintf("[init] Reap error: %d\n\r", (int)r);
            }
            break;
        } else {
            sched_yield();
        }
    }

    /* ── hand over to the interactive shell ────────────────────────────
     * The boot regression suites share one console, so the prompt stays out
     * of their output until every one of them has exited.  Then simshell
     * owns the terminal for the rest of the boot. */
    while (!boot_suites_done()) sched_yield();

    if (gop_available() && gop_enable_backbuffer()) {
        gop_present();
        kprintf("[GOP] RAM backbuffer enabled; presentation uses dirty-region blits\n\r");
    } else {
        kprintf("[GOP] backbuffer allocation unavailable; using direct framebuffer\n\r");
    }

    kprintf("\n[init] Boot suites finished. Starting simshell...\n\r");
    pid_t_v shell_pid = spawn_boot_elf("simshell", 0);
    if (shell_pid < 0) {
        kprintf("[init] ERROR: simshell spawn failed (%d)\n\r", (int)shell_pid);
        return;
    }
    kprintf("[init] simshell pid %u running.\n\r", (uint64_t)shell_pid);

    for (;;) {
        int32_t status = 0;
        pid_t_v r = process_try_reap(0, shell_pid, &status);
        if (r > 0) {
            kprintf("[init] simshell exited with status %u.\n\r",
                    (uint64_t)(uint32_t)status);
            /* The shell is the last thing on the console: respawn it so an
             * accidental `exit` cannot leave the machine with no prompt. */
            shell_pid = spawn_boot_elf("simshell", 0);
            if (shell_pid < 0) return;
            kprintf("[init] simshell restarted, pid %u.\n\r", (uint64_t)shell_pid);
            continue;
        }
        if (r < 0) {
            if (r != -VE_CHILD)
                kprintf("[init] shell reap error: %d\n\r", (int)r);
            return;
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
    dev_init();
    serial_drv_register();
    tty_init();    /* line discipline on top of the serial console */
    kbd_init();    /* PS/2 keyboard so the framebuffer console can be typed on */

    /* Phase 11 device registry regression: deterministic [DEV] checks,
     * no interrupts, runs before the scheduler exists. */
    dev_self_test();

    /* Phase 14 TTY line-discipline self-check (synthetic bytes → tty_feed) */
    tty_selftest();
    rtc_selftest();

    idt_register_irq(0, timer_handler);
    lapic_init(100);

    sched_init();
    process_init();
    syscall_init();

    /* Regression test: address-space isolation */
    test_address_space_isolation();

    sched_create_kthread(init_thread, NULL);

    /* Phase 7 IPC test: spawn and wait for completion */
    kprintf("[init] Spawning IPC test...\n\r");
    pid_t_v ipc_test_pid = spawn_boot_elf("ipc_test", 0);
    if (ipc_test_pid > 0) {
        kprintf("[init] IPC test pid %u running.\n\r", (uint64_t)ipc_test_pid);
        track_boot_child(ipc_test_pid);
    } else {
        kprintf("[init] ERROR: IPC test spawn failed (%d)\n\r", (int)ipc_test_pid);
    }

    /* Phase 8 fork/lifecycle test: spawn and wait for completion */
    kprintf("[init] Spawning fork/exec test...\n\r");
    pid_t_v forkexec_pid = spawn_boot_elf("forkexec_test", 0);
    if (forkexec_pid > 0) {
        kprintf("[init] fork/exec test pid %u running.\n\r", (uint64_t)forkexec_pid);
        track_boot_child(forkexec_pid);
    } else {
        kprintf("[init] ERROR: fork/exec test spawn failed (%d)\n\r", (int)forkexec_pid);
    }

    /* Phase 9 service test: spawn the calc service first, then the client
     * that looks it up.  calc runs forever (never exits), so the client
     * discovers it via the kernel service registry and serves requests. */
    kprintf("[init] Spawning calc service...\n\r");
    pid_t_v calc_pid = spawn_boot_elf("calc", 0);
    if (calc_pid > 0) {
        kprintf("[init] calc service pid %u running.\n\r", (uint64_t)calc_pid);
    } else {
        kprintf("[init] ERROR: calc spawn failed (%d)\n\r", (int)calc_pid);
    }

    kprintf("[init] Spawning service test client...\n\r");
    pid_t_v srvtest_pid = spawn_boot_elf("srv_test", 0);
    if (srvtest_pid > 0) {
        kprintf("[init] service test pid %u running.\n\r", (uint64_t)srvtest_pid);
        track_boot_child(srvtest_pid);
    } else {
        kprintf("[init] ERROR: service test spawn failed (%d)\n\r", (int)srvtest_pid);
    }

    /* Phase 9 lifecycle test: service registers → client round-trips → the
     * service exits (forked child dies) → the registry forgets the name. */
    kprintf("[init] Spawning lifecycle test...\n\r");
    pid_t_v lifecycle_pid = spawn_boot_elf("lifecycle_test", 0);
    if (lifecycle_pid > 0) {
        kprintf("[init] lifecycle test pid %u running.\n\r", (uint64_t)lifecycle_pid);
        track_boot_child(lifecycle_pid);
    } else {
        kprintf("[init] ERROR: lifecycle test spawn failed (%d)\n\r", (int)lifecycle_pid);
    }

    /* Phase 10 VFS test: open/read/close/cwd against the embedded tree. */
    kprintf("[init] Spawning VFS test...\n\r");
    pid_t_v vfs_test_pid = spawn_boot_elf("vfs_test", 0);
    if (vfs_test_pid > 0) {
        kprintf("[init] VFS test pid %u running.\n\r", (uint64_t)vfs_test_pid);
        track_boot_child(vfs_test_pid);
    } else {
        kprintf("[init] ERROR: VFS test spawn failed (%d)\n\r", (int)vfs_test_pid);
    }

    /* Phase 12 mm test: brk/sbrk/mmap/munmap + fork-heap isolation. */
    kprintf("[init] Spawning mm test...\n\r");
    pid_t_v mm_test_pid = spawn_boot_elf("mm_test", 0);
    if (mm_test_pid > 0) {
        kprintf("[init] mm test pid %u running.\n\r", (uint64_t)mm_test_pid);
        track_boot_child(mm_test_pid);
    } else {
        kprintf("[init] ERROR: mm test spawn failed (%d)\n\r", (int)mm_test_pid);
    }

    /* Phase 13 malloc test: userland allocator / libc runtime. */
    kprintf("[init] Spawning malloc test...\n\r");
    pid_t_v malloc_test_pid = spawn_boot_elf("malloc_test", 0);
    if (malloc_test_pid > 0) {
        kprintf("[init] malloc test pid %u running.\n\r", (uint64_t)malloc_test_pid);
        track_boot_child(malloc_test_pid);
    } else {
        kprintf("[init] ERROR: malloc test spawn failed (%d)\n\r", (int)malloc_test_pid);
    }

    /* Phase 14 TTY test: console splice from the user side. */
    kprintf("[init] Spawning tty test...\n\r");
    pid_t_v tty_test_pid = spawn_boot_elf("tty_test", 0);
    if (tty_test_pid > 0) {
        kprintf("[init] tty test pid %u running.\n\r", (uint64_t)tty_test_pid);
        track_boot_child(tty_test_pid);
    } else {
        kprintf("[init] ERROR: tty test spawn failed (%d)\n\r", (int)tty_test_pid);
    }

    /* Track C dynamic-linker test: a PIE whose PT_INTERP pulls in ld-void.so.
     * The kernel loads the PIE at ELF_DYN_BASE and the rtld (statically linked
     * ET_EXEC) runs first, relocates the PIE, then jumps to its entry. */
    kprintf("[init] Spawning dynamic-linker test...\n\r");
    pid_t_v dynamic_pid = spawn_boot_elf("dynamic_test", 0);
    if (dynamic_pid > 0) {
        kprintf("[init] dynamic-linker test pid %u running.\n\r", (uint64_t)dynamic_pid);
        track_boot_child(dynamic_pid);
    } else {
        kprintf("[init] ERROR: dynamic-linker test spawn failed (%d)\n\r", (int)dynamic_pid);
    }

    pid_t_v cpurend_pid = spawn_boot_elf("rhgdrv.dv", 0);
    if (cpurend_pid > 0) {
        kprintf("[init] rhgdrv.dv service pid %u running.\n\r", (uint64_t)cpurend_pid);
        pid_t_v test_pid = spawn_boot_elf("cpurend_test", 0);
        if (test_pid > 0) track_boot_child(test_pid);
        else kprintf("[init] ERROR: cpurend test spawn failed (%d)\n\r", (int)test_pid);
    } else {
        kprintf("[init] ERROR: cpurend.dv spawn failed (%d)\n\r", (int)cpurend_pid);
    }

    const void *lua_program = NULL;
    uint64_t lua_program_size = 0;
    if (voidfs_find_file("/boot/lua_sample.elf", &lua_program, &lua_program_size)) {
        pid_t_v lua_pid = process_spawn_elf(lua_program, lua_program_size, 0);
        kprintf("[initrd] Lua-compiled program %s (pid %u)\n\r",
                lua_pid > 0 ? "started" : "failed", (uint64_t)(uint32_t)lua_pid);
    } else {
        kprintf("[initrd] no Lua sample ELF found\n\r");
    }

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
