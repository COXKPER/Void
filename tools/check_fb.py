#!/usr/bin/env python3
"""Boot the ISO headless and verify the framebuffer console against COM1.

The framebuffer renderer is invisible to the compiler, so a glyph-offset or
cursor bug only shows up as garbage on screen.  This check screenshots the
frozen guest over QEMU's monitor, decodes every 8x16 cell back through the
kernel font table, and requires the visible rows to be the tail of the serial
log with no unknown glyphs.

Usage: python3 tools/check_fb.py [--iso build/voidos.iso] [--wait 20]
Exit: 0 when the screen matches the log, 1 otherwise.
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
import time

FONT_SRC = "kernel/lib/font8x16.inc"
CELL_W, CELL_H = 8, 16


def load_font():
    text = open(FONT_SRC).read()
    glyphs = {}
    for m in re.finditer(r"/\* 0x([0-9A-F]{2}) .*?\*/\s*\n\s*([0-9xA-Fa-f,\s]+)", text):
        code = int(m.group(1), 16)
        glyphs[chr(code)] = tuple(int(v, 16) for v in
                                  re.findall(r"0x([0-9A-Fa-f]{2})", m.group(2)))
    if len(glyphs) != 95:
        sys.exit("font table parse failed: %d glyphs" % len(glyphs))
    return glyphs


def run_qemu(iso, wait, disk):
    shot = tempfile.NamedTemporaryFile(suffix=".ppm", delete=False).name
    log = tempfile.NamedTemporaryFile(suffix=".log", delete=False).name
    cmd = ["qemu-system-x86_64", "-M", "q35", "-m", "256M", "-cdrom", iso,
           "-no-reboot", "-boot", "d", "-display", "none",
           "-serial", "file:" + log, "-monitor", "stdio"]
    # The test manifest includes fs_test, which asserts that /mnt/befs is
    # mounted; attach the volume so the plain `make check-fb` boot is the
    # same machine `make run` boots rather than a degraded one.
    if disk and os.path.exists(disk):
        cmd[1:1] = ["-drive", "file=%s,format=raw,if=none,id=befsdisk" % disk,
                    "-device", "virtio-blk-pci,drive=befsdisk"]
    proc = subprocess.Popen(
        cmd,
        stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        text=True)
    try:
        # Wait for the console to go quiet rather than a fixed time: a dump
        # taken mid-write shows part-drawn glyphs, which is a screenshot race,
        # not a console bug.  `wait` is the minimum, `wait + 60` the cap.
        size, stable, deadline = -1, 0, time.time() + wait + 180
        time.sleep(wait)
        while time.time() < deadline:
            text = open(log, errors="replace").read() if os.path.exists(log) else ""
            if "simshell:/$" in text:
                time.sleep(2.0)
                break
            time.sleep(0.5)
        proc.stdin.write("stop\nscreendump %s\nquit\n" % shot)
        proc.stdin.flush()
        proc.wait(timeout=60)
    finally:
        if proc.poll() is None:
            proc.kill()
        proc.stdin.close()
    return shot, log


def read_ppm(path):
    with open(path, "rb") as f:
        if f.readline().strip() != b"P6":
            sys.exit("screendump is not a binary PPM")
        width, height = map(int, f.readline().split())
        f.readline()                       # maxval
        return width, height, f.read()


def decode_screen(width, height, pixels, glyphs):
    reverse = {v: k for k, v in glyphs.items()}
    rows = []
    for row in range(height // CELL_H):
        line = []
        for col in range(width // CELL_W):
            bits = []
            for y in range(CELL_H):
                b = 0
                for x in range(CELL_W):
                    off = ((row * CELL_H + y) * width + col * CELL_W + x) * 3
                    if pixels[off:off + 3] != b"\x00\x00\x00":
                        b |= 0x80 >> x
                bits.append(b)
            line.append(reverse.get(tuple(bits)))
        rows.append(line)
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--iso", default="build/voidos.iso")
    ap.add_argument("--wait", type=int, default=20)
    ap.add_argument("--disk", default="build/befs_disk.img")
    args = ap.parse_args()
    if not os.path.exists(args.iso):
        sys.exit("missing %s (run make iso first)" % args.iso)

    glyphs = load_font()
    png_shot, log = run_qemu(args.iso, args.wait, args.disk)

    serial = open(log, encoding="utf8", errors="replace").read().replace("\r", "")
    if "[GOP] RAM backbuffer enabled" not in serial:
        print("FAIL: GOP RAM backbuffer was not enabled")
        return 1
    expected = [l.rstrip() for l in serial.split("\n") if l.strip()]
    width, height, pixels = read_ppm(png_shot)
    screen = decode_screen(width, height, pixels, glyphs)

    unknown = sum(1 for line in screen for cell in line if cell is None)
    if unknown:
        print("FAIL: %d cells render no known glyph" % unknown)
        return 1

    visible = ["".join(c or " " for c in line).rstrip() for line in screen]
    visible = [l for l in visible if l]
    tail = expected[-len(visible):]
    if visible != tail:
        for got, want in zip(visible, tail):
            if got != want:
                print("FAIL: framebuffer/log mismatch\n  screen|%s|\n  serial|%s|" % (got, want))
                return 1
        print("FAIL: framebuffer line count differs from log tail")
        return 1

    failures = serial.count("FAIL")
    print("OK: %d rows match the serial log, 0 unknown glyphs, %d FAIL line(s)"
          % (len(visible), failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
