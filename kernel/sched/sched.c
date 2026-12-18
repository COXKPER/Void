/* VoidOS — Preemptive round-robin kernel thread scheduler
 *
 * Design:
 *   - Each kernel thread has a TCB with a saved RSP pointing to an isr_frame_t
 *   - Timer IRQ calls sched_tick() which saves current RSP, picks next thread,
 *     returns next thread's RSP — isr_common restores from the new stack
 *   - New threads get a synthetic isr_frame_t on their stack so they start
 *     via iretq to their entry function
 *   - Thread 0 = the boot thread (converted from current context)
 *   - An idle thread runs HLT in a loop when nothing else is ready
 */
#include <sched/sched.h>
#include <proc/process.h>
#include <mm/pmm.h>
#include <mm/vmm.h>
#include <mm/kheap.h>
#include <arch/x86_64/gdt.h>
#include <arch/x86_64/cpu.h>
#include <dev/serial.h>
#include <dev/console.h>
#include <syscall/syscall.h>
#include <void/boot.h>
#include <void/kpanic.h>

#define MAX_THREADS         64

/* ── thread table ────────────────────────────────────────────────────── */
static thread_t  threads[MAX_THREADS];
static uint32_t  next_tid;
static thread_t *current;
static thread_t *idle_thread;
static bool      scheduler_active;

/* ── thread entry wrapper ────────────────────────────────────────────── */
/* New threads start here. Calls the real function, then exits. */
static void thread_entry_trampoline(void) {
    /* The function pointer and arg are stashed in r12/r13 by sched_create_kthread */
    thread_func_t func;
    void *arg;
    __asm__ volatile ("mov %%r12, %0" : "=r"(func));
    __asm__ volatile ("mov %%r13, %0" : "=r"(arg));

    interrupts_enable();
    func(arg);
    sched_exit();
}

/* ── allocate a kernel stack (mapped pages) ──────────────────────────── */
static uint64_t *alloc_kstack(uint64_t *out_base) {
    /* Allocate virtual range + physical frames.
     * ponytail: static vaddr bump allocator; MUST stay disjoint from the
     * kheap range, which spans [0x90000000, 0xA00000000) in the same
     * address family. Stacks therefore start one page above KHEAP_MAX;
     * the 256 MiB band [0xA0000000, 0xB0000000) is stack VA space. If
     * that is ever tight, reserve the range with a real VA allocator
     * instead of this bump pointer. */
    static uint64_t next_stack_vaddr = 0xFFFFFFFFA0001000ULL;
    if (next_stack_vaddr >= 0xFFFFFFFFB0000000ULL) return NULL; /* VA exhausted */
    uint64_t cr3 = vmm_kernel_pml4();

    uint64_t base = next_stack_vaddr;
    next_stack_vaddr += KTHREAD_STACK_SIZE + PAGE_SIZE; /* +guard page gap */

    for (uint64_t off = 0; off < KTHREAD_STACK_SIZE; off += PAGE_SIZE) {
        uint64_t frame = pmm_alloc_frame();
        if (!frame) return NULL;
        vmm_map_page((uint64_t *)cr3, base + off, frame, VMM_KERN_RW);
    }

    *out_base = base;
    return (uint64_t *)(base + KTHREAD_STACK_SIZE); /* stack top */
}

/* ── idle thread function ────────────────────────────────────────────── */
static void idle_func(void *arg) {
    (void)arg;
    for (;;) {
        __asm__ volatile ("hlt");
    }
}

/* ── sched_init ──────────────────────────────────────────────────────── */
void sched_init(void) {
    /* Zero all TCBs */
    for (int i = 0; i < MAX_THREADS; i++) {
        threads[i].state = THREAD_EXITED;
        threads[i].tid   = 0;
        threads[i].proc  = NULL;
        threads[i].next  = NULL;
        threads[i].wq_next = NULL;
        threads[i].wake_tick = 0;
        threads[i].wake_reason = 0;
        threads[i].in_wq = NULL;
    }

    /* Thread 0: the current boot execution context.
     * Its RSP will be saved on the first timer interrupt. */
    thread_t *t0 = &threads[0];
    t0->tid        = 0;
    t0->state      = THREAD_RUNNING;
    t0->cr3        = vmm_kernel_pml4();
    t0->stack_base = NULL;  /* boot stack, not dynamically allocated */
    t0->stack_size = 0;
    t0->rsp        = 0;     /* will be filled on first context switch */
    t0->next       = t0;    /* circular: points to self initially */

    current   = t0;
    next_tid  = 1;
    scheduler_active = false;

    /* Create idle thread */
    uint32_t idle_tid = sched_create_kthread(idle_func, NULL);
    idle_thread = &threads[idle_tid];

    kprintf("[SCHED] Initialised. Boot thread=0, idle thread=%u\n\r",
            (uint64_t)idle_tid);
}

