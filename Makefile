# VoidOS build — gcc host cross-compiled as freestanding x86_64, GNU ld,
# nasm for entry assembly, Limine as the boot protocol, xorriso for the ISO.
# skipped: cross-compiler build (x86_64-elf-gcc); add if host gcc ever stops
# defaulting to x86_64 (e.g. porting the build to an ARM host).

override KERNEL   := build/voidos.elf
override ISO      := build/voidos.iso
override CC       := cc
override LD       := ld
override ASM      := nasm

override CFLAGS := -std=c2x -Wall -Wextra -O2 -g \
	-ffreestanding -fno-stack-protector -fno-stack-check -fno-pic -fno-pie \
	-mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mcmodel=kernel \
	-m64 -march=x86-64 \
	-Ikernel/include

override LDFLAGS := -nostdlib -z max-page-size=0x1000 \
	-T kernel/linker.ld

override ASMFLAGS := -f elf64 -g

# ── userland ELF test executables ────────────────────────────────────────
# Freestanding static non-PIE binaries, linked at a fixed base and embedded
# into the kernel image by kernel/elf/elf_blobs.asm.  max-page-size=0x1000
# keeps p_align at 4 KiB; the default 2 MiB would pad the file enormously.
override UCFLAGS := -std=c2x -Wall -Wextra -O2 \
	-ffreestanding -fno-stack-protector -fno-stack-check -fno-pic -fno-pie \
	-mno-red-zone -mno-mmx -mno-sse -mno-sse2 \
	-m64 -march=x86-64 -Isystem/include -MMD -MP

override ULDFLAGS := -nostdlib -static -z max-page-size=0x1000 -z noexecstack

# ── ported Vintage Unix utilities (Phase 2 Unix DNA) ─────────────────────
# V7 and 4.4BSD-Lite2 sources mechanically adapted to ISO C11.  UUFLAGS is
# UCFLAGS with userland/include first, so <stdio.h>/<stdlib.h>/<string.h>
# resolve to the vintage-shaped shims instead of the host's headers.
override UUFLAGS := $(UCFLAGS) -Iuserland/include -Iuserland
UU_LIBC = build/userland/libc/stdio.o build/userland/libc/stdlib.o \
	build/userland/libc/posix.o build/userland/libc/extra.o \
	build/userland/libc/ctype.o $(LIBC_OBJ)
UU_PROGS := build/system/cat.elf build/system/wc.elf build/system/echo.elf \
	build/system/basename.elf build/system/head.elf

# ── userland ELF images ─────────────────────────────────────────────────
# osh source list intentionally excludes session.c, whose UNIX-socket
# functionality is outside the current syscall/VFS ABI.
OSH_SRC := $(filter-out system/osh/src/core/session.c,$(shell find system/osh/src -name '*.c'))
OSH_OBJ := $(OSH_SRC:system/osh/src/%.c=build/system/osh/%.o)
OSH_LIBC := build/userland/libc/stdio.o build/userland/libc/stdlib.o \
	build/userland/libc/posix.o build/userland/libc/extra.o \
	build/userland/libc/ctype.o build/system/libc/mem.o \
	build/system/libc/malloc.o build/system/libc/utf.o \
	build/system/libc/fmt.o build/system/libc/fmtio.o

UELF := build/system/elf_test.elf build/system/elf_packed.elf build/system/init.elf build/system/ipc_test.elf build/system/forkexec_test.elf build/system/calc.elf build/system/srv_test.elf build/system/lifecycle_test.elf build/system/vfs_test.elf build/system/fs_test.elf build/system/mm_test.elf build/system/malloc_test.elf build/system/tty_test.elf build/system/ld_so.elf build/system/libc.so build/system/dynamic_test.elf build/system/multidso_test.elf build/system/simshell.elf build/system/cpurend.elf build/system/rhgdrv.dv build/system/cpurend_test.elf build/system/sig_test.elf build/system/wq_test.elf build/system/cow_test.elf build/system/mmap_test.elf build/system/smp_test.elf build/system/sysrq_test.elf build/system/sysrq_crash.elf build/system/ns_test.elf build/system/uname_test.elf build/system/argv_test.elf build/system/devfs_test.elf build/system/osh_test.elf build/system/osh.elf $(UU_PROGS)

