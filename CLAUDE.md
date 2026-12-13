# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project Overview

**VoidOS** is a custom 64-bit x86_64 operating system implementing a **Hybrid-Microkernel** architecture. The kernel runs in Ring 0 with minimal responsibilities (PMM, VMM, Scheduler, SysCall, IPC). All drivers, filesystems, and network services run as independent Ring 3 modules.

### Licensing (MUST follow)

- VoidOS is **dual licensed**: `MIT OR GPL-2.0-only`. Top-level `LICENSE` is the dual grant; full texts are `LICENSES/MIT.txt` and `LICENSES/GPL-2.0.txt`. New original VoidOS files carry the SPDX form `MIT OR GPL-2.0-only`.
- **Ported files keep their upstream license and its notice.** Adding the dual grant never relicenses upstream code: a V7 port still carries the Caldera Ancient Unix terms, a 4.4BSD port still carries the BSD 4-Clause advertising clause (which is GPL-2.0-incompatible, so the MIT option does not reach it). Every ported file's header names the upstream file, copyright, license, and the exact "what changed and why" of the adaptation.
- Provenance header forms in use:
  - V7 (Caldera Ancient Unix): `userland/{cat,wc,echo,basename}.c`
  - 4.4BSD-Lite2 (BSD 4-Clause, advertising clause): `kernel/fs/bsd_fd.c`, `kernel/include/fs/bsd_fd.h`, `kernel/proc/cred.c`, `kernel/include/proc/cred.h`, `userland/head.c`
  - Lux (MIT): `kernel/acpi/acpi.c`, and the fd/cwd discipline noted in `kernel/vfs/voidfs.c`
  - Limine (BSD Zero Clause): `kernel/include/boot/limine.h`, `limine/` — vendored, never edited
- Do not delete or shrink a provenance header to "tidy" a file. Cite upstream `file:line` for anything ported; never invent an upstream layout from memory.

### Architecture Constraints (MUST follow)

- **Boot protocol**: Limine bootloader v9.x. Kernel receives CPU already in **64-bit Long Mode** with PAE/PML4 paging active. No 16-bit legacy code or manual mode switching.
- **Binary format**: ELF64 for kernel + all userland/modules. Flat binary (.bin) only for stage-1 bootloader if needed.
- **Compiler**: Host `gcc` with `-ffreestanding -fno-stack-protector -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mcmodel=kernel`. Target is effectively x86_64-unknown-none-elf.
- **ABI**: System V AMD64 — RDI/RSI/RDX/RCX/R8/R9 for parameters, RAX for syscall numbers.
- **Memory layout**: Higher-Half Kernel Mapping. Userland = lower-half (`0x0000_0000_0000_0000` – `0x0000_7FFF_FFFF_FFFF`), Kernel = higher-half (`0xFFFF_8000_0000_0000` – `0xFFFF_FFFF_FFFF_FFFF`). Kernel virtual base in linker script: `0xFFFFFFFF80000000`.
- **Syscalls**: Native `SYSCALL`/`SYSRET` only (no INT 0x80). MSRs: IA32_STAR, IA32_LSTAR→`syscall_entry`, IA32_FMASK.
- **Userland handover**: `IRETQ` to Ring 3 with CS/SS selectors at RPL=3, IF=1.
- **Scheduler**: Preemptive Round-Robin driven by LAPIC Timer interrupt (10–100Hz). TCB stores full register state + CR3.
- **IPC**: VFS-based named nodes under `/Devices/IPC/`. Kernel-managed circular ring buffers. `sys_read()` on empty node → process BLOCKED.
- **Panic**: `kpanic()` only for unrecoverable Ring-0 errors. Ring-3 errors kill the process, never panic. On panic: CLI, (SMP: IPI halt), dump registers+stack trace to serial COM1 + framebuffer, HLT loop.

## Build Commands

## RTC, Unix Time, and Display Sync

- `kernel/dev/rtc.c` reads a stable CMOS calendar snapshot (interpreted as UTC) and converts valid Gregorian dates to Unix seconds. `SYS_time` (201) returns epoch seconds; a non-null pointer also receives the value. RTC read failure returns `-EIO`.
- Display presentation has two hardware paths plus a software fallback (`kernel/dev/display_sync.c`, probed once at boot after `pci_init()`):
  - **Bochs/QEMU std-VGA** (`1234:1111`, DISPI ID `b0c0`–`b0c5`): VRAM is programmed to `2 x height` lines, the kernel blits the dirty rows into the hidden page, and a flip is one `Y_OFFSET` (`0x09`) write bracketed by the VGA vertical-retrace bit (`inb(0x3da) & 0x08`). Requires `VRAM >= pitch * height * 2` **and** that the second page is actually mapped: `fb_map_range()` extends the kernel mapping over the whole two-frame aperture, and dispi_init() refuses double buffering if that fails, so a flip can never pan the CRTC onto VRAM the kernel never filled.
  - **virtio-gpu-pci** (`1af4:1050`/`1010`): 2D scanout through `GET_DISPLAY_INFO`, `RESOURCE_CREATE_2D`, `RESOURCE_ATTACH_BACKING`, `SET_SCANOUT`, then per frame a dirty-rect `TRANSFER_TO_HOST_2D` + `RESOURCE_FLUSH`. The host resource **is** the console surface: when the GPU is the only scanout (`-vga none`) `display_sync_framebuffer()` exposes it and `kernel_main` adopts it as `g_boot.fb`, so there is no VRAM copy at all (`display_sync_copies_frame()` makes `gop_present()` skip the blit). Both transports are supported - modern capability windows via `pci_virtio_locate()`, and the 0.9.5 I/O/MMIO window for transitional parts.
  - **Fallback**: when neither controller is usable every entry point returns false and `gop_present()` keeps the dirty-rect RAM blit, so an unsupported adapter still boots with a correct screen. `display_sync_selftest()` proves the DISPI hidden page is writable and that `Y_OFFSET` follows a flip, or on the GPU path that the scanout backing is writable and a transfer+flush completes.
  - Three details cost a boot each to rediscover and are documented in the driver: VRAM must be enabled **before** `VIRT_WIDTH`/`VIRT_HEIGHT` are written (QEMU only re-encodes the CRTC start address on an enabled card); `XRES`/`YRES`/`BPP` are never rewritten (Limine already set the mode); and `virtio_gpu_display_one` is 24 bytes (rect + enabled/flags), so the naive `{enabled,format,width,height}` layout reports the wrong scanout as active.
  - With a firmware framebuffer present the VGA device owns the visible scanout, so the GPU is deliberately left alone and DISPI is used; the GPU path only engages when Limine hands over no framebuffer.
- `make check-fb` decodes a monitor screendump back through the kernel font and requires it to match the serial log; it accepts a dump taken mid-glyph and interleaved serial lines, but still requires the screen tail to be near the log tail. `make check-fb-gpu` runs the same pixel comparison on the virtio-gpu path (`-vga none`, so the GPU resource is the only scanout and the kernel must adopt it as `g_boot.fb`).
- Run `make test-rtc` for the host calendar conversion checks. Boot-time Gregorian conversion checks are also emitted by the kernel self-test.

## SMP bring-up

- Starting an AP is a **write**, not a call: Limine zeroes `goto_address` in each `limine_mp_info` and the AP spins on it until the BSP stores an entry point. `smp_init()` writes `ap_entry` into that field; reading it (as the code once did) always sees 0, so every AP is skipped and the machine silently stays uniprocessor. `boot_mp_info_t` in `void/boot.h` mirrors the Limine struct so the BSP owns the field.
- The scheduler is still single-CPU (`current` and the run queue are global), so an AP must not take timer IRQs: `ap_entry` masks its LAPIC timer and parks in `sti; hlt`, and `sched_tick()` returns early when `this_cpu() != cpu_local_get(0)` as a second line of defence. APs are online and usable for IPIs, but do not run threads until the scheduler grows per-CPU state.
- `make test-smp` boots 4 vCPUs and requires `online=4` plus `[SMP-TEST] PASS`. Four vCPUs under TCG are much slower than one, so the harness waits up to 300 s (a 45 s budget reports a false failure).
- The kernel console is SMP-safe: one spinlock per message, with the re-entrancy depth and saved RFLAGS kept per-CPU in `cpu_local_t`. A global depth counter plus `cli` was wrong twice over, since `cli` stops only the calling CPU and a shared counter lets another CPU think it already holds the lock. `console_putchar()` takes the lock too (it is the writer `serial_write()` calls per byte), and `serial_write()` holds it once for the whole buffer so a user write cannot be split by a kernel message.
- The Makefile compiles with `-MMD -MP` and includes the `.d` files for both kernel and userland. Without that, changing a struct in a header leaves objects built against the old layout linked next to new ones: `cpu_local_t` grew, `cpu.c.o` was never rebuilt, and `g_cpus[]` kept its old stride so every per-CPU field read the neighbouring CPU's slot. Header edits now rebuild every dependent object.

## Graphics Driver

- `rhgdrv.dv` is the Red Hat Graphics Driver userland ELF, built from the CPU framebuffer renderer and launched at boot. It registers `gpu.rhgdrv` and uses the validated framebuffer info/fill syscalls. It is a software renderer, not a Red Hat hardware GPU driver; presentation is done by the kernel's `display_sync` paths described above.

## Unix-style system information

- `free` reports page-aligned usable and currently free PMM memory. `managed` is PMM-managed usable memory, not process RSS.
- `df` and `lsfs` describe the read-only in-memory `voidfs` and optional `/boot` newc archive. There is no block-device capacity; archive bytes are not presented as disk size.
- `/Devices` aliases the canonical `/dev` directory. Paths and cwd resolve canonically to `/dev`; the directory is empty until device nodes are mounted into VFS.

```bash
make              # Build ISO (build/voidos.iso)
make run          # Run in QEMU with BIOS boot, serial to stdio
make run-uefi     # Run in QEMU with UEFI (OVMF) boot
make clean        # Remove build/ directory
```

- `make run` opens QEMU's graphical display; framebuffer output is the
  default when Limine supplies a supported GOP framebuffer.
- `make initrd` — build `build/voidos.initrd` (requires FASM for sample ELF).
- `make -C tools/compiler check` and `python3 tools/test_initrd.py` — host checks.


## Directory Structure

