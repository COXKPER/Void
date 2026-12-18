/* VoidOS — <setjmp.h> for freestanding userland
 *
 * osh uses setjmp/longjmp for exactly one thing: `exit` from inside the
 * interactive loop, straight out to main's cleanup (src/core/osh.c:89,
 * src/exec/builtin.c:358).  That is a same-frame-stack jump within one
 * process, so the x86_64 SysV callee-saved set is the whole story: rbx,
 * rbp, r12-r15, rsp and the return address.
 *
 * No signal mask is saved (the kernel's sigprocmask is separate state and
 * osh never expects longjmp to restore it) and no floating-point state is
 * saved because the entire userland build is -mno-sse -mno-sse2.
 *
 * Adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only).  See LICENSE.
 */
#ifndef VOID_USERLAND_SETJMP_H
#define VOID_USERLAND_SETJMP_H 1

#include <stdint.h>

typedef struct {
    uint64_t rbx, rbp, r12, r13, r14, r15;
    uint64_t rsp, rip;
} __void_jmp_buf;

typedef __void_jmp_buf jmp_buf[1];

/* setjmp returns 0 on the direct call and `val` (forced non-zero) after a
 * longjmp.  Both are static inline so the compiler sees the call in the
 * caller's frame — a real function would save *its own* return address. */
static inline int setjmp(jmp_buf env) {
    __void_jmp_buf *b = env;
    uint64_t rsp, rip;
    /* rsp+8 / *(rsp) must be computed in registers first: LEA and a memory
       read are not valid destinations for a memory output operand. */
    __asm__ volatile (
        "mov %%rbx, %0\n\t"
        "mov %%rbp, %1\n\t"
        "mov %%r12, %2\n\t"
        "mov %%r13, %3\n\t"
        "mov %%r14, %4\n\t"
        "mov %%r15, %5\n\t"
        "lea 8(%%rsp), %6\n\t"
        "mov (%%rsp), %7\n\t"
        : "=m"(b->rbx), "=m"(b->rbp), "=m"(b->r12), "=m"(b->r13),
          "=m"(b->r14), "=m"(b->r15), "=r"(rsp), "=r"(rip)
        :
        : "memory");
    b->rsp = rsp;
    b->rip = rip;
    return 0;
}

void longjmp(jmp_buf env, int val);

#endif /* VOID_USERLAND_SETJMP_H */
