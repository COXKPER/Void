/* libvoid — minimal crt0 entry point
 *
 * Entry point for ELF executables.  The kernel maps PT_LOAD segments and
 * builds the System V initial stack frame:
 *
 *     RSP -> [argc] [argv[0] .. argv[argc-1]] [NULL] [envp..] [NULL] [auxv...]
 *
 * Alignment (x86_64 ABI): we are entered, not called, so RSP mod 16 == 0 at
 * _start; a callee expects RSP mod 16 == 8 after the CALL pushes its return
 * address.  We subtract 8 to account for the CALL itself.
 *
 * ABI: main takes (argc, argv, envp) — the ISO C signature plus the
 * POSIX/System V third argument, which is simply the vector that follows
 * argv's NULL terminator.  A program that ignores any of them never reads
 * the register, so older tests are unaffected.
 */
.section .text
.global _start
.type _start, @function

_start:
    /* RDI = argc, RSI = argv, RDX = envp, straight from the initial frame.
     * envp starts right after the argv NULL terminator: argv + argc + 1. */
    mov (%rsp), %rdi            /* argc */
    lea 8(%rsp), %rsi           /* argv = &argv[0] */
    lea 8(%rsi,%rdi,8), %rdx    /* envp = argv + argc + 1 */

    /* RSP mod 16 == 0 at entry.  Sub 8 so the CALL pushes the callee's
     * return address and main sees RSP mod 16 == 8. */
    sub $8, %rsp

    call main

    /* If main returns, exit with its value.  SYS_exit = 60, status in RDI. */
    mov %eax, %edi
    mov $60, %rax
    syscall

    hlt
.size _start, . - _start
