/* VoidOS — <dirent.h> for freestanding userland
 *
 * opendir()/readdir() sit on SYS_readdir (kernel/vfs/vfs.c:254), which
 * returns one entry name per call and advances the file position.  So the
 * "directory stream" is just an fd plus a single-entry buffer: no libc
 * directory buffering, and rewinddir() is an lseek to 0.
 *
 * d_type is always DT_UNKNOWN because the kernel returns names only;
 * lstat()/stat() answer the type.  Filling it in would mean a stat per
 * entry, which the completion path in osh does anyway when it needs it.
 *
 * Adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only).  See LICENSE.
 */
#ifndef VOID_USERLAND_DIRENT_H
#define VOID_USERLAND_DIRENT_H 1

#include <limits.h>
#include <sys/types.h>

#define DT_UNKNOWN 0
#define DT_REG 8
#define DT_DIR 4
#define DT_LNK 10

struct dirent {
    ino_t d_ino;
    int   d_type;
    char  d_name[NAME_MAX + 1];
};

typedef struct __void_dir {
    int  fd;
    int  eof;
    struct dirent ent;
} DIR;

DIR *opendir(const char *path);
struct dirent *readdir(DIR *dir);
int closedir(DIR *dir);
void rewinddir(DIR *dir);

#endif /* VOID_USERLAND_DIRENT_H */
