/* VoidOS — BeFS (BFS1) read/write backend over the virtio block device.
 *
 * On-disk format follows BeOS BFS1 as documented by Haiku's bfs.h and
 * Linux fs/befs:
 *   - superblock at byte 512 of block 0 (PPC layout at byte 0 also accepted)
 *   - block_run = {int32 allocation_group, uint16 start, uint16 length};
 *     block number = (group << ag_shift) + start
 *   - inode is one block, magic 0x3bbe0ad9, a data stream of 12 direct runs
 *     plus indirect and double-indirect, then small_data attributes
 *   - a directory's data stream holds a B+tree string map whose value is the
 *     inode block number of the entry
 *   - allocation bitmap starts at block 1, bit i covers block i + 1, LSB first
 *
 * B+tree node: 28-byte header (left, right, overflow, key count, key bytes),
 * packed keys, a uint16 cumulative key-offset array aligned to 8, then one
 * int64 value per key. Interior nodes store "separator = largest key in the
 * child, value = child offset"; the extra child beyond the last separator is
 * the overflow link. Leaf nodes have overflow == -1.
 */
#include <dev/befs.h>
#include <dev/virtio_blk.h>
#include <void/voidfs.h>
#include <syscall/syscall.h>
#include <mm/kheap.h>
#include <dev/serial.h>
#include <dev/rtc.h>

#define BEFS_SUPER_OFFSET 512u
#define BEFS_SUPER_MAGIC1 0x42465331u  /* 'BFS1' */
#define BEFS_SUPER_MAGIC2 0xdd121031u
#define BEFS_SUPER_MAGIC3 0x15b6830eu
#define BEFS_SUPER_CLEAN 0x434c454eu   /* 'CLEN' */
#define BEFS_BYTEORDER_LE 0x42494745u  /* 'BIGE' */
#define BEFS_INODE_MAGIC 0x3bbe0ad9u
#define BEFS_BTREE_MAGIC 0x69f6c2e8u
#define BEFS_BTREE_NULL (-1LL)
#define BEFS_BTREE_STRING 0u
#define BEFS_DIRECT_BLOCKS 12
#define BEFS_INODE_IN_USE 0x00000001u
#define BEFS_INODE_DELETED 0x00000010u
#define BEFS_FILE_NAME_TYPE 0x43535452u  /* 'CSTR' */
#define BEFS_FILE_NAME_NAME 0x13
#define BEFS_MAX_NAME 255
#define BEFS_NODE_HEAD 28u   /* left, right, overflow (int64) + key count, key bytes (uint16) */
#define BEFS_INODE_DATA 72u
#define BEFS_INODE_SMALL_DATA 232u
#define BEFS_SMALL_DATA_HEAD 8u /* type(4) + name_size(2) + data_size(2) */
#define BEFS_STREAM_SIZE 144u
#define BEFS_XATTR_MAX_DATA 1024u
#define BEFS_BTREE_DEPTH 24
#define S_IFMT 0170000u
#define S_IFDIR 0040000u
#define S_IFREG 0100000u

typedef struct PACKED { int32_t group; uint16_t start, length; } bfs_run_t;
typedef struct PACKED {
    bfs_run_t direct[BEFS_DIRECT_BLOCKS];
    int64_t max_direct_range;
    bfs_run_t indirect;
    int64_t max_indirect_range;
    bfs_run_t double_indirect;
    int64_t max_double_indirect_range;
    int64_t size;
} bfs_stream_t;

typedef struct {
    bool mounted, read_only;
    uint64_t block_size, block_shift, total_blocks, used_blocks;
    uint64_t ag_shift, blocks_per_ag, num_ags, inode_size;
    uint64_t root_block, indices_block;
    uint64_t bitmap_block, bitmap_blocks;
    uint64_t free_hint;
    uint8_t *block_buf;   /* one block of staging for single-block access */
    uint8_t *node_buf;    /* node_size scratch for splits */
    vfs_node_t root;
} befs_t;

static befs_t g_befs;

/* ── little-endian scalars and byte helpers ──────────────────────────── */
static uint16_t ld16(const void *p) { const uint8_t *b = p; return (uint16_t)(b[0] | (b[1] << 8)); }
static uint32_t ld32(const void *p) { const uint8_t *b = p; return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24); }
static uint64_t ld64(const void *p) { return (uint64_t)ld32(p) | ((uint64_t)ld32((const uint8_t *)p + 4) << 32); }
static void st16(void *p, uint16_t v) { uint8_t *b = p; b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
static void st32(void *p, uint32_t v) { uint8_t *b = p; b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24); }
static void st64(void *p, uint64_t v) { st32(p, (uint32_t)v); st32((uint8_t *)p + 4, (uint32_t)(v >> 32)); }
static void bcopy(void *d, const void *s, uint64_t n) { uint8_t *a = d; const uint8_t *b = s; for (uint64_t i = 0; i < n; i++) a[i] = b[i]; }
static void bzero(void *d, uint64_t n) { uint8_t *a = d; for (uint64_t i = 0; i < n; i++) a[i] = 0; }
static bool seq(const char *a, const char *b) { if (!a || !b) return false; while (*a && *a == *b) { a++; b++; } return *a == *b; }
static uint64_t slen(const char *s) { uint64_t n = 0; while (s && s[n]) n++; return n; }
static bool valid_name(const char *s) {
    if (!s || !s[0] || slen(s) > BEFS_MAX_NAME) return false;
    if (seq(s, ".") || seq(s, "..")) return false;
    for (uint64_t i = 0; s[i]; i++) if (s[i] == '/') return false;
    return true;
}

/* ── block I/O ───────────────────────────────────────────────────────── */
static int blk_read(uint64_t block, void *buf, uint32_t count) {
    if (!g_befs.mounted || !virtio_blk_present() || !buf || !count) return -VE_IO;
    if (block >= g_befs.total_blocks || count > g_befs.total_blocks - block) return -VE_INVAL;
    uint64_t sectors = (uint64_t)count << (g_befs.block_shift - 9);
    if (sectors > UINT32_MAX) return -VE_INVAL;
    return virtio_blk_read_blocks(block << (g_befs.block_shift - 9), (uint32_t)sectors, buf);
}
static int blk_write(uint64_t block, const void *buf, uint32_t count) {
    if (!g_befs.mounted || !virtio_blk_present() || !buf || !count) return -VE_IO;
    if (g_befs.read_only) return -VE_ACCES;
    if (block >= g_befs.total_blocks || count > g_befs.total_blocks - block) return -VE_INVAL;
    uint64_t sectors = (uint64_t)count << (g_befs.block_shift - 9);
    if (sectors > UINT32_MAX) return -VE_INVAL;
    return virtio_blk_write_blocks(block << (g_befs.block_shift - 9), (uint32_t)sectors, buf);
}
static uint64_t run_block(bfs_run_t run) { return ((uint64_t)(uint32_t)run.group << g_befs.ag_shift) + run.start; }
static bfs_run_t make_run(uint64_t block, uint16_t length) {
    bfs_run_t r;
    r.group = (int32_t)(block >> g_befs.ag_shift);
    r.start = (uint16_t)(block & ((1ULL << g_befs.ag_shift) - 1));
    r.length = length;
    return r;
}
static bool run_valid(bfs_run_t run) {
    if (!run.length) return false;
    uint64_t block = run_block(run);
    return block < g_befs.total_blocks && run.length <= g_befs.total_blocks - block;
}
static uint64_t max_run_length(void) { return (1ULL << g_befs.ag_shift) - 1; }

/* ── allocation bitmap ───────────────────────────────────────────────── */
static int bitmap_read(uint8_t *out) { return blk_read(g_befs.bitmap_block, out, (uint32_t)g_befs.bitmap_blocks); }
static int bitmap_write(const uint8_t *bits) { return blk_write(g_befs.bitmap_block, bits, (uint32_t)g_befs.bitmap_blocks); }
static bool bit_get(const uint8_t *bits, uint64_t block) { uint64_t i = block - 1; return (bits[i >> 3] >> (i & 7)) & 1; }
static void bit_put(uint8_t *bits, uint64_t block, bool used) {
    uint64_t i = block - 1;
    uint8_t mask = (uint8_t)(1u << (i & 7));
    if (used) bits[i >> 3] |= mask; else bits[i >> 3] &= (uint8_t)~mask;
}
/* Allocate `count` contiguous blocks, marking them used on disk. */
static int alloc_blocks(uint64_t count, uint64_t *out) {
    if (!count || count > g_befs.total_blocks) return -VE_INVAL;
    /* Blocks 0..bitmap_blocks are the boot block and the bitmap itself; they
     * are never data even if a hand-made image forgets to mark them. */
    uint64_t first = g_befs.bitmap_blocks + 1;
    uint8_t *bits = kmalloc(g_befs.bitmap_blocks * g_befs.block_size);
    if (!bits) return -VE_NOMEM;
    int e = bitmap_read(bits);
    uint64_t start = 0;
    if (!e) {
        for (uint64_t block = first; block < g_befs.total_blocks;) {
            if (bit_get(bits, block)) { block++; continue; }
            uint64_t run = 0;
            while (block + run < g_befs.total_blocks && run < count && !bit_get(bits, block + run)) run++;
            if (run >= count) { start = block; break; }
            block += run + 1;
        }
        if (!start) e = -VE_SPACE;
    }
    if (!e) {
        for (uint64_t i = 0; i < count; i++) bit_put(bits, start + i, true);
        e = bitmap_write(bits);
        if (!e) {
            g_befs.used_blocks += count;
            g_befs.free_hint = start + count;
            *out = start;
        }
    }
    kfree(bits);
    return e;
}
static int free_blocks(uint64_t start, uint64_t count) {
    if (!count || start < g_befs.bitmap_blocks + 1 || count > g_befs.total_blocks - start) return -VE_INVAL;
    uint8_t *bits = kmalloc(g_befs.bitmap_blocks * g_befs.block_size);
    if (!bits) return -VE_NOMEM;
    int e = bitmap_read(bits);
    if (!e) {
        for (uint64_t i = 0; i < count; i++) bit_put(bits, start + i, false);
        e = bitmap_write(bits);
        if (!e) {
            g_befs.used_blocks -= count;
            if (start < g_befs.free_hint) g_befs.free_hint = start;
        }
    }
    kfree(bits);
    return e;
}