PRODUCTION_ELFS := build/system/init.elf build/system/simshell.elf build/system/calc.elf build/system/ld_so.elf build/system/libc.so build/system/cpurend.elf build/system/rhgdrv.dv
TEST_ELFS := build/system/elf_test.elf build/system/ipc_test.elf build/system/forkexec_test.elf build/system/srv_test.elf build/system/lifecycle_test.elf build/system/vfs_test.elf build/system/fs_test.elf build/system/mm_test.elf build/system/malloc_test.elf build/system/tty_test.elf build/system/dynamic_test.elf build/system/multidso_test.elf build/system/cpurend_test.elf build/system/sig_test.elf build/system/wq_test.elf build/system/cow_test.elf build/system/mmap_test.elf build/system/smp_test.elf build/system/sysrq_test.elf build/system/sysrq_crash.elf build/system/ns_test.elf build/system/unix_dna_test.elf build/system/uname_test.elf build/system/argv_test.elf build/system/devfs_test.elf build/system/osh_test.elf build/system/osh.elf $(UU_PROGS)

# libc runtime objects (freestanding userland helpers); linked into the
# tests that need them.  Compiled with the same UCFLAGS as the tests.
# libfmt/libutf join the runtime: ns_test is their first caller, and every
# binary that links LIBC_OBJ gains print()/snprint() for free.
LIBC_OBJ := build/system/libc/mem.o build/system/libc/malloc.o \
	build/system/libc/utf.o build/system/libc/fmt.o \
	build/system/libc/fmtio.o

# Position-independent libc + test for the dynamic-linker regression: UCFLAGS
# is -fno-pic -fno-pie (a static non-PIE), so the PIE side of the tree has its
# own flag set.  PICFLAGS is UCFLAGS with the two anti-PIC flags swapped for
# -fPIC; the -shared link produces the ET_DYN image the kernel loads at
# ELF_DYN_BASE and the rtld relocates.
override PICFLAGS := $(subst -fno-pic -fno-pie,-fPIC,$(UCFLAGS))
override PICLDFLAGS := -nostdlib -shared -z max-page-size=0x1000 -z noexecstack --hash-style=sysv
LIBC_PIC_OBJ := build/system/libc/mem-pic.o build/system/libc/malloc-pic.o \
	build/system/libc/utf-pic.o build/system/libc/fmt-pic.o \
	build/system/libc/fmtio-pic.o

CSRC := $(shell find kernel -name '*.c')
ASMSRC := $(shell find kernel -name '*.asm')
OBJ := $(CSRC:%.c=build/%.c.o) $(ASMSRC:%.asm=build/%.asm.o)

.PHONY: all clean run run-uefi check-fb check-fb-gpu check-font test-simshell test-rtc test-blk test-befs test-smp test-sysrq iso userland system initrd test-initrd
all: $(ISO)

# ── BeFS test volume ────────────────────────────────────────────────────
# 16 MiB raw image built by tools/mkbefs.py; the kernel mounts it read-write
# at /mnt/befs and self-tests persistence across boots.
build/befs_disk.img: tools/mkbefs.py
	@mkdir -p $(dir $@)
	python3 tools/mkbefs.py $@ --size-mb 16

BEFS_DRIVE := -drive file=build/befs_disk.img,format=raw,if=none,id=befsdisk -device virtio-blk-pci,drive=befsdisk
check-font:
	python3 tools/gen_font.py
system: $(UELF)
userland: $(UELF)

build/system/elf_test.c.o: system/elf_test.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/elf_test.elf: build/system/elf_test.c.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld $< -o $@

build/system/elf_packed.elf: build/system/elf_test.c.o system/user_packed.ld
	$(LD) $(ULDFLAGS) -T system/user_packed.ld $< -o $@

build/system/init.c.o: system/init/main.c system/crt0.S
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c system/init/main.c -o $@

build/system/crt0.asm.o: system/crt0.S
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/init.elf: build/system/init.c.o build/system/crt0.asm.o system/init.ld
	$(LD) $(ULDFLAGS) -T system/init.ld build/system/crt0.asm.o build/system/init.c.o -o $@

