#!/usr/bin/env python3
"""Type at simshell over QEMU's PS/2 keyboard and check the console replies.

Boots the ISO headless, waits for the shell prompt on COM1, then drives the
8042 keyboard through QEMU's monitor (`sendkey`) exactly as a person at the
framebuffer would, and requires the expected replies in the serial log.  This
is the only way to cover kbd.c: the compiler cannot see a scancode table.

Usage: python3 tools/test_simshell.py [--iso build/voidos.iso] [--wait 30]
Exit: 0 when every command produced its reply, 1 otherwise.
"""
import argparse
import os
import subprocess
import sys
import tempfile
import time

# monitor key names for a command line
KEYS = {
    " ": "spc", "-": "minus", "/": "slash", ".": "dot", "_": "shift-minus",
}

def read_log(path):
    try:
        return open(path, encoding="utf8", errors="replace").read().replace("\r", "")
    except FileNotFoundError:
        return ""

def type_line(proc, text):
    for ch in text:
        key = KEYS.get(ch)
        if key is None:
            if ch.isupper():
                key = "shift-" + ch.lower()
            else:
                key = ch
        # The 8042 output buffer is one byte deep, so keys must be spaced
        # further apart than QEMU's default 100 ms hold time or they overlap
        # and get dropped.  A short hold plus a real gap is a human typing.
        proc.stdin.write("sendkey %s 20\n" % key)
        proc.stdin.flush()
        time.sleep(0.12)
    proc.stdin.write("sendkey ret 20\n")
    proc.stdin.flush()
    time.sleep(0.5)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--iso", default="build/voidos.iso")
    ap.add_argument("--wait", type=int, default=30)
    args = ap.parse_args()
    if not os.path.exists(args.iso):
        sys.exit("missing %s" % args.iso)

    log = tempfile.NamedTemporaryFile(suffix=".log", delete=False).name
    proc = subprocess.Popen(
        ["qemu-system-x86_64", "-M", "q35", "-m", "256M", "-cdrom", args.iso,
         "-no-reboot", "-boot", "d", "-display", "none",
         "-serial", "file:" + log, "-monitor", "stdio"],
        stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL, text=True)
    try:
        # Poll the log for the prompt instead of sleeping a fixed time: the
        # regression suites that run before the shell take ~20 s.
        deadline = time.time() + args.wait
        while time.time() < deadline:
            if "simshell:" in read_log(log):
                break
            time.sleep(0.5)
        for cmd in ("help", "ver", "pwd", "ls", "cat /hello.txt", "cpurend_test", "init"):
            type_line(proc, cmd)
        time.sleep(1.0)
        proc.stdin.write("quit\n")
        proc.stdin.flush()
        proc.wait(timeout=30)
    finally:
        if proc.poll() is None:
            proc.kill()
        proc.stdin.close()

    text = read_log(log)
    problems = []

    if "[simshell]" not in text:
        problems.append("shell banner missing")
    # The typed line is echoed by the kernel line discipline, so each command
    # must appear at least twice: once echoed, once as the prompt tail.
    for cmd in ("help", "ver", "pwd", "ls", "cat", "init"):
        if text.count(cmd) < 2:
            problems.append("'%s' was not echoed back" % cmd)
    for want in ("builtins: help echo pwd cd ls cat pid ver exit",
                 "VoidOS 1.0 ABI 1",
                 "Hello, VoidOS!",          # VFS read through the shell
                 "[exit 42]",               # fork+exec+wait of a real image
                 "clipped fill reply: PASS"):
        if want not in text:
            problems.append("missing reply: %r" % want)

    if problems:
        for p in problems:
            print("FAIL:", p)
        print("--- log tail ---")
        print("\n".join(text.split("\n")[-25:]))
        return 1
    print("OK: simshell accepted typed input and answered every command")
    return 0

if __name__ == "__main__":
    sys.exit(main())