/* ── inode access ────────────────────────────────────────────────────── */
static int inode_read(uint64_t block, uint8_t *raw) {
    if (block >= g_befs.total_blocks) return -VE_INVAL;
    int e = blk_read(block, raw, 1);
    if (e) return e;
    if (ld32(raw) != BEFS_INODE_MAGIC) return -VE_INVAL;
    if (run_block(*(const bfs_run_t *)(raw + 4)) != block) return -VE_INVAL;
    if (!(ld32(raw + 24) & BEFS_INODE_IN_USE)) return -VE_NOENT;
    return 0;
}
static int inode_write(uint64_t block, const uint8_t *raw) { return blk_write(block, raw, 1); }
static void inode_fill(uint8_t *raw, uint64_t block, uint64_t parent, uint32_t mode, uint32_t flags) {
    bzero(raw, g_befs.block_size);
    st32(raw, BEFS_INODE_MAGIC);
    bfs_run_t self = make_run(block, 1);
    bcopy(raw + 4, &self, sizeof(self));
    st32(raw + 12, 0);              /* uid */
    st32(raw + 16, 0);              /* gid */
    st32(raw + 20, mode);
    st32(raw + 24, flags);
    int64_t now = 0;
    rtc_datetime_t dt;
    if (!rtc_read(&dt)) now = rtc_to_unix(&dt);
    st64(raw + 28, (uint64_t)now);
    st64(raw + 36, (uint64_t)now);
    bfs_run_t parent_run = make_run(parent, 1);
    bcopy(raw + 44, &parent_run, sizeof(parent_run));
    st32(raw + 64, (uint32_t)g_befs.inode_size);
}
static int inode_alloc(uint64_t parent, uint32_t mode, uint64_t *block_out, uint8_t *raw) {
    uint64_t block = 0;
    int e = alloc_blocks(1, &block);
    if (e) return e;
    inode_fill(raw, block, parent, mode, BEFS_INODE_IN_USE);
    e = inode_write(block, raw);
    if (e) { free_blocks(block, 1); return e; }
    *block_out = block;
    return 0;
}

/* ── data stream mapping ─────────────────────────────────────────────── */
/* Walk the stream in logical order, calling back with each run's extent. */
typedef bool (*run_fn)(uint64_t logical, bfs_run_t run, void *ctx);

static int stream_walk(const uint8_t *raw, run_fn fn, void *ctx, uint64_t *blocks_out) {
    const bfs_stream_t *ds = (const bfs_stream_t *)(raw + BEFS_INODE_DATA);
    uint64_t logical = 0;
    for (uint32_t i = 0; i < BEFS_DIRECT_BLOCKS; i++) {
        bfs_run_t run;
        bcopy(&run, &ds->direct[i], sizeof(run));
        if (!run.length) continue;
        if (!run_valid(run)) return -VE_INVAL;
        if (fn && !fn(logical, run, ctx)) return -VE_NOENT;
        logical += run.length;
    }
    uint64_t indirect_blocks = logical;
    bfs_run_t indirect;
    bcopy(&indirect, &ds->indirect, sizeof(indirect));
    if (indirect.length) {
        if (!run_valid(indirect)) return -VE_INVAL;
        uint64_t per_block = g_befs.block_size / sizeof(bfs_run_t);
        for (uint64_t b = 0; b < indirect.length; b++) {
            if (blk_read(run_block(indirect) + b, g_befs.block_buf, 1)) return -VE_IO;
            for (uint64_t s = 0; s < per_block; s++) {
                bfs_run_t run;
                bcopy(&run, g_befs.block_buf + s * sizeof(run), sizeof(run));
                if (!run.length) continue;
                if (!run_valid(run)) return -VE_INVAL;
                if (fn && !fn(logical, run, ctx)) return -VE_NOENT;
                logical += run.length;
            }
        }
    }
    (void)indirect_blocks;
    if (blocks_out) *blocks_out = logical;
    return 0;
}

typedef struct { uint64_t want; uint64_t found; } find_ctx_t;
static bool find_run_cb(uint64_t logical, bfs_run_t run, void *ctx) {
    find_ctx_t *f = ctx;
    if (f->want < logical || f->want >= logical + run.length) return true;
    f->found = run_block(run) + (f->want - logical);
    return false;
}
static int stream_block_for(const uint8_t *raw, uint64_t logical, uint64_t *disk) {
    find_ctx_t ctx = { logical, 0 };
    int e = stream_walk(raw, find_run_cb, &ctx, NULL);
    if (e == -VE_NOENT && ctx.found) { *disk = ctx.found; return 0; }
    return e ? e : -VE_NOENT;
}

/* Append a run to the stream (direct slot first, then the indirect block). */
static int stream_append(uint8_t *raw, uint64_t block, uint16_t length) {
    bfs_stream_t *ds = (bfs_stream_t *)(raw + BEFS_INODE_DATA);
    for (uint32_t i = 0; i < BEFS_DIRECT_BLOCKS; i++) {
        if (ds->direct[i].length) continue;
        ds->direct[i] = make_run(block, length);
        uint64_t covered = 0;
        for (uint32_t j = 0; j < BEFS_DIRECT_BLOCKS; j++) covered += ds->direct[j].length;
        st64(&ds->max_direct_range, covered * g_befs.block_size);
        return 0;
    }
    uint64_t per_block = g_befs.block_size / sizeof(bfs_run_t);
    if (!ds->indirect.length) {
        uint64_t ind = 0;
        int e = alloc_blocks(1, &ind);
        if (e) return e;
        ds->indirect = make_run(ind, 1);
        bzero(g_befs.block_buf, g_befs.block_size);
        bfs_run_t run = make_run(block, length);
        bcopy(g_befs.block_buf, &run, sizeof(run));
        e = blk_write(ind, g_befs.block_buf, 1);
        if (e) { free_blocks(ind, 1); ds->indirect.length = 0; return e; }
    } else {
        for (uint64_t b = 0; b < ds->indirect.length; b++) {
            if (blk_read(run_block(ds->indirect) + b, g_befs.block_buf, 1)) return -VE_IO;
            for (uint64_t s = 0; s < per_block; s++) {
                bfs_run_t run;
                bcopy(&run, g_befs.block_buf + s * sizeof(run), sizeof(run));
                if (run.length) continue;
                run = make_run(block, length);
                bcopy(g_befs.block_buf + s * sizeof(run), &run, sizeof(run));
                int e = blk_write(run_block(ds->indirect) + b, g_befs.block_buf, 1);
                if (e) return e;
                goto appended;
            }
        }
        return -VE_SPACE;
    }
appended: {
        uint64_t covered = 0;
        for (uint32_t i = 0; i < BEFS_DIRECT_BLOCKS; i++) covered += ds->direct[i].length;
        uint64_t total = covered;
        for (uint64_t b = 0; b < ds->indirect.length; b++) {
            if (blk_read(run_block(ds->indirect) + b, g_befs.block_buf, 1)) return -VE_IO;
            for (uint64_t s = 0; s < per_block; s++) {
                bfs_run_t run;
                bcopy(&run, g_befs.block_buf + s * sizeof(run), sizeof(run));
                total += run.length;
            }
        }
        st64(&ds->max_indirect_range, total * g_befs.block_size);
    }
    return 0;
}

/* Grow the stream so logical block `logical` exists; returns its disk block.
 * Newly allocated blocks are zeroed so a reused block never leaks stale data. */
static int stream_ensure(uint8_t *raw, uint64_t logical, uint64_t *disk) {
    uint64_t covered = 0;
    int e = stream_walk(raw, NULL, NULL, &covered);
    if (e) return e;
    while (covered <= logical) {
        uint64_t run = 0;
        uint64_t want = 16;
        if (logical + 1 - covered < want) want = logical + 1 - covered;
        if (want > max_run_length()) want = max_run_length();
        e = alloc_blocks(want, &run);
        if (e) return e;
        bzero(g_befs.block_buf, g_befs.block_size);
        for (uint64_t i = 0; i < want; i++) {
            if (blk_write(run + i, g_befs.block_buf, 1)) { e = -VE_IO; break; }
        }
        if (!e) e = stream_append(raw, run, (uint16_t)want);
        if (e) { free_blocks(run, want); return e; }
        covered += want;
    }
    return stream_block_for(raw, logical, disk);
}

/* Read `n` bytes at `pos` of the stream (zero-filling holes). */
static int64_t stream_read(const uint8_t *raw, uint64_t pos, void *buf, uint64_t n) {
    const bfs_stream_t *ds = (const bfs_stream_t *)(raw + BEFS_INODE_DATA);
    uint64_t size = (uint64_t)ds->size;
    if (pos >= size) return 0;
    if (n > size - pos) n = size - pos;
    uint64_t done = 0;
    while (done < n) {
        uint64_t at = pos + done;
        uint64_t logical = at >> g_befs.block_shift;
        uint64_t offset = at & (g_befs.block_size - 1);
        uint64_t chunk = g_befs.block_size - offset;
        if (chunk > n - done) chunk = n - done;
        uint64_t disk = 0;
        int e = stream_block_for(raw, logical, &disk);
        if (e) { bzero((uint8_t *)buf + done, chunk); }
        else if (blk_read(disk, g_befs.block_buf, 1)) return done ? (int64_t)done : -VE_IO;
        else bcopy((uint8_t *)buf + done, g_befs.block_buf + offset, chunk);
        done += chunk;
    }
    return (int64_t)done;
}

/* Write `n` bytes at `pos`, allocating blocks and extending the size. */
static int64_t stream_write(uint8_t *raw, uint64_t pos, const void *buf, uint64_t n) {
    bfs_stream_t *ds = (bfs_stream_t *)(raw + BEFS_INODE_DATA);
    if (pos > UINT64_MAX - n) return -VE_INVAL;
    uint64_t done = 0;
    while (done < n) {
        uint64_t at = pos + done;
        uint64_t logical = at >> g_befs.block_shift;
        uint64_t offset = at & (g_befs.block_size - 1);
        uint64_t chunk = g_befs.block_size - offset;
        if (chunk > n - done) chunk = n - done;
        uint64_t disk = 0;
        int e = stream_ensure(raw, logical, &disk);
        if (e) return done ? (int64_t)done : e;
        /* Preserve the untouched tail of a partially written block. */
        if (offset || chunk < g_befs.block_size) {
            if (blk_read(disk, g_befs.block_buf, 1)) return done ? (int64_t)done : -VE_IO;
        } else {
            bzero(g_befs.block_buf, g_befs.block_size);
        }
        bcopy(g_befs.block_buf + offset, (const uint8_t *)buf + done, chunk);
        e = blk_write(disk, g_befs.block_buf, 1);
        if (e) return done ? (int64_t)done : e;
        done += chunk;
    }
    if (pos + n > (uint64_t)ds->size) st64(&ds->size, pos + n);
    return (int64_t)n;
}

