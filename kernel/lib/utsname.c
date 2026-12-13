/* VoidOS — the system identity tuple, compiled once
 *
 * The struct is 390 bytes of string literals, so it lives in .rodata with no
 * initializer function to call and nothing to keep in sync at runtime.
 *
 * SPDX-License-Identifier: MIT OR GPL-2.0-only
 */
#include <void/utsname.h>

const struct void_utsname g_utsname = {
    .sysname    = VOID_KERNEL_SYSNAME,
    .nodename   = VOID_KERNEL_NODENAME,
    .release    = VOID_KERNEL_RELEASE,
    .version    = VOID_KERNEL_VERSION,
    .machine    = VOID_KERNEL_MACHINE,
    .domainname = "",
};