build/system/lua_sample.asm: tools/compiler/sample.lua tools/compiler/compiler.py
	python3 tools/compiler/compiler.py $< -o $@

build/system/lua_sample.elf: build/system/lua_sample.asm
	fasm $< $@

# ── production initrd (regression suites are opt-in) ────────────────────
INITRD_ELFS := $(PRODUCTION_ELFS) build/system/lua_sample.elf
TEST_INITRD_ELFS := $(INITRD_ELFS) $(TEST_ELFS)
build/voidos.initrd: $(INITRD_ELFS) tools/mkinitrd.py
	python3 tools/mkinitrd.py $@ $(INITRD_ELFS)

build/voidos-test.initrd: $(TEST_INITRD_ELFS) tools/mkinitrd.py
	python3 tools/mkinitrd.py $@ $(TEST_INITRD_ELFS)

build/voidos-test.iso: $(KERNEL) build/voidos-test.initrd
	@rm -rf build/test_iso_root
	@mkdir -p build/test_iso_root/boot build/test_iso_root/EFI/BOOT
	@cp $(KERNEL) build/test_iso_root/boot/voidos.elf
	@cp build/voidos-test.initrd build/test_iso_root/boot/initrd.cpio
	@cp scripts/limine-test.conf build/test_iso_root/boot/limine.conf
	@cp limine/limine-bios.sys limine/limine-bios-cd.bin limine/limine-uefi-cd.bin build/test_iso_root/boot/
	@cp limine/BOOTX64.EFI limine/BOOTIA32.EFI build/test_iso_root/EFI/BOOT/
	xorriso -as mkisofs -R -r -J -b boot/limine-bios-cd.bin -no-emul-boot -boot-load-size 4 -boot-info-table --efi-boot boot/limine-uefi-cd.bin -efi-boot-part --efi-boot-image --protective-msdos-label build/test_iso_root -o $@

# Same image as the test ISO with `crash=1` on the kernel cmdline, so init
# boots /etc/crash.conf and the intentional-panic oneshot runs.  Rewriting the
# limine.conf inside an existing ISO with xorriso drops the El Torito boot
# record and yields an image QEMU will not boot, hence a full rebuild here.
build/voidos-crash.iso: $(KERNEL) build/voidos-test.initrd
	@rm -rf build/crash_iso_root
	@mkdir -p build/crash_iso_root/boot build/crash_iso_root/EFI/BOOT
	@cp $(KERNEL) build/crash_iso_root/boot/voidos.elf
	@cp build/voidos-test.initrd build/crash_iso_root/boot/initrd.cpio
	@cp scripts/limine-crash.conf build/crash_iso_root/boot/limine.conf
	@cp limine/limine-bios.sys limine/limine-bios-cd.bin limine/limine-uefi-cd.bin build/crash_iso_root/boot/
	@cp limine/BOOTX64.EFI limine/BOOTIA32.EFI build/crash_iso_root/EFI/BOOT/
	xorriso -as mkisofs -R -r -J -b boot/limine-bios-cd.bin -no-emul-boot -boot-load-size 4 -boot-info-table --efi-boot boot/limine-uefi-cd.bin -efi-boot-part --efi-boot-image --protective-msdos-label build/crash_iso_root -o $@

test-initrd: build/voidos-test.initrd

initrd: build/voidos.initrd

build/system/ipc_test.c.o: system/ipc_test.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/ipc_test.elf: build/system/ipc_test.c.o build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $< -o $@

build/system/forkexec_test.c.o: system/forkexec_test.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/forkexec_test.elf: build/system/forkexec_test.c.o build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $< -o $@

build/system/calc.c.o: system/services/calc.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/calc.elf: build/system/calc.c.o build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $< -o $@

build/system/srv_test.c.o: system/services/srv_test.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/srv_test.elf: build/system/srv_test.c.o build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $< -o $@

build/system/lifecycle_test.c.o: system/services/lifecycle_test.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/lifecycle_test.elf: build/system/lifecycle_test.c.o build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $< -o $@

build/system/vfs_test.c.o: system/vfs_test.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/vfs_test.elf: build/system/vfs_test.c.o build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $< -o $@

