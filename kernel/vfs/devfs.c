/* VoidOS — devfs: the device registry as a filesystem, mounted at /dev.
 *
 * A genfs tree built once at mount time from two sources:
 *
 *   registry devices  every entry dev_register()ed before the mount (serial,
 *                     vda) gets a node of its own name: a character device
 *                     reads/writes through dev_open/dev_read/dev_write, a
 *                     block device reports its geometry
 *   console nodes     tty, kbd and fb0 are not registry entries (the console
 *                     path owns them directly), so they are named here; null
 *                     and zero are the two anonymous nodes every /dev has
 *
 * Reads go through the same seams the kernel uses: tty_read/tty_write for the
 * terminal, kbd_getchar for the keyboard, and dev_open/dev_read/dev_close for
 * a registry device.  fb0 generates nothing because its only consumer is
 * VOID_FB_GET_INFO, which sys_vfs_ioctl answers from g_boot.fb — the node
 * exists so that open() succeeds, and it stays VFS_KIND_SPECIAL so the ioctl
 * gate accepts it (kernel/vfs/vfs.c: sys_vfs_ioctl).
 *
 * ponytail: the node set is fixed at mount time, so a driver registering
 * later (or dev_self_test's throwaway devices) is not visible; a hot-plug
 * needs a `resolve` hook in genfs, as kernel/include/void/pseudo_fs.h notes.
 *
 * ponytail: /dev/vda reports geometry, not sectors, because genfs generates a
 * whole file and a block device has no bounded text.  Raw sector I/O is the
 * device layer's job (dev_open/dev_read), so nothing loses the capability;
 * give genfs a positioned read op when a userland tool wants dd-style access.
 */
#include <void/genfs.h>
#include <void/pseudo_fs.h>
#include <void/vfs_internal.h>
#include <void/device.h>
#include <dev/virtio_blk.h>
#include <dev/tty.h>
#include <dev/kbd.h>
#include <syscall/syscall.h>

/* O_* open flags are file-private to vfs.c; the console nodes need the one
 * that reaches the line discipline. */
#define O_NONBLOCK 0x800

/* ── text helpers ──────────────────────────────────────────────────────── */
static void put(char *b, uint64_t cap, uint64_t *n, const char *s) {
    while (*s && *n + 1 < cap) b[(*n)++] = *s++;
}
static void putd(char *b, uint64_t cap, uint64_t *n, uint64_t v) {
    char t[24]; uint32_t m = 0;
    do { t[m++] = (char)('0' + v % 10); v /= 10; } while (v && m < sizeof(t));
    while (m && *n + 1 < cap) b[(*n)++] = t[--m];
}

/* ── registry-backed nodes ─────────────────────────────────────────────── */
/* One context per registry slot, so a node's generator knows which device to
 * open.  Static: the tree is built once at boot and never unmounted, so the
 * slots are reused by name and nothing is allocated. */
static struct dev_ctx { const char *name; } g_ctx[DEV_MAX_DEVICES];

/* A character device: hand back whatever the driver has ready right now.  The
 * instance is opened per read (the layer's open is a token, not an allocation
 * for the drivers that exist) and released before returning. */
static uint64_t gen_chardev(void *ctx, char *b, uint64_t cap) {
    const struct dev_ctx *c = ctx;
    if (!c || !c->name || !cap) return 0;
    void *inst = dev_open(c->name);
    if (!inst) return 0;
    int r = dev_read(inst, (uint64_t)(uintptr_t)b, cap);
    dev_close(inst);
    return r > 0 ? (uint64_t)r : 0;
}
static int64_t wr_chardev(void *ctx, const void *buf, uint64_t n) {
    const struct dev_ctx *c = ctx;
    if (!c || !c->name) return -VE_INVAL;
    void *inst = dev_open(c->name);
    if (!inst) return -VE_NOENT;
    int r = dev_write(inst, buf, n);
    dev_close(inst);
    return r;
}

/* A block device: "<sectors> sectors x <size> bytes" from its own get-info
 * ioctl, so the number is the driver's, not a guess from the size field. */
