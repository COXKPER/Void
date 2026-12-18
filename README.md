# VoidOS

VoidOS is a 64-bit x86_64 hobby operating system kernel and freestanding userland with Limine boot support, SMP, VFS/tmpfs/BeFS, IPC, POSIX-shaped syscalls, and ported Unix utilities including **osh** (Oricade Shell).

## Features

- **Kernel (`kernel/`)**: x86_64 preemptive round-robin scheduler, SMP (LAPIC/ACPI), PMM/VMM with copy-on-write `fork()`, `execve()`, signals (`sigaction`/`sigreturn`), wait queues, pipes (`SYS_pipe`), BSD file-descriptor semantics (`dup`/`dup2`/`fcntl`), IPC endpoints, and `/proc`/`/dev`/`/sys` virtual filesystems.
- **Filesystems**: embedded `voidfs`, `initrd` (newc cpio), `tmpfs` (`/tmp`, `/var`, `/home`), `devfs` (`/dev`), `procfs` (`/proc`), `sysfs` (`/sys`), and read-write BeFS (`/mnt/befs`).
- **Userland (`system/`, `userland/`)**:
  - Freestanding POSIX/C11 shim (`userland/libc/`, `userland/include/`) and Plan 9-derived `libfmt`/`libutf` (`system/libc/`).
  - `init` supervisor (`/etc/boot.conf`, `/etc/test.conf`, `/etc/crash.conf`), `simshell`, dynamic linker `ld.so` + `libc.so`, and classic utilities (`cat`, `wc`, `echo`, `basename`, `head`).
  - **osh** (`system/osh/`): MIT C11 shell with pipelines, redirections, heredocs, functions, command substitution, parameter expansion, and a built-in `--self-test` suite (117/117 checks passing).

## Building

Requires `gcc`, `nasm`, `ld`, `xorriso`, `python3`, and `qemu-system-x86_64`.

```sh
# Build the kernel, userland, initrd, and bootable ISO
make -j4

# Build the test ISO (runs all ring-3 regression tests on boot)
make -j4 build/voidos-test.iso build/befs_disk.img
```

## Running & Testing

```sh
# Boot in QEMU
make run

# Run host and QEMU regression suites
make test-rtc
make test-blk
make test-befs
make test-smp
make test-sysrq
```

To verify the full boot regression suite (including `osh_test.elf` and `osh --self-test`) under KVM:

```sh
qemu-system-x86_64 -M q35 -enable-kvm -m 256M \
  -cdrom build/voidos-test.iso \
  -drive file=build/befs_disk.img,format=raw,if=none,id=befsdisk \
  -device virtio-blk-pci,drive=befsdisk \
  -no-reboot -boot d -display none -serial stdio
```

## License

Dual-licensed under **MIT OR GPL-2.0-only** unless noted otherwise in individual ported files (see `LICENSE` and `LICENSES/`).
