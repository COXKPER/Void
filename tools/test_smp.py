#!/usr/bin/env python3
"""Headless four-core SMP boot smoke test. Checks AP startup and cpuinfo."""
import argparse
import os
import re
import subprocess
import tempfile
import time


def boot(iso, disk, cpus, wait):
    log = tempfile.NamedTemporaryFile(suffix=".log", delete=False).name
    cmd = ["qemu-system-x86_64", "-M", "q35", "-smp", str(cpus), "-m", "256M",
           "-cdrom", iso, "-drive", f"file={disk},format=raw,if=none,id=befsdisk",
           "-device", "virtio-blk-pci,drive=befsdisk", "-serial", f"file:{log}",
           "-display", "none", "-monitor", "none", "-no-reboot"]
    p = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    deadline = time.time() + wait
    text = ""
    try:
        while time.time() < deadline:
            with open(log, errors="replace") as f:
                text = f.read()
            if f"[SMP] started=" in text or "[SMP] no APs" in text:
                # allow the test init process and SMP suite to run
                if "[SMP-TEST]" in text:
                    break
            if p.poll() is not None:
                break
            time.sleep(.25)
    finally:
        p.terminate()
        try:
            p.wait(timeout=5)
        except subprocess.TimeoutExpired:
            p.kill()
    with open(log, errors="replace") as f:
        text = f.read()
    return text


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--iso", default="build/voidos-test.iso")
    ap.add_argument("--disk", default="build/befs_disk.img")
    ap.add_argument("--cpus", type=int, default=4)
    ap.add_argument("--wait", type=int, default=300,
                    help="seconds to wait for the suite; 4 vCPUs under TCG "
                         "are much slower than one, so allow a real budget")
    a = ap.parse_args()
    text = boot(a.iso, a.disk, a.cpus, a.wait)
    for line in text.splitlines():
        if "[SMP" in line or "[ACPI]" in line or "FAULT" in line or "PANIC" in line:
            print(line.strip())
    started = re.search(r"\[SMP\] started=(\d+) online=(\d+) total=(\d+)", text)
    if not started or int(started.group(2)) != a.cpus:
        raise SystemExit("FAIL: expected %d online CPUs" % a.cpus)
    if "[SMP-TEST] PASS" not in text:
        raise SystemExit("FAIL: SMP test suite did not pass")
    print("PASS: %d CPUs online and SMP test passed" % a.cpus)


if __name__ == "__main__":
    main()
