#!/usr/bin/env python3
"""Boot the ISO headless with a virtio-blk disk and require the sector
round-trip self-test to pass.

The driver writes a pattern into the last sector, flushes, reads it back and
restores the original contents, so a passing log proves real block I/O over
the virtio queue rather than a cached/mocked path.

Usage: python3 tools/test_blk.py [--iso build/voidos.iso] [--wait 30]
Exit: 0 on PASS, 1 otherwise.
"""
import argparse
import os
import subprocess
import sys
import tempfile
import time

DISK_BYTES = 16 << 20


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--iso", default="build/voidos.iso")
    ap.add_argument("--wait", type=int, default=30)
    args = ap.parse_args()

    disk = tempfile.NamedTemporaryFile(suffix=".img", delete=False).name
    with open(disk, "wb") as f:
        f.truncate(DISK_BYTES)
    log = tempfile.NamedTemporaryFile(suffix=".log", delete=False).name
    out = open(log, "w+")
    proc = subprocess.Popen(
        ["qemu-system-x86_64", "-M", "q35", "-m", "256M",
         "-cdrom", args.iso,
         "-drive", "file=%s,format=raw,if=none,id=disk" % disk,
         "-device", "virtio-blk-pci,drive=disk",
         "-serial", "file:%s" % log, "-display", "none", "-monitor", "none",
         "-no-reboot"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    verdict = None
    deadline = time.time() + args.wait
    try:
        while time.time() < deadline:
            if proc.poll() is not None:
                break
            out.seek(0)
            text = out.read()
            if "[VBLK-TEST] sector round-trip PASS" in text:
                verdict = True
                break
            if "[VBLK-TEST]" in text and "FAIL" in text:
                verdict = False
                break
            time.sleep(0.25)
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
        out.seek(0)
        text = out.read()
        out.close()

    for line in text.splitlines():
        if "[PCI] 00:" in line or "VBLK" in line:
            print(line.strip())
    if verdict is None:
        print("FAIL: no virtio-blk round-trip verdict within %ds" % args.wait)
        print("serial log: %s" % log)
        return 1
    os.unlink(disk)
    if not verdict:
        print("serial log: %s" % log)
        return 1
    print("PASS: virtio-blk sector round-trip")
    os.unlink(log)
    return 0


if __name__ == "__main__":
    sys.exit(main())