build/system/fs_test.c.o: system/fs_test.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/fs_test.elf: build/system/fs_test.c.o build/system/libc/mem.o build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o build/system/libc/mem.o build/system/fs_test.c.o -o $@

build/system/mm_test.c.o: system/mm_test.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/mm_test.elf: build/system/mm_test.c.o build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $< -o $@

build/system/malloc_test.c.o: system/malloc_test.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/malloc_test.elf: build/system/malloc_test.c.o $(LIBC_OBJ) build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $(LIBC_OBJ) $< -o $@

build/system/tty_test.c.o: system/tty_test.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/tty_test.elf: build/system/tty_test.c.o build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $< -o $@

build/system/simshell.c.o: system/simshell.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/simshell.elf: build/system/simshell.c.o build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $< -o $@

build/system/cpurend.c.o: system/cpurend.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/cpurend.elf: build/system/cpurend.c.o build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $< -o $@

build/system/rhgdrv.dv: system/cpurend.c system/include/render.h system/include/fb.h system/include/ipc.h system/include/svc.h build/system/crt0.asm.o system/user.ld
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -DRHGDRV -c system/cpurend.c -o build/system/rhgdrv.c.o
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o build/system/rhgdrv.c.o -o $@

build/system/cpurend_test.c.o: system/cpurend_test.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/cpurend_test.elf: build/system/cpurend_test.c.o build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $< -o $@

build/system/sig_test.c.o: system/sig_test.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/sig_test.elf: build/system/sig_test.c.o build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $< -o $@

build/system/wq_test.c.o: system/wq_test.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/wq_test.elf: build/system/wq_test.c.o build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $< -o $@

build/system/cow_test.c.o: system/cow_test.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/cow_test.elf: build/system/cow_test.c.o build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $< -o $@

build/system/mmap_test.c.o: system/mmap_test.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/mmap_test.elf: build/system/mmap_test.c.o build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $< -o $@

build/system/smp_test.c.o: system/smp_test.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/smp_test.elf: build/system/smp_test.c.o build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $< -o $@

build/system/sysrq_test.c.o: system/sysrq_test.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/sysrq_test.elf: build/system/sysrq_test.c.o build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o build/system/sysrq_test.c.o -o $@

build/system/sysrq_crash.c.o: system/sysrq_crash.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/sysrq_crash.elf: build/system/sysrq_crash.c.o build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o build/system/sysrq_crash.c.o -o $@

build/system/ns_test.c.o: system/ns_test.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

# ns_test is the first caller of libfmt + libutf, so it links the whole libc
# runtime (LIBC_OBJ) rather than a single object.
build/system/ns_test.elf: build/system/ns_test.c.o $(LIBC_OBJ) build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $(LIBC_OBJ) $< -o $@

# ── Ported Vintage Unix utilities (Phase 2) ─────────────────────────────
# Each utility is one source file in userland/, compiled against the stdio
# and stdlib shims, and linked with the shared libc runtime.  The link order
# puts crt0 first so _start is the entry point.
build/userland/libc/%.o: userland/libc/%.c
	@mkdir -p $(dir $@)
	$(CC) $(UUFLAGS) -c $< -o $@

build/system/%.c.o: userland/%.c
	@mkdir -p $(dir $@)
	$(CC) $(UUFLAGS) -c $< -o $@

$(UU_PROGS): build/system/%.elf: build/system/%.c.o $(UU_LIBC) build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $(UU_LIBC) $< -o $@

# The Phase 2 regression links the same runtime the utilities use: it drives
# them through execve and asserts their byte-exact output.
build/system/unix_dna_test.elf: build/system/unix_dna_test.c.o $(UU_LIBC) build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $(UU_LIBC) $< -o $@

build/system/unix_dna_test.c.o: system/unix_dna_test.c
	@mkdir -p $(dir $@)
	$(CC) $(UUFLAGS) -c $< -o $@

# uname(2) regression: libfmt for the [UNAME] lines, libc string for strcmp.
build/system/uname_test.elf: build/system/uname_test.c.o $(LIBC_OBJ) build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $(LIBC_OBJ) $< -o $@

