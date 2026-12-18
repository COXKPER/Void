/* VoidOS osh-specific startup. */
.section .text
.global _start
.type _start,@function
_start:
    mov (%rsp), %rdi
    lea 8(%rsp), %rsi
    lea 8(%rsi,%rdi,8), %rdx
    sub $8, %rsp
    push %rdx
    push %rsi
    push %rdi
    mov %rdx, %rdi
    call __libc_set_environ
    pop %rdi
    pop %rsi
    pop %rdx
    add $8, %rsp
    call main
    mov %eax, %edi
    mov $60, %rax
    syscall
    hlt
.size _start,.-_start
