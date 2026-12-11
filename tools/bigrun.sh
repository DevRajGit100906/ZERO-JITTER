#!/bin/sh
# Phase 8's acceptance test: N orders (default 10 million) through the engine on an
# isolated hart with the full order log on, then compare its event log with the Linux
# build's byte for byte, then rebuild the book from the log. Needs about 2.5 GB in $TMPDIR.
set -e
N=${1:-10000000}
B=${B:-build}
QEMU=${QEMU:-qemu-system-riscv64}
D=$(mktemp -d)
trap 'rm -rf "$D"' EXIT
boot() {
    $QEMU -machine virt -smp 4 -m 1G -nographic -bios default -kernel $B/kernel.elf -global virtio-mmio.force-legacy=false \
        -drive file="$D/disk.img",if=none,format=raw,id=d0 -device virtio-blk-device,drive=d0,bus=virtio-mmio-bus.0 \
        -append "$1" < /dev/null | tr -d '\r' | grep -aE "^(engine|ENGINE|TRAPS|REBUILD|EXIT|PANIC)"
}
python3 tools/mkdisk.py "$D/disk.img" --log-mb $((N / 8000 + 64))
boot "isolate=1-3 run=engine:n=$N:log=1"
$B/linux/engine n=$N events="$D/linux.bin" | grep -E "^(engine|ENGINE)"
python3 tools/olog.py "$D/disk.img" --no-crc --events "$D/zj.bin"
cmp "$D/linux.bin" "$D/zj.bin"
echo "event logs are byte-identical: $(stat -c %s "$D/zj.bin") bytes"
boot "run=engine:rebuild"