build/system/osh/%.o: system/osh/src/%.c system/osh/include/osh.h
	@mkdir -p $(dir $@)
	$(CC) $(UUFLAGS) -D_FORTIFY_SOURCE=0 -fno-builtin -Isystem/osh/include -c $< -o $@

build/system/osh_crt0.asm.o: system/osh_crt0.S
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

build/system/osh.elf: $(OSH_OBJ) $(OSH_LIBC) build/system/osh_crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/osh_crt0.asm.o $(OSH_OBJ) $(OSH_LIBC) -o $@

build/system/osh_test.elf: system/osh_test.c $(OSH_LIBC) build/system/crt0.asm.o system/user.ld
	@mkdir -p $(dir $@)
	$(CC) $(UUFLAGS) -c $< -o build/system/osh_test.c.o
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o build/system/osh_test.c.o $(OSH_LIBC) -o $@

build/system/devfs_test.c.o: system/devfs_test.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@
build/system/devfs_test.elf: build/system/devfs_test.c.o build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $< -o $@

build/system/uname_test.c.o: system/uname_test.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

# execve argv/envp forwarding: libc string for seq(), no libfmt needed.
build/system/argv_test.elf: build/system/argv_test.c.o build/system/crt0.asm.o system/user.ld
	$(LD) $(ULDFLAGS) -T system/user.ld build/system/crt0.asm.o $< -o $@

build/system/argv_test.c.o: system/argv_test.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

$(LIBC_OBJ): build/system/libc/%.o: system/libc/%.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

# ── position-independent libc (the -fPIC twin of LIBC_OBJ) ────────
$(LIBC_PIC_OBJ): build/system/libc/%-pic.o: system/libc/%.c
	@mkdir -p $(dir $@)
	$(CC) $(PICFLAGS) -c $< -o $@

build/system/libc.so: $(LIBC_PIC_OBJ)
	@mkdir -p $(dir $@)
	$(LD) $(PICLDFLAGS) -soname libc.so $(LIBC_PIC_OBJ) -o $@

# ── the userland dynamic linker (ld-void.so) ──────────────────────
# A statically linked ET_EXEC at 0x400000: it must be loadable with no
# linker of its own.  The kernel loads it whenever a PIE's PT_INTERP names
# it; it relocates the PIE using the auxv the kernel seeded, then jumps to
# AT_ENTRY.  It is embedded like every other test blob (elf_blobs.asm).
build/system/ld.so/rtld.c.o: system/ld.so/rtld.c system/ld.so/rtld.h
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c system/ld.so/rtld.c -o $@

build/system/ld.so/rtld_start.asm.o: system/ld.so/rtld_start.S
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c system/ld.so/rtld_start.S -o $@

build/system/ld_so.elf: build/system/ld.so/rtld.c.o build/system/ld.so/rtld_start.asm.o system/ld.so/rtld.ld
	$(LD) $(ULDFLAGS) -T system/ld.so/rtld.ld build/system/ld.so/rtld_start.asm.o build/system/ld.so/rtld.c.o -o $@

# ── the dynamic-linker regression (dynamic_test) ────────────────────
# A PIE ("shared object that is the whole program"): -shared with a .interp,
# every libc function built -fPIC into the same image, entry = dynamic_main.
# Its four relocation types all name in-image symbols the rtld can resolve.
build/system/dynamic_test.c.o: system/dynamic_test.c
	@mkdir -p $(dir $@)
	$(CC) $(PICFLAGS) -c system/dynamic_test.c -o $@

build/system/dynamic_test.interp.o: system/ld.so/interp.c
	@mkdir -p $(dir $@)
	$(CC) $(PICFLAGS) -c system/ld.so/interp.c -o $@

build/system/dynamic_test.elf: build/system/dynamic_test.c.o $(LIBC_PIC_OBJ) build/system/dynamic_test.interp.o
	$(LD) $(PICLDFLAGS) -e dynamic_main build/system/dynamic_test.c.o $(LIBC_PIC_OBJ) build/system/dynamic_test.interp.o -o $@

build/system/multidso_test.c.o: system/multidso_test.c
	@mkdir -p $(dir $@)
	$(CC) $(PICFLAGS) -c $< -o $@

