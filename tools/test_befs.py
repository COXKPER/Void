#!/usr/bin/env python3
"""Boot the ISO twice against the same BeFS disk and require the kernel's
BeFS self-test to pass both times, with the persistence counter advancing.

Boot 1 writes the counter file, boot 2 reads it back and rewrites it. A
counter of 2 proves the data actually reached the virtio-blk medium instead
of living in a RAM cache, and covers superblock parsing, inode allocation,
B+tree directory insert/lookup, datastream write, and the bitmap.

Usage: python3 tools/test_befs.py [--iso build/voidos.iso] [--disk build/befs_disk.img] [--wait 40]
Exit: 0 on PASS, 1 otherwise.
"""
import argparse
import re
import subprocess
import sys
import tempfile
import time

COUNTER = re.compile(r"\[BEFS-TEST\] boot counter (\d+)")
VERDICT = re.compile(r"\[BEFS-TEST\] (PASS|FAIL)")

def boot(iso, disk, wait):
    """Run one QEMU boot; return (log_text, counter, verdict)."""
    log = tempfile.NamedTemporaryFile(suffix=".log", delete=False).name
    out = open(log, "w+")
    proc = subprocess.Popen(
        ["qemu-system-x86_64", "-M", "q35", "-m", "256M",
         "-cdrom", iso,
         "-drive", "file=%s,format=raw,if=none,id=befsdisk" % disk,
         "-device", "virtio-blk-pci,drive=befsdisk",
         "-serial", "file:%s" % log, "-display", "none", "-monitor", "none",
         "-no-reboot"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    deadline = time.time() + wait
    text = ""
    try:
        while time.time() < deadline:
            out.seek(0)
            text = out.read()
            if VERDICT.search(text):
                # give the log a moment to flush the trailing lines
                time.sleep(0.5)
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
    counter = COUNTER.search(text)
    verdict = VERDICT.search(text)
    return text, int(counter.group(1)) if counter else None, verdict.group(1) if verdict else None

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--iso", default="build/voidos.iso")
    ap.add_argument("--disk", default="build/befs_disk.img")
    ap.add_argument("--wait", type=int, default=40)
    args = ap.parse_args()

    failures = 0
    counters = []
    for index in (1, 2):
        text, counter, verdict = boot(args.iso, args.disk, args.wait)
        for line in text.splitlines():
            if "[BEFS" in line or "[PCI] 00:" in line:
                print("boot%d | %s" % (index, line.strip()))
        if verdict is None:
            print("FAIL: boot %d produced no [BEFS-TEST] verdict" % index)
            failures += 1
        elif verdict != "PASS":
            print("FAIL: boot %d self-test reported FAIL" % index)
            failures += 1
        if counter is None:
            print("FAIL: boot %d produced no persistence counter" % index)
            failures += 1
        else:
            counters.append(counter)

    if len(counters) == 2:
        if counters[1] != counters[0] + 1:
            print("FAIL: counter did not advance across boots (%s)" % counters)
            failures += 1
        elif counters[1] < 2:
            print("FAIL: counter never reached 2 (%s)" % counters)
            failures += 1

    if failures:
        print("FAIL: %d BeFS check(s) failed" % failures)
        return 1
    print("PASS: BeFS mounted, round-trip clean, counter persisted %s" % counters)
    return 0

if __name__ == "__main__":
    sys.exit(main())
