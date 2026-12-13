/* VoidOS — canonical system identity (uname(2), /proc/version)
 *
 * One source of truth for "what am I running on": the kernel's UTS name tuple
 * plus the version numbers.  SYS_void_info packs the same major/minor, so
 * bumping VOID_KERNEL_* moves every reporter at once.
 *
 * The tuple is Linux's `struct utsname` shape (6 fields, 65 bytes each, all
 * NUL-terminated) so a libc port drops in unchanged — Void's `domainname`
 * is always empty, there is no NIS domain here.
 *
 * SPDX-License-Identifier: MIT OR GPL-2.0-only
 */
#ifndef VOID_UTSNAME_H
#define VOID_UTSNAME_H 1

#include <void/types.h>

#define VOID_KERNEL_MAJOR   1
#define VOID_KERNEL_MINOR   0
#define VOID_KERNEL_PATCH   0
#define VOID_KERNEL_MACHINE "x86_64"
#define VOID_KERNEL_VERSION "#1 SMP"
#define VOID_KERNEL_SYSNAME "VoidOS"
#define VOID_KERNEL_NODENAME "voidos"

#define VOID_STR_(x) #x
#define VOID_STR(x)  VOID_STR_(x)
#define VOID_KERNEL_RELEASE \
    VOID_STR(VOID_KERNEL_MAJOR) "." VOID_STR(VOID_KERNEL_MINOR) "." \
    VOID_STR(VOID_KERNEL_PATCH)

#define VOID_UTS_FIELD 65

struct void_utsname {
    char sysname[VOID_UTS_FIELD];
    char nodename[VOID_UTS_FIELD];
    char release[VOID_UTS_FIELD];
    char version[VOID_UTS_FIELD];
    char machine[VOID_UTS_FIELD];
    char domainname[VOID_UTS_FIELD];
};

/* Read-only, filled at compile time — no lock, no init order. */
extern const struct void_utsname g_utsname;

#endif /* VOID_UTSNAME_H */
