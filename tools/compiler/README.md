# Void Lua subset compiler

This is a small source-to-source compiler, not a full Lua implementation. It
accepts only `print("literal")` and `os.exit(integer)` statements, one per
line, and emits FASM x86-64 source for an ELF64 ET_EXEC program at `0x400000`.
`print` uses Void's Linux-compatible `write` syscall; `os.exit` uses `exit`.
Every generated program also queries Void syscall 512 before executing source.

Build flow: `compiler.py input.lua -o output.asm`, then `fasm output.asm output.elf`. The kernel ELF loader accepts the resulting static ET_EXEC image. This compiler deliberately does not implement Lua expressions, variables, functions, or bytecode/runtime.

FASM is required to assemble the generated ELF.
