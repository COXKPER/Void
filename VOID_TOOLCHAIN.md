# Void toolchain work

- `userland/` was renamed to `system/`; Makefile inputs and embedded test ELFs
  now use that path. This preserves the existing Ring-3 runtime and regression
  suite rather than deleting code required to build and boot.
- Void syscall extension IDs start outside Linux-compatible IDs. `512` is
  `sys_void_info()`: low word `0x00010000` is kernel version 1.0; high word is
  `VOID_ABI_VERSION`.
- Limine loads `initrd.cpio` with command line `type=initrd`. The kernel mounts
  validated `newc` regular files under `/boot`, prefers `/boot/init.elf` for
  init, and runs `/boot/lua_sample.elf` when included. Missing/malformed initrd
  does not prevent fallback to embedded init.
- `tools/compiler/` compiles a deliberately tiny Lua-like subset, `print("text")`
  and `os.exit(0..255)`, to FASM x86-64 ELF source. It is not full Lua or a
  bytecode compiler. `make -C tools/compiler check` runs its parser checks.
- `make build/voidos.initrd` builds the archive. The ISO target packages it.
  FASM 1.73.34 is installed and now assembles the sample as ELF64.
