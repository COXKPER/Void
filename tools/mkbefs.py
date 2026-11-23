#!/usr/bin/env python3
"""Build a minimal, valid BeFS (BFS1) volume image.

Layout (all little-endian, 4096-byte blocks):

    block 0          boot block; superblock lives at byte offset 512
    block 1..1+B-1   allocation bitmap, one bit per block, LSB first
    next             root directory inode
    next             root directory B+tree header
    next             root directory B+tree root leaf node
    next             indices inode
    next             indices B+tree header
    next             indices B+tree leaf

A single allocation group is used (ag_shift 13, blocks_per_ag 8192), so a
block number maps to disk offset ``block * block_size`` and the bitmap is
contiguous from block 1.

Usage: python3 tools/mkbefs.py build/befs_disk.img [--size-mb 16] [--check]
"""
import argparse
import struct
import sys

BLOCK_SIZE = 4096
INODE_SIZE = BLOCK_SIZE
SUPER_OFFSET = 512
SUPER_MAGIC1 = 0x42465331  # 'BFS1'
SUPER_MAGIC2 = 0xDD121031
SUPER_MAGIC3 = 0x15B6830E
SUPER_CLEAN = 0x434C454E    # 'CLEN'
BYTE_ORDER_LE = 0x42494745  # 'BIGE'
INODE_MAGIC1 = 0x3BBE0AD9
INODE_IN_USE = 0x00000001
BTREE_MAGIC = 0x69F6C2E8
BTREE_STRING_TYPE = 0
BTREE_NODE_SIZE = 1024
BTREE_NULL = -1
S_IFDIR = 0o040000
S_IFREG = 0o100000
FILE_NAME_TYPE = 0x43535452  # 'CSTR'
FILE_NAME_NAME = 0x13
AG_SHIFT = 13
BLOCKS_PER_AG = 1 << AG_SHIFT
NODE_HEAD = struct.Struct("<qqqHH")          # left, right, overflow, count, keylen
BTREE_HEAD = struct.Struct("<IIIIqqq")       # magic, node_size, levels, type, root, free, max


def align8(value):
    return (value + 7) & ~7


def block_run(group, start, length):
    return struct.pack("<IHH", group, start, length)


def small_data(attr_type, name, data):
    """Serialise one inode small_data attribute (name is bytes)."""
    if isinstance(name, int):
        name = bytes([name])
    return (struct.pack("<IHH", attr_type, len(name), len(data)) + name
            + b"\0" * 3 + data + b"\0")


def data_stream(direct, indirect, size):
    """direct/indirect are lists of (group, start, length) runs."""
    runs = list(direct[:12]) + [(0, 0, 0)] * (12 - len(direct[:12]))
    out = b"".join(block_run(*run) for run in runs)
    direct_blocks = sum(run[2] for run in runs)
    out += struct.pack("<q", direct_blocks * BLOCK_SIZE)
    if indirect:
        out += block_run(*indirect)
        ind_blocks = indirect[2] * BLOCK_SIZE // 8 * 65535
        out += struct.pack("<q", (direct_blocks + ind_blocks) * BLOCK_SIZE)
    else:
        out += block_run(0, 0, 0) + struct.pack("<q", 0)
    out += block_run(0, 0, 0) + struct.pack("<q", 0)   # double indirect
    out += struct.pack("<q", size)
    assert len(out) == 144, len(out)
    return out


def inode(block, mode, flags, parent, ds, attrs=b"", uid=0, gid=0):
    body = struct.pack(
        "<I8sIIIIqq8s8sIII",
        INODE_MAGIC1,
        block_run(block >> AG_SHIFT, block & (BLOCKS_PER_AG - 1), 1),
        uid, gid, mode, flags,
        0, 0,                                    # create/modified time
        block_run(parent >> AG_SHIFT, parent & (BLOCKS_PER_AG - 1), 1),
        block_run(0, 0, 0),                      # attributes inode
        0,                                       # attribute type
        INODE_SIZE, 0)
    body += ds
    body += struct.pack("<qii", 0, 0, 0)         # status change time + pad
    body += attrs
    assert len(body) <= INODE_SIZE
    return body + b"\0" * (INODE_SIZE - len(body))


def btree_header(node_size, root_off, max_size):
    return BTREE_HEAD.pack(BTREE_MAGIC, node_size, 1, BTREE_STRING_TYPE,
                           root_off, BTREE_NULL, max_size)


def btree_node(entries, node_size=BTREE_NODE_SIZE, leaf=True):
    """entries is a list of (key bytes, value int), already sorted."""
    keys = b"".join(k for k, _ in entries)
    lengths = b""
    running = 0
    for k, _ in entries:
        running += len(k)
        lengths += struct.pack("<H", running)
    head = NODE_HEAD.pack(BTREE_NULL, BTREE_NULL,
                          BTREE_NULL if leaf else 0, len(entries), len(keys))
    body = head + keys
    body += b"\0" * (align8(len(body)) - len(body))
    body += lengths
    body += b"".join(struct.pack("<q", v) for _, v in entries)
    assert len(body) <= node_size, (len(body), node_size)
    return body + b"\0" * (node_size - len(body))