/* ── B+tree nodes ────────────────────────────────────────────────────── */
typedef struct { uint64_t left, right, overflow, keys, key_bytes; } bnode_t;
static void node_parse(const uint8_t *raw, bnode_t *node) {
    node->left = ld64(raw);
    node->right = ld64(raw + 8);
    node->overflow = ld64(raw + 16);
    node->keys = ld16(raw + 24);
    node->key_bytes = ld16(raw + 26);
}
static void node_init(uint8_t *raw, uint64_t node_size, bool leaf) {
    bzero(raw, node_size);
    st64(raw, (uint64_t)BEFS_BTREE_NULL);
    st64(raw + 8, (uint64_t)BEFS_BTREE_NULL);
    st64(raw + 16, leaf ? (uint64_t)BEFS_BTREE_NULL : 0);
    st16(raw + 24, 0);
    st16(raw + 26, 0);
}
static uint64_t node_offsets(const bnode_t *node) { return (BEFS_NODE_HEAD + node->key_bytes + 7) & ~7ULL; }
/* Post-parse bounds validation: reject key/byte counts whose worst-case
 * layout (key data + index + values) would run past the node buffer.
 * Everything downstream indexes off these two fields. */
static bool node_bounds_ok(const bnode_t *node, uint64_t node_size) {
    if (node->key_bytes > node_size - BEFS_NODE_HEAD) return false;
    uint64_t off = node_offsets(node);
    /* count*2 index entries + count*8 values must both fit. */
    if (off > node_size || node->keys * 10 > node_size - off) return false;
    return true;
}
static bool node_key(const uint8_t *raw, const bnode_t *node, uint64_t index, const uint8_t **key, uint64_t *len) {
    if (index >= node->keys) return false;
    uint64_t off = node_offsets(node);
    if (off + node->keys * 2 > g_befs.block_size) return false;
    uint64_t end = ld16(raw + off + index * 2);
    uint64_t start = index ? ld16(raw + off + (index - 1) * 2) : 0;
    if (end < start || end > node->key_bytes) return false;
    *key = raw + BEFS_NODE_HEAD + start;
    *len = end - start;
    return true;
}
static uint64_t node_value(const uint8_t *raw, const bnode_t *node, uint64_t index) {
    uint64_t off = node_offsets(node) + node->keys * 2 + index * 8;
    if (index >= node->keys || off + 8 > g_befs.block_size) return (uint64_t)BEFS_BTREE_NULL;
    return ld64(raw + off);
}
static int key_cmp(const uint8_t *a, uint64_t alen, const char *b, uint64_t blen) {
    uint64_t n = alen < blen ? alen : blen;
    for (uint64_t i = 0; i < n; i++) {
        uint8_t x = a[i], y = (uint8_t)b[i];
        if (x != y) return x < y ? -1 : 1;
    }
    if (alen == blen) return 0;
    return alen < blen ? -1 : 1;
}
/* First index whose key >= name; returns n.keys when all keys are smaller. */
static int node_lower_bound(const uint8_t *raw, const bnode_t *node, const char *name, uint64_t nlen, bool *exact) {
    int64_t lo = 0, hi = (int64_t)node->keys;
    *exact = false;
    while (lo < hi) {
        int64_t mid = (lo + hi) / 2;
        const uint8_t *key; uint64_t klen;
        if (!node_key(raw, node, (uint64_t)mid, &key, &klen)) return -1;
        int cmp = key_cmp(key, klen, name, nlen);
        if (!cmp) { *exact = true; return (int)mid; }
        if (cmp < 0) lo = mid + 1; else hi = mid;
    }
    return (int)lo;
}
/* Rebuild a node from parallel arrays of keys and values. */
static void node_build(uint8_t *raw, uint64_t node_size, bool leaf, uint64_t left, uint64_t right,
                       uint64_t overflow, const char **keys, const uint64_t *lens,
                       const uint64_t *values, uint64_t count) {
    node_init(raw, node_size, leaf);
    st64(raw, left);
    st64(raw + 8, right);
    st64(raw + 16, overflow);
    st16(raw + 24, (uint16_t)count);
    uint64_t bytes = 0;
    for (uint64_t i = 0; i < count; i++) {
        bcopy(raw + BEFS_NODE_HEAD + bytes, keys[i], lens[i]);
        bytes += lens[i];
    }
    st16(raw + 26, (uint16_t)bytes);
    uint64_t off = (BEFS_NODE_HEAD + bytes + 7) & ~7ULL;
    uint64_t running = 0;
    for (uint64_t i = 0; i < count; i++) { running += lens[i]; st16(raw + off + i * 2, (uint16_t)running); }
    for (uint64_t i = 0; i < count; i++) st64(raw + off + count * 2 + i * 8, values[i]);
}
/* Number of bytes a node body needs for `count` keys totalling `bytes`. */
static bool node_fits(uint64_t node_size, uint64_t bytes, uint64_t count) {
    return ((BEFS_NODE_HEAD + bytes + 7) & ~7ULL) + count * 10 <= node_size;
}

/* ── B+tree operations over a directory datastream ───────────────────── */
static int tree_header(const uint8_t *dir_raw, uint64_t *node_size, uint64_t *root_off) {
    uint8_t hdr[40];
    if (stream_read(dir_raw, 0, hdr, sizeof(hdr)) != (int64_t)sizeof(hdr)) return -VE_IO;
    if (ld32(hdr) != BEFS_BTREE_MAGIC) return -VE_INVAL;
    uint64_t ns = ld32(hdr + 4);
    if (ns < BEFS_NODE_HEAD + 64 || ns > g_befs.block_size || (g_befs.block_size % ns)) return -VE_INVAL;
    *node_size = ns;
    *root_off = ld64(hdr + 16);
    return 0;
}
static int node_load(const uint8_t *dir_raw, uint64_t node_size, uint64_t off, uint8_t *node) {
    if (off % node_size) return -VE_INVAL;
    if (stream_read(dir_raw, off, node, node_size) != (int64_t)node_size) return -VE_IO;
    return 0;
}
/* 1 found, 0 absent, negative error; *value receives the entry's inode block. */
static int tree_find(const uint8_t *dir_raw, const char *name, uint64_t *value) {
    uint64_t nlen = slen(name);
    if (!nlen || nlen > BEFS_MAX_NAME) return -VE_NAMETOOLONG;
    uint64_t node_size, off;
    int e = tree_header(dir_raw, &node_size, &off);
    if (e) return e;
    for (uint32_t depth = 0; depth < BEFS_BTREE_DEPTH; depth++) {
        if (node_load(dir_raw, node_size, off, g_befs.node_buf)) return -VE_IO;
        bnode_t n;
        node_parse(g_befs.node_buf, &n);
        if (!node_bounds_ok(&n, node_size)) return -VE_INVAL;
        bool exact = false;
        int index = node_lower_bound(g_befs.node_buf, &n, name, nlen, &exact);
        if (index < 0) return -VE_INVAL;
        if (n.overflow == (uint64_t)BEFS_BTREE_NULL) {
            if (!exact) return 0;
            *value = node_value(g_befs.node_buf, &n, (uint64_t)index);
            return 1;
        }
        /* Interior: descend into the child that would hold the key; the last
         * separator's sibling beyond the key array is the overflow link. */
        if ((uint64_t)index >= n.keys) off = n.overflow;
        else off = node_value(g_befs.node_buf, &n, (uint64_t)index);
        if (off == (uint64_t)BEFS_BTREE_NULL) return 0;
    }
    return -VE_INVAL;
}
/* Enumerate leaf keys in order; index counts keys, not nodes. */
static int tree_read(const uint8_t *dir_raw, uint64_t index, char *name, uint64_t cap, uint64_t *value) {
    uint64_t node_size, off;
    int e = tree_header(dir_raw, &node_size, &off);
    if (e) return e;
    for (uint32_t depth = 0; depth < BEFS_BTREE_DEPTH; depth++) {
        if (node_load(dir_raw, node_size, off, g_befs.node_buf)) return -VE_IO;
        bnode_t n;
        node_parse(g_befs.node_buf, &n);
        if (n.overflow == (uint64_t)BEFS_BTREE_NULL) break;
        off = n.keys ? node_value(g_befs.node_buf, &n, 0) : n.overflow;
        if (off == (uint64_t)BEFS_BTREE_NULL) return 0;
    }
    uint64_t seen = 0;
    for (uint32_t hop = 0; hop < 65536; hop++) {
        if (node_load(dir_raw, node_size, off, g_befs.node_buf)) return -VE_IO;
        bnode_t n;
        node_parse(g_befs.node_buf, &n);
        if (!node_bounds_ok(&n, node_size)) return -VE_INVAL;
        if (index < seen + n.keys) {
            const uint8_t *key; uint64_t klen;
            if (!node_key(g_befs.node_buf, &n, index - seen, &key, &klen)) return -VE_INVAL;
            if (klen + 1 > cap) return -VE_NAMETOOLONG;
            for (uint64_t i = 0; i < klen; i++) name[i] = (char)key[i];
            name[klen] = 0;
            *value = node_value(g_befs.node_buf, &n, index - seen);
            return (int)klen;
        }
        seen += n.keys;
        if (n.right == (uint64_t)BEFS_BTREE_NULL) return 0;
        off = n.right;
    }
    return -VE_INVAL;
}

/* ── directory entry sets ────────────────────────────────────────────── */
#define BEFS_DIR_MAX_ENTRIES 512
#define BEFS_DIR_MAX_KEYBYTES (64 * 1024)
typedef struct {
    char *keys;
    uint64_t *lens, *vals;
    uint64_t count, bytes;
} dentry_t;

