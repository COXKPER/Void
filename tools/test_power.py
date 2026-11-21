#!/usr/bin/env python3
"""Smoke-test power syscalls under QEMU with -no-reboot for observable reset exit."""
import argparse
import subprocess
import tempfile
import time


def run(iso, command, marker, timeout):
    log = tempfile.NamedTemporaryFile(suffix=".log", delete=False).name
    def read_log():
        with open(log, encoding="utf8", errors="replace") as source:
            return source.read()
    proc = subprocess.Popen(
        ["qemu-system-x86_64", "-M", "q35", "-m", "256M", "-cdrom", iso,
         "-no-reboot", "-boot", "d", "-display", "none",
         "-serial", "file:" + log, "-monitor", "stdio"],
        stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL, text=True)
    try:
        deadline = time.time() + timeout
        while time.time() < deadline:
            text = read_log()
            if "simshell:" in text and "simshell:/$ " in text:
                break
            if proc.poll() is not None:
                raise RuntimeError("QEMU exited before shell prompt: " + text[-1000:])
            time.sleep(.25)
        else:
            raise RuntimeError("timed out waiting for shell prompt")

        for ch in command:
            key = {" ": "spc"}.get(ch, ch)
            proc.stdin.write("sendkey %s 20\n" % key)
            proc.stdin.flush()
            time.sleep(.12)
        proc.stdin.write("sendkey ret 20\n")
        proc.stdin.flush()
        deadline = time.time() + 15
        saw_marker = False
        while time.time() < deadline:
            text = read_log()
            if marker in text:
                saw_marker = True
            if proc.poll() is not None:
                if command == "reboot" and saw_marker:
                    print("OK: reboot command reset QEMU (-no-reboot exited it)")
                    return
                if command != "reboot" and saw_marker:
                    print("OK: %s command powered off QEMU" % command)
                    return
                raise RuntimeError("QEMU exited without %s" % marker)
            time.sleep(.25)
        text = read_log()
        if command != "reboot" and "[POWER] ACPI poweroff unavailable; halted" in text:
            raise RuntimeError("poweroff reached CPU halt fallback, QEMU did not exit cleanly")
        raise RuntimeError("QEMU did not reset/poweroff for %s" % command)
    finally:
        if proc.poll() is None:
            proc.kill()
        proc.stdin.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--iso", default="build/voidos.iso")
    ap.add_argument("--wait", type=int, default=60)
    args = ap.parse_args()
    for command in ("reboot", "poweroff", "shutdown"):
        try:
            run(args.iso, command, "[POWER] " + ("reboot requested" if command == "reboot" else "poweroff requested"), args.wait)
        except Exception as exc:
            raise SystemExit("FAIL: %s" % exc)


if __name__ == "__main__":
    main()
