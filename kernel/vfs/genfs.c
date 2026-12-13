/* VoidOS — genfs tree backend (procfs / sysfs shape)
 *
 * One tree implementation for every "generated files, no storage" filesystem.
 * Files are produced on read; directories are walked linearly.  Writes are
 * only possible on a VFS_KIND_SPECIAL node that carries a `wr` callback.
 */
#include <void/genfs.h>
#include <void/vfs_internal.h>
#include <syscall/syscall.h>
#include <mm/kheap.h>

static void copy_name(char *dst, const char *src) {
    uint64_t i = 0;
    while (src && src[i] && i + 1 < VFS_NAME_MAX) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

static genfs_node_t *gn(vfs_node_t *n) { return n ? (genfs_node_t *)n->private_data : NULL; }

genfs_node_t *genfs_new_dir(const char *name) {
    genfs_node_t *n = kmalloc(sizeof(*n));
    if (!n) return NULL;
    n->vfs.kind = VFS_KIND_DIR; n->vfs.size = 0; n->vfs.flags = 0;
    n->vfs.ino = (uint64_t)(uintptr_t)n; n->vfs.private_data = n;
    n->parent = n->child = n->sibling = NULL; n->gen = NULL; n->wr = NULL;
    n->ctx = NULL;
    copy_name(n->name, name);
    return n;
}

genfs_node_t *genfs_new_file(const char *name, uint32_t kind,
                             genfs_gen_fn gen, genfs_write_fn wr, void *ctx) {
    genfs_node_t *n = genfs_new_dir(name);
    if (!n) return NULL;
    n->vfs.kind = kind;
    n->gen = gen;
    n->wr = wr;
    n->ctx = ctx;
    return n;
}

static genfs_node_t *find_child(genfs_node_t *dir, const char *name) {
    for (genfs_node_t *c = dir ? dir->child : NULL; c; c = c->sibling)
        if (vfs_streq(c->name, name)) return c;
    return NULL;
}

int genfs_add(genfs_node_t *dir, genfs_node_t *child) {
    if (!dir || !child || dir->vfs.kind != VFS_KIND_DIR || child->parent)
        return -VE_INVAL;
    if (find_child(dir, child->name)) return -VE_EXIST;
    child->parent = dir;
    if (!dir->child) dir->child = child;
    else {
        genfs_node_t *c = dir->child;
        while (c->sibling) c = c->sibling;
        c->sibling = child;
    }
    return 0;
}

/* ── ops ───────────────────────────────────────────────────────────────── */

static vfs_node_t *gf_lookup(void *fs, vfs_node_t *dir, const char *name) {
    (void)fs;
    genfs_node_t *d = gn(dir);
    if (!d || d->vfs.kind != VFS_KIND_DIR) return NULL;
    genfs_node_t *c = find_child(d, name);
    return c ? &c->vfs : NULL;
}

static int64_t gf_read(void *fs, vfs_node_t *node, uint64_t pos, void *buf,
                       uint64_t n, uint32_t flags) {
    (void)fs; (void)flags;
    genfs_node_t *f = gn(node);
    if (!f) return -VE_BADF;
    if (f->vfs.kind == VFS_KIND_DIR) return -VE_ISDIR;
    if (!f->gen) return 0;

    /* Generate the whole file, then serve the requested slice.  `size` is
     * stable for the duration of one read, which is what a file read needs. */
    char *text = kmalloc(GENFS_MAX);
    if (!text) return -VE_NOMEM;
    uint64_t size = f->gen(f->ctx, text, GENFS_MAX);
    if (size > GENFS_MAX) size = GENFS_MAX;
    int64_t r;
    if (pos >= size) r = 0;
    else {
        if (n > size - pos) n = size - pos;
        for (uint64_t i = 0; i < n; i++) ((uint8_t *)buf)[i] = (uint8_t)text[pos + i];
        r = (int64_t)n;
    }
    kfree(text);
    return r;
}

static int64_t gf_write(void *fs, vfs_node_t *node, uint64_t pos,
                        const void *buf, uint64_t n) {
    (void)fs; (void)pos;
    genfs_node_t *f = gn(node);
    if (!f || !f->wr) return -VE_ACCES;
    return f->wr(f->ctx, buf, n);
}

static int64_t gf_readdir(void *fs, vfs_node_t *dir, uint64_t index, char *name,
                          uint64_t cap, vfs_node_t **out) {
    (void)fs;
    genfs_node_t *d = gn(dir);
    if (!d || d->vfs.kind != VFS_KIND_DIR) return -VE_NOTDIR;
    genfs_node_t *c = d->child;
    while (c && index--) c = c->sibling;
    if (!c) return 0;
    uint64_t len = vfs_strlen(c->name);
    if (len + 1 > cap) return -VE_NAMETOOLONG;
    for (uint64_t i = 0; i <= len; i++) name[i] = c->name[i];
    if (out) *out = &c->vfs;
    return (int64_t)len;
}

/* No map_data: a generated file is produced by read(), and handing mmap the
 * transient buffer would leak it (the caller kfrees what it gets back). */
static const vfs_ops_t genfs_ops = {
    .lookup = gf_lookup, .read = gf_read, .write = gf_write,
    .readdir = gf_readdir,
};

static void gf_destroy(void *fs, vfs_node_t *root) {
    (void)fs;
    genfs_node_t *n = gn(root);
    while (n && n->child) {
        genfs_node_t *c = n->child;
        n->child = c->sibling;
        kfree(c);
    }
    if (n) kfree(n);
}

int genfs_mount(const char *target, const char *fstype, genfs_node_t *root) {
    if (!target || !fstype || !root) return -VE_INVAL;
    int id = vfs_mount(target, fstype, &genfs_ops, NULL, &root->vfs, VFS_MNT_RO);
    if (id < 0) { gf_destroy(NULL, &root->vfs); return id; }
    return 0;
}