static const char *entry_key(const dentry_t *d, uint64_t index, uint64_t *len) {
    uint64_t off = 0;
    for (uint64_t i = 0; i < index; i++) off += d->lens[i];
    *len = d->lens[index];
    return d->keys + off;
}
static void dentry_free(dentry_t *d) {
    if (!d) return;
    kfree(d->keys); kfree(d->lens); kfree(d->vals);
    bzero(d, sizeof(*d));
}
static int dentry_load(const uint8_t *dir_raw, dentry_t *d) {
    bzero(d, sizeof(*d));
    d->keys = kmalloc(BEFS_DIR_MAX_KEYBYTES);
    d->lens = kmalloc(sizeof(uint64_t) * BEFS_DIR_MAX_ENTRIES);
    d->vals = kmalloc(sizeof(uint64_t) * BEFS_DIR_MAX_ENTRIES);
    if (!d->keys || !d->lens || !d->vals) { dentry_free(d); return -VE_NOMEM; }
    uint64_t node_size, off;
    int e = tree_header(dir_raw, &node_size, &off);
    if (e) { dentry_free(d); return e; }
    /* Descend once to the leftmost leaf, then follow the right links: one node
     * load per node instead of one tree_read() per entry (which restarts at
     * the root and re-walks the whole chain, i.e. quadratic on 40+ entries). */
    for (uint32_t depth = 0; depth < BEFS_BTREE_DEPTH; depth++) {
        if (node_load(dir_raw, node_size, off, g_befs.node_buf)) { dentry_free(d); return -VE_IO; }
        bnode_t n;
        node_parse(g_befs.node_buf, &n);
        if (!node_bounds_ok(&n, node_size)) { dentry_free(d); return -VE_INVAL; }
        if (n.overflow == (uint64_t)BEFS_BTREE_NULL) break;
        off = n.keys ? node_value(g_befs.node_buf, &n, 0) : n.overflow;
        if (off == (uint64_t)BEFS_BTREE_NULL) return 0;
    }
    for (uint32_t hop = 0; hop < 65536; hop++) {
        if (node_load(dir_raw, node_size, off, g_befs.node_buf)) { dentry_free(d); return -VE_IO; }
        bnode_t n;
        node_parse(g_befs.node_buf, &n);
        if (!node_bounds_ok(&n, node_size)) { dentry_free(d); return -VE_INVAL; }
        for (uint64_t k = 0; k < n.keys; k++) {
            const uint8_t *key; uint64_t klen;
            if (!node_key(g_befs.node_buf, &n, k, &key, &klen)) { dentry_free(d); return -VE_INVAL; }
            if (d->count >= BEFS_DIR_MAX_ENTRIES || d->bytes + klen > BEFS_DIR_MAX_KEYBYTES) {
                dentry_free(d);
                return -VE_SPACE;
            }
            bcopy(d->keys + d->bytes, key, klen);
            d->lens[d->count] = klen;
            d->vals[d->count] = node_value(g_befs.node_buf, &n, k);
            d->bytes += klen;
            d->count++;
        }
        if (n.right == (uint64_t)BEFS_BTREE_NULL) return 0;
        off = n.right;
    }
    dentry_free(d);
    return -VE_INVAL;
}
static int dentry_insert(dentry_t *d, const char *name, uint64_t value) {
    uint64_t len = slen(name);
    if (!len || len > BEFS_MAX_NAME) return -VE_NAMETOOLONG;
    if (d->count >= BEFS_DIR_MAX_ENTRIES || d->bytes + len > BEFS_DIR_MAX_KEYBYTES) return -VE_SPACE;
    uint64_t pos = 0, off = 0;
    while (pos < d->count) {
        uint64_t klen;
        const char *k = entry_key(d, pos, &klen);
        int cmp = key_cmp((const uint8_t *)k, klen, name, len);
        if (!cmp) return -VE_EXIST;
        if (cmp > 0) break;
        off += d->lens[pos];
        pos++;
    }
    for (uint64_t i = d->bytes; i > off; i--) d->keys[i - 1 + len] = d->keys[i - 1];
    bcopy(d->keys + off, name, len);
    for (uint64_t i = d->count; i > pos; i--) { d->lens[i] = d->lens[i - 1]; d->vals[i] = d->vals[i - 1]; }
    d->lens[pos] = len;
    d->vals[pos] = value;
    d->count++;
    d->bytes += len;
    return 0;
}
static int dentry_remove(dentry_t *d, const char *name) {
    uint64_t len = slen(name);
    uint64_t pos = 0, off = 0;
    while (pos < d->count) {
        uint64_t klen;
        const char *k = entry_key(d, pos, &klen);
        if (!key_cmp((const uint8_t *)k, klen, name, len)) break;
        off += d->lens[pos];
        pos++;
    }
    if (pos == d->count) return -VE_NOENT;
    for (uint64_t i = off; i + len < d->bytes; i++) d->keys[i] = d->keys[i + len];
    d->bytes -= len;
    for (uint64_t i = pos; i + 1 < d->count; i++) { d->lens[i] = d->lens[i + 1]; d->vals[i] = d->vals[i + 1]; }
    d->count--;
    return 0;
}

/* Rewrite a directory's whole B+tree from its sorted entry set.
 * ponytail: full rebuild on every mutation instead of in-place split/merge.
 * Directories are bounded at 512 entries / 64 KiB of names, so the cost is
 * a few block writes; switch to insert-with-split if that ever bites. */
static int tree_store(uint8_t *dir_raw, dentry_t *d) {
    uint64_t node_size = 1024;
    uint64_t ignored;
    if (!tree_header(dir_raw, &node_size, &ignored)) { /* keep the on-disk size */ }
    else node_size = 1024;

    uint64_t cap = BEFS_DIR_MAX_ENTRIES + 2;
    const char **kp = kmalloc(sizeof(char *) * cap);
    uint64_t *kl = kmalloc(sizeof(uint64_t) * cap);
    uint64_t *loff = kmalloc(sizeof(uint64_t) * cap);
    uint64_t *lmax = kmalloc(sizeof(uint64_t) * cap);
    uint64_t *noff = kmalloc(sizeof(uint64_t) * cap);
    uint64_t *nmax = kmalloc(sizeof(uint64_t) * cap);
    int e = -VE_NOMEM;
    if (!kp || !kl || !loff || !lmax || !noff || !nmax) goto done;

    uint64_t written = 0, lcount = 0, i = 0, prev_leaf = 0;
    do {
        uint64_t bytes = 0, count = 0;
        while (i + count < d->count) {
            uint64_t len = d->lens[i + count];
            if (!node_fits(node_size, bytes + len, count + 1)) break;
            bytes += len;
            count++;
        }
        uint64_t off = node_size * (written + 1);
        uint64_t key_off = 0;
        for (uint64_t j = 0; j < i; j++) key_off += d->lens[j];
        for (uint64_t j = 0; j < count; j++) {
            kp[j] = d->keys + key_off;
            kl[j] = d->lens[i + j];
            key_off += d->lens[i + j];
        }
        node_build(g_befs.node_buf, node_size, true, prev_leaf ? prev_leaf : (uint64_t)BEFS_BTREE_NULL,
                   (uint64_t)BEFS_BTREE_NULL, (uint64_t)BEFS_BTREE_NULL,
                   kp, kl, d->vals + i, count);
        e = (int)stream_write(dir_raw, off, g_befs.node_buf, node_size);
        if (e < 0) goto done;
        e = 0;
        if (prev_leaf) {
            uint8_t link[8];
            st64(link, off);
            if (stream_write(dir_raw, prev_leaf + 8, link, sizeof(link)) != (int64_t)sizeof(link)) { e = -VE_IO; goto done; }
        }
        prev_leaf = off;
        loff[lcount] = off;
        lmax[lcount] = count ? i + count - 1 : 0;
        lcount++;
        written++;
        i += count;
    } while (i < d->count);

    uint64_t levels = 1;
    while (lcount > 1) {
        uint64_t nc = 0, p = 0;
        while (p < lcount) {
            uint64_t k = 1, bytes = 0;
            while (p + k < lcount) {
                uint64_t len;
                entry_key(d, lmax[p + k - 1], &len);
                if (!node_fits(node_size, bytes + len, k)) break;
                bytes += len;
                k++;
            }
            if (k < 2) { e = -VE_NAMETOOLONG; goto done; }
            uint64_t scount = k - 1;
            for (uint64_t j = 0; j < scount; j++) kp[j] = entry_key(d, lmax[p + j], &kl[j]);
            uint64_t off = node_size * (written + 1);
            node_build(g_befs.node_buf, node_size, false, (uint64_t)BEFS_BTREE_NULL,
                       (uint64_t)BEFS_BTREE_NULL, loff[p + k - 1], kp, kl, loff + p, scount);
            e = (int)stream_write(dir_raw, off, g_befs.node_buf, node_size);
            if (e < 0) goto done;
            e = 0;
            noff[nc] = off;
            nmax[nc] = lmax[p + k - 1];
            nc++;
            written++;
            p += k;
        }
        uint64_t *t = loff; loff = noff; noff = t;
        t = lmax; lmax = nmax; nmax = t;
        lcount = nc;
        levels++;
    }

    uint8_t hdr[40];
    bzero(hdr, sizeof(hdr));
    st32(hdr, BEFS_BTREE_MAGIC);
    st32(hdr + 4, (uint32_t)node_size);
    st32(hdr + 8, (uint32_t)levels);
    st32(hdr + 12, BEFS_BTREE_STRING);
    st64(hdr + 16, loff[0]);
    st64(hdr + 24, (uint64_t)BEFS_BTREE_NULL);
    st64(hdr + 32, node_size * (written + 1));
    e = (int)stream_write(dir_raw, 0, hdr, sizeof(hdr));
    if (e >= 0) {
        e = 0;
        st64(dir_raw + BEFS_INODE_DATA + 136, node_size * (written + 1));
    }
done:
    kfree(kp); kfree(kl); kfree(loff); kfree(lmax); kfree(noff); kfree(nmax);
    return e;
}

