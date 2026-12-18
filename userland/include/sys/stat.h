/* VoidOS — <sys/stat.h> for freestanding userland
 *
 * `struct stat` mirrors the fields the shell and the ported utilities
 * actually read: mode (regular vs directory), size and owner.  There is no
 * inode number, device or timestamp because VoidOS's VFS has no such
 * metadata (kernel/include/void/voidfs.h vfs_node_t).  `stat()` is derived
 * from open(2)+lseek(2)/readdir(2) in userland/libc/posix.c — the kernel
 * exposes no SYS_stat yet, and inventing one to report zeros would be worse
 * than deriving the truth from the calls that exist.
 *
 * Adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only).  See LICENSE.
 */
#ifndef VOID_USERLAND_SYS_STAT_H
#define VOID_USERLAND_SYS_STAT_H 1

#include <sys/types.h>

#define S_IFMT   0170000
#define S_IFREG  0100000
#define S_IFDIR  0040000
#define S_ISUID  04000
#define S_ISGID  02000
#define S_ISVTX  01000
#define S_IRWXU  0700
#define S_IRUSR  0400
#define S_IWUSR  0200
#define S_IXUSR  0100
#define S_IRWXG  070
#define S_IRWXO  07

#define S_ISREG(m)  (((m) & S_IFMT) == S_IFREG)
#define S_ISDIR(m)  (((m) & S_IFMT) == S_IFDIR)
#define S_ISCHR(m)  0
#define S_ISBLK(m)  0
#define S_ISFIFO(m) 0
#define S_ISLNK(m)  0

struct stat {
    mode_t  st_mode;
    off_t   st_size;
    uid_t   st_uid;
    gid_t   st_gid;
    ino_t   st_ino;
    dev_t   st_dev;
};

int stat(const char *path, struct stat *st);
int lstat(const char *path, struct stat *st);   /* no symlinks: == stat */
int fstat(int fd, struct stat *st);
int fchmod(int fd, mode_t mode);                /* no-op: no permission bits */
int chmod(const char *path, mode_t mode);
int mkdir(const char *path, mode_t mode);
mode_t umask(mode_t mask);

#endif /* VOID_USERLAND_SYS_STAT_H */