```
kernel/
├── arch/x86_64/       # Architecture-specific code
│   ├── entry.asm      # _start, Limine request markers, BSS zero, stack setup
│   ├── isr_stubs.asm  # ISR stub macros + isr_common + stub table (vectors 0–47, 255)
│   ├── syscall_entry.asm # SYSCALL stub: stack switch, isr_frame_t build, IRETQ return
│   ├── gdt.c          # GDT + TSS init, gdt_set_kernel_stack (TSS.RSP0)
│   └── idt.c          # IDT init + IRQ dispatch + exception handler (user faults kill proc)
├── boot/
│   └── boot.c         # Parses Limine responses into global g_boot struct
├── dev/
│   ├── serial.c       # COM1 UART driver + kprintf()
│   ├── serial_drv.c   # device-layer wrapper: registers "serial" DEV_CHAR
│   ├── device.c       # device registry + instance layer (Phase 11)
│   ├── pci.c          # PCI mechanism #1 config scan + BAR decode (Step 2)
│   ├── virtio_blk.c   # virtio-blk split virtqueue, /dev/vda (Step 2)
│   └── lapic.c        # LAPIC timer + PIC disable + calibration
├── include/
│   ├── arch/x86_64/   # Arch headers (gdt.h, idt.h)
│   ├── boot/
│   │   └── limine.h   # Vendored Limine v9.6.7 protocol header (DO NOT EDIT)
│   ├── dev/           # Device headers (serial.h, serial_drv.h, lapic.h, console.h)
│   ├── mm/            # Memory management headers (pmm.h, vmm.h, kheap.h, user_mem.h)
│   ├── fs/            # Namespace + BSD fd headers (ns.h, 9p.h, bsd_fd.h)
│   ├── proc/          # Process abstraction + credentials (process.h, cred.h)
│   ├── sched/         # Scheduler headers (sched.h)
│   ├── syscall/       # Syscall ABI + numbers + errno + name table (syscall.h)
│   └── void/          # Core kernel API:
│       ├── types.h    # Base types, port I/O macros, compiler hints
│       ├── boot.h     # Boot context struct (g_boot), module/mmap/fb info
│       ├── device.h   # Device registry + instance API (Phase 11)
│       ├── utsname.h  # One identity tuple: version numbers, sysname, release
│       └── kpanic.h   # Panic API, panic_regs_t snapshot struct
├── lib/
│   ├── kpanic.c       # kpanic() implementation (serial + fb output, font8x8)
│   └── font8x8.inc    # Embedded 8×8 bitmap font data for panic renderer
├── mm/
│   ├── pmm.c          # Physical Memory Manager (bitmap frame allocator)
│   ├── vmm.c          # Virtual Memory Manager (4-level paging, vmm_get_pte)
│   ├── kheap.c        # Kernel heap allocator (first-fit free-list)
│   └── user_mem.c     # User address-space: heap (brk) + anonymous mmap region
├── proc/
│   ├── process.c      # Process/address-space abstraction, lifecycle, user spawn
│   ├── cred.c         # uid/euid/gid/egid/umask (4.4BSD-Lite2 kern_prot.c rules)
│   └── user_test.asm  # Ring-3 test blobs (raw PIC machine code, no ELF yet)
├── sched/
│   └── sched.c        # Preemptive round-robin scheduler (kernel + user threads)
├── syscall/
│   ├── syscall.c      # MSR setup, user-pointer validation, syscall dispatcher
│   └── syscall_table.c # The ABI's single name table (unknown-syscall naming)
├── vfs/
│   ├── voidfs.c       # Kernel VFS: embedded readonly tree + fd-layer syscalls
│   ├── tmpfs.c        # Writable in-memory backend (/tmp, /var, /home)
│   └── befs.c         # BeFS (BFS1) on /dev/vda: B+tree dirs, datastreams, bitmap
├── fs/                # Phase 1/2: namespace + BSD fd semantics
│   ├── ns.c           # per-process bind/union mount table (9front bindmount/cmount port)
│   ├── 9p.c           # 9P2000 wire codec (plan9port convM2S/convS2M port)
│   ├── 9p_selftest.c  # [9P] codec round-trip self-test (runs before the scheduler)
│   └── bsd_fd.c       # dup/dup2/F_DUPFD/FD_CLOEXEC (4.4BSD-Lite2 kern_descrip.c port)
├── acpi/
│   └── acpi.c         # Phase 14 Track B: RSDP→RSDT/XSDT walk + table list (Lux tables.c port)
├── dev/
│   └── tty.c          # Phase 14 Track A: FD_TTY kernel line discipline (echo/backspace/EOF/ioctl)
├── main.c             # kernel_main(): orchestrates init sequence
└── linker.ld          # Higher-half linker script (KERNEL_VBASE=0xFFFFFFFF80000000)

system/  # freestanding Ring-3 programs/runtime; renamed from userland/
├── include/
│   ├── void.h              # libvoid syscall wrappers (write/read/open/close/lseek/cwd/fork/…)
│   └── libc/               # Phase 13 runtime: string/mem primitives + malloc
├── libc/
│   ├── mem.c               # memcpy/memmove/memset/strlen/strcmp/… (byte loops, -mno-sse)
│   ├── malloc.c            # boundary-tag allocator on brk(12)/mmap(9) ABI
│   ├── fmt.c               # Plan 9 fmt vocabulary: fmtprint/fmtvprint/fmtsprint
│   ├── fmtio.c             # fmtfdinit/fmtfdflush: fmt onto a file descriptor
│   └── utf.c               # Rune/UTF-8 encode+decode (Plan 9 utf.c vocabulary)
├── crt0.S                  # Minimal entry point: stack alignment + main() + exit
├── init/
│   └── main.c              # First init process: calls getpid/write/sched_yield/exit
├── init.ld                 # Linker script for init.elf (0x400000 base, page-aligned PT_LOAD)
├── user.ld                 # Linker script for Phase 4 test ELF (elf_test.elf)
├── user_packed.ld          # Linker script for .text+.rodata in same page (tests permission union)
├── elf_test.c              # Phase 5A test executable (Phase 4 compatibility)
├── ipc_test.c              # Phase 7 IPC test (11 checks)
├── forkexec_test.c         # Phase 8 fork/exec/lifecycle test (checks=0xFF)
├── vfs_test.c              # Phase 10 VFS test (20+ checks, [VFS] Done: 0 fail)
├── mm_test.c               # Phase 12 brk/sbrk/mmap/munmap + fork-heap test ([MM] Done: 0 fail)
├── malloc_test.c           # Phase 13 allocator regression ([MALLOC] Done: 0 fail)
├── tty_test.c              # Phase 14 Track A TTY test ([TTY] Done: 0 fail)
├── dynamic_test.c          # Phase 14 Track C: -shared PIE → [DYNAMIC] Done: 0 fail
├── ns_test.c               # Phase 1: bind/union namespace + fmt/utf ([ns] done: 0 fail)
├── unix_dna_test.c         # Phase 2: 28 checks over dup/dup2/fcntl/cred/utilities ([UDNA])
├── uname_test.c            # uname(2) ABI shape, identity values, EFAULT gates ([UNAME])
├── ld.so/                  # Phase 14 Track C: the userland dynamic linker
│   ├── rtld.c              # relocating linker: auxv→PT_DYNAMIC→relocs, returns AT_ENTRY
│   ├── rtld.h              # ELF64 dyn ABI subset (4 reloc types, auxv types)
│   ├── rtld_start.S        # entry stub: hands RSP to rtld_main, jmp *%rax to AT_ENTRY
│   ├── rtld.ld             # static ET_EXEC at 0x400000 (loadable with no linker)
│   └── interp.c            # .interp section: "/lib/ld-void.so" PT_INTERP marker
└── services/               # Phase 9 user-space services + their clients
    ├── calc.c              # first service (named endpoint, request→reply over IPC)
    ├── srv_test.c          # client with svc_lookup
    └── lifecycle_test.c    # register → discover → exit → registry-clean → lookup-fails

userland/  # Phase 2: ported V7/4.4BSD utilities + their vintage C library shims
├── cat.c                  # V7 usr/src/cmd/cat.c port (Caldera Ancient Unix)
├── wc.c                   # V7 wc.c port (-lwc, 7-bit printable word rule)
├── echo.c                 # V7 echo.c port (-n)
├── basename.c             # V7 basename.c port (dir + suffix strip)
├── head.c                 # 4.4BSD-Lite2 head.c port (-n NUM, obsolete -NUM)
├── include/{stdio.h,stdlib.h,string.h}
└── libc/{stdio.c,stdlib.c}    # FILE on an fd; unbuffered putc; fopen-family subset

LICENSES/
├── MIT.txt              # MIT text (dual-license option 1)
└── GPL-2.0.txt          # GPLv2 text (dual-license option 2)
LICENSE                  # dual grant + third-party carve-outs (SPDX: MIT OR GPL-2.0-only)

scripts/
└── limine.cfg         # Limine boot config (kernel path, module definitions)

tools/
├── compiler/          # deliberately tiny Lua-like subset → FASM ELF source
├── mkinitrd.py        # validated input ELF → newc CPIO initrd
├── mkbefs.py          # builds the BeFS test volume (superblock, inodes, B+tree)
├── bootlog.sh         # headless QEMU boot → build/boot.log (kills stale qemu first)
├── test_blk.py        # headless QEMU virtio-blk sector round-trip
└── test_befs.py       # two boots on one BeFS image, asserts persistence

limine/                # Vendored Limine v9.6.7 (git submodule, DO NOT MODIFY)
```

## Build Dependencies

- `gcc` (host, Ubuntu 11.4+) — used as freestanding cross-compiler
- `nasm` — for entry.asm assembly
- `ld` (GNU binutils) — linking
- `xorriso` — ISO creation
- `qemu-system-x86_64` — testing
- `limine/` directory must contain Limine v9.x binaries (BOOTX64.EFI, limine-bios-cd.bin, etc.)

## Current Implementation Status

**Phase 1 — Bootstrap (COMPLETE):**
- ✅ Makefile + linker.ld (higher-half)
- ✅ entry.asm (Limine handover, BSS zero, stack)
- ✅ boot.c (Limine response parsing → g_boot)
- ✅ GDT + TSS (Ring 0/3 code/data segments)
- ✅ Serial COM1 driver + kprintf()
- ✅ kpanic() skeleton (serial + framebuffer output)