/* ── releasing and shrinking a datastream ───────────────────────────── */
static void stream_recount(uint8_t *raw) {
    bfs_stream_t *ds = (bfs_stream_t *)(raw + BEFS_INODE_DATA);
    uint64_t direct = 0, indirect = 0;
    for (uint32_t i = 0; i < BEFS_DIRECT_BLOCKS; i++) direct += ds->direct[i].length;
    st64(&ds->max_direct_range, direct * g_befs.block_size);
    if (ds->indirect.length) {
        uint64_t per = g_befs.block_size / sizeof(bfs_run_t);
        for (uint64_t b = 0; b < ds->indirect.length; b++) {
            if (blk_read(run_block(ds->indirect) + b, g_befs.block_buf, 1)) break;
            for (uint64_t s = 0; s < per; s++) {
                bfs_run_t run;
                bcopy(&run, g_befs.block_buf + s * sizeof(run), sizeof(run));
                indirect += run.length;
            }
        }
    }
    st64(&ds->max_indirect_range, (direct + indirect) * g_befs.block_size);
}
/* Free every block the stream owns, including its indirect containers. */
static int stream_release(uint8_t *raw) {
    bfs_stream_t *ds = (bfs_stream_t *)(raw + BEFS_INODE_DATA);
    int e = 0;
    for (uint32_t i = 0; i < BEFS_DIRECT_BLOCKS; i++) {
        if (!ds->direct[i].length) continue;
        if (run_valid(ds->direct[i])) {
            int r = free_blocks(run_block(ds->direct[i]), ds->direct[i].length);
            if (r && !e) e = r;
        }
        ds->direct[i].length = 0;
    }
    if (ds->indirect.length) {
        if (run_valid(ds->indirect)) {
            uint64_t per = g_befs.block_size / sizeof(bfs_run_t);
            for (uint64_t b = 0; b < ds->indirect.length; b++) {
                if (blk_read(run_block(ds->indirect) + b, g_befs.block_buf, 1)) { if (!e) e = -VE_IO; continue; }
                for (uint64_t s = 0; s < per; s++) {
                    bfs_run_t run;
                    bcopy(&run, g_befs.block_buf + s * sizeof(run), sizeof(run));
                    if (!run.length || !run_valid(run)) continue;
                    int r = free_blocks(run_block(run), run.length);
                    if (r && !e) e = r;
                }
            }
            int r = free_blocks(run_block(ds->indirect), ds->indirect.length);
            if (r && !e) e = r;
        }
        ds->indirect.length = 0;
    }
    /* Double-indirect streams are never produced by this driver; if a foreign
     * image has one its blocks stay allocated rather than being guessed at. */
    ds->double_indirect.length = 0;
    st64(&ds->max_direct_range, 0);
    st64(&ds->max_indirect_range, 0);
    st64(&ds->max_double_indirect_range, 0);
    st64(&ds->size, 0);
    return e;
}
/* Drop whole runs that start past `new_size`. Runs straddling the cut keep
 * their tail blocks allocated; correctness only needs the size field. */
static int stream_shrink(uint8_t *raw, uint64_t new_size) {
    bfs_stream_t *ds = (bfs_stream_t *)(raw + BEFS_INODE_DATA);
    uint64_t limit = (new_size + g_befs.block_size - 1) >> g_befs.block_shift;
    int e = 0;
    uint64_t logical = 0;
    for (uint32_t i = 0; i < BEFS_DIRECT_BLOCKS; i++) {
        bfs_run_t run = ds->direct[i];
        if (!run.length) continue;
        if (logical >= limit) {
            if (run_valid(run)) { int r = free_blocks(run_block(run), run.length); if (r && !e) e = r; }
            ds->direct[i].length = 0;
        }
        logical += run.length;
    }
    if (ds->indirect.length) {
        uint64_t per = g_befs.block_size / sizeof(bfs_run_t);
        bool kept = false;
        for (uint64_t b = 0; b < ds->indirect.length; b++) {
            if (blk_read(run_block(ds->indirect) + b, g_befs.block_buf, 1)) { if (!e) e = -VE_IO; break; }
            bool dirty = false;
            for (uint64_t s = 0; s < per; s++) {
                bfs_run_t run;
                bcopy(&run, g_befs.block_buf + s * sizeof(run), sizeof(run));
                if (!run.length) continue;
                if (logical >= limit) {
                    if (run_valid(run)) { int r = free_blocks(run_block(run), run.length); if (r && !e) e = r; }
                    bfs_run_t none = {0, 0, 0};
                    bcopy(g_befs.block_buf + s * sizeof(run), &none, sizeof(none));
                    dirty = true;
                } else kept = true;
                logical += run.length;
            }
            if (dirty && blk_write(run_block(ds->indirect) + b, g_befs.block_buf, 1) && !e) e = -VE_IO;
        }
        if (!kept) {
            if (run_valid(ds->indirect)) { int r = free_blocks(run_block(ds->indirect), ds->indirect.length); if (r && !e) e = r; }
            ds->indirect.length = 0;
        }
    }
    st64(&ds->size, new_size);
    stream_recount(raw);
    return e;
}

/* ── node table ──────────────────────────────────────────────────────── */
/* Fixed pool: a node stays alive while any descriptor holds it, and lookups
 * reuse the same slot for the same inode, so path resolution cannot leak. */
#define BEFS_NODE_POOL 96
typedef struct {
    vfs_node_t vfs;
    uint64_t block, parent;
    uint32_t mode;
    bool used, unlinked;
} bfs_node_t;
static bfs_node_t g_nodes[BEFS_NODE_POOL];

static bfs_node_t *node_lookup_slot(uint64_t block) {
    for (int i = 0; i < BEFS_NODE_POOL; i++)
        if (g_nodes[i].used && g_nodes[i].block == block) return &g_nodes[i];
    return NULL;
}
static void node_bind(bfs_node_t *n, const uint8_t *raw) {
    n->mode = ld32(raw + 20);
    n->parent = run_block(*(const bfs_run_t *)(raw + 44));
    n->vfs.kind = (n->mode & S_IFMT) == S_IFDIR ? VFS_KIND_DIR : VFS_KIND_REG;
    n->vfs.flags = 0;
    n->vfs.size = (uint64_t)ld64(raw + BEFS_INODE_DATA + 136);
    n->vfs.ino = n->block;
}
static bfs_node_t *node_get(uint64_t block) {
    bfs_node_t *n = node_lookup_slot(block);
    if (n) return n;
    for (int i = 0; i < BEFS_NODE_POOL; i++) {
        if (g_nodes[i].used) continue;
        bzero(&g_nodes[i], sizeof(g_nodes[i]));
        g_nodes[i].used = true;
        g_nodes[i].block = block;
        g_nodes[i].vfs.private_data = &g_nodes[i];
        return &g_nodes[i];
    }
    return NULL;
}
static bfs_node_t *node_load_checked(uint64_t block) {
    if (!block || block >= g_befs.total_blocks) return NULL;
    if (inode_read(block, g_befs.block_buf)) return NULL;
    bfs_node_t *n = node_get(block);
    if (!n) return NULL;
    node_bind(n, g_befs.block_buf);
    return n;
}

/* ── VFS operations ──────────────────────────────────────────────────── */
static uint8_t *inode_stage(void) { return kmalloc(g_befs.block_size); }

/* Final close of an open_count>0 node: if it was unlinked while open, its
 * storage dies here. open_count in vfs_node_t has already been decremented
 * by release_file() before this runs. */
static void befs_release(void *fs, vfs_node_t *node) {
    (void)fs;
    bfs_node_t *b = node ? node->private_data : NULL;
    if (!b || !b->unlinked) return;
    b->unlinked = false;
    if (node->open_count) return;              /* other handles still open */
    uint8_t *raw = inode_stage();
    if (!raw) return;                          /* ponytail: leak stays leaked on OOM; blocks stay allocated in bitmap */
    if (!inode_read(b->block, raw)) {
        stream_release(raw);
        st32(raw + 24, ld32(raw + 24) & ~BEFS_INODE_IN_USE);
        inode_write(b->block, raw);
        free_blocks(b->block, 1);
    }
    kfree(raw);
    b->used = false;
    b->block = 0;
}

