#!/usr/bin/env python3
"""Build a deterministic newc initrd from ELF programs.

Each program is placed at the path the kernel will see it: shared objects
(``*.so``) go to ``/lib``, everything else to ``/boot``.  Directory records
are emitted for every directory, so the archive is a real tree and the
kernel's initrd parser can descend it instead of flattening it.
"""
import os
import stat
import sys

# Where each kind of image lives in the initrd.  Keyed by filename suffix.
LAYOUT = ((".so", "lib"),)
DEFAULT_DIR = "boot"


def target_for(program: str) -> str:
    name = os.path.basename(program)
    for suffix, directory in LAYOUT:
        if name.endswith(suffix):
            return f"{directory}/{name}"
    return f"{DEFAULT_DIR}/{name}"


def newc_entry(name: str, data: bytes, ino: int, mode: int) -> bytes:
    name_b = name.encode("utf-8") + b"\0"
    fields = (ino, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(name_b), 0)
    header = b"070701" + b"".join(f"{field:08x}".encode("ascii") for field in fields)
    record = header + name_b
    record += b"\0" * (-len(record) % 4)
    record += data
    record += b"\0" * (-len(data) % 4)
    return record


def main(argv: list[str]) -> int:
    if len(argv) < 3:
        print(f"usage: {argv[0]} OUTPUT INIT.ELF [PROGRAM.ELF ...]", file=sys.stderr)
        return 2
    output, *programs = argv[1:]
    records = []
    ino = 1
    seen_dirs = set()

    def emit_dir(path: str) -> None:
        nonlocal ino
        if path in seen_dirs:
            return
        seen_dirs.add(path)
        records.append(newc_entry(path, b"", ino, stat.S_IFDIR | 0o755))
        ino += 1

    # "." is the archive root; every other directory is created as reached.
    emit_dir(".")
    for program in programs:
        with open(program, "rb") as source:
            elf = source.read()
        if len(elf) < 64 or elf[:4] != b"\x7fELF" or elf[4] != 2 or elf[5] != 1:
            raise SystemExit(f"not a little-endian ELF64 image: {program}")
        target = target_for(program)
        emit_dir(target.rsplit("/", 1)[0])
        records.append(newc_entry(target, elf, ino, stat.S_IFREG | 0o755))
        ino += 1
    records.append(newc_entry("TRAILER!!!", b"", ino, 0))
    with open(output, "wb") as archive:
        archive.write(b"".join(records))
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
