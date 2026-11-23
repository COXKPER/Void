/* VoidOS — BeFS (BFS1) backend: public API. */
#ifndef VOID_BEFS_H
#define VOID_BEFS_H 1
#include <void/types.h>

#define BEFS_MOUNT_POINT "/mnt/befs"
#define BEFS_MAX_XATTR_NAME 64

/* Probe /dev/vda and mount it at BEFS_MOUNT_POINT when a valid BFS1
 * superblock is present. Safe to call when no disk is attached. */
void befs_init(void);

/* fstype entry point (registered as "befs"); source is the block device
 * path, target the mount point. Returns 0 or a negative -VE_* value. */
int befs_mount(const char *source, const char *target);

bool befs_present(void);
uint64_t befs_block_size(void);
uint64_t befs_total_blocks(void);
uint64_t befs_used_blocks(void);

/* Extended attributes (BeFS small_data). `ino` is the inode block number as
 * reported by vfs_node_t.ino. get returns the byte count, or -VE_NOENT;
 * set/list/remove return 0 or a negative -VE_* value. `type` is the four-char
 * attribute type ('CSTR' for the file name, user types use 'USER'). */
int64_t befs_xattr_get(uint64_t ino, const char *name, void *buf, uint64_t cap);
int befs_xattr_set(uint64_t ino, uint32_t type, const char *name,
                   const void *data, uint64_t size);
int befs_xattr_remove(uint64_t ino, const char *name);
/* Fill `names` with newline-separated attribute names; returns the length. */
int64_t befs_xattr_list(uint64_t ino, char *names, uint64_t cap);
#endif
