/* VoidOS — Kernel Panic implementation
 * See <void/kpanic.h> for contract.
 *
 * Output goes through the kernel console (framebuffer when Limine supplied
 * one, COM1 otherwise).  The panic switches the console to a dark red
 * background for immediate visual distinction; serial output is unaffected.
 */
#include <void/kpanic.h>
#include <void/types.h>
#include <dev/console.h>
#include <dev/lapic.h>
#include <arch/x86_64/cpu.h>

/* ── capture current CPU state ────────────────────────────────────────── */
static panic_regs_t capture_regs(void) {
    panic_regs_t r = {0};
    __asm__ volatile (
        "mov %%rax, %0\n\t"
        "mov %%rbx, %1\n\t"
        "mov %%rcx, %2\n\t"
        "mov %%rdx, %3\n\t"
        "mov %%rsi, %4\n\t"
        "mov %%rdi, %5\n\t"
        "mov %%rbp, %6\n\t"
        "mov %%r8,  %7\n\t"
        "mov %%r9,  %8\n\t"
        "mov %%r10, %9\n\t"
        "mov %%r11, %10\n\t"
        "mov %%r12, %11\n\t"
        "mov %%r13, %12\n\t"
        "mov %%r14, %13\n\t"
        "mov %%r15, %14\n\t"
        : "=m"(r.rax), "=m"(r.rbx), "=m"(r.rcx), "=m"(r.rdx),
          "=m"(r.rsi), "=m"(r.rdi), "=m"(r.rbp),
          "=m"(r.r8),  "=m"(r.r9),  "=m"(r.r10), "=m"(r.r11),
          "=m"(r.r12), "=m"(r.r13), "=m"(r.r14), "=m"(r.r15)
    );
    __asm__ volatile ("mov %%cr2, %0" : "=r"(r.cr2));
    __asm__ volatile ("mov %%cr3, %0" : "=r"(r.cr3));
    __asm__ volatile ("pushfq; pop %0" : "=r"(r.rflags));
    uint64_t rip;
    __asm__ volatile("leaq 0(%%rip), %0" : "=r"(rip));
    r.rip = rip;
    __asm__ volatile ("mov %%rsp, %0" : "=r"(r.rsp));
    return r;
}

/* ── register dump ────────────────────────────────────────────────────── */
static void dump_regs(const panic_regs_t *r) {
    const char *names[] = {
        "RAX", "RBX", "RCX", "RDX", "RSI", "RDI", "RBP", "RSP",
        "R8",  "R9",  "R10", "R11", "R12", "R13", "R14", "R15",
        "RIP", "RFLAGS", "CR2", "CR3", NULL
    };
    const uint64_t *vals[] = {
        &r->rax, &r->rbx, &r->rcx, &r->rdx, &r->rsi, &r->rdi, &r->rbp, &r->rsp,
        &r->r8,  &r->r9,  &r->r10, &r->r11, &r->r12, &r->r13, &r->r14, &r->r15,
        &r->rip, &r->rflags, &r->cr2, &r->cr3, NULL
    };

    for (int i = 0; names[i]; i++)
        kprintf("  %s=0x%016x%s", names[i], *vals[i],
                ((i + 1) % 2 == 0) ? "\n\r" : "  ");
}

/* ── crude stack trace (walk RBP chain, max 16 frames) ────────────────── */
static void dump_stack_trace(uint64_t rbp) {
    kprintf("\n\rStack trace:\n\r");
    for (int i = 0; i < 16; i++) {
        if (rbp < 0xffff800000000000ULL || rbp > 0xfffffffffffffff0ULL || (rbp & 7)) break;
        uint64_t *frame = (uint64_t *)rbp;
        uint64_t next = frame[0], rip = frame[1];
        kprintf("  [%u] 0x%016x\n\r", (uint64_t)i, rip);
        if (next <= rbp || next - rbp > 0x100000) break;
        rbp = next;
    }
}

/* ── shared panic body ────────────────────────────────────────────────── */
static NO_RETURN void panic_body(const panic_regs_t *regs, const char *fmt,
                                 __builtin_va_list ap) {
    interrupts_disable();
    /* Park other cores first so they cannot scribble on the console or
     * shared state while we dump.  Then take the console lock unconditionally:
     * a CPU halted mid-message may still hold it, and waiting would deadlock
     * before a single panic byte is printed. */
    if (cpu_online_count() > 1) lapic_halt_others();
    console_force_acquire();
    console_set_bg(0x400000);
    console_clear();

    kprintf("\n\r!!! KERNEL PANIC !!!\n\r");
    kprintf_va(fmt, ap);
    kprintf("\n\r");

    kprintf("Register dump:\n\r");
    dump_regs(regs);
    dump_stack_trace(regs->rbp);
    console_present();

    cpu_halt();
    __builtin_unreachable();
}

/* ════════════════════════════════════════════════════════════════════════
 *  kpanic — fatal kernel error, never returns
 * ════════════════════════════════════════════════════════════════════════ */
NO_RETURN void kpanic(const char *fmt, ...) {
    panic_regs_t regs = capture_regs();
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    panic_body(&regs, fmt, ap);
}

/* ════════════════════════════════════════════════════════════════════════
 *  kpanic_regs — panic with pre-captured register snapshot (from IDT)
 * ════════════════════════════════════════════════════════════════════════ */
NO_RETURN void kpanic_regs(const panic_regs_t *regs, const char *fmt, ...) {
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    panic_body(regs, fmt, ap);
}
