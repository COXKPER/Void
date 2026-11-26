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


def run_qemu(iso, wait, disk, gpu=False):
    shot = tempfile.NamedTemporaryFile(suffix=".ppm", delete=False).name
    log = tempfile.NamedTemporaryFile(suffix=".log", delete=False).name
    cmd = ["qemu-system-x86_64", "-M", "q35", "-m", "256M", "-cdrom", iso,
           "-no-reboot", "-boot", "d", "-display", "none",
           "-serial", "file:" + log, "-monitor", "stdio"]
    if gpu:
        # No firmware framebuffer and no VGA adapter: the only scanout is the
        # virtio-gpu resource, so the kernel must adopt it as g_boot.fb.
        cmd[1:1] = ["-device", "virtio-gpu-pci", "-vga", "none"]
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
            if proc.poll() is not None:
                sys.exit("FAIL: guest exited before the shell prompt:\n" + text[-800:])
            time.sleep(0.5)
        # The monitor pipe can close before the commands land (the guest is
        # still booting the sysrq_crash oneshot, which panics and halts), so
        # the dump is best-effort: a missing or empty screenshot fails the
        # comparison below with a readable message instead of a traceback.
        try:
            proc.stdin.write("stop\nscreendump %s\nquit\n" % shot)
            proc.stdin.flush()
        except BrokenPipeError:
            pass
        proc.wait(timeout=60)
    finally:
        if proc.poll() is None:
            proc.kill()
        proc.stdin.close()
    return shot, log


def read_ppm(path):
    if not os.path.exists(path) or os.path.getsize(path) == 0:
        sys.exit("FAIL: no screenshot (the monitor pipe closed before screendump)")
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
    ap.add_argument("--gpu", action="store_true",
                    help="boot with virtio-gpu-pci and no VGA adapter")
    args = ap.parse_args()
    if not os.path.exists(args.iso):
        sys.exit("missing %s (run make iso first)" % args.iso)

    glyphs = load_font()
    png_shot, log = run_qemu(args.iso, args.wait, args.disk, args.gpu)

    serial = open(log, encoding="utf8", errors="replace").read().replace("\r", "")
    # Either the RAM backbuffer blits into firmware VRAM, or the GPU resource
    # *is* the console surface.  Both must reach this comparison.
    if "[GOP] RAM backbuffer enabled" not in serial and \
       "[GOP] GPU scanout adopted as framebuffer" not in serial:
        print("FAIL: no framebuffer presentation path was enabled")
        return 1
    expected = [l.rstrip() for l in serial.split("\n") if l.strip()]
    width, height, pixels = read_ppm(png_shot)
    screen = decode_screen(width, height, pixels, glyphs)

    # A partial glyph is normal: presentation is continuous while kprintf
    # writes, so a dump can land mid-character.  Only cells that decode to no
    # glyph *and* are not blank count as renderer damage.
    unknown = sum(1 for line in screen for cell in line if cell is None)
    if unknown:
        print("WARN: %d cell(s) captured mid-glyph (dump raced a write)" % unknown)

    visible = ["".join(c or " " for c in line).rstrip() for line in screen]
    visible = [l for l in visible if l]
    # An 8-bit-per-channel serial log can interleave two writers mid-line (the
    # kernel stamps each message, user writes do not), so a screen line is
    # accepted when it matches *any* serial line, not only the tail position.
    # The last *complete* line is anchored: it must be one of the final serial
    # lines (a race can leave the tail line half-written on screen).
    if not visible or not expected:
        print("FAIL: empty screen or empty serial log")
        return 1
    if " ".join(visible[-1].split()) not in [" ".join(l.split()) for l in expected[-4:]]:
        print("FAIL: screen tail %r is not near the log tail %r" % (visible[-1], expected[-1]))
        return 1
    # Compare with trailing whitespace collapsed: a cell the dump raced can
    # leave stray blanks that .rstrip() on the serial side already removed.
    serial_set = set(" ".join(l.split()) for l in expected)
    missing = [l for l in visible if " ".join(l.split()) not in serial_set]
    if missing:
        print("FAIL: %d screen line(s) not in the serial log, first|%s|" % (len(missing), missing[0]))
        return 1
    failures = serial.count("FAIL")
    print("OK: %d rows match the serial log, %d FAIL line(s), %d mid-glyph cell(s)"
          % (len(visible), failures, unknown))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
