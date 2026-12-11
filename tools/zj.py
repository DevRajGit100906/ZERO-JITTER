"""Shared by the host-side tools: how to boot the kernel and how to read its disk."""
import os, shlex, struct, subprocess, threading
from mkdisk import SB_MAGIC, crc32c

REC_MAGIC, TYPE_COMMIT = 0x5A4A5245, 0xC0
ORDERS, EVENTS, DIGEST = 1, 2, 3


def qemu_cmd(kernel, args, disk=None, cpus=4, mem="256M", cpu=None):
    cmd = shlex.split(os.environ.get("QEMU", "qemu-system-riscv64"))
    cmd += ["-machine", "virt", "-smp", str(cpus), "-m", mem, "-nographic", "-bios", "default",
            "-kernel", kernel, "-global", "virtio-mmio.force-legacy=false", "-append", args]
    if cpu:
        cmd += ["-cpu", cpu]
    if disk:
        cmd += ["-drive", f"file={disk},if=none,format=raw,id=d0",
                "-device", "virtio-blk-device,drive=d0,bus=virtio-mmio-bus.0"]
    return cmd


def boot(kernel, args, disk=None, cpus=4, mem="256M", timeout=120, stdin=None, cpu=None):
    """Run to power-off. Returns (output, timed_out). stdin is typed once the shell is up:
    initialising a UART clears its FIFO, so anything typed earlier would be lost."""
    p = subprocess.Popen(qemu_cmd(kernel, args, disk, cpus, mem, cpu), stdin=subprocess.PIPE if stdin else subprocess.DEVNULL,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    late = threading.Event()
    timer = threading.Timer(timeout, lambda: (late.set(), p.kill()))
    timer.start()
    out = b""
    while chunk := p.stdout.read1(65536):
        out += chunk
        if stdin and b"zj shell" in out:
            p.stdin.write(stdin)
            p.stdin.flush()
            stdin = None
    p.wait()
    timer.cancel()
    return clean(out), late.is_set()


def clean(raw):
    text = raw.decode("utf-8", "replace").replace("\r", "")
    at = text.find("Zero-Jitter on")                # drop the firmware's banner
    return text[at:] if at >= 0 else text


def read_log(image, check=True):
    """An independent reader for kernel/olog.c's format, so that a bug in the kernel's
    recovery cannot hide itself. Yields (seq, type, payload) for committed records.
    check=False skips the checksums, which pure Python makes slow on a gigabyte."""
    with open(image, "rb") as f:
        magic, _, _, log_start, log_sectors = struct.unpack("<8sQQQQ", f.read(40))
        if magic != b"ZJDISK1\0":
            raise ValueError("no disk label")
        base, end = log_start * 512, log_sectors * 512
        sbs = []
        for i in (0, 1):
            f.seek(base + i * 512)
            s = f.read(40)
            fields = struct.unpack("<QQQQII", s)
            if fields[0] == SB_MAGIC and fields[5] == crc32c(s[:36]):
                sbs.append(fields)
        if not sbs:
            raise ValueError("no valid log superblock")
        max_epoch = max(sbs, key=lambda x: x[1])[4]
        pos, seq, epoch, pending = 8 * 512, 0, 0, []
        while pos + 32 <= end:
            f.seek(base + pos)
            h = f.read(32)
            m, crc, rseq, length, kind, rep, pad = struct.unpack("<IIQIIII", h)
            if m == 0 and pos % 512:
                pos = (pos + 511) & ~511
                continue
            commit = kind == TYPE_COMMIT
            if m != REC_MAGIC or length > 32768 or not epoch <= rep <= max_epoch:
                break
            if rseq != (seq if commit else seq + 1) or (commit and (pos % 512 or length)):
                break
            payload = f.read(length)
            if check and crc32c(payload, crc32c(h[:4] + b"\0\0\0\0" + h[8:])) != crc:
                break
            epoch = rep
            if commit:
                yield from pending
                pending = []
                pos += 512
            else:
                seq += 1
                pending.append((rseq, kind, payload))
                pos += (32 + length + 7) & ~7