static vfs_node_t *befs_lookup(void *fs, vfs_node_t *dir, const char *name) {
    (void)fs;
    bfs_node_t *d = dir ? dir->private_data : NULL;
    if (!d || d->vfs.kind != VFS_KIND_DIR || !name) return NULL;
    uint8_t *raw = inode_stage();
    if (!raw) return NULL;
    vfs_node_t *out = NULL;
    uint64_t child = 0;
    if (!inode_read(d->block, raw) && tree_find(raw, name, &child) == 1) {
        bfs_node_t *n = node_load_checked(child);
        if (n) out = &n->vfs;
    }
    kfree(raw);
    return out;
}
static int64_t befs_read(void *fs, vfs_node_t *node, uint64_t pos, void *buf,
                         uint64_t n, uint32_t flags) {
    (void)fs; (void)flags;
    bfs_node_t *b = node ? node->private_data : NULL;
    if (!b) return -VE_INVAL;
    if (b->vfs.kind == VFS_KIND_DIR) return -VE_ISDIR;
    uint8_t *raw = inode_stage();
    if (!raw) return -VE_NOMEM;
    int64_t r = inode_read(b->block, raw);
    if (!r) r = stream_read(raw, pos, buf, n);
    kfree(raw);
    return r;
}
static int64_t befs_write(void *fs, vfs_node_t *node, uint64_t pos, const void *buf, uint64_t n) {
    (void)fs;
    bfs_node_t *b = node ? node->private_data : NULL;
    if (!b) return -VE_INVAL;
    if (b->vfs.kind == VFS_KIND_DIR) return -VE_ISDIR;
    if (g_befs.read_only) return -VE_ACCES;
    uint8_t *raw = inode_stage();
    if (!raw) return -VE_NOMEM;
    int64_t r = inode_read(b->block, raw);
    if (!r) r = stream_write(raw, pos, buf, n);
    if (r > 0) {
        rtc_datetime_t dt;
        if (!rtc_read(&dt)) st64(raw + 36, (uint64_t)rtc_to_unix(&dt));
        int e = inode_write(b->block, raw);
        if (e) r = e;
        else b->vfs.size = (uint64_t)ld64(raw + BEFS_INODE_DATA + 136);
    }
    kfree(raw);
    return r;
}
static int64_t befs_readdir(void *fs, vfs_node_t *dir, uint64_t index, char *name, uint64_t cap, vfs_node_t **out) {
    (void)fs;
    bfs_node_t *d = dir ? dir->private_data : NULL;
    if (!d || d->vfs.kind != VFS_KIND_DIR) return -VE_NOTDIR;
    uint8_t *raw = inode_stage();
    if (!raw) return -VE_NOMEM;
    int64_t r = inode_read(d->block, raw);
    if (!r) {
        uint64_t value = 0;
        r = tree_read(raw, index, name, cap, &value);
        if (r > 0 && out) {
            bfs_node_t *n = node_load_checked(value);
            *out = n ? &n->vfs : NULL;
        }
    }
    kfree(raw);
    return r;
}
/* Shared tail of create and mkdir: allocate an inode and link it by name. */
static int dir_link(uint64_t dir_block, const char *name, uint32_t mode, uint64_t *child_out) {
    if (!valid_name(name)) return -VE_INVAL;
    uint8_t *dir_raw = inode_stage(), *new_raw = inode_stage();
    if (!dir_raw || !new_raw) { kfree(dir_raw); kfree(new_raw); return -VE_NOMEM; }
    int e = inode_read(dir_block, dir_raw);
    if (e) goto out;
    uint64_t existing = 0;
    e = tree_find(dir_raw, name, &existing);
    if (e < 0) goto out;
    if (e == 1) { e = -VE_EXIST; goto out; }
    uint64_t child = 0;
    e = inode_alloc(dir_block, mode, &child, new_raw);
    if (e) goto out;
    dentry_t d;
    e = dentry_load(dir_raw, &d);
    if (e) { free_blocks(child, 1); goto out; }
    e = dentry_insert(&d, name, child);
    if (!e) {
        if ((mode & S_IFMT) == S_IFDIR) {
            dentry_t empty;
            bzero(&empty, sizeof(empty));
            e = tree_store(new_raw, &empty);
            if (!e) e = inode_write(child, new_raw);
        }
    }
    if (!e) e = tree_store(dir_raw, &d);
    if (!e) e = inode_write(dir_block, dir_raw);
    dentry_free(&d);
    if (e) { free_blocks(child, 1); goto out; }
    *child_out = child;
out:
    kfree(dir_raw);
    kfree(new_raw);
    return e;
}
static int befs_create(void *fs, vfs_node_t *dir, const char *name, vfs_node_t **out) {
    (void)fs;
    bfs_node_t *d = dir ? dir->private_data : NULL;
    if (!d || d->vfs.kind != VFS_KIND_DIR) return -VE_NOTDIR;
    if (g_befs.read_only) return -VE_ACCES;
    uint64_t child = 0;
    int e = dir_link(d->block, name, S_IFREG | 0644, &child);
    if (e) return e;
    bfs_node_t *n = node_load_checked(child);
    if (!n) return -VE_IO;
    if (out) *out = &n->vfs;
    return 0;
}
static int befs_mkdir(void *fs, vfs_node_t *dir, const char *name, vfs_node_t **out) {
    (void)fs;
    bfs_node_t *d = dir ? dir->private_data : NULL;
    if (!d || d->vfs.kind != VFS_KIND_DIR) return -VE_NOTDIR;
    if (g_befs.read_only) return -VE_ACCES;
    uint64_t child = 0;
    int e = dir_link(d->block, name, S_IFDIR | 0755, &child);
    if (e) return e;
    bfs_node_t *n = node_load_checked(child);
    if (!n) return -VE_IO;
    if (out) *out = &n->vfs;
    return 0;
}
/* Remove a directory entry and reclaim the inode and its data. */
static int dir_unlink(uint64_t dir_block, const char *name, bool want_dir) {
    uint8_t *dir_raw = inode_stage(), *child_raw = inode_stage();
    if (!dir_raw || !child_raw) { kfree(dir_raw); kfree(child_raw); return -VE_NOMEM; }
    int e = inode_read(dir_block, dir_raw);
    if (e) goto out;
    uint64_t child = 0;
    e = tree_find(dir_raw, name, &child);
    if (e < 0) goto out;
    if (!e) { e = -VE_NOENT; goto out; }
    e = inode_read(child, child_raw);
    if (e) goto out;
    uint32_t mode = ld32(child_raw + 20);
    bool is_dir = (mode & S_IFMT) == S_IFDIR;
    if (is_dir != want_dir) { e = want_dir ? -VE_NOTDIR : -VE_ISDIR; goto out; }
    if (is_dir) {
        dentry_t kids;
        e = dentry_load(child_raw, &kids);
        if (e) goto out;
        bool empty = kids.count == 0;
        dentry_free(&kids);
        if (!empty) { e = -VE_NOTEMPTY; goto out; }
    }
    bfs_node_t *n = node_lookup_slot(child);
    bool open_now = n && n->vfs.open_count;
    dentry_t d;
    e = dentry_load(dir_raw, &d);
    if (e) goto out;
    e = dentry_remove(&d, name);
    if (!e) e = tree_store(dir_raw, &d);
    dentry_free(&d);
    if (e) goto out;
    e = inode_write(dir_block, dir_raw);
    if (e) goto out;
    if (open_now) {
        /* POSIX: the name disappears now; storage dies at the last close.
         * The inode stays IN_USE on disk so open handles keep reading and
         * writing it; befs_release frees everything on the final close. */
        st32(child_raw + 24, ld32(child_raw + 24) | BEFS_INODE_DELETED);
        e = inode_write(child, child_raw);
        if (e) goto out;
        n->unlinked = true;
    } else {
        e = stream_release(child_raw);
        st32(child_raw + 24, ld32(child_raw + 24) & ~BEFS_INODE_IN_USE);
        if (inode_write(child, child_raw) && !e) e = -VE_IO;
        if (free_blocks(child, 1) && !e) e = -VE_IO;
        if (n) { n->used = false; n->block = 0; n->unlinked = false; }
    }
out:
    kfree(dir_raw);
    kfree(child_raw);
    return e;
}
static int befs_unlink(void *fs, vfs_node_t *dir, const char *name) {
    (void)fs;
    bfs_node_t *d = dir ? dir->private_data : NULL;
    if (!d || d->vfs.kind != VFS_KIND_DIR || !valid_name(name)) return -VE_INVAL;
    if (g_befs.read_only) return -VE_ACCES;
    return dir_unlink(d->block, name, false);
}
static int befs_rmdir(void *fs, vfs_node_t *dir, const char *name) {
    (void)fs;
    bfs_node_t *d = dir ? dir->private_data : NULL;
    if (!d || d->vfs.kind != VFS_KIND_DIR || !valid_name(name)) return -VE_INVAL;
    if (g_befs.read_only) return -VE_ACCES;
    if (d->block == g_befs.root_block) { /* allowed, the check below catches cycles */ }
    return dir_unlink(d->block, name, true);
}
static int befs_rename(void *fs, vfs_node_t *old_dir, const char *old_name,
                       vfs_node_t *new_dir, const char *new_name) {
    (void)fs;
    bfs_node_t *od = old_dir ? old_dir->private_data : NULL;
    bfs_node_t *nd = new_dir ? new_dir->private_data : NULL;
    if (!od || !nd || od->vfs.kind != VFS_KIND_DIR || nd->vfs.kind != VFS_KIND_DIR) return -VE_NOTDIR;
    if (!valid_name(old_name) || !valid_name(new_name)) return -VE_INVAL;
    if (g_befs.read_only) return -VE_ACCES;
    uint8_t *oraw = inode_stage(), *nraw = inode_stage(), *craw = inode_stage();
    if (!oraw || !nraw || !craw) { kfree(oraw); kfree(nraw); kfree(craw); return -VE_NOMEM; }
    int e = inode_read(od->block, oraw);
    if (e) goto out;
    uint64_t child = 0;
    e = tree_find(oraw, old_name, &child);
    if (e < 0) goto out;
    if (!e) { e = -VE_NOENT; goto out; }
    e = inode_read(child, craw);
    if (e) goto out;
    bool is_dir = (ld32(craw + 20) & S_IFMT) == S_IFDIR;
    if (is_dir) {
        /* Refuse to move a directory inside itself. */
        uint64_t up = nd->block;
        for (uint32_t depth = 0; depth < 64 && up && up != g_befs.root_block; depth++) {
            if (up == child) { e = -VE_INVAL; goto out; }
            uint8_t *u = inode_stage();
            if (!u) { e = -VE_NOMEM; goto out; }
            int r = inode_read(up, u);
            up = r ? 0 : run_block(*(const bfs_run_t *)(u + 44));
            kfree(u);
        }
        if (up == child) { e = -VE_INVAL; goto out; }
    }
    dentry_t nd_set;
    e = dentry_load(nraw, &nd_set);
    if (e) goto out;
    e = dentry_insert(&nd_set, new_name, child);
    if (!e) e = tree_store(nraw, &nd_set);
    dentry_free(&nd_set);
    if (e) goto out;
    e = inode_write(nd->block, nraw);
    if (e) goto out;
    if (od->block != nd->block) {
        dentry_t od_set;
        e = dentry_load(oraw, &od_set);
        if (e) goto undo;
        e = dentry_remove(&od_set, old_name);
        if (!e) e = tree_store(oraw, &od_set);
        dentry_free(&od_set);
        if (e) goto undo;
        e = inode_write(od->block, oraw);
        if (e) goto undo;
        bfs_run_t parent_run = make_run(nd->block, 1);
        bcopy(craw + 44, &parent_run, sizeof(parent_run));
        if (inode_write(child, craw)) { e = -VE_IO; goto out; }
        bfs_node_t *cn = node_lookup_slot(child);
        if (cn) cn->parent = nd->block;
    } else {
        /* Same directory: the stored tree already holds only new_name. */
        dentry_t same;
        e = dentry_load(nraw, &same);
        if (!e) { e = dentry_remove(&same, old_name); dentry_free(&same); }
        if (!e) e = tree_store(nraw, &same);
        if (!e) e = inode_write(nd->block, nraw);
        if (e) goto undo;
    }
    goto out;
undo:
    {
        dentry_t roll;
        if (!dentry_load(nraw, &roll)) {
            if (!dentry_remove(&roll, new_name)) { tree_store(nraw, &roll); inode_write(nd->block, nraw); }
            dentry_free(&roll);
        }
    }
out:
    kfree(oraw);
    kfree(nraw);
    kfree(craw);
    return e;
}
static int befs_truncate(void *fs, vfs_node_t *node, uint64_t size) {
    (void)fs;
    bfs_node_t *b = node ? node->private_data : NULL;
    if (!b || b->vfs.kind != VFS_KIND_REG) return -VE_INVAL;
    if (g_befs.read_only) return -VE_ACCES;
    uint8_t *raw = inode_stage();
    if (!raw) return -VE_NOMEM;
    int e = inode_read(b->block, raw);
    if (e) { kfree(raw); return e; }
    uint64_t old = (uint64_t)ld64(raw + BEFS_INODE_DATA + 136);
    if (size == 0) e = stream_release(raw);
    else if (size < old) e = stream_shrink(raw, size);
    else if (size > old) {
        uint8_t *zero = kmalloc(g_befs.block_size);
        if (!zero) e = -VE_NOMEM;
        else {
            bzero(zero, g_befs.block_size);
            for (uint64_t at = old; at < size && !e;) {
                uint64_t chunk = size - at;
                if (chunk > g_befs.block_size) chunk = g_befs.block_size;
                int64_t w = stream_write(raw, at, zero, chunk);
                if (w < 0) e = (int)w;
                else at += (uint64_t)w;
            }
            kfree(zero);
        }
    }
    if (!e) e = inode_write(b->block, raw);
    if (!e) b->vfs.size = size;
    kfree(raw);
    return e;
}
static const void *befs_map_data(void *fs, vfs_node_t *node, uint64_t *size) {
    (void)fs;
    bfs_node_t *b = node ? node->private_data : NULL;
    if (!b || b->vfs.kind != VFS_KIND_REG) return NULL;
    if (size) *size = b->vfs.size;
    if (!b->vfs.size) return NULL;
    /* ponytail: whole-file copy for mmap; add page-cache mapping if a large
     * file ever needs to be mapped. */
    if (b->vfs.size > (8u << 20)) return NULL;
    uint8_t *copy = kmalloc(b->vfs.size);
    if (!copy) return NULL;
    if (befs_read(NULL, node, 0, copy, b->vfs.size, 0) != (int64_t)b->vfs.size) { kfree(copy); return NULL; }
    return copy;
}
static int befs_sync(void *fs) { (void)fs; return virtio_blk_flush(); }
static void befs_destroy(void *fs, vfs_node_t *root) {
    (void)fs; (void)root;
    for (int i = 0; i < BEFS_NODE_POOL; i++) bzero(&g_nodes[i], sizeof(g_nodes[i]));
    kfree(g_befs.block_buf);
    kfree(g_befs.node_buf);
    bzero(&g_befs, sizeof(g_befs));
}
static uint64_t befs_used_bytes(void *fs) { (void)fs; return g_befs.used_blocks * g_befs.block_size; }
static uint64_t befs_capacity_bytes(void *fs) { (void)fs; return g_befs.total_blocks * g_befs.block_size; }