def build(path, size_mb):
    num_blocks = size_mb * 1024 * 1024 // BLOCK_SIZE
    bits_per_block = BLOCK_SIZE * 8
    bitmap_blocks = (num_blocks + bits_per_block - 1) // bits_per_block
    if bitmap_blocks != 1:
        sys.exit("image too large for a single bitmap block")

    used = []

    def take(count):
        start = used[-1][0] + used[-1][1] if used else 1 + bitmap_blocks
        used.append((start, count))
        return start

    root_inode = take(1)
    # Header and root node share one block: the header stores root_off=1024,
    # so the node must live at stream offset 1024, not in the next block.
    root_btree = take(1)
    indices_inode = take(1)
    indices_btree = take(1)
    # free space starts after the metadata
    free_start = used[-1][0] + used[-1][1]

    bitmap = bytearray(BLOCK_SIZE)
    # Bit i covers block i+1, so block 0 has no bit; every metadata block
    # including the bitmap itself must be marked or the allocator hands out
    # the bitmap as free space.
    for b in range(1, free_start):
        bitmap[b >> 3] |= 1 << (b & 7)

    root_ds = data_stream([(0, root_btree, 1)], None, BLOCK_SIZE)
    indices_ds = data_stream([(0, indices_btree, 1)], None, BLOCK_SIZE)
    name_attr = small_data(FILE_NAME_TYPE, FILE_NAME_NAME, b"befs\0")

    image = bytearray(num_blocks * BLOCK_SIZE)

    def put(block, data, offset=0):
        off = block * BLOCK_SIZE + offset
        image[off:off + len(data)] = data

    sb = bytearray(SUPER_OFFSET)
    sb += struct.pack("<32sIIIIQQIIIIII", b"VoidOS", SUPER_MAGIC1,
                      BYTE_ORDER_LE, BLOCK_SIZE, 12, num_blocks, free_start,
                      INODE_SIZE, SUPER_MAGIC2, BLOCKS_PER_AG, AG_SHIFT, 1,
                      SUPER_CLEAN)
    sb += block_run(0, 0, 0) + struct.pack("<qq", 0, 0) + struct.pack("<I", SUPER_MAGIC3)
    sb += block_run(0, root_inode, 1) + block_run(0, indices_inode, 1)
    sb += b"\0" * (BLOCK_SIZE - len(sb))
    put(0, sb)
    put(1, bytes(bitmap))
    put(root_inode, inode(root_inode, S_IFDIR | 0o755, INODE_IN_USE,
                          root_inode, root_ds, name_attr))
    put(indices_inode, inode(indices_inode, S_IFREG | 0o600, INODE_IN_USE,
                             root_inode, indices_ds, name_attr))
    for base in (root_btree, indices_btree):
        put(base, btree_header(BTREE_NODE_SIZE, BTREE_NODE_SIZE, BLOCK_SIZE))
        put(base, btree_node([]), BTREE_NODE_SIZE)

    with open(path, "wb") as f:
        f.write(image)
    print("wrote %s: %d blocks, %d used, root inode @%d"
          % (path, num_blocks, free_start, root_inode))


def check(path):
    with open(path, "rb") as f:
        data = f.read()
    sb = data[SUPER_OFFSET:SUPER_OFFSET + 512]
    name = sb[:32].split(b"\0")[0]
    magic1, order, bsize, shift, nblocks, used = struct.unpack_from("<IIIIQQ", sb, 32)
    inode_size, magic2, bpa, agshift, nags, flags = struct.unpack_from("<IIIIII", sb, 64)
    magic3 = struct.unpack_from("<I", sb, 112)[0]
    root = struct.unpack_from("<IHH", sb, 116)
    assert magic1 == SUPER_MAGIC1 and magic2 == SUPER_MAGIC2 and magic3 == SUPER_MAGIC3
    assert bsize == BLOCK_SIZE and shift == 12 and 1 << shift == bsize
    assert inode_size == INODE_SIZE and flags == SUPER_CLEAN
    assert len(data) == nblocks * bsize
    root_off = root[1] * bsize
    root_inode = data[root_off:root_off + INODE_SIZE]
    assert struct.unpack_from("<I", root_inode)[0] == INODE_MAGIC1
    mode = struct.unpack_from("<I", root_inode, 20)[0]
    assert mode & 0o170000 == S_IFDIR, oct(mode)
    ds_off = 72
    run = struct.unpack_from("<IHH", root_inode, ds_off)
    assert run[1] == root_off // bsize + 1, (run, root_off // bsize)
    hdr_off = run[1] * bsize
    hdr = data[hdr_off:hdr_off + BTREE_HEAD.size]
    magic, node_size, _levels, _type, root_off, _free, _max = BTREE_HEAD.unpack(hdr)
    assert magic == BTREE_MAGIC
    assert root_off % node_size == 0, (root_off, node_size)
    node = data[hdr_off + root_off:hdr_off + root_off + node_size]
    left, right, overflow, count, keylen = NODE_HEAD.unpack_from(node)
    assert left == BTREE_NULL and right == BTREE_NULL and overflow == BTREE_NULL
    assert count == 0 and keylen == 0
    print("OK: %s name=%s blocks=%d used=%d root=%d btree@%d node@%d"
          % (path, name.decode(), nblocks, used, root[1], run[1], root_off))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("path", nargs="?", default="build/befs_disk.img")
    ap.add_argument("--size-mb", type=int, default=16)
    ap.add_argument("--check", action="store_true")
    args = ap.parse_args()
    if args.check:
        check(args.path)
    else:
        build(args.path, args.size_mb)
        check(args.path)


if __name__ == "__main__":
    main()
