/* VoidOS — Unix process credentials (uid/gid/umask)
 *
 * Port provenance: 4.4BSD-Lite2 usr/src/sys/kern/kern_prot.c and
 *                  usr/src/sys/sys/filedesc.h (fd_cmask).
 *   Copyright (c) 1982, 1986, 1989, 1993
 *        The Regents of the University of California.  All rights reserved.
 *   Redistribution and use in source and binary forms, with or without
 *   modification, are permitted provided that the following conditions
 *   are met:
 *   1. Redistributions of source code must retain the above copyright
 *      notice, this list of conditions and the following disclaimer.
 *   2. Redistributions in binary form must reproduce the above copyright
 *      notice, this list of conditions and the following disclaimer in the
 *      documentation and/or other materials provided with the distribution.
 *   3. All advertising materials mentioning features or use of this software
 *      must display the following acknowledgement:
 *        This product includes software developed by the University of
 *        California, Berkeley and its contributors.
 *   4. Neither the name of the University nor the names of its contributors
 *      may be used to endorse or promote products derived from this software
 *      without specific prior written permission.
 *   THIS SOFTWARE IS PROVIDED BY THE REGENTS AND CONTRIBUTORS ``AS IS'' AND
 *   ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 *   IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 *   PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE REGENTS OR CONTRIBUTORS
 *   BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 *   CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 *   SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 *   INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 *   CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 *   ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 *   THE POSSIBILITY OF SUCH DAMAGE.
 *
 * Ported and adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only); the
 * upstream notice above still governs this port.  See LICENSE.
 *
 * Reference anchors:
 *   kern_prot.c:247  setuid()     -> sys_setuid()
 *   kern_prot.c:2360 umask()      -> sys_umask()
 *   filedesc.h:61    u_short fd_cmask
 *
 * ── VoidOS policy ──────────────────────────────────────────────────────
 * There is no user database yet: the initial credential is uid 0 / gid 0
 * (root), inherited by fork and preserved across exec.  BSD's setuid() lets
 * a process drop to, or (as root) raise to, any id; that rule is kept
 * verbatim because it is what a future login path will rely on.  Nothing
 * consults the credentials for permission decisions yet — the VFS mount
 * table and the ns bind table remain the only access control.  That is a
 * documented gap, not an accident: `ponytail:` marks the upgrade path.
 */
#ifndef VOID_CRED_H
#define VOID_CRED_H 1

#include <void/types.h>
#include <proc/process.h>

/* Initial credentials for a fresh process: root, umask 022 (the v7/BSD
 * default that lets group and other read but not write). */
#define CRED_ROOT_UID  0u
#define CRED_ROOT_GID  0u
#define CRED_DEFAULT_UMASK 022u

/* Fill `c` with the boot credentials.  Called by process_alloc(). */
void cred_init(proc_cred_t *c);

/* Inherit: fork gives the child an exact copy (BSD does this by sharing the
 * cred struct; VoidOS keeps a per-process copy). */
void cred_copy(proc_cred_t *dst, const proc_cred_t *src);

/* ── setters, returning 0 or -errno ───────────────────────────────────── */
int sys_setuid(process_t *p, uid_t_v uid);
int sys_setgid(process_t *p, gid_t_v gid);
/* umask(newmask): stores newmask & 0777, returns the previous mask.  This is
 * the one setter whose success value is data, not 0, so it returns int64_t. */
int64_t sys_umask(process_t *p, uint32_t newmask);

#endif /* VOID_CRED_H */
