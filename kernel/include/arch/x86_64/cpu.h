#ifndef VOID_CPU_H
#define VOID_CPU_H 1

#include <void/types.h>
#include <arch/x86_64/gdt.h>

#define MAX_CPUS 16

struct thread;
typedef struct cpu_local {
    uint32_t cpu_id;
    uint32_t lapic_id;
    struct cpu_local *self;
    struct thread *current_thread;
    struct thread *idle_thread;
    uint64_t kernel_rsp;
    tss_t tss;
    gdt_entry_t gdt[7];
    uint64_t online;
    uint64_t gs_is_kernel;
    uint32_t console_depth;   /* re-entrancy count for the console lock */
    uint64_t console_flags;   /* saved RFLAGS for the console spinlock */
} cpu_local_t;

cpu_local_t *this_cpu(void);
cpu_local_t *cpu_local_get(uint32_t cpu_id);
uint32_t cpu_online_count(void);
void cpu_local_set(cpu_local_t *cpu);
void cpu_init_bsp(uint32_t lapic_id);
void cpu_init_ap(cpu_local_t *cpu);
int smp_init(void);

#endif
