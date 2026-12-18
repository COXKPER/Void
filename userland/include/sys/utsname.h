/* VoidOS — <sys/utsname.h> for freestanding userland
 *
 * The kernel's SYS_uname fills a Linux-shaped `struct utsname`
 * (system/include/void.h), so this header is the same shape and uname()
 * is a thin wrapper.  gethostname() lives in <unistd.h> and derives from
 * the same call's nodename field.
 *
 * Adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only).  See LICENSE.
 */
#ifndef VOID_USERLAND_SYS_UTSNAME_H
#define VOID_USERLAND_SYS_UTSNAME_H 1

struct utsname {
    char sysname[65];
    char nodename[65];
    char release[65];
    char version[65];
    char machine[65];
    char domainname[65];
};

int uname(struct utsname *out);

#endif /* VOID_USERLAND_SYS_UTSNAME_H */