static void free_kstack(uint64_t *stack_base, uint64_t stack_size) {
    if (!stack_base || !stack_size) return;
    uint64_t cr3 = vmm_kernel_pml4();
    uint64_t base = (uint64_t)stack_base;
    for (uint64_t off = 0; off < stack_size; off += PAGE_SIZE) {
        uint64_t phys = vmm_virt_to_phys((uint64_t *)cr3, base + off);
        vmm_unmap_page((uint64_t *)cr3, base + off);
        if (phys) pmm_free_frame(phys);
    }
}

static thread_t *alloc_thread_slot(void) {
    if (next_tid < MAX_THREADS) {
        thread_t *t = &threads[next_tid];
        t->tid = next_tid++;
        return t;
    }
    for (int i = 1; i < MAX_THREADS; i++) {
        thread_t *t = &threads[i];
        if (t == current || t == idle_thread) continue;
        if (t->state == THREAD_EXITED && !t->proc) {
            /* Unlink from circular run queue before reusing the slot. */
            thread_t *prev = current;
            while (prev && prev->next != t && prev->next != current)
                prev = prev->next;
            if (prev && prev->next == t)
                prev->next = t->next;
            free_kstack(t->stack_base, t->stack_size);
            t->stack_base = NULL;
            t->stack_size = 0;
            t->tid = next_tid++;
            return t;
        }
    }
    return NULL;
}

/* ── sched_create_kthread ────────────────────────────────────────────── */
uint32_t sched_create_kthread(thread_func_t func, void *arg) {
    thread_t *t = alloc_thread_slot();
    if (!t) return 0;
    t->cr3   = vmm_kernel_pml4();
    t->state = THREAD_READY;

    /* Allocate kernel stack */
    uint64_t base;
    uint64_t *stack_top = alloc_kstack(&base);
    if (!stack_top) return 0;
    t->stack_base = (uint64_t *)base;
    t->stack_size = KTHREAD_STACK_SIZE;

    /* Build a synthetic isr_frame_t on the new stack so iretq starts the thread.
     * isr_common will pop: r15..rax, vector, error_code, then iretq pops rip,cs,rflags,rsp,ss */
    isr_frame_t *frame = (isr_frame_t *)((uint8_t *)stack_top - sizeof(isr_frame_t));

    frame->ss     = GDT_SEL_KDATA;
    frame->rsp    = (uint64_t)stack_top;  /* stack pointer after iretq */
    frame->rflags = 0x202;                /* IF=1 (interrupts enabled) */
    frame->cs     = GDT_SEL_KCODE;
    frame->rip    = (uint64_t)thread_entry_trampoline;
    frame->error_code = 0;
    frame->vector     = 0;

    /* Pass func/arg via callee-saved registers r12/r13 */
    frame->r12 = (uint64_t)func;
    frame->r13 = (uint64_t)arg;
    frame->rax = frame->rbx = frame->rcx = frame->rdx = 0;
    frame->rsi = frame->rdi = frame->rbp = 0;
    frame->r8 = frame->r9 = frame->r10 = frame->r11 = 0;
    frame->r14 = frame->r15 = 0;

    t->rsp = (uint64_t)frame;
    t->wq_next = NULL;
    t->wake_tick = 0;
    t->wake_reason = 0;
    t->in_wq = NULL;

    /* Insert into circular ready queue after current */
    t->next = current->next;
    current->next = t;

    return t->tid;
}

/* ── pick next runnable thread ───────────────────────────────────────── */
static thread_t *pick_next(void) {
    thread_t *t = current->next;
    thread_t *start = t;
    do {
        if (t->state == THREAD_READY)
            return t;
        t = t->next;
    } while (t != start);

    /* Nothing ready — run idle */
    return idle_thread;
}

