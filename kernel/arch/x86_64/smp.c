#include <arch/x86_64/cpu.h>
#include <arch/x86_64/gdt.h>
#include <void/boot.h>
#include <dev/lapic.h>
#include <dev/serial.h>
#include <sched/sched.h>

static volatile uint32_t g_ap_online;
extern void idt_load(void);

static NO_RETURN void ap_entry(void *arg) {
    struct limine_mp_info *info = arg;
    if (!info) for (;;) __asm__ volatile("cli; hlt");
    uint32_t cpu_id = 0;
    for (; cpu_id < g_boot.cpu_count; cpu_id++) if (g_boot.cpus[cpu_id].info == info) break;
    if (cpu_id >= MAX_CPUS || cpu_id >= g_boot.cpu_count) for (;;) __asm__ volatile("cli; hlt");
    boot_cpu_t *boot_cpu = &g_boot.cpus[cpu_id];
    cpu_local_t *cpu = cpu_local_get(cpu_id);
    if (!cpu) for (;;) __asm__ volatile("cli; hlt");
    cpu->cpu_id = cpu_id;
    cpu->lapic_id = boot_cpu->lapic_id;
    cpu->current_thread = NULL;
    cpu->idle_thread = NULL;
    cpu->kernel_rsp = 0;
    cpu->online = 1;
    cpu_init_ap(cpu);
    gdt_init_cpu(cpu->gdt, &cpu->tss, 0);
    idt_load();
    lapic_ap_init(100);
    __atomic_add_fetch(&g_ap_online, 1, __ATOMIC_RELEASE);
    kprintf("[SMP] AP online cpu=%u lapic=%u\n\r", cpu->cpu_id, cpu->lapic_id);
    for (;;) __asm__ volatile("sti; hlt");
}

int smp_init(void) {
    if (!g_boot.cpus || g_boot.cpu_count < 2 || g_boot.cpu_count > MAX_CPUS) {
        kprintf("[SMP] no APs available; CPUs=%u\n\r", g_boot.cpu_count);
        return 0;
    }
    g_ap_online = 0;
    uint32_t started = 0;
    for (uint64_t i = 0; i < g_boot.cpu_count; i++) {
        boot_cpu_t *cpu = &g_boot.cpus[i];
        if (cpu->lapic_id == g_boot.bsp_lapic_id || !cpu->goto_address) continue;
        cpu_local_t *local = cpu_local_get((uint32_t)i);
        if (!local) break;
        local->cpu_id = (uint32_t)i;
        local->lapic_id = cpu->lapic_id;
        cpu->goto_address(cpu->info);
        started++;
    }
    for (uint64_t i = 0; i < 100000000 && __atomic_load_n(&g_ap_online, __ATOMIC_ACQUIRE) < started; i++)
        __asm__ volatile("pause");
    kprintf("[SMP] started=%u online=%u total=%u\n\r", started,
            __atomic_load_n(&g_ap_online, __ATOMIC_ACQUIRE) + 1, g_boot.cpu_count);
    return (int)(__atomic_load_n(&g_ap_online, __ATOMIC_ACQUIRE) + 1);
}
