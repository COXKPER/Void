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

def wait_for_log(path, text, timeout=10, start_pos=0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if text in read_log(path)[start_pos:]:
            return True
        time.sleep(0.1)
    return text in read_log(path)[start_pos:]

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
        replies = [
            ("help", "builtins: help echo pwd cd ls cat pid ver free df lsfs PATH shutdown reboot poweroff exit"),
            ("ver", "VoidOS 1.0 ABI 1"),
            ("pwd", "/"),
            ("free", "MemTotal:"),
            ("cat /proc/cmdline", "simshell:"),
            ("cat /proc/uptime", "."),
            ("cat /proc/cpuinfo", "architecture: x86_64"),
            ("ls /dev", "null"),
            ("cat /dev/null", "simshell:/$ "),
            ("df", "No block devices are mounted."),
            ("lsfs", "newc initrd /boot: read-only archive"),
            ("cd /Devices", "simshell:/dev$ "),
            ("pwd", "/dev"),
            ("cd /", "simshell:/$ "),
            ("ls", "hello.txt"),
            ("cat /hello.txt", "Hello, VoidOS!"),
            ("cpurend_test", "not found in PATH"),
        ]
        for cmd, reply in replies:
            pos = len(read_log(log))
            type_line(proc, cmd)
            if not wait_for_log(log, cmd, 10, pos):
                print("FAIL: command not echoed: %r" % cmd)
                print("--- log tail ---")
                print("\\n".join(read_log(log).splitlines()[-50:]))
                return 1
            if reply and not wait_for_log(log, reply, 10, pos):
                print("FAIL: missing reply: %r" % reply)
                print("--- log tail ---")
                print("\n".join(read_log(log).splitlines()[-30:]))
                return 1
            wait_for_log(log, "simshell:", 10, pos)
            time.sleep(0.2)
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
    for cmd in ("help", "ver", "pwd", "free", "df", "lsfs", "cd", "ls", "cat"):
        if text.count(cmd) < 2:
            problems.append("'%s' was not echoed back" % cmd)
    for want in ("builtins: help echo pwd cd ls cat pid ver free df lsfs PATH shutdown reboot poweroff exit",
                 "VoidOS 1.0 ABI 1",
                 "No block devices are mounted.",
                 "Hello, VoidOS!",          # VFS read through the shell
                 "MemTotal:",
                 "architecture: x86_64"):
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
