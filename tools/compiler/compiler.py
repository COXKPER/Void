#!/usr/bin/env python3
"""Compile the documented tiny Lua-like subset to FASM x86-64 source."""
import argparse
import re
import sys
from pathlib import Path

STATEMENT = re.compile(r'[ \t]*(print\("((?:[^"\\\\]|\\\\["\\\\nrt])*)"\)|os\.exit\((-?(?:0|[1-9][0-9]*))\))[ \t]*(?:--[^\n]*)?')


def parse(source):
    statements = []
    pos = 0
    while pos < len(source):
        if source[pos:].strip() == "":
            break
        match = STATEMENT.match(source, pos)
        if not match:
            raise ValueError(f"unsupported syntax at line {source.count(chr(10), 0, pos) + 1}")
        text = match.group(1)
        if text.startswith("print"):
            raw = match.group(2)
            value = bytes(raw, "utf-8").decode("unicode_escape").encode("utf-8")
            statements.append(("print", value))
        else:
            value = int(match.group(3))
            if not 0 <= value <= 255:
                raise ValueError("os.exit status must be in range 0..255")
            statements.append(("exit", value))
        pos = match.end()
        if pos < len(source) and source[pos] == ";":
            pos += 1
        elif pos < len(source) and source[pos] in "\r\n":
            while pos < len(source) and source[pos] in "\r\n":
                pos += 1
        elif pos < len(source):
            raise ValueError(f"expected newline or ';' at line {source.count(chr(10), 0, pos) + 1}")
    return statements


# The generated source queries Void's custom kernel/ABI version syscall first.
def compile_source(source):
    statements = parse(source)
    lines = ["format ELF64 executable 3", "entry _start", "segment readable executable", "_start:",
             "    mov eax, 512", "    syscall"]
    strings = []
    for i, (kind, arg) in enumerate(statements):
        if kind == "print":
            label = f"msg_{i}"
            strings.append((label, arg + b"\n"))
            lines += ["    mov eax, 1", "    mov edi, 1", f"    mov rsi, {label}", f"    mov edx, {len(arg) + 1}", "    syscall"]
        else:
            lines += [f"    mov edi, {arg}", "    mov eax, 60", "    syscall"]
    lines += ["    xor edi, edi", "    mov eax, 60", "    syscall", "segment readable writeable", "align 16"]
    for label, data in strings:
        lines.append(f"{label} db " + ", ".join(str(byte) for byte in data))
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("-o", "--output", type=Path, required=True)
    args = parser.parse_args()
    try:
        result = compile_source(args.source.read_text(encoding="utf-8"))
    except (OSError, UnicodeError, ValueError) as exc:
        parser.error(str(exc))
    args.output.write_text(result, encoding="ascii")


if __name__ == "__main__":
    main()
