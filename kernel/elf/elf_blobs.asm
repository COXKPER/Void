; VoidOS — kernel-embedded static dynamic linker only.
; All executable programs are loaded through the VFS from the initrd or a
; future filesystem.  The static rtld remains embedded so the ELF loader can
; resolve PT_INTERP without needing a filesystem while bootstrapping it.

bits 64
section .rodata

align 4096
global elf_ld_void_so_start
global elf_ld_void_so_end
elf_ld_void_so_start:
    incbin "build/system/ld_so.elf"
elf_ld_void_so_end:
