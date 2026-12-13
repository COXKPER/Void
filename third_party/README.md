# third_party — vendored upstream sources

Nothing here is compiled by the VoidOS build. Each tree is a source drop kept
for a future port, so `make` only ever reads the kernel and `system/` trees.

## tinycc

- Upstream: <https://repo.or.cz/tinycc.git>, branch `mob`, commit `04a35765`.
- License: GNU LGPL v2.1 (`tinycc/COPYING`). It is *not* covered by the VoidOS
  MIT-or-GPL-2.0 dual grant and stays LGPL on its own terms.
- Status: **unbuilt, unlinked**. Kept because Void is heading toward an
  on-target C compiler (the `system/` userland is already freestanding C with
  a hand-written syscall layer), and a compiler is the natural next thing to
  run in Ring 3. Committing the source makes that decision reviewable instead
  of pointing at a moving upstream branch.

What it would take to use it (none of this exists yet):

1. A libc surface for tcc's `libtcc1` and `tccrun` on top of `libvoid`
   (`open/read/write/lseek/mmap/brk` are present; `malloc` is `system/libc/`).
2. A writable filesystem or in-memory-only mode (`tcc -run` from a buffer),
   since the VFS is read-only and the initrd is a fixed cpio archive.
3. A target selection: tcc's own `x86_64-gen.c` already emits what this kernel
   loads (ET_EXEC/ET_DYN at a fixed base), so the host toolchain's `ld` is not
   in the picture.

Skipped: any build integration, any patch series. Add them when a Ring-3 `cc`
program is actually being written; the tree is inert until then.
