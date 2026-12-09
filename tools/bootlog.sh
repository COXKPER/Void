#!/bin/sh
# Boot the test ISO headless and dump serial to build/boot.log.
# Kills any previous qemu first (the disk image refuses a second writer),
# waiting until the process is really gone so the lock is released.
set -e
cd "$(dirname "$0")/.."
pkill -f 'qemu-system-x86[_]64' 2>/dev/null || true
for _ in 1 2 3 4 5 6 7 8 9 10; do
    pgrep -f 'qemu-system-x86[_]64' >/dev/null || break
    sleep 1
done
rm -f build/boot.log
exec timeout "${2:-400}" qemu-system-x86_64 -M q35 -m 256M \
    -cdrom "${1:-build/voidos-test.iso}" \
    -drive file=build/befs_disk.img,format=raw,if=none,id=befsdisk \
    -device virtio-blk-pci,drive=befsdisk \
    -serial file:build/boot.log -display none -monitor none -no-reboot \
    >/tmp/q.out 2>&1