static const vfs_ops_t befs_ops = {
    .lookup = befs_lookup, .read = befs_read, .write = befs_write,
    .create = befs_create, .mkdir = befs_mkdir,
    .unlink = befs_unlink, .rmdir = befs_rmdir, .rename = befs_rename,
    .readdir = befs_readdir, .truncate = befs_truncate, .map_data = befs_map_data,
    .release = befs_release,
    .sync = befs_sync, .destroy = befs_destroy,
    .used_bytes = befs_used_bytes, .capacity_bytes = befs_capacity_bytes,
};

/* ── mount ───────────────────────────────────────────────────────────── */
int befs_mount(const char *source, const char *target) {
    if (!target) return -VE_INVAL;
    if (!virtio_blk_present()) return -VE_NOENT;
    if (source && !(source[0] == '/' && source[1] == 'd' && source[2] == 'e' && source[3] == 'v' &&
                    source[4] == '/' && source[5] == 'v' && source[6] == 'd')) return -VE_NOENT;
    if (g_befs.mounted) return -VE_BUSY;

    uint64_t sectors = virtio_blk_sector_count();
    if (sectors < 8) return -VE_NOENT;
    uint8_t *sb = kmalloc(4096);
    if (!sb) return -VE_NOMEM;
    if (virtio_blk_read_blocks(0, 8, sb)) { kfree(sb); return -VE_IO; }
    const uint8_t *s = sb + BEFS_SUPER_OFFSET;
    if (ld32(s + 32) != BEFS_SUPER_MAGIC1 || ld32(s + 68) != BEFS_SUPER_MAGIC2 ||
        ld32(s + 112) != BEFS_SUPER_MAGIC3 || ld32(s + 36) != BEFS_BYTEORDER_LE) {
        kfree(sb);
        return -VE_INVAL;
    }
    uint64_t block_size = ld32(s + 40);
    uint64_t shift = ld32(s + 44);
    if (block_size < 1024 || block_size > 4096 || (block_size & (block_size - 1)) ||
        shift != __builtin_ctzll(block_size)) { kfree(sb); return -VE_INVAL; }
    uint64_t total = ld64(s + 48);
    uint64_t used = ld64(s + 56);
    uint64_t inode_size = ld32(s + 64);
    uint64_t ag_shift = ld32(s + 76);
    uint64_t per_ag = ld32(s + 72);
    uint64_t num_ags = ld32(s + 80);
    if (!total || total > sectors / (block_size / 512) || used > total) { kfree(sb); return -VE_INVAL; }
    if (inode_size != block_size || ag_shift >= 32 || per_ag != (1ULL << ag_shift)) { kfree(sb); return -VE_INVAL; }
    if (!num_ags || num_ags > (total >> ag_shift) + 1) { kfree(sb); return -VE_INVAL; }

    bfs_run_t root_run;
    bcopy(&root_run, s + 116, sizeof(root_run));
    uint64_t root_block = ((uint64_t)(uint32_t)root_run.group << ag_shift) + root_run.start;
    if (!root_run.length || root_block >= total || root_run.length > total - root_block) {
        kfree(sb);
        return -VE_INVAL;
    }
    uint64_t bitmap_blocks = (total + block_size * 8 - 1) / (block_size * 8);
    if (!bitmap_blocks || 1 + bitmap_blocks > root_block) { kfree(sb); return -VE_INVAL; }
    kfree(sb);

    bzero(&g_befs, sizeof(g_befs));
    g_befs.block_size = block_size;
    g_befs.block_shift = shift;
    g_befs.total_blocks = total;
    g_befs.used_blocks = used;
    g_befs.ag_shift = ag_shift;
    g_befs.blocks_per_ag = per_ag;
    g_befs.num_ags = num_ags;
    g_befs.inode_size = inode_size;
    g_befs.root_block = root_block;
    g_befs.bitmap_block = 1;
    g_befs.bitmap_blocks = bitmap_blocks;
    g_befs.free_hint = 1;
    g_befs.block_buf = kmalloc(block_size);
    g_befs.node_buf = kmalloc(block_size);
    if (!g_befs.block_buf || !g_befs.node_buf) {
        kfree(g_befs.block_buf); kfree(g_befs.node_buf);
        bzero(&g_befs, sizeof(g_befs));
        return -VE_NOMEM;
    }
    g_befs.mounted = true;
    if (inode_read(root_block, g_befs.block_buf) ||
        (ld32(g_befs.block_buf + 20) & S_IFMT) != S_IFDIR) {
        befs_destroy(NULL, NULL);
        return -VE_INVAL;
    }
    bfs_node_t *root = node_get(root_block);
    if (!root) { befs_destroy(NULL, NULL); return -VE_NOMEM; }
    node_bind(root, g_befs.block_buf);
    int id = vfs_mount(target, "befs", &befs_ops, &g_befs, &root->vfs, 0);
    if (id < 0) { befs_destroy(NULL, NULL); return id; }
    kprintf("[BEFS] BFS1 on %s: %u blocks x %u, %u used, root inode %u\n\r",
            target, total, block_size, used, root_block);
    return 0;
}

bool befs_present(void) { return g_befs.mounted; }
uint64_t befs_block_size(void) { return g_befs.block_size; }
uint64_t befs_total_blocks(void) { return g_befs.total_blocks; }
uint64_t befs_used_blocks(void) { return g_befs.used_blocks; }

/* ── extended attributes (BeFS small_data) ───────────────────────────── */
/* Layout inside the inode block: {u32 type, u16 name_size, u16 data_size},
 * name, 3 pad, data, 1 pad. The list starts at BEFS_INODE_SMALL_DATA and ends
 * at the block boundary; a zero type terminates it. */
typedef struct { uint64_t off, size; uint32_t type; uint16_t name_len, data_len; } xattr_t;

static bool xattr_next(const uint8_t *raw, uint64_t off, xattr_t *out) {
    if (off + BEFS_SMALL_DATA_HEAD > g_befs.block_size) return false;
    uint32_t type = ld32(raw + off);
    if (!type) return false;
    uint64_t name_len = ld16(raw + off + 4);
    uint64_t data_len = ld16(raw + off + 6);
    uint64_t size = BEFS_SMALL_DATA_HEAD + name_len + 3 + data_len + 1;
    if (off + size > g_befs.block_size) return false;
    out->off = off;
    out->size = size;
    out->type = type;
    out->name_len = (uint16_t)name_len;
    out->data_len = (uint16_t)data_len;
    return true;
}
static bool xattr_find(const uint8_t *raw, const char *name, xattr_t *out) {
    uint64_t nlen = slen(name);
    for (uint64_t off = BEFS_INODE_SMALL_DATA;;) {
        xattr_t a;
        if (!xattr_next(raw, off, &a)) return false;
        if (a.name_len == nlen) {
            bool same = true;
            for (uint64_t i = 0; i < nlen; i++)
                if (raw[a.off + BEFS_SMALL_DATA_HEAD + i] != (uint8_t)name[i]) { same = false; break; }
            if (same) { *out = a; return true; }
        }
        off += a.size;
    }
}
int64_t befs_xattr_get(uint64_t ino, const char *name, void *buf, uint64_t cap) {
    if (!g_befs.mounted || !valid_name(name)) return -VE_INVAL;
    uint8_t *raw = inode_stage();
    if (!raw) return -VE_NOMEM;
    int64_t r = inode_read(ino, raw);
    if (r) { kfree(raw); return r; }
    xattr_t a;
    if (!xattr_find(raw, name, &a)) r = -VE_NOENT;
    else {
        uint64_t n = a.data_len;
        if (n > cap) n = cap;
        bcopy(buf, raw + a.off + BEFS_SMALL_DATA_HEAD + a.name_len + 3, n);
        r = (int64_t)n;
    }
    kfree(raw);
    return r;
}
int64_t befs_xattr_list(uint64_t ino, char *names, uint64_t cap) {
    if (!g_befs.mounted || !names) return -VE_INVAL;
    uint8_t *raw = inode_stage();
    if (!raw) return -VE_NOMEM;
    int64_t r = inode_read(ino, raw);
    if (r) { kfree(raw); return r; }
    uint64_t used = 0;
    for (uint64_t off = BEFS_INODE_SMALL_DATA;;) {
        xattr_t a;
        if (!xattr_next(raw, off, &a)) break;
        if (a.type == BEFS_FILE_NAME_TYPE) { off += a.size; continue; }
        if (used + a.name_len + 1 > cap) { r = -VE_SPACE; break; }
        bcopy(names + used, raw + a.off + BEFS_SMALL_DATA_HEAD, a.name_len);
        used += a.name_len;
        names[used++] = '\n';
        off += a.size;
    }
    kfree(raw);
    return r ? r : (int64_t)used;
}
int befs_xattr_set(uint64_t ino, uint32_t type, const char *name,
                   const void *data, uint64_t size) {
    if (!g_befs.mounted || !valid_name(name) || !type || size > BEFS_XATTR_MAX_DATA) return -VE_INVAL;
    uint64_t nlen = slen(name);
    if (nlen > BEFS_MAX_XATTR_NAME) return -VE_NAMETOOLONG;
    uint8_t *raw = inode_stage();
    if (!raw) return -VE_NOMEM;
    int e = inode_read(ino, raw);
    if (e) { kfree(raw); return e; }
    /* Compact the list in place, dropping any same-name entry. The write
     * cursor only ever lags the read cursor, so the shift is safe without a
     * second buffer. */
    uint64_t dst = BEFS_INODE_SMALL_DATA;
    for (uint64_t off = BEFS_INODE_SMALL_DATA;;) {
        xattr_t a;
        if (!xattr_next(raw, off, &a)) break;
        bool match = a.name_len == nlen;
        if (match) for (uint64_t i = 0; i < nlen; i++)
            if (raw[a.off + BEFS_SMALL_DATA_HEAD + i] != (uint8_t)name[i]) { match = false; break; }
        if (!match) {
            if (a.off != dst) bcopy(raw + dst, raw + a.off, a.size);
            dst += a.size;
        }
        off += a.size;
    }
    uint64_t need = BEFS_SMALL_DATA_HEAD + nlen + 3 + size + 1;
    if (dst + need > g_befs.block_size) { kfree(raw); return -VE_SPACE; }
    st32(raw + dst, type);
    st16(raw + dst + 4, (uint16_t)nlen);
    st16(raw + dst + 6, (uint16_t)size);
    bcopy(raw + dst + BEFS_SMALL_DATA_HEAD, name, nlen);
    bcopy(raw + dst + BEFS_SMALL_DATA_HEAD + nlen + 3, data, size);
    bzero(raw + dst + need, g_befs.block_size - (dst + need));
    e = inode_write(ino, raw);
    kfree(raw);
    return e;
}
int befs_xattr_remove(uint64_t ino, const char *name) {
    if (!g_befs.mounted || !valid_name(name)) return -VE_INVAL;
    uint8_t *raw = inode_stage();
    if (!raw) return -VE_NOMEM;
    int e = inode_read(ino, raw);
    if (e) { kfree(raw); return e; }
    uint64_t off = BEFS_INODE_SMALL_DATA, nlen = slen(name);
    bool found = false;
    for (;;) {
        xattr_t a;
        if (!xattr_next(raw, off, &a)) break;
        bool match = a.name_len == nlen;
        if (match) for (uint64_t i = 0; i < nlen; i++)
            if (raw[a.off + BEFS_SMALL_DATA_HEAD + i] != (uint8_t)name[i]) { match = false; break; }
        if (match) {
            uint64_t tail = g_befs.block_size - (off + a.size);
            for (uint64_t i = 0; i < tail; i++) raw[off + i] = raw[off + a.size + i];
            bzero(raw + g_befs.block_size - a.size, a.size);
            found = true;
            break;
        }
        off += a.size;
    }
    if (!found) { kfree(raw); return -VE_NOENT; }
    e = inode_write(ino, raw);
    kfree(raw);
    return e;
}

