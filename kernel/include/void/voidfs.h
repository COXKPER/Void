/* VoidOS — VFS and filesystem backend interfaces. */
#ifndef VOID_VOIDFS_H
#define VOID_VOIDFS_H 1

#include <void/types.h>
#include <proc/process.h>

#define VFS_PATH_MAX 512
#define VFS_NAME_MAX 96
#define VFS_MAX_MOUNTS 16
#define VFS_KIND_REG 0
#define VFS_KIND_DIR 1
#define VFS_KIND_SPECIAL 2
#define VFS_MNT_RO 1u

typedef struct vfs_node vfs_node_t;
typedef struct vfs_ops vfs_ops_t;
typedef struct vfs_mount vfs_mount_t;
typedef struct vfs_file_t vfs_file_t;

/* Backend nodes embed this as their first field. */
struct vfs_node {
    uint32_t kind;
    uint32_t flags;
    uint64_t size;
    uint64_t ino;
    uint64_t open_count;
    void *private_data;
};

/* Operations receive the backend mount-private pointer. Reads/writes return
 * byte counts or negative -VE_* values; mutators return 0 or negative errors. */
struct vfs_ops {
    vfs_node_t *(*lookup)(void *fs, vfs_node_t *dir, const char *name);
    /* `flags` are the open-file flags of the caller's fd (O_NONBLOCK reaches
     * the console line discipline through here). */
    int64_t (*read)(void *fs, vfs_node_t *node, uint64_t pos, void *buf,
                    uint64_t n, uint32_t flags);
    int64_t (*write)(void *fs, vfs_node_t *node, uint64_t pos, const void *buf, uint64_t n);
    int (*create)(void *fs, vfs_node_t *dir, const char *name, vfs_node_t **out);
    int (*mkdir)(void *fs, vfs_node_t *dir, const char *name, vfs_node_t **out);
    int (*unlink)(void *fs, vfs_node_t *dir, const char *name);
    int (*rmdir)(void *fs, vfs_node_t *dir, const char *name);
    int (*rename)(void *fs, vfs_node_t *old_dir, const char *old_name,
                  vfs_node_t *new_dir, const char *new_name);
    int64_t (*readdir)(void *fs, vfs_node_t *dir, uint64_t index,
                       char *name, uint64_t cap, vfs_node_t **out);
    int (*truncate)(void *fs, vfs_node_t *node, uint64_t size);
    const void *(*map_data)(void *fs, vfs_node_t *node, uint64_t *size);
    void (*release)(void *fs, vfs_node_t *node);
    int (*sync)(void *fs);
    void (*destroy)(void *fs, vfs_node_t *root);
    uint64_t (*used_bytes)(void *fs);
    uint64_t (*capacity_bytes)(void *fs);
    void *(*open)(void *fs,vfs_node_t *node,int flags);
    int (*close)(void *fs,vfs_node_t *node,void *handle);
    int64_t (*read_file)(void *fs,vfs_node_t *node,void *handle,uint64_t pos,void *buf,uint64_t count);
    int64_t (*write_file)(void *fs,vfs_node_t *node,void *handle,uint64_t pos,const void *buf,uint64_t count);
};

struct vfs_mount {
    bool inuse;
    char path[VFS_PATH_MAX];
    char fstype[16];
    uint32_t flags;
    const vfs_ops_t *ops;
    void *fs;
    vfs_node_t *root;
    uint64_t capacity_bytes;
    uint64_t used_bytes;
};

typedef struct {
    char path[VFS_PATH_MAX];
    char fstype[16];
    uint32_t flags;
    uint32_t reserved;
    uint64_t capacity_bytes;
    uint64_t used_bytes;
} void_mount_info_t;

typedef int (*vfs_fs_mount_fn)(const char *source, const char *target);

/* VFS core and initial backends. */
void voidfs_init(void);
bool voidfs_mount_initrd(const void *archive, uint64_t size);
bool voidfs_is_mounted(void);
bool voidfs_is_initrd_mounted(void);
uint64_t voidfs_initrd_bytes(void);
uint64_t voidfs_file_bytes(void);
bool voidfs_find_file(const char *path, const void **data, uint64_t *size);
void *voidfs_read_file_alloc(const char *path, uint64_t *size_out);
int64_t voidfs_read_exec_file_alloc(const char *path, void **data, uint64_t *size_out);
int64_t voidfs_exec_file(process_t *p, uint64_t upath, void **image, uint64_t *size_out);
void vfs_close_process_fds(process_t *p);
void vfs_file_ref_inc(void *file);
int vfs_get_file_info(void *file_obj, const char **out_data, uint64_t *out_size, int *out_kind);
void vfs_put_file_data(const char *data);

int vfs_register_fstype(const char *name, vfs_fs_mount_fn fn);
int vfs_mount(const char *path, const char *fstype, const vfs_ops_t *ops,
              void *fs, vfs_node_t *root, uint32_t flags);
int vfs_umount(const char *path);
vfs_mount_t *vfs_mount_at(const char *path);
uint32_t vfs_mount_count(void);
uint32_t vfs_mount_snapshot(void_mount_info_t *out, uint32_t cap);
int vfs_resolve(const char *path, vfs_mount_t **mount, vfs_node_t **node);

/* Namespace-aware resolution: exactly vfs_resolve(), but every candidate the
 * calling process's bind table (fs/ns.h) produces is tried in union order and
 * the first that exists wins.  A process with no binds gets one candidate —
 * the path itself — so this is a no-op wrapper over vfs_resolve(). */
int vfs_resolve_in(process_t *p, const char *path, vfs_mount_t **mount,
                   vfs_node_t **node);

/* 9front cmount()'s Emount rules: the mount point and the thing bound onto it
 * must both exist and agree about being a directory, and a non-directory
 * accepts only MREPL.  Returns 0 or -VE_*. */
int64_t vfs_mount_point_ok(process_t *p, const char *from, const char *to,
                           int flags);

void vfs_init_defaults(void);
int tmpfs_mount(const char *source, const char *target);

int64_t sys_vfs_open(process_t *p, uint64_t upath, int flags);
int64_t sys_vfs_read(process_t *p, int fd, uint64_t ubuf, uint64_t count);
int64_t sys_vfs_write(process_t *p, int fd, uint64_t ubuf, uint64_t count);
int64_t sys_vfs_ioctl(process_t *p, int fd, uint64_t request, uint64_t arg);
int64_t sys_vfs_close(process_t *p, int fd);
int64_t sys_vfs_lseek(process_t *p, int fd, int64_t offset, int whence);
int64_t sys_vfs_chdir(process_t *p, uint64_t upath);
int64_t sys_vfs_getcwd(process_t *p, uint64_t ubuf, uint64_t size);
int64_t sys_vfs_readdir(process_t *p, int fd, uint64_t ubuf);
int64_t sys_vfs_mkdir(process_t *p, uint64_t upath);
int64_t sys_vfs_unlink(process_t *p, uint64_t upath);
int64_t sys_vfs_rmdir(process_t *p, uint64_t upath);
int64_t sys_vfs_rename(process_t *p, uint64_t oldpath, uint64_t newpath);
int64_t sys_vfs_mount(process_t *p, uint64_t source, uint64_t target,
                      uint64_t fstype, uint64_t flags);
int64_t sys_vfs_umount(process_t *p, uint64_t target);
int64_t sys_vfs_sync(process_t *p);
int vfs_sync_all(void);

#endif