/* ── sched_tick — called from timer IRQ, returns new frame ───────────── */
isr_frame_t *sched_tick(isr_frame_t *frame) {
    if (!scheduler_active) return frame;

    /* The scheduler's `current` and run queue are global (single-CPU).  A
     * timer IRQ taken on an AP must not touch them: it would park the BSP's
     * thread on the AP's stack.  APs keep their LAPIC timer masked, so this
     * is the belt to that braces. */
    if (this_cpu() != cpu_local_get(0)) return frame;

    /* Save current thread's RSP (points to its isr_frame_t on its stack).
     * Validate the frame we are about to park: a pointer below the stack
     * base or a bogus CS means the entry stub's push sequence was disturbed
     * and restoring it later would iretq into garbage. */
    {
        isr_frame_t *in = frame;
        bool in_stack = !current->stack_base ||
                        ((uint64_t)in >= (uint64_t)current->stack_base &&
                         (uint64_t)in + sizeof(isr_frame_t) <=
                             (uint64_t)current->stack_base + current->stack_size);
        bool in_cs = in && (in->cs == 0x08 || in->cs == 0x23);
        if (!in_stack || !in_cs) {
            kpanic("sched: bad save tid=%u frame=%p base=%p cs=%x",
                   current->tid, (void *)in, (void *)current->stack_base,
                   (unsigned)(in ? in->cs : 0));
        }
    }
    current->rsp = (uint64_t)frame;
    if (current->state == THREAD_RUNNING)
        current->state = THREAD_READY;

    sched_check_timeouts(ktime_ticks());

    /* Pick next */
    thread_t *next = pick_next();
    next->state = THREAD_RUNNING;

    /* Switch address space if the next thread lives in another one.
     * Safe to do here because every process PML4 shares the kernel's
     * upper half, so this code and this stack stay mapped across the load. */
    if (next->cr3 != current->cr3)
        __asm__ volatile ("mov %0, %%cr3" : : "r"(next->cr3) : "memory");

    /* Retarget TSS.RSP0 and the SYSCALL stack at the incoming thread
     * before it runs, so a Ring 3 fault or syscall lands on its own stack. */
    process_on_switch(next);

    current = next;

    /* Return the new thread's saved frame — isr_common will restore from it.
     * Validate before restoring: a frame outside the thread's kernel stack,
     * or with a bogus CS, would iretq into nowhere (#GP with a garbage
     * trailer). Panic with the thread identity so the corruptor is
     * identifiable instead of dying three frames later. */
    isr_frame_t *out = (isr_frame_t *)next->rsp;
    /* tid 0 is the boot thread: it runs on the Limine boot stack, so it has
     * no allocated kstack to bound-check — only its CS is validated. */
    bool stack_ok = !next->stack_base ||
                    ((uint64_t)out >= (uint64_t)next->stack_base &&
                     (uint64_t)out + sizeof(isr_frame_t) <=
                         (uint64_t)next->stack_base + next->stack_size);
    bool cs_ok = out && (out->cs == 0x08 || out->cs == 0x23);
    if (!stack_ok || !cs_ok) {
        /* Dump the parked TCB and the frame head so the corrupting write is
         * identifiable from one boot log. */
        kprintf("[SCHED] TCB dump tid=%u state=%d cr3=%p next=%p wq_next=%p\n\r",
                next->tid, (int)next->state, (void *)next->cr3,
                (void *)next->next, (void *)next->wq_next);
        const uint64_t *q = (const uint64_t *)out;
        for (int i = 0; i < 22; i += 4) {
            kprintf("[SCHED] frame[%d]=%p %p %p %p\n\r", i,
                    (void *)q[i], (void *)q[i + 1],
                    (void *)q[i + 2], (void *)q[i + 3]);
        }
        kpanic("sched: corrupt frame tid=%u rsp=%p base=%p cs=%x",
               next->tid, (void *)next->rsp, (void *)next->stack_base,
               (unsigned)(out ? out->cs : 0));
    }
    return out;
}

/* ── sched_yield ─────────────────────────────────────────────────────────
 * Kernel-side yield: enter the same vector the timer uses so the switch
 * goes through one code path.  isr_dispatch will send a LAPIC EOI with
 * nothing in service, which the LAPIC ignores — safe here because callers
 * always have IF=1 and are therefore not inside a handler.  Ring 3 yields
 * arrive via SYS_sched_yield instead and never touch the EOI path. */
void sched_yield(void) {
    __asm__ volatile ("int $32");
}

/* ── sched_exit ──────────────────────────────────────────────────────── */
NO_RETURN void sched_exit(void) {
    interrupts_disable();
    current->state = THREAD_EXITED;
    interrupts_enable();
    sched_yield();
    /* Should never reach here */
    cpu_halt();
    __builtin_unreachable();
}

