#!/usr/bin/env python3
"""Boot the ISO headless and verify /proc/sysrq end to end on COM1.

Phase 1: the sysrq_test.elf oneshot exercises 'm', 't', 's', the rejection
paths, and the /proc/sysrq-trigger alias; we require its [SYSRQ] PASS verdict
and the observable dump lines it triggers.

Phase 2: a second boot with crash=1 selects /etc/crash.conf, whose oneshot
writes 'c' to /proc/sysrq; the kernel must kpanic with a full register snapshot
and stack walk.  We require the panic banner, the SysRq message, a 16-digit RIP,
and the stack trace on COM1.  (The crash oneshot is kept out of the normal test
manifest so the suite can reach the shell.)

Usage: python3 tools/test_sysrq.py [--iso build/voidos-test.iso] [--disk build/befs_disk.img]
Exit: 0 on PASS, 1 otherwise.
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
import time

VERDICT = re.compile(r"\[SYSRQ\] (PASS|FAIL)")


def boot(iso, disk, wait):
    """Run one QEMU boot; return the serial log text."""
    log = tempfile.NamedTemporaryFile(suffix=".log", delete=False).name
    out = open(log, "w+")
    cmd = ["qemu-system-x86_64", "-M", "q35", "-m", "256M", "-cdrom", iso]
    if disk and os.path.exists(disk):
        cmd += ["-drive", "file=%s,format=raw,if=none,id=befsdisk" % disk,
                "-device", "virtio-blk-pci,drive=befsdisk"]
    cmd += ["-serial", "file:%s" % log, "-display", "none",
            "-monitor", "none", "-no-reboot"]
    proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL)
    deadline = time.time() + wait
    text = ""
    try:
        while time.time() < deadline:
            out.seek(0)
            text = out.read()
            if VERDICT.search(text) or "KERNEL PANIC" in text:
                time.sleep(1.0)
                out.seek(0)
                text = out.read()
                break
            if proc.poll() is not None:
                out.seek(0)
                text = out.read()
                break
            time.sleep(0.25)
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
        out.close()
    return text


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--iso", default="build/voidos-test.iso")
    ap.add_argument("--crash-iso", default="build/voidos-crash.iso")
    ap.add_argument("--disk", default="build/befs_disk.img")
    # The suite early-exits the moment a verdict appears, so a generous cap costs
    # nothing on success.  It only has to outlast the whole manifest on TCG,
    # where the BeFS stress tests alone run for minutes.
    ap.add_argument("--wait", type=int, default=600)
    args = ap.parse_args()
    for path in (args.iso, args.crash_iso):
        if not os.path.exists(path):
            sys.exit("missing %s (run make build/voidos-test.iso build/voidos-crash.iso)" % path)

    failures = 0

    # ── phase 1: non-fatal sysrq commands ──────────────────────────────
    text = boot(args.iso, args.disk, args.wait)
    for line in text.splitlines():
        if "[SYSRQ]" in line:
            print("phase1 | %s" % line.strip())
    if "[SysRq] MemTotal=" not in text:
        print("FAIL: 'm' memory dump missing from serial log")
        failures += 1
    if "[SysRq] PID=" not in text:
        print("FAIL: 't' task dump missing from serial log")
        failures += 1
    if "[SysRq] sync complete" not in text:
        print("FAIL: 's' sync completion line missing")
        failures += 1
    if not VERDICT.search(text):
        print("FAIL: sysrq_test produced no verdict")
        failures += 1
    elif VERDICT.search(text).group(1) != "PASS":
        print("FAIL: sysrq_test verdict FAIL")
        failures += 1

    # ── phase 2: fatal 'c' trigger via the crash manifest's oneshot ────
    # build/voidos-crash.iso is the same kernel+initrd with `crash=1` on the
    # cmdline, so init selects /etc/crash.conf.  Patching limine.conf inside an
    # existing ISO with xorriso drops the El Torito boot record, so the image is
    # built from scratch by the Makefile target instead.
    text2 = boot(args.crash_iso, args.disk, args.wait)
    if "KERNEL PANIC" not in text2:
        print("FAIL: phase2 panic banner missing on COM1")
        failures += 1
    if "SysRq: Triggering a crash" not in text2:
        print("FAIL: phase2 SysRq message missing")
        failures += 1
    if not re.search(r"RIP\s*=\s*0x[0-9a-f]{16}", text2):
        print("FAIL: phase2 register dump missing (RIP)")
        failures += 1
    if "Stack trace:" not in text2:
        print("FAIL: phase2 stack trace missing")
        failures += 1
    if "[SYSRQ-CRASH] FAIL" in text2:
        print("FAIL: phase2 crash trigger reported panic did not fire")
        failures += 1
    print("phase2 | panic banner + registers + stack trace verified on COM1"
          if "KERNEL PANIC" in text2 and "Stack trace:" in text2
          else "phase2 | incomplete")

    print("PASS" if not failures else "FAIL")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
