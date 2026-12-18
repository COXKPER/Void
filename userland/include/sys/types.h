/* VoidOS — <sys/types.h> for freestanding userland
 *
 * The x86_64 LP64 shapes.  sizes are 64-bit because the kernel's fd offsets
 * and file sizes are uint64_t (see kernel/include/void/voidfs.h).
 *
 * Adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only).  See LICENSE.
 */
#ifndef VOID_USERLAND_SYS_TYPES_H
#define VOID_USERLAND_SYS_TYPES_H 1

#include <stddef.h>
#include <stdint.h>

typedef long          ssize_t;
typedef long          off_t;
typedef int32_t       pid_t;
typedef uint32_t      uid_t;
typedef uint32_t      gid_t;
typedef uint32_t      mode_t;
typedef uint64_t      ino_t;
typedef uint64_t      dev_t;
typedef int64_t       time_t;
typedef long          clock_t;
typedef uint32_t      nlink_t;

#endif /* VOID_USERLAND_SYS_TYPES_H */