/* ── accessors ───────────────────────────────────────────────────────── */
thread_t *sched_current(void) { return current; }

/* ── sched_alloc_kstack — expose stack allocation to process layer ───── */
uint64_t sched_alloc_kstack(uint64_t *out_base) {
    uint64_t base;
    uint64_t *top = alloc_kstack(&base);
    if (!top) return 0;
    *out_base = base;
    return (uint64_t)top;
}

/* ── sched_adopt_thread — enqueue a caller-built thread ──────────────── */
thread_t *sched_adopt_thread(uint64_t rsp, uint64_t cr3, void *proc,
                             uint64_t *kstack_base, uint64_t kstack_size) {
    thread_t *t = alloc_thread_slot();
    if (!t) return NULL;
    t->rsp        = rsp;
    t->cr3        = cr3;
    t->proc       = proc;
    t->stack_base = kstack_base;
    t->stack_size = kstack_size;
    t->state      = THREAD_READY;
    t->wq_next    = NULL;
    t->wake_tick  = 0;
    t->wake_reason = 0;
    t->in_wq      = NULL;

    t->next = current->next;
    current->next = t;
    return t;
}

void sched_start(void) {
    scheduler_active = true;
    kprintf("[SCHED] Scheduler active.\n\r");
}

/* ── wait queue API ───────────────────────────────────────────────────── */

void wq_init(wait_queue_t *wq) {
    if (wq) wq->head = NULL;
}

static void wq_add(wait_queue_t *wq, thread_t *t) {
    if (!wq || !t) return;
    t->wq_next = wq->head;
    wq->head = t;
    t->in_wq = wq;
}

void wq_remove(wait_queue_t *wq, thread_t *t) {
    if (!wq || !t) return;
    thread_t **curr = &wq->head;
    while (*curr) {
        if (*curr == t) {
            *curr = t->wq_next;
            t->wq_next = NULL;
            t->in_wq = NULL;
            return;
        }
        curr = &(*curr)->wq_next;
    }
}

void wq_wake_one(wait_queue_t *wq) {
    if (!wq || !wq->head) return;
    thread_t *t = wq->head;
    wq->head = t->wq_next;
    t->wq_next = NULL;
    t->in_wq = NULL;
    t->wake_tick = 0;
    t->wake_reason = 0;
    t->state = THREAD_READY;
    if (t->proc) t->proc->state = PROC_READY;
}

void wq_wake_all(wait_queue_t *wq) {
    if (!wq) return;
    while (wq->head) {
        wq_wake_one(wq);
    }
}

int wq_sleep_timeout(wait_queue_t *wq, uint64_t timeout_ticks) {
    thread_t *t = sched_current();
    if (!t) return -VE_PERM;
    process_t *p = t->proc;
    if (p && ((p->signal_pending & ~p->signal_mask) != 0)) {
        return -VE_INTR;
    }

    t->wake_reason = 0;
    if (timeout_ticks > 0) {
        t->wake_tick = ktime_ticks() + timeout_ticks;
    } else {
        t->wake_tick = 0;
    }

    if (wq) {
        wq_add(wq, t);
    }
    t->state = THREAD_BLOCKED;
    if (p) p->state = PROC_BLOCKED;

    sched_yield();

    /* Thread resumed after wakeup */
    if (t->in_wq) {
        wq_remove(t->in_wq, t);
    }
    t->wake_tick = 0;
    t->state = THREAD_RUNNING;
    if (p) p->state = PROC_RUNNING;

    if (t->wake_reason == -VE_INTR || (p && ((p->signal_pending & ~p->signal_mask) != 0))) {
        return -VE_INTR;
    }
    return t->wake_reason; /* 0 for normal wakeup, 1 for timeout */
}

int wq_sleep(wait_queue_t *wq) {
    return wq_sleep_timeout(wq, 0);
}

void sched_check_timeouts(uint64_t current_ticks) {
    for (int i = 0; i < MAX_THREADS; i++) {
        thread_t *t = &threads[i];
        if (t->state == THREAD_BLOCKED && t->wake_tick > 0 && current_ticks >= t->wake_tick) {
            t->wake_tick = 0;
            t->wake_reason = 1; /* timeout */
            if (t->in_wq) {
                wq_remove(t->in_wq, t);
            }
            t->state = THREAD_READY;
            if (t->proc) t->proc->state = PROC_READY;
        }
    }
}
