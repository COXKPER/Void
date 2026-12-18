/* VoidOS — BSD file-descriptor semantics, implementation.
 *
 * Port provenance: see include/fs/bsd_fd.h (4.4BSD-Lite2 kern_descrip.c).
 * Ported and adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only); the
 * upstream notice above still governs this port.  See LICENSE.
 *
 * Reference anchors from the upstream file:
 *   kern_descrip.c:87   dup()      -> bsd_dup()
 *   kern_descrip.c:120  dup2()     -> bsd_dup2()
 *   kern_descrip.c:310  finishdup()-> bsd_finishdup()
 *   kern_descrip.c:495  fdalloc()  -> bsd_fdalloc()
 *   kern_descrip.c:186  F_DUPFD    -> bsd_fddup()
 */
#include <fs/bsd_fd.h>
#include <syscall/syscall.h>
#include <void/voidfs.h>
#include <mm/kheap.h>

/* ── descriptor validation ─────────────────────────────────────────────── */

/* 4.4BSD's EBADF test is a single range+duty check at the top of every
 * entry point (kern_descrip.c:110).  Slot 0..2 are TTY by birth, so "type ==
 * FD_NONE" is the VoidOS spelling of "fd_ofiles[fd] == NULL". */
static bool slot_live(process_t *p, int fd) {
    return p && fd >= 0 && fd < MAX_FDS && p->fds[fd].type != FD_NONE;
}

/* Close one slot.  FD_VFS descriptors own a refcounted vfs_file_t, so they go
 * through sys_vfs_close() (which drops the reference); every other kind is a
 * plain slot clear.  Mirrors BSD's closef() on the file being displaced. */
static void slot_close(process_t *p, int fd) {
    if (p->fds[fd].type == FD_VFS)
        (void)sys_vfs_close(p, fd);
    else if (p->fds[fd].type == FD_PIPE)
        pipe_fd_release(&p->fds[fd]); else {
        p->fds[fd].type   = FD_NONE;
        p->fds[fd].object = NULL;
        p->fds[fd].offset = 0;
        p->fds[fd].flags  = 0;
    }
    p->fds[fd].fdflags = 0;
}

/* ── fdalloc: lowest free slot, at or above `want` ──────────────────────
 * BSD searches from max(want, fd_freefile) (kern_descrip.c:495).  VoidOS has
 * no fd_freefile hint and the table is 16 slots wide, so the linear scan from
 * `want` is both simpler and exactly equivalent.  Slots below VFS_ROOT_FDS
 * are the console and only allocatable when `want` really asks for them. */
static int bsd_fdalloc(process_t *p, int want) {
    if (want < 0 || want >= MAX_FDS) return -VE_INVAL;
    for (int i = want; i < MAX_FDS; i++)
        if (p->fds[i].type == FD_NONE) return i;
    return -VE_BADF;                    /* table full: POSIX says EMFILE */
}

/* ── finishdup: BSD's shared tail ───────────────────────────────────────
 * Install the same open file in `new`, take a second reference, and clear the
 * close-on-exec bit on the new slot (kern_descrip.c:310-320).  The open-file
 * status flags are shared because they belong to the file, not the slot. */
static int bsd_finishdup(process_t *p, int old, int new) {
    fd_entry_t *src = &p->fds[old];
    fd_entry_t *dst = &p->fds[new];

    dst->type   = src->type;
    dst->object = src->object;
    dst->offset = src->offset;
    dst->flags  = src->flags;
    dst->fdflags = 0;                   /* UF_EXCLOSE cleared on the copy */

    if (dst->type == FD_VFS && dst->object)
        vfs_file_ref_inc(dst->object);
    else if (dst->type == FD_PIPE && dst->object)
        pipe_fd_ref(dst);
    return new;
}

/* ── fcntl F_GETFD / F_SETFD ───────────────────────────────────────────── */

int bsd_fd_getfd(process_t *p, int fd) {
    if (!slot_live(p, fd)) return -VE_BADF;
    return (int)(p->fds[fd].fdflags & BSD_FD_CLOEXEC);
}

int bsd_fd_setfd(process_t *p, int fd, uint64_t arg) {
    if (!slot_live(p, fd)) return -VE_BADF;
    p->fds[fd].fdflags = (uint32_t)(arg & 1);   /* BSD: `& 1`, only bit 0 */
    return 0;
}

/* ── dup ───────────────────────────────────────────────────────────────── */

int bsd_dup(process_t *p, int fd) {
    if (!slot_live(p, fd)) return -VE_BADF;
    int new = bsd_fdalloc(p, 0);
    if (new < 0) return new;
    return bsd_finishdup(p, fd, new);
}

/* ── dup2 ──────────────────────────────────────────────────────────────── */

int bsd_dup2(process_t *p, int from, int to) {
    if (!slot_live(p, from) || to < 0 || to >= MAX_FDS)
        return -VE_BADF;
    if (from == to) return to;           /* validated, nothing to do */

    /* dup2() must succeed even if closing the target fails: BSD calls
     * closef() and ignores the error (kern_descrip.c:150). */
    if (p->fds[to].type != FD_NONE)
        slot_close(p, to);
    return bsd_finishdup(p, from, to);
}

/* ── fcntl(fd, F_DUPFD, min) ───────────────────────────────────────────── */

int bsd_fddup(process_t *p, int fd, int minfd) {
    if (!slot_live(p, fd)) return -VE_BADF;
    if (minfd < 0 || minfd >= MAX_FDS) return -VE_INVAL;
    int new = bsd_fdalloc(p, minfd);
    if (new < 0) return new;
    return bsd_finishdup(p, fd, new);
}

/* ── exec: close-on-exec sweep ─────────────────────────────────────────── */

int bsd_fd_close_on_exec(process_t *p) {
    if (!p) return 0;
    int n = 0;
    for (int fd = 0; fd < MAX_FDS; fd++)
        if (p->fds[fd].type != FD_NONE &&
            (p->fds[fd].fdflags & BSD_FD_CLOEXEC)) {
            slot_close(p, fd);
            n++;
        }
    return n;
}
