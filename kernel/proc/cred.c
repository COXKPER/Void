/* VoidOS — Unix process credentials, implementation.
 *
 * Port provenance: see include/proc/cred.h (4.4BSD-Lite2 kern_prot.c).
 * Ported and adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only); the
 * upstream notice above still governs this port.  See LICENSE.
 */
#include <proc/cred.h>
#include <syscall/syscall.h>

void cred_init(proc_cred_t *c) {
    c->ruid = CRED_ROOT_UID;
    c->euid = CRED_ROOT_UID;
    c->rgid = CRED_ROOT_GID;
    c->egid = CRED_ROOT_GID;
    c->umask = CRED_DEFAULT_UMASK;
}

void cred_copy(proc_cred_t *dst, const proc_cred_t *src) {
    *dst = *src;
}

/* ── setuid ─────────────────────────────────────────────────────────────
 * BSD (kern_prot.c:247) allows a process holding root to set any id, and a
 * non-root process to set only its own real or effective id.  Both real and
 * effective ids move together, which is the historical behaviour and the
 * one `login` sequences expect. */
int sys_setuid(process_t *p, uid_t_v uid) {
    if (!p) return -VE_PERM;
    bool is_root = (p->cred.euid == CRED_ROOT_UID);
    if (!is_root && uid != p->cred.ruid && uid != p->cred.euid)
        return -VE_PERM;
    p->cred.ruid = uid;
    p->cred.euid = uid;
    return 0;
}

/* ── setgid ─────────────────────────────────────────────────────────────
 * Identical privilege rule to setuid (kern_prot.c:315). */
int sys_setgid(process_t *p, gid_t_v gid) {
    if (!p) return -VE_PERM;
    bool is_root = (p->cred.euid == CRED_ROOT_UID);
    if (!is_root && gid != p->cred.rgid && gid != p->cred.egid)
        return -VE_PERM;
    p->cred.rgid = gid;
    p->cred.egid = gid;
    return 0;
}

/* ── umask ──────────────────────────────────────────────────────────────
 * BSD (kern_prot.c:2360) stores `newmask & ALLPERMS` and returns the old
 * mask.  VoidOS has no permission bits yet, so the mask is remembered and
 * reported (both readable and settable) but not applied to inodes; the VFS
 * will consult it when mode bits land. */
int64_t sys_umask(process_t *p, uint32_t newmask) {
    if (!p) return -VE_PERM;
    uint16_t old = p->cred.umask;
    p->cred.umask = (uint16_t)(newmask & 0777u);
    return (int64_t)old;
}
