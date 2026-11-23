#include <arch/x86_64/cpu.h>

#define IA32_GS_BASE 0xC0000101
#define IA32_KERNEL_GS_BASE 0xC0000102

static volatile uint64_t g_cpus_online = 1;
static cpu_local_t g_cpus[MAX_CPUS] ALIGNED(64);

cpu_local_t *cpu_local_get(uint32_t cpu_id) {
    return cpu_id < MAX_CPUS ? &g_cpus[cpu_id] : NULL;
}

uint32_t cpu_online_count(void) {
    return (uint32_t)__atomic_load_n(&g_cpus_online, __ATOMIC_ACQUIRE);
}

static void wrmsr(uint32_t msr, uint64_t value) {
    __asm__ volatile("wrmsr" : : "c"(msr), "a"((uint32_t)value), "d"((uint32_t)(value >> 32)));
}

cpu_local_t *this_cpu(void) {
    /* Kernel GS contract: KERNEL_GS_BASE always names the cpu_local_t.  Reading
     * it via RDMSR is safe from any kernel context (GS_BASE may be 0 when no
     * swapgs has happened yet, so gs-relative access would fault). */
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000102u));
    uint64_t base = ((uint64_t)hi << 32) | lo;
    return base ? (cpu_local_t *)base : &g_cpus[0];
}

void cpu_local_set(cpu_local_t *cpu) {
    if (!cpu || cpu->cpu_id >= MAX_CPUS) return;
    cpu_local_t *slot = &g_cpus[cpu->cpu_id];
    slot->cpu_id = cpu->cpu_id;
    slot->lapic_id = cpu->lapic_id;
    slot->current_thread = cpu->current_thread;
    slot->idle_thread = cpu->idle_thread;
    slot->kernel_rsp = cpu->kernel_rsp;
    slot->tss = cpu->tss;
    for (uint32_t i = 0; i < 7; i++) slot->gdt[i] = cpu->gdt[i];
    slot->online = cpu->online;
    slot->self = slot;
    /* Contract: KERNEL_GS_BASE holds &cpu_local_t and is swapped into GS on
     * every Ring 3 entry (swapgs in the syscall/ISR paths).  GS_BASE itself
     * holds the user value, which starts as 0. */
    wrmsr(IA32_KERNEL_GS_BASE, (uint64_t)slot);
    wrmsr(IA32_GS_BASE, 0);
}

void cpu_init_bsp(uint32_t lapic_id) {
    cpu_local_t *cpu = &g_cpus[0];
    cpu->cpu_id = 0;
    cpu->lapic_id = lapic_id;
    cpu->online = 1;
    cpu_local_set(cpu);
}

void cpu_init_ap(cpu_local_t *cpu) {
    cpu_local_set(cpu);
    if (cpu) {
        __atomic_store_n(&cpu->online, 1, __ATOMIC_RELEASE);
        __atomic_add_fetch(&g_cpus_online, 1, __ATOMIC_ACQ_REL);
    }
}

/* GS swap-state tracker, read/written by the syscall and ISR entry stubs.
 * 1 = GS_BASE currently holds the kernel cpu_local_t pointer (a swapgs has
 * happened on entry from Ring 3 and its matching exit swapgs has not run).
 * 0 = GS_BASE holds the user value (0).  The flag must be consulted instead
 * of the IRET frame's CS because a context switch inside an interrupt
 * handler can replace the frame we return on: the frame's CS then says
 * nothing about whether GS was swapped on the way in.
 * Single-CPU for now; the SMP port moves this into cpu_local_t reached
 * through the kernel GS base. */
uint64_t g_gs_is_kernel;
