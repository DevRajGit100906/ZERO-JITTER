#!/usr/bin/env python3
"""Build a disk image: label, file system (kernel/fs.c's layout), order log (kernel/olog.c's).

    mkdisk.py out.img [--fs-mb 16] [--log-mb 32] [/path/on/disk=host/file ...]

The image is sparse, so a large --log-mb costs nothing until it is written.
"""
import argparse, struct

SECTOR, BLOCK = 512, 4096
FS_MAGIC, SB_MAGIC = 0x31305346204A5A, 0x31474F4C4F4A5A
NINODES, NDIRECT, NINDIRECT = 1024, 12, BLOCK // 4
T_FILE, T_DIR = 1, 2

_crc = []
for i in range(256):
    c = i
    for _ in range(8):
        c = (c >> 1) ^ 0x82F63B78 if c & 1 else c >> 1
    _crc.append(c)


def crc32c(data, crc=0):
    crc ^= 0xFFFFFFFF
    for b in data:
        crc = _crc[(crc ^ b) & 0xFF] ^ (crc >> 8)
    return crc ^ 0xFFFFFFFF


class FS:
    def __init__(self, nblocks):
        self.n = nblocks
        if nblocks > BLOCK * 8:
            raise SystemExit("file system larger than one bitmap block can describe (128 MiB)")
        self.itable = 3
        self.data = self.itable + NINODES * 128 // BLOCK
        self.blocks = {}
        self.dbmap, self.ibmap = bytearray(BLOCK), bytearray(BLOCK)
        self.next_block, self.next_ino = self.data, 1
        for b in range(self.data):
            self.dbmap[b // 8] |= 1 << b % 8
        self.ibmap[0] |= 1                          # inode 0 means "none"
        self.inodes = {}
        self.dirs = {"/": (self.inode(T_DIR), [])}

    def inode(self, kind):
        i = self.next_ino
        self.next_ino += 1
        self.ibmap[i // 8] |= 1 << i % 8
        self.inodes[i] = [kind, 0, []]
        return i

    def block(self, data):
        b = self.next_block
        self.next_block += 1
        if b >= self.n:
            raise SystemExit("file system full")
        self.dbmap[b // 8] |= 1 << b % 8
        self.blocks[b] = data.ljust(BLOCK, b"\0")
        return b

    def fill(self, ino, data):
        if len(data) > (NDIRECT + NINDIRECT) * BLOCK:
            raise SystemExit("file too large")
        self.inodes[ino][1] = len(data)
        self.inodes[ino][2] = [self.block(data[o:o + BLOCK]) for o in range(0, len(data), BLOCK)]

    def mkdir(self, path):
        if path in self.dirs:
            return
        parent, name = path.rsplit("/", 1)
        self.mkdir(parent or "/")
        ino = self.inode(T_DIR)
        self.dirs[path] = (ino, [])
        self.dirs[parent or "/"][1].append((name, ino))

    def add(self, path, data):
        parent, name = path.rsplit("/", 1)
        if len(name) > 27:
            raise SystemExit(f"name too long: {name}")
        self.mkdir(parent or "/")
        ino = self.inode(T_FILE)
        self.fill(ino, data)
        self.dirs[parent or "/"][1].append((name, ino))

    def write(self, f, base):
        for ino, entries in self.dirs.values():
            self.fill(ino, b"".join(struct.pack("<I28s", i, n.encode()) for n, i in entries))
        table = bytearray(NINODES * 128)
        for ino, (kind, size, blocks) in self.inodes.items():
            direct = (blocks[:NDIRECT] + [0] * NDIRECT)[:NDIRECT]
            rest = blocks[NDIRECT:]
            indirect = self.block(struct.pack(f"<{len(rest)}I", *rest)) if rest else 0
            struct.pack_into("<HHIQ12II", table, ino * 128, kind, 1, 0, size, *direct, indirect)
        self.blocks[0] = struct.pack("<QIIIIII", FS_MAGIC, self.n, NINODES, 1, 2, self.itable, self.data)
        self.blocks[1], self.blocks[2] = bytes(self.ibmap), bytes(self.dbmap)
        for i in range(NINODES * 128 // BLOCK):
            self.blocks[self.itable + i] = bytes(table[i * BLOCK:(i + 1) * BLOCK])
        for b, data in self.blocks.items():
            f.seek(base + b * BLOCK)
            f.write(data)


def log_superblock():
    s = struct.pack("<QQQQI", SB_MAGIC, 2, 8, 0, 0)     # generation 2 lives in sector 0
    return s + struct.pack("<I", crc32c(s))


def build(out, files, fs_mb=16, log_mb=32):
    fs_start, fs_sectors = 8, fs_mb * 2048 - 8
    log_start, log_sectors = fs_start + fs_sectors, log_mb * 2048
    fs = FS(fs_sectors // 8)
    for path, data in files:
        fs.add(path, data)
    with open(out, "wb") as f:
        f.truncate((log_start + log_sectors) * SECTOR)
        f.write(struct.pack("<8sQQQQ", b"ZJDISK1", fs_start, fs_sectors, log_start, log_sectors))
        fs.write(f, fs_start * SECTOR)
        f.seek(log_start * SECTOR)
        f.write(log_superblock())


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("files", nargs="*", metavar="PATH=FILE")
    ap.add_argument("--fs-mb", type=int, default=16)
    ap.add_argument("--log-mb", type=int, default=32)
    a = ap.parse_intermixed_args()
    items = []
    for spec in a.files:
        path, _, host = spec.partition("=")
        with open(host, "rb") as fh:
            items.append((path, fh.read()))
    build(a.out, items, a.fs_mb, a.log_mb)
