format ELF64 executable 3
entry _start
segment readable executable
_start:
    mov eax, 512
    syscall
    mov eax, 1
    mov edi, 1
    mov rsi, msg_0
    mov edx, 16
    syscall
    mov edi, 7
    mov eax, 60
    syscall
    xor edi, edi
    mov eax, 60
    syscall
segment readable writeable
align 16
msg_0 db 72, 101, 108, 108, 111, 32, 102, 114, 111, 109, 32, 86, 111, 105, 100, 10