build/system/multidso_test.elf: build/system/multidso_test.c.o build/system/libc.so build/system/dynamic_test.interp.o
	$(LD) $(PICLDFLAGS) -e multidso_main build/system/multidso_test.c.o build/system/dynamic_test.interp.o build/system/libc.so -o $@

# incbin reads the linked user ELFs, so they must exist before nasm runs.
build/kernel/elf/elf_blobs.asm.o: $(UELF)

build/%.c.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

build/%.asm.o: %.asm
	@mkdir -p $(dir $@)
	$(ASM) $(ASMFLAGS) $< -o $@

$(KERNEL): $(OBJ) kernel/linker.ld
	$(LD) $(LDFLAGS) $(OBJ) -o $@

# Header dependencies.  Without these a struct change in a header leaves stale
# objects compiled against the old layout: cpu_local_t grew, cpu.c.o was never
# rebuilt, and g_cpus[] kept its old stride so every per-CPU field read back
# the neighbour's.  -MP stops a deleted header from breaking the build.
-include $(OBJ:.o=.d)
-include $(wildcard build/system/*.d build/system/libc/*.d)

$(ISO): $(KERNEL) build/voidos.initrd
	@rm -rf build/iso_root
	@mkdir -p build/iso_root/boot build/iso_root/EFI/BOOT
	cp $(KERNEL) build/iso_root/boot/voidos.elf
	cp build/voidos.initrd build/iso_root/boot/initrd.cpio
	cp scripts/limine.conf build/iso_root/boot/limine.conf
	cp limine/limine-bios.sys limine/limine-bios-cd.bin limine/limine-uefi-cd.bin build/iso_root/boot/
	cp limine/BOOTX64.EFI build/iso_root/EFI/BOOT/
	cp limine/BOOTIA32.EFI build/iso_root/EFI/BOOT/
	xorriso -as mkisofs -R -r -J -b boot/limine-bios-cd.bin \
		-no-emul-boot -boot-load-size 4 -boot-info-table \
		--efi-boot boot/limine-uefi-cd.bin \
		-efi-boot-part --efi-boot-image --protective-msdos-label \
		build/iso_root -o $@

run: $(ISO) build/befs_disk.img
	qemu-system-x86_64 -M q35 -m 256M -cdrom $(ISO) -no-reboot -boot d $(BEFS_DRIVE)

run-uefi: $(ISO) build/befs_disk.img
	qemu-system-x86_64 -M q35 -m 256M -bios /usr/share/ovmf/OVMF.fd -cdrom $(ISO) -no-reboot -boot d $(BEFS_DRIVE)

# Screenshot the framebuffer over QEMU's monitor and require it to decode back
# to the serial log: catches glyph/cursor bugs the compiler cannot see.
check-fb: build/voidos-test.iso build/befs_disk.img
	python3 tools/check_fb.py --iso build/voidos-test.iso --wait 30 --disk build/befs_disk.img

# Same pixel check on the virtio-gpu 2D path: no VGA adapter, no firmware
# framebuffer, so the GPU resource is the only scanout the kernel can adopt.
check-fb-gpu: build/voidos-test.iso build/befs_disk.img
	python3 tools/check_fb.py --iso build/voidos-test.iso --wait 30 --disk build/befs_disk.img --gpu

test-rtc:
	$(CC) -std=c2x -Wall -Wextra -Ikernel/include tools/test_rtc.c kernel/dev/rtc.c -o build/test_rtc
	build/test_rtc
test-simshell: $(ISO)
	python3 tools/test_simshell.py --iso $(ISO)
test-blk: $(ISO)
	python3 tools/test_blk.py --iso $(ISO)
test-befs: $(ISO) build/befs_disk.img
	python3 tools/test_befs.py --iso $(ISO) --disk build/befs_disk.img

test-smp: build/voidos-test.iso build/befs_disk.img
	python3 tools/test_smp.py --iso build/voidos-test.iso --disk build/befs_disk.img --cpus 4

test-sysrq: build/voidos-test.iso build/voidos-crash.iso build/befs_disk.img
	python3 tools/test_sysrq.py --iso build/voidos-test.iso --crash-iso build/voidos-crash.iso --disk build/befs_disk.img

clean:
	rm -rf build
