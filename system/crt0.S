/* libvoid — minimal crt0 entry point
 *
 * Entry point for ELF executables.  The kernel maps PT_LOAD segments and
 * builds the System V initial stack frame:
 *
 *     RSP -> [argc] [argv[0] .. argv[argc-1]] [NULL] [envp NULL] [auxv...]
 *
 * Alignment (x86_64 ABI): we are entered, not called, so RSP mod 16 == 0 at
 * _start; a callee expects RSP mod 16 == 8 after the CALL pushes its return
 * address.  We subtract 8 to account for the CALL itself.
 *
 * ABI: main takes (argc, argv) exactly as ISO C specifies, so a userland
 * program that ignores both (every older VoidOS test) still works — the
 * registers are simply not read.
 */
.section .text
.global _start
.type _start, @function

_start:
    /* RDI = argc, RSI = argv, straight from the initial stack frame. */
    mov (%rsp), %rdi            /* argc */
    lea 8(%rsp), %rsi           /* argv */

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
