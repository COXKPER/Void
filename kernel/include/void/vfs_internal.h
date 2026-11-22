/* VFS core-private helpers shared with the voidfs backend. */
#ifndef VOID_VFS_INTERNAL_H
#define VOID_VFS_INTERNAL_H
#include <void/voidfs.h>

uint64_t vfs_strlen(const char *s);
bool vfs_streq(const char *a, const char *b);
bool vfs_absolutize(process_t *p, const char *path, char *out, uint64_t cap);
int vfs_copy_user_path(process_t *p, uint64_t upath, char *out, uint64_t cap);
int vfs_normalize(const char *in, char *out, uint64_t cap);
int voidfs_backend_init(vfs_node_t **root_out);
extern const vfs_ops_t voidfs_vfs_ops;

#endif