**Phase 2 — Core MM + IDT (COMPLETE):**
- ✅ IDT + exception handlers (#DE, #UD, #DF, #GP, #PF — vectors 0–31)
- ✅ PMM (Physical Memory Manager) — bitmap frame allocator from mmap
- ✅ VMM (Virtual Memory Manager) — 4-level paging, map_page/unmap_page, virt_to_phys
- ✅ Kernel Heap Allocator (kmalloc/kfree) — first-fit free-list on top of VMM

**Phase 3 — Scheduling + Interrupts (COMPLETE):**
- ✅ LAPIC Timer — PIC disabled, LAPIC calibrated via PIT, 100 Hz periodic
- ✅ IRQ infrastructure — handlers for vectors 32–47, LAPIC EOI, spurious vector 255
- ✅ Scheduler — preemptive round-robin, kernel threads, context switch via isr_frame_t swap

**Phase 4 — Process + User Mode + Syscall (COMPLETE):**
- ✅ Process abstraction — per-process PML4, kernel upper half shared by reference
- ✅ PID allocation + process states (EMBRYO/READY/RUNNING/BLOCKED/ZOMBIE)
- ✅ Ring 3 execution — reordered GDT for SYSRET, TSS.RSP0 per thread, IRETQ entry
- ✅ Void-native `sys_void_info` syscall at 512 returns kernel version 1.0 and `VOID_ABI_VERSION=1`; Linux-compatible syscall numbers remain unchanged.
- ✅ Syscall ABI — SYSCALL/SYSRET MSRs, Linux-compatible numbers, IRETQ return path
- ✅ Syscalls: write(1), sched_yield(24), getpid(39), exit(60), wait4(61)
- ✅ User pointer validation — PRESENT+USER+WRITE checked per page, EFAULT on failure
- ✅ Process lifecycle — spawn_user, exit, wait/reap, parent-child, zombie reaping
- ✅ Ring 3 faults kill the process (SIGSEGV/SIGBUS status), never panic
- ✅ File descriptor abstraction — per-process fd table, fd 0/1/2 → console

**Phase 5A — ELF64 Loader (COMPLETE):**
- ✅ ELF64 validation (magic, machine, type, phdr bounds, file/virtual ranges, alignment congruence, W^X rejection, entry-point placement)
- ✅ PT_LOAD loading (page-by-page via HHDM, BSS zeroing, permission union on shared pages)
- ✅ Two-phase validation+loading (malformed binaries rejected before any mapping)
- ✅ process_spawn_elf() integration with existing scheduler/process lifecycle
- ✅ elf_selftest: 35+ negative tests (mutation-based validation of every check)

**Phase 5B — First Real Userland (COMPLETE):**
- ✅ libvoid: syscall wrappers (write/getpid/sched_yield/exit) matching Linux x86_64 ABI
- ✅ crt0.S: minimal entry point with stack alignment for main() entry
- ✅ init/main.c: first Ring 3 ELF process (test getpid/write/sched_yield/exit)
- ✅ init.elf embedded in kernel, spawned at boot via process_spawn_elf
- ✅ Verified Ring 3 execution, clean shutdown, parent reap
- ✅ All Phase 4 regression tests still passing

**Phase 6 — Next (NOT STARTED):**
- brk/mmap for user heap
- Dynamic linking, libc services

**Phase 6C-1 — Console Input (COMPLETE):**
- ✅ serial_getchar() non-blocking UART input (COM1 RBR polled)
- ✅ sys_read(0) syscall (SYS_read=0, Linux-compatible number)
- ✅ copy_to_user() helper — HHDM + page-table walk (mirror of copy_from_user)
- ✅ init.elf tests sys_read(0): non-blocking read with no data → returns 0
- ✅ All Phase 4/5 regression tests still passing

**Phase 7 — Void + Lux Merger: IPC Foundation (COMPLETE, first merger milestone):**
- ✅ Void-native IPC: endpoints, per-process handle table, 512-byte tagged messages
- ✅ Circular per-endpoint message queue (16 deep) in a global registry (1024 max)
- ✅ Syscalls 62–65: ipc_endpoint_create, ipc_send, ipc_recv, ipc_close — ASYNC/poll semantics
- ✅ No blocking yet; recv on empty queue returns 0 (poll). No VFS-backed /Devices/IPC nodes.
- ✅ All user pointers (data, tag_out, data_out) validated via user_range_ok + HHDM copy
- ✅ Endpoints die at process exit (not reap) via ipc_endpoint_unregister_by_owner — no dangling refs
- ✅ Handle table lazily allocated on first IPC syscall, freed at process_destroy
- ✅ userland/include/ipc.h wrappers use explicit R10 for arg3 (SYSCALL-clobbered RCX)
- ✅ userland/ipc_test.c: 11/11 tests pass in QEMU (loopback, FIFO, EBADF, EFAULT, poll, close, getpid/write regressions)
- ⚠️ Auth/security model not yet enforced (Lux's per-endpoint uid/gid check deferred — it needs a user model first)

**Phase 8 — fork() + execve() + Process Lifecycle (COMPLETE, second merger milestone):**
- ✅ SYS_fork (67, Void slot): `process_fork_current()` — eager private copy of every user page
- ✅ Eager copy, NOT copy-on-write — Void has no user-PF handler or frame refcounts, so shared pages would double-free on independent exit. Correctness first. (COW when uPF + refcounts land.)
- ✅ SYS_execve (59, Linux number): `process_execve_current()` — atomic scratch-space → live-space swap, PID preserved
- ✅ Exec image source is a kernel-resident embedded blob (no VFS): `elf_find_embedded()` resolves short names (init / elf_test / ipc_test / fork_test)
- ✅ Invalid ELF / unknown name → -ENOEXEC, bad pointer → -EFAULT, old image keeps running (validation+load happen before any live-space change)
- ✅ CR3 reloaded explicitly in exec (thread->cr3 alone leaves the CPU on freed tables when rescheduled alone)
- ✅ Orphans reparented on exit (to the exiting process's parent; chain terminates at immortal pid 0), so no zombie is unreachable
- ✅ pid-0 children reaped by the kernel idle loop — no boot-test PID-slot leak
- ✅ `process_destroy_user_space()` extracted, shared by destroy/exit/exec swap
- ✅ userland/forkexec_test.c: 8-bit-check suite — fork PIDs, address-space privacy, .data inheritance, wait4 reap, exec PID preservation, -ENOEXEC, -EFAULT — all pass (checks=0xFF)
- ✅ Full regression rerun in QEMU (×3): all 11 Phase 7 IPC tests, getpid/write/sys_read, address-space isolation, init.elf (status 42)

**Phase 9 — User-Space Service / IPC Router Architecture (COMPLETE, third merger milestone):**
- ✅ Kernel service registry: name → (owner_pid, endpoint_id), fixed array (SVC_MAX_SERVICES=64), `name[0]=='\0'` free marker; transport stays on the existing endpoint/handle IPC (registry holds addresses only)
- ✅ New syscalls: `ipc_connect` (66, Lux data-plane pattern), `svc_name_register` (68), `svc_name_unregister` (69), `svc_lookup` (70)
- ✅ `sr_register`/`sr_unregister` require an endpoint handle the *caller owns* with a *live* endpoint (`svc_check_endpoint`); a name can only ever name the registering process's endpoint
- ✅ `sr_lookup` mints the fresh handle — the one address-space-creation privilege; `ipc_connect` re-validates endpoint liveness so a minted handle never outlives the endpoint it names (the destroy/revoke race)
- ✅ Lifecycle cleanup on both ends of a service's life: `svc_cleanup_owner()` (process exit/destroy) and `svc_on_endpoint_close()` (owner `ipc_close`) — a dead service is never discoverable by name
- ✅ First user-space service: `calc` (sub/add/mul/div request→reply over IPC) + `srv_test` client + `lifecycle_test` (start→register→discover→request→reply→exit→registry-clean→lookup-fails)
- ✅ Wire protocol is flat byte arrays with explicit offsets (`calc_proto.h`) because `ipc_send` caps `data_len` at (512 − header)
- ✅ Security boundaries: no cross-memory paths, no forged handles (endpoint liveness re-checked at mint time), all user pointers HHDM-validated; kernel unit check → deterministic QEMU tests ×3 + full Phase 4–8 regression, all green
- 🐛 **Found and fixed a pre-existing kernel heap bug** (see design decision #17): `kmalloc`/`split_block` left the allocated block linked into the freelist → freelist cycles under churn → `coalesce()` livelock. Fix: unlink the winner before splitting (both paths); `split_block` deleted. ≥8 consecutive QEMU runs green post-fix.
- ⚠️ Lux classification: BRING (service==named endpoint, registry-as-directory, handle-mint as the single privilege), PORT (message framing), REFERENCE (per-endpoint uid/gid auth — deferred, needs a user model), SKIP (in-Lux "service context"/capability trees — overbuild)

**Phase 10 — Kernel VFS / File Layer (COMPLETE, fourth merger milestone):**
- ✅ Embedded readonly in-memory filesystem (`kernel/vfs/voidfs.c`): a vnode tree rooted at "/" (hello.txt / test.txt / etc/version.txt), heap-built once at boot, with full path resolution
- ✅ Syscalls 2/3/8/79/80/89/318: `open`, `close`, `lseek`, `getcwd`, `chdir`, `readdir`, `stat` (Linux x86_64 numbers). `read(0)`/`write(1)` now dispatch on fd type: FD_SERIAL (console) vs FD_VFS (embedded tree)
- ✅ fd table → open file → filesystem node → backend layering: per-process `fd_entry_t` (FD_VFS) holds a `vfs_file_t` (node + position + per-open id + refcount). VFS fds start at 3, below that the console
- ✅ Path/cwd resolution: absolute + relative (cwd-prefix, the Lux recipe), `.`, `..`, interior/double slashes, trailing-slash-is-ENOTDIR. `getcwd`/`chdir` normalize/rebuild the absolute path root-down
- ✅ Process integration: `cwd` field on `process_t` (inherited by fork, preserved by exec). `vfs_close_process_fds()` on exit/destroy so no file object leaks; fork deep-copies the fd table and bumps the shared `vfs_file_t` refcount
- ✅ User-pointer safety: every path/buffer validated via `user_range_ok`/`copy_{from,to}_user` (the same HHDM walk as IPC), returns -VE_* errno (ENOENT/EACCES/EISDIR/ENOTDIR/ENAMETOOLONG/EBADF…)
- ✅ `vfs_test`: 20+ deterministic checks in QEMU (open/read/EOF/lseek/ENOENT/EACCES/dir readdir/ENOTDIR/close/EBADF/cwd flow/relative+`..`/trailing-slash) — `[VFS test] Done: 0 fail(s)` ×3
- ✅ Full regression (IPC 11/11, fork/exec checks=0xFF, service registry, lifecycle, init status 42) all green ×3, no panics
- ⚠️ Design notes: the tree is readonly (no mounts/permissions/hardlinks by spec). The fd/VFS interface is deliberately shaped so the tree can later become a *user-space filesystem service* behind IPC — swap the backend, not the fd table or syscall surface
- 🐛 **Lux provenance finding**: Lux's kernel has **no** VFS — every file syscall (`file.c`) is a `requestServer()` IPC forward to a user-space server (lumen). There is no in-kernel vnode/backend/path-walker to port. So Void's vnode/tree/path-resolution is Void-native; what was *actually ported* from Lux is the fd-slot discipline (`io.c` openIO/closeIO), the cwd-prefix recipe (`cwd.c`), the per-open `FileDescriptor{position,refcount,id}` object shape (`file.c`), and the kernel-side cwd field. Lux is MIT; attribution is in `kernel/vfs/voidfs.c`'s header

**Phase 11 — Device Abstraction / Driver Boundary (COMPLETE, fifth milestone):**
- ✅ Minimal device layer (`kernel/dev/device.c`, `kernel/include/void/device.h`): a named device (`void_device_t`) with a small ops table `{open, close, read, write, ioctl}` held in a static registry (`DEV_MAX_DEVICES=32`). `dev_register/unregister/lookup` plus an instance layer — `dev_open()` mints a heap wrapper that pins a driver's per-open handle to the registry slot (birth-magic check), so a forged/stale handle is rejected `-VE_BADF`, and `dev_unregister` refuses while refs are open (`-VE_BUSY`) — the spec's "unregistering with active users handled safely."
- ✅ Serial integrated as the first driver (`kernel/dev/serial_drv.c`): wraps the register-level `serial.c` *unchanged* into the registry as the `"serial"` DEV_CHAR device; `sys_read(0)`/`sys_write(1)` now route through `dev_read`/`dev_write` on a single kernel-minted console instance. Console behavior is byte-identical — `kprintf`, serial/VGA output, `kout=serial`/`kout=vga` all unchanged (console.c and serial.c untouched).
- ✅ Ownership: the console is one shared terminal, so its instance is kernel-owned — opened once at `serial_drv_register()`, never closed, held out-of-band from any fd table. No process holds a device reference, so process exit can never leak one and fd 0/1/2 keep working across fork/exec.
- ✅ Device↔VFS boundary prep: `dev_probe()` walks the registry as the enumeration seam (a future `/dev` vnode backend calls this). No `/dev` tree, no VoidFS changes — per spec.
- ✅ IPC preparation: the device seam is shaped so a future driver can sit behind IPC — process→syscall→kernel device layer→driver is the same interface as process→IPC→device service→kernel device layer→driver. No IPC modified (no concrete integration problem surfaced).
- ✅ Regression: `dev_self_test()` runs at boot before the scheduler — the 8 specified `[DEV]` checks (register/lookup/open/close/invalid/duplicate/unregister/stale) plus three lifetime proofs (BUSY-on-active + still-usable, re-register mints a fresh open, the `"serial"` device is findable). 13/13 PASS ×3, full Phase 4–10 regression (IPC/VFS/forkexec/srv/lifecycle/init status 42) all green ×3, 0 panics / 0 page faults / 0 unknown syscalls.
- ⚠️ Lux classification (kernel device story): **no in-kernel driver table exists in Lux to port** — `kernel/irq.c` forwards IRQ notifications to *user-space* drivers over a socket (`serverSocket()` + `IRQCommand`), `platform.h` is a CPU HAL (ioperm/paging/context, not devices), and `modules.h` is userspace module loading over an initramfs (USTAR). So the named-table + open-refcount discipline in `device.c` is **Void-native**, shaped like Void's own IPC handle table (Phase 7). BRING — verification-by-liveness-before-every-access (the "no stale handle" discipline Void already uses); PORT — interplay between IRQ dispatch and device ownership (as the lapic/timer boundary when a timer driver exists); REFERENCE — per-driver I/O-port privilege handoff (`platformIoperm`) once a user-space driver model exists; SKIP — everything else (Lux's whole driver story is "everything is a server", which Void will *become*, not embed).

**Phase 11 — Next:**
- brk/mmap for user heap ✅ (→ Phase 12)
- Writable backend / real FS (or user-space VFS service behind IPC)
- Dynamic linking, libc services
- Signals (deferred per Phase 8 spec)
- Remaining driver candidates behind the seam: framebuffer/console as a DEV_FB device, keyboard as DEV_INPUT, and a user-space driver demo over IPC

**Phase 13 — Userland Memory Allocator & libc Runtime (COMPLETE, seventh milestone):**
- ✅ Minimal freestanding libc runtime (`userland/include/libc/` + `userland/libc/`): the 9 memory/string primitives (`memcpy memmove memset memcmp strlen strcpy strncpy strcmp strncmp`) as plain byte loops (`-mno-sse -mno-sse2`), then `malloc/calloc/realloc/free` on top of Phase 12's `brk(12)/sbrk` + `mmap(9)/munmap(11)` ABI
- ✅ Boundary-tag allocator: 16-byte-aligned `btag_t{size,flags}` header+footer per block; explicit free list (node in payload); first-fit split/reuse; neighbor coalescing on free via the PREV bit + footer mirror. `MIN_BLOCK=48` = header(16)+node(16)+footer(16) (32 was a node/footer-collision bug). Block tags: `B_ALLOC`/`B_PREV`/`B_MMAP`
- ✅ arena-via-init-latch: first allocation takes `sbrk(0)` as `a_start`/`a_end`; growth in page-aligned chunks by extending the top free block in place (or a fresh block above an allocated top). `malloc(0)` returns a real unique freeable block; `free(NULL)` is a no-op; double-free is a deterministic `memerr` + exit, not UB
- ✅ mmap-backed large allocations: `size ≥ MALLOC_MMAP_THRESHOLD (128 KiB)` → a private anonymous mapping (tagged `B_MMAP`), released whole by `free()`. Below-threshold allos share the brk arena, so one big allocation can never fragment it. `mmap_alloc` rounds to 4 KiB page granularity
- ✅ calloc overflow-safe via `__builtin_mul_overflow` (refuses rather than wraps); realloc grows allocate→copy→free (original preserved when allocation fails — the §16 check), shrinks by splitting the tail off the block in place; overflow-safe `size_to_need()` everywhere (`align16()` can wrap near `SIZE_MAX`, which made `realloc(huge)` take the shrink path — found by the suite)
- ✅ allocator state is process-local statics, so eager-copy fork and atomic-scratch exec need no special handling: fork copies the heap pages with the address space; exec's fresh .bss zeroes the allocator. `malloc_test` has an explicit fork-isolation check (child allocates, parent's selfcheck stays consistent) and an exec-clean-state path
- ✅ `malloc_selfcheck()` — walks the free list verifying size/alignment/in-arena/footer-mirror/no-adjacent-free invariants; returns 0 or a negative code; the suite calls it between phases and after the fork test and the 40-round stress
- ✅ `[MALLOC]` suite (`userland/malloc_test.c`, embedded + spawned at boot): 23 checks — basic sizes/alignment/writability, calloc zero+write+overflow, realloc grow/shrink/null + failure-preserves-original, free reuse, coalescing, mmap-threshold isolation + selfcheck, malloc(0)/free(NULL), fork heap isolation, stress → `[MALLOC test] Done: 0 fail(s)` ×3 from clean build
- ✅ Full regression 3× from clean build: DEV 0 FAIL / IPC / VFS / MM / MALLOC / forkexec `checks=0xFF` / srv / lifecycle / init status 42 all green, **0 panics / 0 faults / 0 unknown syscalls**
- ⚠️ **Test-harness determinism fix** (found while wiring the suite): the `Done:` marker in ipc/vfs/lifecycle/malloc tests was emitted as **three** `sys_write` calls, and other processes' bytes interleave into the shared COM1 stream between calls — tearing the exact line the boot regression greps for (observed `Done: 0\x0b@ fail(s)`). Each test now emits its marker as **one** write; lifecycle also replaced a hardcoded `len=16` on every `say()` with the true string length. The regression is now deterministic, not lucky
- ⚠️ Recorded in memory, not CLAUDE.md (Lux audit provenance): `userland/libc/malloc.c`, `mem.c`, `string.h`, `malloc.h` are **Void-native**, no Lux-derived code (see `[[phase-13-userland-allocator]]`)

**Phase 12 — User Memory: brk/sbrk + mmap/munmap (COMPLETE, sixth milestone):**
- ✅ Per-process heap state (`heap_start`/`brk_current`/`brk_perm` on `process_t`, set by `brk_init()` from the loaded image's top). Kernel break tracks the break; libvoid `sys_sbrk`/`sys_brk` implement the userspace cache + query.
- ✅ `brk(12)/sbrk` — grow maps zeroed user pages (NX kept from the image), shrink frees whole pages at/above the new break. `-ENOMEM` on frame exhaustion (break unchanged), `-EINVAL` below BSS, `sbrk(0)` is a pure read (a fixed libvoid bug — a query used to shrink the break to a stale cache).
- ✅ Anonymous `mmap(9)/munmap(11)` — MAP_PRIVATE|MAP_ANONYMOUS only, PROT_WRITE/READ/EXEC (PROT_NONE refused: x86 PTE can't express read-disabled). Top-down reservation below the stack floor via `um_mmap_reserve()` (page tables are the source of truth for free ranges). Eager page allocation — Void has no user-PF handler. Rejects: length 0, absurd/gigantic length, fixed-map at unaligned, overlapping a mapped page, overlapping the stack, or any junk flags/fd/offset.
- ✅ `kernel/mm/user_mem.c` + `kernel/include/mm/user_mem.h` — heap grow/shrink, `um_range_clear()` (overlap probe), `um_mmap_reserve()` (top-down carve), `um_release_from()` (munmap+brk-shrink share one release path, capped below the stack).
- ✅ fork/exec/exit integration — fork copies `heap_start`/`brk_current`/`brk_perm` to the child (and the eager page copy already duplicates every heap+mmap page via `umap[]`); exec rebuilds them from the new image in the scratch space; exit frees heap+mmap pages through the existing destroy path (they're ordinary `umap[]` pages). `process_t.umap[]` widened 64→256 to hold the new pages.
- ✅ `syscall` ABI uses Linux x86_64 numbers (brk=12, mmap=9, munmap=11); argument order matches Linux (mmap: addr/length/prot/flags via R10). All user pointers validated through the standard `copy_*`/user-range machinery.
- ✅ Page-fault interplay is minimal by design: eager allocation means a valid mapping never #PFs. The one coupling to faulting is that a user #PF (e.g. bad pointer) kills the process — unchanged from before.
- ✅ NX fix en route: the ELF loader's `elf_init()` was never called at boot, so pages were always marked executable. Now called (in `kernel_main` after `kheap_init`); user pages (heap/mmap) are NX when EFER.NXE is available.
- ✅ Dynamic-linking prep: `exec_from_user`/spawn preserve a chunk-granular address layout; no barrier to a future ET_DYN loader, but a real linker is not done (out of scope).
- ✅ `[MM]` regression (userland/mm_test.c, embedded + spawned at boot): 20+ deterministic checks — sbrk init/grow/shrink/below, brk set/query/stable, mmap base/zero/write/second/isoleak, munmap ok/again/never, EINVAL rejections, fork-heap inheritance + isolation (eager copy), wait4-poll reap. `[MM test] Done: 0 fail(s)` ×3. Full Phase 4–11 regression (IPC/VFS/forkexec/srv/lifecycle/init 42) green ×3, 0 panics/0 faults/0 unknown syscalls.
- ⚠️ Remaining (NOT started): user-VFS "writable backend"; shared libraries / dynamic linking; a user-PF handler + COW (fork is still eager copy); signals. mmap is anonymous-only (no file-backed mapping yet; the VFS tree is readonly so file-backed would be dead code).

**Phase 14 — Terminal, ACPI, and dynamic linking (COMPLETE, three-track milestone):**
- ✅ Track A — TTY subsystem (`kernel/dev/tty.c`, `kernel/include/dev/tty.h`): fd 0/1/2 now route to `FD_TTY`, dispatched by `sys_read`/`sys_write` to a kernel line discipline — canonical input staging (`tty_line[256]`: printable+echo, DEL/backspace pops+erases, CR/LF completes a line, Ctrl-D flushes, Ctrl-C literal, 128-drain cap), `tty_read` = non-blocking poll of the staged line (no safe sleep/wakeup yet, so blocking reads stay deferred), `tty_ioctl` echo on/off via `SYS_ioctl=16`, `tty_write` splices to the `"serial"` device instance (`dev_write`) — register-level serial/console untouched. `tty_selftest()` (11 synthetic-byte checks) + `userland/tty_test.c` (7 checks) both green.
- ✅ Track B — ACPI (`kernel/acpi/acpi.c`, `kernel/include/void/acpi.h`): RSDP→RSDT/XSDT table walk + find-by-signature + version detection, "no RSDP → cleanly disabled". Physical access goes through a byte-safe private kernel window (`ACPI_MAP_WIN`) because Limine's HHDM maps only memory-map entries — the low-ROM RSDP page #PF'd on a direct HHDM read. Lux `tables.c` (MIT) ported for table-list/shape (BRING), with checksum validation and bound-checked walks ADDED (Lux skips them). `[ACPI]` selftest green, no #PF/panic.
- ✅ Track C — dynamic ELF linking (`kernel/elf/elf.c`, `userland/ld.so/`, `userland/dynamic_test.c`): ET_DYN/PIE at a deterministic base `ELF_DYN_BASE=0x40000000` (1 GiB, no ASLR), ET_EXEC unchanged, `elf_validate` accepts both, PT_INTERP/PT_DYNAMIC parsed. When a PIE has PT_INTERP, `elf_load_interp()` loads the embedded `ld-void.so` rtld (a statically-linked ET_EXEC at 0x400000) into the same address space — segments only, so the auxv already seeded for the *main* binary survives — and hands it the entry. The rtld relocates the main image in place (RELATIVE/GLOB_DAT/JUMP_SLOT/R_X86_64_64, the four types a single-image `-shared` PIE emits) against its own dynsym, then jumps to AT_ENTRY. Initial stack is a full System V frame: `[argc][argv][NULL][envp][NULL][auxv…][AT_NULL]` with AT_PHDR/PHENT/PHNUM/PAGESZ/BASE/ENTRY. libc (`mem`/`malloc`) builds both static (`-fno-pic`) and dynamic (`-fPIC`) twins; `dynamic_test` is a `-shared` PIE exercising all four reloc types + a libc call (strlen) needing dynamic resolution. `[DYNAMIC] Done: 0 fail` ×3.
- ✅ **Full Phase 14 regression ×3 from clean build**: DEV (13/13 PASS since Phase 11) / TTY / ACPI / IPC / VFS / MM / MALLOC / forkexec `checks=0xFF` / srv / lifecycle / `[DYNAMIC] Done: 0 fail` / init status 42 — all green, **0 panics / 0 faults / 0 unknown syscalls** on every run. Logs byte-identical across the 3 runs (deterministic).

**Phase 15 — Early GOP, Manifest-driven PID 1, POSIX Signals & Special VFS (COMPLETE):**
- ✅ Early GOP persistent backbuffer: activated immediately after `kheap_init()` in `kernel_main` before `gop_selftest()`, ensuring early boot logs and user-mode drawing share a persistent backbuffer with zero flicker; verified via `make check-fb`.
- ✅ Special VFS nodes under `/dev` (`null`, `zero`, `tty`, `kbd`, `fb0`), `/proc` (`meminfo`, `uptime`, `cmdline`, `cpuinfo`, `1/status`), and `/sys` (`power/state`).
- ✅ Manifest-driven PID 1 supervisor (`system/init/main.c`): removed hardcoded kernel spawns from `kernel/main.c`. Init parses `/etc/boot.conf` (production) or `/etc/test.conf` (`test=1` in `/proc/cmdline`), orchestrating `service`, `oneshot`, and supervised `respawn` (simshell) tasks.
- ✅ POSIX-style signals & exceptions: syscalls `kill` (520), `sigaction` (521), `sigprocmask` (522), `sigreturn` (523); Ring 3 exception-to-signal translation (`#UD` -> `SIGILL`, `#DE` -> `SIGFPE`, `#BP`/`#DB` -> `SIGTRAP`, `#PF`/`#GP` -> `SIGSEGV`); uncaught fault exits with status `128 + sig`; regression verified with `sig_test`.
- ✅ Signal-aware power management: on shutdown/reboot requests, the supervisor broadcasts `SIGTERM`, yields/reaps during a grace window, escalates to `SIGKILL`, and triggers ACPI poweroff or reset; verified via `tools/test_power.py`.

**Milestone A — Wait Queues, Interruptible Sleep, Blocking TTY/IPC & nanosleep (COMPLETE):**
- ✅ Wait Queue Primitive (`kernel/include/sched/sched.h`, `kernel/sched/sched.c`): `wait_queue_t`, `wq_init`, `wq_sleep`, `wq_sleep_timeout`, `wq_wake_one`, `wq_wake_all`, `wq_remove`, integrated with `THREAD_BLOCKED`/`PROC_BLOCKED`, timeout tracking via `wake_tick` checked on timer IRQ (`sched_check_timeouts`), and unmasked signal wakeups returning `-VE_INTR`.
- ✅ sys_nanosleep (`SYS_nanosleep=35`): Linux x86_64 compatible `nanosleep(const struct timespec *req, struct timespec *rem)`, converting nanoseconds to 100 Hz timer ticks, handling parameter validation (`-VE_INVAL`, `-VE_FAULT`), and populating `rem` on signal interruption (`-VE_INTR`).
- ✅ Blocking TTY (`kernel/dev/tty.c`, `kernel/include/dev/tty.h`): canonical line discipline integrated with `tty_wq`, waking readers upon newline completion or EOF; non-blocking poll semantics preserved when `O_NONBLOCK` (`0x800`) is passed or configured via `SYS_fcntl=72` (`F_GETFL=3`, `F_SETFL=4`); timer-driven input pumping decoupled to run `tty_poll` only when readers wait (`tty_has_waiters`), preventing echo-during-write races in shells.
- ✅ Blocking IPC (`kernel/ipc/ipc.c`, `kernel/include/ipc/`): endpoints integrated with wait queues; `sys_ipc_send` wakes waiting receivers via `wq_wake_one`; endpoint teardown wakes all waiters with `IPC_ENDPOINT_CLOSED`; non-blocking poll semantics preserved via `IPC_NOWAIT=0x01` (`ipc_recv_flags`); standard daemons (`calc.elf`, `rhgdrv.dv`) now block cleanly on requests instead of busy-yielding.
- ✅ Regression Suite (`system/wq_test.c`): added to `/etc/test.conf` and verified in QEMU: zero-sleep, error validation, 50ms sleep, signal-interrupted sleep (`-EINTR` + remaining time check), cross-process blocking IPC wakeup, and TTY `O_NONBLOCK` + `fcntl` manipulation. All checks PASS with 0 failures across QEMU `make check-fb`, `tools/test_simshell.py`, and `tools/test_power.py`.

**Milestone B — Copy-On-Write (COW) Fork, PMM Refcounting & Write #PF Handling (COMPLETE):**
- ✅ PMM Frame Refcounting (`kernel/mm/pmm.c`, `kernel/include/mm/pmm.h`): `frame_refcount` array dynamically sized and reserved in usable memory alongside the frame bitmap; `pmm_alloc_frame` sets refcount to 1; `pmm_retain_frame` increments refcount; `pmm_free_frame` decrements and only frees to bitmap on reaching <= 1; `pmm_get_ref` queries reference count.
- ✅ VMM COW Primitives (`kernel/mm/vmm.c`, `kernel/include/mm/vmm.h`): architecture-standard software PTE bit `VMM_COW` (`1ULL << 9`); `vmm_get_pte_ptr` retrieves direct pointer to leaf PTE; `vmm_handle_cow(proc, fault_va)` breaks COW by duplicating frame when `ref > 1` (updating leaf PTE, `p->umap`, and flushing TLB via `invlpg`) or promoting to writable in-place when `ref == 1`.
- ✅ Copy-On-Write `fork()` (`kernel/proc/process.c`): replaced eager 4 KiB per-page duplication with zero-cost COW mapping. Parent marks writable PTEs as read-only + `VMM_COW` and flushes CR3; child inherits the same physical frames marked `VMM_COW`; `pmm_retain_frame` increments frame refcount. Fork memory overhead dropped from tens of pages to purely child page-table and stack structures.
- ✅ Write `#PF` Handling (`kernel/arch/x86_64/idt.c`, `kernel/syscall/syscall.c`): CPU vector 14 writes into COW pages transparently trapped in IDT and resolved via `vmm_handle_cow` without process disruption; `user_range_ok` in syscall subsystem checks for write intent into COW user buffers and proactively breaks COW before `copy_to_user`.
- ✅ Regression Suite (`system/cow_test.c`): added to `/etc/test.conf` and verified in QEMU: zero-cost fork memory sharing (32 pages shared with 0 frame duplicates), on-demand write fault breaking, parent-child memory isolation, multi-ref COW sharing across 2+ children, in-place promotion upon sibling exit, and syscall `sys_read` (`copy_to_user`) into COW pages. Verified clean PASS across `make check-fb`, `tools/test_simshell.py`, and `tools/test_power.py`.

**Milestone C — File-backed mmap, Shared /lib/libc.so & Multi-DSO Dynamic Linker (COMPLETE):**
- ✅ File-backed mmap & MAP_FIXED (`kernel/syscall/syscall.c`, `kernel/include/void/voidfs.h`, `kernel/vfs/voidfs.c`, `system/include/void.h`): `vfs_get_file_info` exposes regular file payload and size from VFS descriptors; `sys_mmap` supports `MAP_PRIVATE`, `MAP_SHARED`, and `MAP_FIXED` (`0x10`); copies file data into allocated pages; verifies offset alignment and bounds; forbids shared writable mappings on read-only filesystem (-VE_ACCES); `MAP_FIXED` safely replaces existing address ranges. Mounted `/lib` alias in `voidfs_mount_initrd` for standard library paths.
- ✅ Shared libc.so (`Makefile`, `system/libc/`): built position-independent `/lib/libc.so` with `-shared -soname libc.so --hash-style=sysv` from `mem-pic.o` and `malloc-pic.o`; packaged in production and test initrd archives.
- ✅ Multi-DSO Dynamic Linker (`system/ld.so/rtld.c`, `system/ld.so/rtld.h`): userland dynamic linker (`ld-void.so`) extended with inline file syscalls (`open`, `read`, `lseek`, `mmap`, `close`); loads `DT_NEEDED` shared objects dynamically into user memory at 0x50000000+ via file-backed `sys_mmap`; parses `DT_HASH` for symbol table bounds; relocates DSO internals; resolves cross-DSO imports (`R_X86_64_JUMP_SLOT`, `R_X86_64_GLOB_DAT`, `R_X86_64_64`) across all loaded libraries.
- ✅ Regression Suites (`system/mmap_test.c`, `system/multidso_test.c`): verified file-backed mmap read/private write isolation, MAP_SHARED permissions, MAP_FIXED rebinding, and parameter validation in `mmap_test`; verified cross-DSO PLT calls (`malloc`, `free`, `memset`, `strcmp`), function pointers, and external symbol resolution in `multidso_test`. Verified clean PASS across `make check-fb`, `tools/test_simshell.py`, `tools/test_power.py`, and `make test-rtc`.

**Milestone D — PCI enumeration, virtio-blk & BeFS (COMPLETE):**
- ✅ PCI bus scan (`kernel/dev/pci.c`): mechanism #1 config reads across bus 0, header-type walk for multi-function devices, BAR decode (I/O + 32-bit MMIO), class/subclass/vendor/device logging as `[PCI] bb:ss.f vvvv:dddd class cc:sc`. Legacy PCI config ports only, no ECAM/MMCONFIG (`ponytail: bus 0 only — extend to a recursive bus walk when a bridge appears`).
- ✅ virtio-blk (`kernel/dev/virtio_blk.c`): split virtqueue with descriptors, avail and used rings in one contiguous low-DMA allocation; supports both the transitional 1af4:1001 I/O-port path and the modern 1af4:1042 capability path. The 0.9.5 legacy used ring must be 4 KiB aligned (a 16-byte alignment silently hangs the device). Request headers also live in DMA, not BSS — a descriptor pointing at a BSS address hands the device a physical address that never existed.
- ✅ `/dev/vda` (read/write/flush) registered through the device layer and exposed as a VFS block node; boot self-test does a write/flush/read/restore sector round trip.
- ✅ BeFS (BFS1) read-write mount at `/mnt/befs` (`kernel/vfs/befs.c`, ~1.6k lines): superblock validation at byte 512 (magic1/2/3, block size, byte order), inode allocation and freeing, datastream direct plus indirect block runs with allocation/release/shrink, B+tree directory nodes (parse/build/split, lower-bound search, cumulative key lengths, 7-byte key alignment), block bitmap allocate/free with free-block accounting, `create`/`mkdir`/`unlink`/`rmdir`/`rename`/`truncate`/`read`/`write`/`sync`, and BeFS `small_data` extended attributes (get/set/list/remove).
- ✅ `tools/mkbefs.py` builds a 16 MiB BFS1 volume from scratch (boot block + superblock, bitmap, root dir inode + B+tree, indices inode + B+tree) and self-validates with `--check`.
- ✅ Directory mutations are linear in the entry count, not quadratic: `dentry_load` descends once to the leftmost leaf and then follows the `right` links, instead of calling `tree_read(i)` per entry (which re-descends from the root every time). The old shape made a 40-entry `unlink` loop issue ~10^5 sector reads - on TCG it looked like a hang rather than a slowdown, and the boot suite never reached the shell.
- ✅ `make test-befs` boots the ISO twice against one disk image and requires the self-test to pass both times with the persistence counter advancing: filesystem state genuinely reaches the virtio-blk medium.
- ✅ `make run`/`run-uefi` attach the BeFS volume, and `system/fs_test.c` exercises BeFS through the *syscall* layer (create/write/read/sync/unlink/noent plus a cross-mount read of the kernel's counter file).
- ✅ Regression fix found while wiring the above: my Step 2 change made `voidfs_open` claim every node and return NULL for anything but `/dev/vda`, so all voidfs opens failed with `-VE_IO` and PID 1 could no longer read `/etc/boot.conf` (init silently fell back to defaults, so *no* userland regression suite ran). Block I/O now lives in `voidfs_read`/`voidfs_write` and every other node opens normally.
- ✅ `/proc/sysrq` + `/proc/sysrq-trigger` (writable special nodes): `c` (controlled kpanic with full `panic_regs_t` snapshot + RBP-chain stack walk), `s` (`vfs_sync_all()`), `b` (reboot), `o` (ACPI poweroff), `m` (PMM/heap stats), `t` (process snapshot dump). Unknown commands return `-EINVAL`; whitespace is skipped; writes >64 bytes are rejected. Opening a special node write-mode is permitted on the read-only root mount — the node authorises via `ops->write`.
- ✅ `kpanic()` hardening: parks other cores via an INIT-IPI broadcast (`lapic_halt_others()`) before dumping, renders the register dump + backtrace to COM1 and the GOP framebuffer (red background, immediate dirty-rect flush), then `cli; hlt`.
- ✅ GS-base contract fixed (SMP groundwork): `cpu_local_set` now loads `IA32_KERNEL_GS_BASE` with `&cpu_local_t` and `IA32_GS_BASE` with the user value (0). `swapgs` decisions in the syscall/ISR stubs are tracked in `g_gs_is_kernel` rather than inferred from the IRET frame's CS — a context switch inside an interrupt handler can replace the return frame, and a frame-CS test alone left `KGS=0`, faulting every Ring-3 syscall after the first preemption.
- ✅ `/dev/tty` non-blocking read: `special_read` routes the TTY directly to `tty_read` with the fd's `O_NONBLOCK` flag (the flags-less `ops->read` signature cannot carry it); the voidfs `SPECIAL` macro mirrors the special id into `node->flags` so the core can identify the node.
- ✅ `tools/test_sysrq.py`: two-phase QEMU regression — phase 1 boots the suite and requires the `[SYSRQ]` verdict plus observable `m`/`t`/`s` dump lines; phase 2 boots again and the `sysrq_crash.elf` oneshot writes `c`, requiring the panic banner, SysRq message, a 16-digit RIP and the stack trace on COM1.

**DNA track Phase 1 — Plan 9 namespace: bind, union mounts, 9P2000, libfmt/libutf (COMPLETE):**
*(Separate numbering from the bootstrap/feature phases above: this is the "Unix DNA" track, Phase 1 of 2.)*
- ✅ Per-process mount table (`kernel/fs/ns.c`, `kernel/include/fs/ns.h`): `ns_bind(ns, from, to, flags)` adds one union member; `flags & 3` is `MREPL`/`MBEFORE`/`MAFTER` and `NS_MCREATE` is the create bit, anything outside `NS_MMASK` is `-VE_INVAL`. Ported from 9front `sysfile.c` `bindmount()` and `chan.c` `cmount()` — the `Mhead`/`Mount` chain becomes a table keyed by the *path* of the mount point, so resolution substitutes at the mount point and table order **is** union order. `ponytail:` path-keyed rather than inode-keyed; upgrade when the VFS exposes node identity.
- ✅ **bind argument order is `bind(new, old, flags)`** (Plan 9 convention: new is mounted onto old). The internal table records `from` = mount point, `to` = mounted object, which is the reverse of the call order — do not "fix" this, and do not reorder the syscall args to match the table.
- ✅ `kernel/fs/9p.c` + `kernel/include/fs/9p.h`: 9P2000 wire codec (little-endian on the wire regardless of host, 16-bit counted strings, self-describing message size) ported from plan9port `conv{S2M,M2S,D2M,M2D}.c` / `fcall.h`. 9P2000 only: no `.u` extension fields, no `Topenfd`. Decode aliases strings into the caller's buffer exactly as `convM2S` does, so the buffer must outlive the `Fcall`.
- ✅ Self-tests run before the scheduler: `[9P] selftest: 0 fail(s)` and `[NS] selftest: 0 fail(s)`.
- ✅ `system/libc/fmt.c` / `fmtio.c` / `utf.c` (Plan 9 fmt vocabulary, Rune-based UTF-8) and `system/ns_test.c` (`[ns] done: 0 fail(s)`) drive the whole thing from Ring 3.

**DNA track Phase 2 — Unix DNA: BSD fd semantics, credentials, V7/4.4BSD utilities (COMPLETE):**
- ✅ `kernel/fs/bsd_fd.c` (`bsd_dup`, `bsd_dup2`, `bsd_fddup`, `bsd_fd_getfd`/`setfd`, `bsd_fd_close_on_exec`) anchors to 4.4BSD-Lite2 `kern_descrip.c:87/120/310/495/186`. `dup`/`dup2`/`F_DUPFD` share the open file through `bsd_finishdup`, so the **file offset is shared, not copied**. `fd_entry_t.fdflags` holds per-slot `FD_CLOEXEC`, and `bsd_finishdup` clears it on the new slot, exactly as BSD's `fdexecve`/`finishdup` do.
- ✅ `kernel/proc/cred.c` (`cred_init`, `cred_copy`, `sys_setuid`, `sys_setgid`, `sys_umask`): per-process `ruid/euid/rgid/egid/umask` on `process_t`, copied on fork. `setuid`/`setgid` follow the BSD `kern_prot.c` rule — root may drop to any id, non-root may not raise back to 0.
- ✅ Syscall numbers are Linux-compatible: `dup 32`, `dup2 33`, `fcntl 72`, `getuid 102`, `geteuid 107`, `getgid 104`, `getegid 108`, `setuid 105`, `setgid 106`, `umask 95`. `fcntl` covers `F_DUPFD`/`F_GETFD`/`F_SETFD`/`F_GETFL`/`F_SETFL`; `FD_CLOEXEC` is 1 and `F_SETFD` stores only bit 0.
- ✅ Five utilities ported from the real sources, each with its provenance header: `userland/{cat,wc,echo,basename}.c` (V7, `' ' < c < 0177` printable rule kept verbatim) and `userland/head.c` (4.4BSD, `-n NUM` plus the obsolete `-NUM` form). V7 `cat`'s `st_dev`/`st_ino` self-clobber guard is dropped: VoidOS has no `fstat` yet.
- ✅ Vintage-shaped stdio/stdlib shims (`userland/include/stdio.h`, `userland/libc/stdio.c`, `userland/include/stdlib.h`, `userland/libc/stdlib.c`): a `FILE` holding an fd plus a read buffer, `getc`/`putc`/`fgets`/`fputs`/`ungetc`/`printf`/`fprintf`/`vfprintf` on `vsnprint`, and a full-contract `strtol` (auto base, `*end`). **Output is deliberately unbuffered** — each `putc` is one `sys_write` — because the regression compares exact byte streams and interleaving with other processes matters more than syscall count. `ponytail:` add an output buffer when a shared console discipline exists.
- ✅ Two loader bugs surfaced while wiring argv and are fixed in `kernel/elf/elf.c`: `execve` captured argv from the *new* space after the cr3 swap (so every program saw `argc == 0`), and the stack laid strings below `rsp` where `main` immediately clobbered them. Both are design decisions #24/#25.
- ✅ `system/unix_dna_test.c` (28 assertions, `[UDNA] done: 0 fail(s)`): the CLOEXEC sweep is observed by re-executing the test image in `cloexec-probe` mode (the only way to see a descriptor table from inside a fresh image), and each utility is driven through fork + `dup2(stdout)` + `execve` + `wait4` with its stdout redirected into a tmpfs file, so the assertion is on the exact byte stream.

## Key Design Decisions

1. **Single source of truth for boot info**: Only `boot.c` includes `<boot/limine.h>`. All other kernel code reads from the `g_boot` singleton defined in `<void/boot.h>`. This isolates the Limine protocol as an implementation detail.

2. **Static buffers in boot.c**: Since kmalloc doesn't exist yet during early boot, memory map entries and module info are stored in fixed-size static arrays (`STATIC_MMAP_MAX=256`, `STATIC_MOD_MAX=32`). These will be replaced with dynamic allocations once the heap allocator is online.

3. **No stdlib dependency**: All code uses `<void/types.h>` for base types, inline asm for I/O, and `__builtin_va_*` for variadic functions. No `<stdio.h>`, `<stdlib.h>`, or any host OS headers.

4. **kprintf over serial_puts**: Early debug output goes exclusively to COM1 (QEMU maps `-serial stdio`). Framebuffer text rendering exists only in kpanic() for fatal error display.

5. **GDT segment selector values**: KC=0x08, KD=0x10, **UD=0x18, UC=0x20**, TSS=0x28. User Data deliberately precedes User Code: SYSRET derives CS from `IA32_STAR[63:48]+16` and SS from `+8`, so with `STAR[63:48]=0x13` we get CS=0x23 and SS=0x1B. Swapping the two entries silently breaks SYSRET.

6. **Kernel half shared by reference**: `process_alloc()` copies PML4 entries 256–511 from the kernel PML4 into every new address space. Because the entries are copied (not the tables they point to), later kernel-side mappings appear in every process without a fixup pass. The lower half starts empty, so user memory is private. This is also why a syscall or interrupt taken in Ring 3 can run kernel code without switching CR3.

7. **One return path for interrupts and syscalls**: `syscall_entry` builds an `isr_frame_t` byte-identical to the one `isr_common` builds, and returns via `IRETQ` rather than `SYSRET`. Both paths end in `mov rsp, rax; ...; iretq`, so the scheduler can switch threads from inside a syscall the same way it does from a timer interrupt — no separate "preempted in a syscall" case.

8. **User pointers are validated, not trusted**: `copy_from_user()` walks the *calling process's* page tables via `vmm_get_pte()` and requires PRESENT+USER (plus WRITE when writing) on every page in the range, then copies through the HHDM rather than the user VA. A bad pointer returns `-EFAULT`; it can never fault in Ring 0 or read kernel memory on the caller's behalf.

9. **Ring 3 faults kill the process, Ring 0 faults panic**: `isr_dispatch` branches on `CS & 3`. A user fault prints diagnostics and calls `process_exit_current()` with a POSIX-shaped status (SIGSEGV=11 for #PF, SIGBUS=7 for #GP). Only kernel-mode faults are treated as unrecoverable.

10. **Syscall numbers match Linux x86_64**: `read=0`, `write=1`, `sched_yield=24`, `getpid=39`, `execve=59`, `exit=60`, `wait4=61`, then **62–65 are Void-native IPC** (`ipc_endpoint_create`, `ipc_send`, `ipc_recv`, `ipc_close`), and **67 is Void-native `fork`** (no Linux index). arg3 is passed in R10 (not RCX, which SYSCALL clobbers). This is ABI *number* compatibility to keep a future libc port shim-free — it is not a POSIX compliance claim.

11. **IPC uses endpoints + handles, not VFS nodes**: Endpoints are kernel-side, per-process message queues registered in a global table keyed by `(owner_pid, endpoint_id)`. Processes reference them through a per-process handle table (like FD table, capped at 64 handles). Messages are fixed 512-byte structs with inline data + tag. Async/polling for MVP — a real `sys_recv` block is deferred until there are wait queues. This keeps IPC self-contained and free of the not-yet-existing VFS.

12. **Lux security model deferred, not dropped**: Lux's IPC enforces per-endpoint permissions (read/write UID checks). Void has no user concept yet (single root/ring-3), so the check would always pass — carrying it would be dead code. The endpoint/handle architecture leaves a clean seam to add a `uid` to the endpoint and gate at `ipc_send`/`ipc_recv` when user IDs land.

13. **fork uses eager page copy, not COW**: `process_fork_current()` allocates a fresh frame for every umap[] entry the parent has mapped and copies it — nothing is shared at the page level, and the child honours the same WRITE/NX flags by re-reading the parent's PTE. **Why not COW**: Void has no on-demand user page-fault handler (a Ring-3 #PF kills the process) and no per-frame refcounting, so a COW mapping would be owned by two processes that both free it on exit — a double-free. Correct eager copy first; COW is marked as the upgrade path and is safe once a user-PF path and frame refcounts exist. Cost is up to ~64 pages copied per fork, an acceptable trade for a microkernel with few, short-lived processes.

14. **exec is an atomic swap into a scratch address space**: `process_execve_current()` validates the ELF and loads it into a *fresh* PML4 (sharing the kernel upper half) before touching the live one. Only after the scratch is fully built does it: free the old user pages + lower-half tables, install the new CR3, and **explicitly reload the CPU CR3** — updating `thread->cr3` alone is a bug because the scheduler only reloads CR3 when switching to a *different* address space, so a rescheduled exec'd thread would run on freed tables. Any failure before the swap leaves the old image intact and returns -errno. PID, fd table, and IPC handle table all survive.

15. **exec resolves names to embedded blobs (no VFS yet)**: every runnable executable is a fixed short name (`init`, `elf_test`, `ipc_test`, `fork_test`) held in the kernel's `.rodata` via `elf_blobs.asm`. `elf_find_embedded()` maps a validated user pathname to its (base,size). When the VFS lands, execve walks the filesystem here instead and the lookup disappears.

16. **Fork children inherit a copy of the IPC handle table**: `process_fork_current()` deep-copies the child's handle-table *entries* (they name `(target_pid, endpoint_id)`), so the child references the same endpoints the parent does. Endpoints themselves are never duplicated and stay single-owner by pid — `ipc_endpoint_unregister_by_owner()` frees only the endpoints a given pid owns, so when parent and child exit independently nothing is double-freed. No reference counting is introduced (the spec explicitly forbade "incorrect refcounting").

17. **Services are named IPC endpoints; the registry is a directory, not a second IPC** (`kernel/svc/svc.c`): A "service" has exactly one meaning in Void — a process that registered a name for one of its own endpoints. The kernel registry maps name → `(owner_pid, endpoint_id)` in a fixed array (`SVC_MAX_SERVICES=64`, free slot marked `name[0]=='\0'`). Transport stays entirely on the Phase 7 endpoint/handle data plane; the registry holds *addresses only*. `sr_register`/`sr_unregister` (68/69) only accept an endpoint handle the caller owns with a live endpoint in the IPC registry (`svc_check_endpoint`), so a name can only ever name the registering process's endpoint. `sr_lookup` (70) returns a fresh handle — it is the **single** privilege that creates a handle to another process's endpoint, granted only for the exact `(owner_pid, endpoint_id)` a server registered. `ipc_connect` (66, the Lux data-plane pattern) is the same mint operation from a raw pid+endpoint-id and re-validates endpoint liveness in the IPC registry at call time, so a minted handle can never outlive the endpoint it names (the destroy/revoke race). Lifecycle cleanup is total on both ends of a service's life: `svc_cleanup_owner()` on process exit/destroy, `svc_on_endpoint_close()` on owner `ipc_close` — a dead service is never discoverable. Errors are `SVC_E_*`, already-negative, returned verbatim. Security boundaries: no cross-memory paths (all user pointers HHDM-validated), no forged handles (liveness re-checked at mint time), and the handle-mint is the only new privilege — there is deliberately no per-service capability system (a server that registered is already serving; another server doing the same is the model). **Why so minimal**: the spec's binding constraint was "do not turn Void into Lux" — Lux ships a full service framework; Void takes only the two architectural insights (service == named endpoint, minted handle carries the authorization) and implements them as ~200 lines against the existing IPC. **Lux classification**: BRING — service==named endpoint, registry-as-directory, handle-mint as the single privilege; PORT — message framing/request-reply shape; REFERENCE — per-endpoint uid/gid auth (deferred: no user model yet, would be dead code); SKIP — in-Lux "capability/service-context" trees (overbuild). **Future migration**: when VFS lands, names become `/Services/<name>` nodes; when a user model lands, permission checks attach to the mint operation, not to transport.

18. **The kernel heap allocator had a freelist-cycle bug (found + fixed in Phase 9)**: `kmalloc`'s first-fit path called `split_block()` while the winning block was still linked into the freelist, leaving the allocated block — and later its remainder chain — reachable twice. Under churn (Phase 9's many short-lived processes allocating/freeing 768-byte handle tables and 8216-byte endpoints) two references to the same block could both be freed and re-split until the list became cyclic and `coalesce()` livelocked in the timer interrupt. Fix: unlink the winner from the freelist **before** splitting, in both the first-fit and grow paths; `split_block()` deleted. `coalesce()` keeps a cycle guard that converts a recurrence from a hang into a `kpanic` (prefer a loud panic over a silent livelock). Not fixed with refcounting or SLABs — a correct first-fit is the boring, sufficient fix. Optional escalation was originally noted for a slab allocator when the workload needs it (it does not today).

19. **The VFS layer ports Lux's *fd discipline*, not a vnode tree — because Lux has no vnode tree to port** (`kernel/vfs/voidfs.c`): The spec asked to "port the useful parts of Lux's VFS." Reading Lux's kernel, every file syscall in `file.c` is a `requestServer()` IPC forward to a user-space server (lumen) over a socket; there is no in-kernel path-walker, superblock, mount table, or filesystem backend. So a literal "port" is impossible — and inventing a full in-kernel VFS on top would be exactly the kind of unnecessary complexity the spec forbade ("do not add a disk driver just because a filesystem exists in Lux"). **What was actually taken from Lux** (MIT, attributed in `voidfs.c`): the per-process IO/fd-slot allocation discipline (`io.c`'s `openIO`/`closeIO` → Void's fd slot scan from 3), the cwd-prefix relative-path recipe (`cwd.c` — `/` prefix or `cwd + '/' + path`), the `FileDescriptor{position, refcount, id}` open-object shape (`file.c` → Void's `vfs_file_t`), and the kernel-side `cwd` field on the process (`sched.c`). **Everything else is Void-native**: the vnode tree, the `/ . ..` path resolver, the `readdir` cursor, the errno surface, and the fd-type dispatch in `sys_read`/`sys_write`. **Why an embedded readonly tree instead of nothing**: Phase 10's deliverable is "a clean filesystem abstraction that can later become a user-space filesystem service behind IPC." The fd table → open file → node → backend layering is that abstraction; the tree is the temporary backend. The spec explicitly encouraged an initramfs/embedded/in-memory simplification — so the tree is heap-static, readonly, with no mounts/permissions/hardlinks, and `write()` is `-EACCES`. **The user-space-VFS seam**: when the VFS service lands, only the backend changes — `vfs_resolve_abs`/the tree builder are replaced by client calls over IPC, while `fd_entry_t`, the `FD_VFS` type, the syscall numbers, and the `sys_vfs_*` dispatch all stay. **Lux classification**: BRING — fd-slot discipline + open-object shape (id + position + refcount); PORT — cwd-prefix recipe, kernel cwd field; SKIP — the entire Lux "VFS" is an IPC server, which Void will *become* rather than embed.

20. **Void introduces a device boundary *before* implementing complex drivers — because the boundary is the architecture, the drivers are content** (`kernel/dev/device.c`, `kernel/include/void/device.h`): The handoff from "everything is directly poked at boot" to "drivers are named, owned, and replaceable" has to happen *before* the hardware stack grows, and the discipline that makes it safe is generic. Phase 11's contract was explicitly *not* to chase driver quantity (no USB/GPU/net/disk, no /dev, no console rewrite) — so Void now has the smallest thing that is still a real device model: a static registry of named devices with a 5-op table and an instance layer that mints a validated heap handle per open. Why this shape: **(a)** it mirrors the two resource tables Void already trusts — the fd table and the IPC handle table — so one ownership story ("close everything at process exit, refuse to reuse a freed id") applies everywhere; **(b)** an open *instance*, not the device, is what an fd slot will eventually hold, which is exactly the FD_VFS already does with a `vfs_file_t`, so the seam to a future `/dev` vnode backend is a one-line swap; **(c)** unregister refusing while refs are open (`-VE_BUSY`) is the "unregistering with active users handled safely" the spec demanded, and it is the kernel-side analog of Phase 10's "open handles are not invalidated under their owner." **Why not a Linux-style model**: Void has no node/bus/class tree, no permissions, no mount points — importing that machinery would be exactly the overbuild the milestone forbade. **How serial fits**: the console is registered as the `"serial"` DEV_CHAR device and the syscall data plane (`sys_read(0)`/`sys_write(1)`) now goes through `dev_read`/`dev_write` on one kernel-minted instance; the register-level driver (`serial.c`) is untouched, so `kprintf`, VGA routing and `kout=serial`/`kout=vga` are byte-for-byte the same. **The userspace-driver future**: the spec's *"do not move code to userspace just because microkernels do it"* means the seam exists so that when a driver genuinely benefits from isolation it can move behind IPC without reshaping the kernel interface — the kernel device layer *is* the interface a user-space driver service will call. **Lux classification**: Lux's kernel has no in-kernel driver table to BRING (its `irq.c` forwards IRQ notifications to user-space drivers over a socket; `platform.h` is a CPU HAL; `modules.h` is userspace module loading), so the registered-device + open-refcount model is Void-native — the only Lux echo is the verification-by-liveness-before-every-access discipline that already governs IPC handles and VFS fds, which the instance layer applies to devices too. BRING — liveness check at every access; REFERENCE — `platformIoperm` (I/O-port privilege) once a user-space driver model lands; SKIP — the entire "everything is a server" driver story, which Void will *become* rather than embed.

21. **User memory is page-granular and *recorded in umap[]*, not region-granular** (`kernel/mm/user_mem.c`, `process_t.umap[]`): The Phase 12 contract was emphatic — "do not rewrite the VMM/PMM/fork/exec". The clean way to grow a heap and an mmap region on top of the existing VMM was to give `process_t` the two dynamic regions the ELF loader already uses (`heap_start`/`brk_current` for the break, and the same lower-half UM being carved top-down for mmap). **Two decisions follow from keeping the page tables as the source of truth**: **(a)** overlap detection (`um_range_clear()`) walks the page tables (PRESENT), not a separate region list — the `vm_area_t` struct exists only as the spec-asked metadata, the actual allocator consults PTEs. **(b)** ownership stays in `umap[]`, so *every* page is released by the same `um_release_from()`/destroy path — a heap page "reached the count of umap" and got reclaimed by a partial `munmap`, then the process exits, must not double-free: unmapping removes the umap entry, so teardown sees no stale reference. **Why eager page allocation, not demand-fault**: Void has no on-demand user-PF handler (a Ring-3 #PF kills the process), so every mapped byte must be present up front — `sys_mmap`/`um_brk_grow` allocate all frames eagerly. This is why mmap is anonymous-only, why `PROT_NONE` is refused, and why fork is eager copy (decision #13) rather than COW.
- ℹ️ Also fixed a dormant boot bug found while wiring NX: `elf_init()` was never called, so NX was never enabled; user pages (heap/mmap) are now NX when the CPU supports it.

22. **The userland allocator is a boundary-tag/arena design, deliberately chose two "boring" structures and one hard correctness bar** (`userland/libc/malloc.c`): the two pre-approved design decisions — **(a)** 16-byte-aligned boundary tags (each block carries a `btag_t{size,flags}` header *and*, when free, a mirrored footer; the PREV bit + footer make left-coalescing safe because a footer only exists before a free block) and **(b)** arena-via-init-latch (the first allocation latches `a_start`/`a_end` from a pure `sbrk(0)` read — never the kernel moving the break — and growth happens in page-aligned chunks by extending the top free block in place). Three follow-on decisions were forced by the surrounding kernel: **(c)** *mmap for large allocations* (`≥128 KiB`, tagged `B_MMAP`, released whole by `free()`) so a single big allocation can't fragment the shared brk arena — this is only sound because Void's `sys_mmap` is private-anonymous-only and `free()` branches on the tag; **(d)** *realloc grows by allocate→copy→free* (original preserved on allocation failure, the §16 hard requirement) with in-place grow deliberately deferred — "boring over clever"; and **(e)** *eager everything* — the allocator is plain process-local statics, so eager-copy fork (decision #13) and atomic-scratch exec (decision #14) need no locking or re-init, and a `malloc_selfcheck()` free-list walk gives the suite a deterministic invariant to assert between phases. **Why this shape**: the boundary-tag/free-list is the smallest structure that gives both first-fit reuse and coalescing with no extra metadata pass; the init-latch avoids a kernel breaking-API change and keeps `malloc` correct across brk-shrink; and, critically, style stayed boring — no size classes, no tcache, no per-thread arenas, no TLS. `malloc(0)`, `free(NULL)` and double-free are all deterministic and documented (§11 contract); the double-free is a loud exit, not UB. **Why not COW/tcache/etc.**: those all need threads, refcounting, or a user-PF handler Void doesn't have; a first-fit boundary-tag allocator is the correct, sufficient implementation for few short-lived processes today. All state is process-local, so fork (eager page copy) and exec (fresh .bss) reset it for free. **Known simplifications, marked `ponytail:` in the source**: no fast path/TLS, no in-place realloc growth — add when profiling calls for it.

23. **Dynamic linking is kernel-runs-interp + userland-rtld, single-image by constraint, deterministic base by design** (`kernel/elf/elf.c` `elf_load_interp()`, `userland/ld.so/rtld.c`): Void's championed shape — the spec's preferred one — is that the *kernel* sees a `PT_INTERP` and hands control to a *userland* dynamic linker rather than relocating in-ring-0. So: the kernel's `elf_validate` now accepts `ET_DYN` alongside `ET_EXEC`, parses `PT_INTERP`/`PT_DYNAMIC`, loads the PIE at `ELF_DYN_BASE=0x40000000` (1 GiB — fixed, non-ASLR, above every test binary, far below the stack), seeds a **full System V initial stack** (`[argc][argv][NULL][envp][NULL][auxv pairs][AT_NULL]` with `AT_PHDR/PHENT/PHNUM/PAGESZ/BASE/ENTRY` — the same frame a real kernel hands a dynamic executable, so the rtld and any future libc consume the standard ABI), then runs the named interpreter: `elf_load_interp()` loads the embedded `ld-void.so` (a *statically linked ET_EXEC* at 0x400000 with its own entry — it must be loadable with no linker of its own) into the same address space via a segments-only helper that deliberately does **not** rebuild the stack, and jumps there. The rtld is a *relocating* linker, not a loader: it walks `AT_PHDR→PT_DYNAMIC`, applies every relocation in place against the image's own dynsym (RELATIVE, GLOB_DAT, JUMP_SLOT, and R_X86_64_64 — the four types the toolchain emits for a `-shared` "shared object that is the whole program"), reports `DT_NEEDED` but refuses imports it cannot resolve (loud exit, never a silent NULL), and returns `AT_ENTRY` to an asm stub that jumps with RSP restored to the kernel's exact frame. **Why single-image**: Void has no writable filesystem and no file-backed mmap, so a DSO has nothing to be *loaded from* — every dynamic symbol the program needs is linked into the same `-shared` image, and the four reloc types all name in-image symbols the single-object rtld can resolve. **Why `-shared` as the PIE recipe**: `ld -nostdlib -shared` + an explicit `.interp` section produces *both* `PT_INTERP` (the kernel's handover key) *and* the full reloc surface in one object — no boundary between program and DSO because there is only one object. **Why a deterministic base and not ASLR**: Void has no entropy source worth the name and a single boot path; a fixed 1 GiB base keeps PIE execution byte-identical to ET_EXEC while earning the PIE's reloc/`-fPIC` benefits. **Lux classification**: Lux has **no** dynamic linker and **no** ET_DYN loader — `kernel/elf/elf.c` is entirely Void-native (the `-shared` whole-program idea is the classic glibc `ld` pattern, not Lux). BRING — the System V initial-frame/auxv *layout* (the ABI any OS must seed); PORT — nothing (there is no Lux loader file to port); REFERENCE — real DSO-load + symbol scope across objects once file-backed mmap and a writable FS exist (`ponytail:` in `rtld.c` marks it); SKIP — lazy binding/`_dl_runtime_resolve`, TLS, IRELATIVE — none exist in Void's toolchain emission today.

24. **execve must capture argv out of the caller's *live* address space, before the page-table swap** (`kernel/elf/elf.c` `elf_argv_capture()`, `kernel/proc/process.c` execve path): The Phase 2 loader read `uargv` while building the new stack, i.e. after `scratch.cr3` was installed — so `copy_from_user` walked the *new* space and every program got `argc == 0`. The fix is a separate step: `elf_argv_capture(p, uargv, &av)` runs against the caller's still-installed cr3 and copies the pointer array **and** every string into a kernel-side `elf_argv_t` (`ELF_ARGV_MAX` 32 elements, `ELF_ARGV_STR_MAX` per element, `ELF_ARGV_MAX_LEN` 1024 total). `elf_load_into_process()` now takes `const elf_argv_t *`, and the kernel's own spawn path passes `NULL`, which `setup_user_stack` turns into the single `"program"` fallback. The bounding is deliberate: a hostile `argv` must not be able to make the kernel hold unbounded state, so an over-long element truncates the vector there rather than failing the exec. **Why a record and not a stack-relative fix**: any design that keeps `uargv` a user pointer is wrong by construction once cr3 changes, and `process_destroy_user_space(&scratch)` on failure must still run without the old space. `elf_argv_t` is plain kernel bytes, so it outlives the swap.

25. **The initial stack puts strings at the top and the word frame below them** (`kernel/elf/elf.c` `setup_user_stack()`): The first cut laid the argv strings *below* the frame, i.e. below the final `rsp` — which is the growth area for the first call the program makes, so `main` clobbered its own argv before reading it. The layout is now System V: `str_base = (USER_STACK_TOP - argv_bytes) & ~0xF`, `rsp = (str_base - n_words * 8) & ~0xF`, so strings occupy the highest addresses and the `[argc][argv…][NULL][envp NULL][auxv pairs][AT_NULL]` frame sits beneath them. Three checks keep it honest: `n_words` is computed and compared against the emitted word count (`w != n_words` returns `ELF_ERR_INVAL`), `uwrite()` is page-boundary aware so a string straddling a page cannot corrupt a neighbour, and the fallback path fixes `argv_bytes` to `sizeof(fallback)` so the arithmetic is identical for `argc == 1`. `AT_PHDR/PHENT/PHNUM/ENTRY/BASE/PAGESZ` are emitted as before — the rtld (decision #23) depends on them.

26. **The syscall ABI has one name table, and the identity tuple has one home** (`kernel/syscall/syscall_table.c`, `kernel/include/void/utsname.h`): The dispatcher stays a switch — every case has its own argument shape, so a table of function pointers would only add casts. What was missing was a *listing*: `syscall_table.c` maps number → name for every syscall in the ABI, and the default branch of the dispatcher prints the name beside the number, so a number that is defined but not implemented names itself in the log instead of printing bare digits. Adding a syscall is now three lines (SYS_x in `syscall.h`, `SY(x)` in the table, one case in the dispatcher) plus a userspace wrapper, and the table is the file to diff when auditing the surface. Separately, `VOID_KERNEL_MAJOR/MINOR/PATCH`, `sysname`, `nodename`, `machine` and `version` live once in `void/utsname.h`, and `g_utsname` (`kernel/lib/utsname.c`) is a `const` struct literal in .rodata — no init function, no lock, nothing to keep in sync. `SYS_void_info` packs the same major/minor, `SYS_uname` (193) copies the tuple, and `/proc/version` renders the same struct in prose. **Why 193 and not Linux's 63**: Linux numbers `uname` 63 and 193 is `fgetxattr`, but 63 is already Void's `ipc_send` in the Linux-compatible block, and renumbering a live IPC call to honour an unrelated Linux index would be worse than a native slot. So `uname` sits in the extension range like `void_info`/`fb_info`; the *struct* is still Linux's `struct utsname` shape (six 65-byte fields, `domainname` always empty), so a libc port needs no shim, only the number. `system/uname_test.c` pins the shape (390 bytes), every value, the cross-check against `void_info`, the `-EFAULT` gates (NULL, unmapped, and a range straddling a real hole), `/proc/version` agreement, and fork invariance.
