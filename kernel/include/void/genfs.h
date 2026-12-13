/* VoidOS — generated-file filesystem tree (the shape procfs/sysfs share)
 *
 * A genfs tree is a directory of directories and *generated* files: each
 * file's bytes are produced on read by a callback, so nothing is stored and
 * nothing goes stale.  procfs and sysfs differ only in the file set and the
 * callbacks, so the tree, the read/slice logic, and the readdir walk live
 * here once.
 *
 * Every node is immutable at runtime (no create/unlink/rename/mkdir): these
 * trees describe the running kernel, they are not a place to put files.
 * Mounts are read-only except for nodes whose kind is VFS_KIND_SPECIAL and
 * which supply a write callback (/proc/sysrq).
 *
 * ponytail: generation is one whole-file buffer per read (GENFS_MAX bytes,
 * kmalloc'd per call); a file whose text outgrows it is *truncated at the
 * ceiling*, not failed.  Add a streaming generator when a file needs to be
 * larger than that (nothing does today).
 */
#ifndef VOID_GENFS_H
#define VOID_GENFS_H 1

#include <void/voidfs.h>

#define GENFS_MAX 8192

typedef struct genfs_node genfs_node_t;

/* Produce the file's current bytes into `buf`; returns the byte count.
 * `ctx` is the node's own context (genfs_new_file), so one function can serve
 * many files that differ only in which object they describe. */
typedef uint64_t (*genfs_gen_fn)(void *ctx, char *buf, uint64_t cap);
/* Handle a write to a writable node; returns bytes accepted or -VE_*. */
typedef int64_t (*genfs_write_fn)(void *ctx, const void *buf, uint64_t n);

struct genfs_node {
    vfs_node_t vfs;
    char name[VFS_NAME_MAX];
    genfs_node_t *parent, *child, *sibling;
    genfs_gen_fn gen;
    genfs_write_fn wr;
    void *ctx;               /* handed back to `gen` / `wr` */
};

genfs_node_t *genfs_new_dir(const char *name);
/* `kind` is VFS_KIND_REG for a plain generated file, VFS_KIND_SPECIAL for a
 * node that may also be written (and may read -VE_ACCES). */
genfs_node_t *genfs_new_file(const char *name, uint32_t kind,
                             genfs_gen_fn gen, genfs_write_fn wr, void *ctx);
int genfs_add(genfs_node_t *dir, genfs_node_t *child);
/* Publish `root` at `target` under `fstype`.  Frees the tree on failure. */
int genfs_mount(const char *target, const char *fstype, genfs_node_t *root);

#endif /* VOID_GENFS_H */