/* ── boot self-test ──────────────────────────────────────────────────── */
/* Writes a counter file, so a second boot over the same disk image proves the
 * data really reached the medium rather than living in a cache. */
#define BEFS_SELFTEST_PATH "/mnt/befs/selftest.log"
static int selftest_open(const char *path, int flags) {
    vfs_mount_t *m = NULL;
    vfs_node_t *n = NULL;
    int e = vfs_resolve(path, &m, &n);
    if (e == -VE_NOENT && (flags & 0x40)) {
        char parent[VFS_PATH_MAX];
        uint64_t len = slen(path), cut = len;
        while (cut > 1 && path[cut - 1] != '/') cut--;
        uint64_t plen = cut > 1 ? cut - 1 : 1;
        for (uint64_t i = 0; i < plen; i++) parent[i] = path[i];
        parent[plen] = 0;
        vfs_node_t *dir = NULL;
        if (vfs_resolve(parent, &m, &dir)) return -VE_NOENT;
        if (!m->ops->create) return -VE_ACCES;
        e = m->ops->create(m->fs, dir, path + cut, &n);
        if (e) return e;
    } else if (e) return e;
    return 0;
}
static void selftest(void) {
    static const char path[] = BEFS_SELFTEST_PATH;
    uint8_t *buf = kmalloc(256);
    if (!buf) { kprintf("[BEFS-TEST] FAIL no memory\n\r"); return; }
    int fails = 0;
    /* persistence counter */
    uint64_t boots = 0;
    vfs_mount_t *m = NULL;
    vfs_node_t *n = NULL;
    if (!vfs_resolve(path, &m, &n)) {
        int64_t got = m->ops->read(m->fs, n, 0, buf, 64, 0);
        if (got > 0) {
            uint64_t i = 0;
            while (i < (uint64_t)got && buf[i] >= '0' && buf[i] <= '9') boots = boots * 10 + (buf[i++] - '0');
        }
    }
    boots++;
    uint64_t digits = 0;
    for (uint64_t v = boots; v; v /= 10) digits++;
    if (!digits) digits = 1;
    for (uint64_t i = 0; i < digits; i++) buf[digits - 1 - i] = (uint8_t)('0' + (boots / (i == 0 ? 1 : (i == 1 ? 10 : (i == 2 ? 100 : 1000)))) % 10);
    if (selftest_open(path, 0x40)) { fails++; kprintf("[BEFS-TEST] FAIL open selftest.log\n\r"); }
    else {
        if (vfs_resolve(path, &m, &n) == 0 && m->ops->write) {
            if (m->ops->truncate && m->ops->truncate(m->fs, n, 0)) fails++;
            if (m->ops->write(m->fs, n, 0, buf, digits) != (int64_t)digits) fails++;
            if (m->ops->sync && m->ops->sync(m->fs)) fails++;
        } else fails++;
    }
    kprintf("[BEFS-TEST] boot counter %u %s\n\r", boots, fails ? "FAIL" : "ok");

    /* create / write / read back / unlink / mkdir / rmdir */
    static const char scratch[] = "/mnt/befs/scratch.tmp";
    static const char marker[] = "voidos-befs-roundtrip";
    uint64_t mlen = sizeof(marker) - 1;
    if (selftest_open(scratch, 0x40)) { fails++; kprintf("[BEFS-TEST] FAIL create scratch\n\r"); }
    else if (vfs_resolve(scratch, &m, &n)) { fails++; }
    else {
        if (m->ops->write(m->fs, n, 0, marker, mlen) != (int64_t)mlen) { fails++; kprintf("[BEFS-TEST] FAIL write\n\r"); }
        /* Extended attributes: set, read back, list, remove. */
        {
            static const char key[] = "user.voidos", value[] = "xattr-ok";
            uint64_t ino = n->ino;
            char xbuf[32];
            bzero(xbuf, sizeof(xbuf));
            if (befs_xattr_set(ino, 0x55534552u, key, value, sizeof(value) - 1)) {
                fails++; kprintf("[BEFS-TEST] FAIL xattr set\n\r");
            } else if (befs_xattr_set(ino, 0x55534552u, key, "second", 6)) {
                fails++; kprintf("[BEFS-TEST] FAIL xattr overwrite\n\r");
            } else {
                int64_t g = befs_xattr_get(ino, key, xbuf, sizeof(xbuf) - 1);
                bool ok = g == 6;
                for (uint64_t i = 0; ok && i < (uint64_t)g; i++) if (xbuf[i] != "second"[i]) ok = false;
                if (!ok) { fails++; kprintf("[BEFS-TEST] FAIL xattr get\n\r"); }
                int64_t l = befs_xattr_list(ino, xbuf, sizeof(xbuf));
                if (l <= 0) { fails++; kprintf("[BEFS-TEST] FAIL xattr list\n\r"); }
                if (befs_xattr_remove(ino, key)) { fails++; kprintf("[BEFS-TEST] FAIL xattr remove\n\r"); }
                else if (befs_xattr_get(ino, key, xbuf, sizeof(xbuf)) != -VE_NOENT) {
                    fails++; kprintf("[BEFS-TEST] FAIL xattr remove left value\n\r");
                }
            }
        }
        if (m->ops->sync && m->ops->sync(m->fs)) fails++;
        bzero(buf, 256);
        if (vfs_resolve(scratch, &m, &n)) fails++;
        else {
            int64_t got = m->ops->read(m->fs, n, 0, buf, mlen, 0);
            bool same = got == (int64_t)mlen;
            for (uint64_t i = 0; same && i < mlen; i++) if (buf[i] != (uint8_t)marker[i]) same = false;
            if (!same) { fails++; kprintf("[BEFS-TEST] FAIL readback\n\r"); }
        }
        if (vfs_resolve("/mnt/befs", &m, &n) == 0 && m->ops->unlink &&
            m->ops->unlink(m->fs, n, "scratch.tmp")) { fails++; kprintf("[BEFS-TEST] FAIL unlink\n\r"); }
        else if (!vfs_resolve(scratch, &m, &n)) { fails++; kprintf("[BEFS-TEST] FAIL unlink left entry\n\r"); }
    }
    /* Clean up any leftover from an interrupted previous boot, then prove
     * mkdir/rmdir round-trip. */
    if (vfs_resolve("/mnt/befs", &m, &n) == 0 && m->ops->rmdir) {
        if (vfs_resolve("/mnt/befs/selftest.dir", &m, &n) == 0) {
            int re = m->ops->rmdir(m->fs, n, "selftest.dir");
            if (re) kprintf("[BEFS-TEST] note: stale rmdir %d\n\r", re);
        }
    }
    if (vfs_resolve("/mnt/befs", &m, &n) == 0 && m->ops->mkdir) {
        int me = m->ops->mkdir(m->fs, n, "selftest.dir", NULL);
        if (me) { fails++; kprintf("[BEFS-TEST] FAIL mkdir (%d)\n\r", me); }
        else if (vfs_resolve("/mnt/befs/selftest.dir", &m, &n) == 0) {
            int rr = vfs_resolve("/mnt/befs", &m, &n);
            if (rr || !m->ops->rmdir) {
                fails++; kprintf("[BEFS-TEST] FAIL rmdir\n\r");
            } else {
                int re = m->ops->rmdir(m->fs, n, "selftest.dir");
                if (re) { fails++; kprintf("[BEFS-TEST] FAIL rmdir (%d)\n\r", re); }
            }
        }
    }
    kfree(buf);
    kprintf("[BEFS-TEST] %s (%d fail(s))\n\r", fails ? "FAIL" : "PASS", fails);
}

void befs_init(void) {
    if (!virtio_blk_present()) {
        kprintf("[BEFS] no block device; skipped\n\r");
        return;
    }
    vfs_register_fstype("befs", befs_mount);
    int e = befs_mount("/dev/vda", BEFS_MOUNT_POINT);
    if (e) {
        kprintf("[BEFS] no BFS1 volume on /dev/vda (%d)\n\r", e);
        return;
    }
    selftest();
}