static uint64_t gen_blockdev(void *ctx, char *b, uint64_t cap) {
    const struct dev_ctx *c = ctx;
    if (!c || !c->name || !cap) return 0;
    void *inst = dev_open(c->name);
    if (!inst) return 0;
    virtio_blk_info_t i = {0};
    int e = dev_ioctl(inst, VIRTIO_BLK_IOCTL_GET_INFO, &i);
    dev_close(inst);
    if (e) return 0;
    uint64_t n = 0;
    putd(b, cap, &n, i.sectors); put(b, cap, &n, " sectors x ");
    putd(b, cap, &n, i.sector_size); put(b, cap, &n, " bytes\n");
    if (n < cap) b[n] = 0;
    return n;
}

/* ── console nodes ─────────────────────────────────────────────────────── */
static uint64_t gen_null(void *ctx, char *b, uint64_t cap) {
    (void)ctx;
    if (cap) b[0] = 0;
    return 0;
}
static int64_t wr_null(void *ctx, const void *buf, uint64_t n) {
    (void)ctx; (void)buf; return (int64_t)n;      /* writes vanish */
}
static uint64_t gen_zero(void *ctx, char *b, uint64_t cap) {
    (void)ctx;
    for (uint64_t i = 0; i < cap; i++) b[i] = 0;
    return cap;
}
static uint64_t gen_tty(void *ctx, char *b, uint64_t cap) {
    (void)ctx;
    int r = tty_read((uint64_t)(uintptr_t)b, cap, O_NONBLOCK);
    return r > 0 ? (uint64_t)r : 0;
}
static int64_t wr_tty(void *ctx, const void *buf, uint64_t n) {
    (void)ctx;
    return tty_write((const char *)buf, n);
}
static uint64_t gen_kbd(void *ctx, char *b, uint64_t cap) {
    (void)ctx;
    uint64_t done = 0;
    while (done < cap) {
        int ch = kbd_getchar();
        if (ch < 0) break;
        b[done++] = (char)ch;
    }
    return done;
}

/* ── tree ──────────────────────────────────────────────────────────────── */
int devfs_mount(const char *target) {
    if (!target) return -VE_INVAL;
    genfs_node_t *root = genfs_new_dir("");
    if (!root) return -VE_NOMEM;

    /* 1. the live registry: one node per registered device. */
    uint32_t slot = 0;
    for (uint32_t idx = 0; slot < DEV_MAX_DEVICES; idx++) {
        const void_device_t *d = dev_enumerate(idx);
        if (!d) break;
        g_ctx[slot].name = d->name;
        bool blk = (d->type & DEV_BLOCK) != 0;
        genfs_node_t *n = genfs_new_file(d->name,
                                         blk ? VFS_KIND_REG : VFS_KIND_SPECIAL,
                                         blk ? gen_blockdev : gen_chardev,
                                         blk ? NULL : wr_chardev,
                                         &g_ctx[slot]);
        if (!n || genfs_add(root, n)) return -VE_NOMEM;
        slot++;
    }

    /* 2. the nodes the kernel's own console path names. */
    static const struct {
        const char *name;
        genfs_gen_fn gen;
        genfs_write_fn wr;
    } builtin[] = {
        { "tty",  gen_tty,  wr_tty  },
        { "kbd",  gen_kbd,  NULL    },
        { "fb0",  NULL,     NULL    },
        { "null", gen_null, wr_null },
        { "zero", gen_zero, NULL    },
    };
    for (uint64_t i = 0; i < sizeof(builtin) / sizeof(builtin[0]); i++) {
        genfs_node_t *n = genfs_new_file(builtin[i].name, VFS_KIND_SPECIAL,
                                         builtin[i].gen, builtin[i].wr, NULL);
        if (!n || genfs_add(root, n)) return -VE_NOMEM;
    }

    /* A failed mount frees the tree (genfs_mount); the unmounted-walk case
     * above leaks it, exactly as procfs_mount already does. */
    return genfs_mount(target, "devfs", root);
}
