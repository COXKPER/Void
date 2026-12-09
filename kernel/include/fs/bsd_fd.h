/* VoidOS — BSD file-descriptor semantics (dup/dup2/F_DUPFD/FD_CLOEXEC)
 *
 * Port provenance: 4.4BSD-Lite2 usr/src/sys/kern/kern_descrip.c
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
 * ── What VoidOS keeps of the BSD model ──────────────────────────────────
 * BSD keeps the *open file* (struct file) separate from the *descriptor*
 * slot (fd_ofiles[]), so dup() gives two slots pointing at one file: the
 * offset and the open flags are shared, while the close-on-exec bit is
 * per-slot (fd_ofileflags[]).  VoidOS's fd_entry_t already holds a refcounted
 * vfs_file_t, so this module reproduces that split exactly:
 *
 *   fd_entry_t.object  -> shared open file (offset lives in vfs_file_t.pos)
 *   fd_entry_t.flags   -> shared open-file status flags (F_GETFL/F_SETFL)
 *   fd_entry_t.fdflags -> per-slot FD_CLOEXEC (F_GETFD/F_SETFD)
 *
 * finishdup() is BSD's shared tail of dup/dup2/F_DUPFD: it installs the same
 * file in the new slot, bumps the reference, and clears the close-on-exec bit
 * on the *new* slot (the copy is never close-on-exec by itself).
 */
#ifndef VOID_BSD_FD_H
#define VOID_BSD_FD_H 1

#include <void/types.h>
#include <proc/process.h>

/* fd_ofileflags[] bit kept by BSD (see sys/filedesc.h UF_EXCLOSE).  The
 * userland value is the POSIX FD_CLOEXEC, which is the same bit. */
#define BSD_FD_CLOEXEC 1u

/* ── descriptor-level control (fcntl F_GETFD / F_SETFD) ────────────────── */
/* Return the FD_CLOEXEC bit for `fd`, or -VE_BADF. */
int bsd_fd_getfd(process_t *p, int fd);
/* Set/clear FD_CLOEXEC; only bit 0 of `arg` is stored (BSD masks with 1). */
int bsd_fd_setfd(process_t *p, int fd, uint64_t arg);

/* ── file duplication ─────────────────────────────────────────────────── */
/* dup(fd): lowest free slot, shared open file.  Returns the new fd or -errno. */
int bsd_dup(process_t *p, int fd);
/* dup2(from, to): `to` becomes a second reference to `from`, closing whatever
 * `to` held.  to == from is a no-op that still validates.  Returns `to`. */
int bsd_dup2(process_t *p, int from, int to);
/* fcntl(fd, F_DUPFD, min): lowest free slot >= min.  Returns the new fd. */
int bsd_fddup(process_t *p, int fd, int minfd);

/* ── exec hook ────────────────────────────────────────────────────────── */
/* Drop every descriptor whose slot carries FD_CLOEXEC.  Called by execve
 * after the new image is installed, exactly where BSD's fdexecve() walks
 * fd_ofileflags.  Returns the number of descriptors closed. */
int bsd_fd_close_on_exec(process_t *p);

#endif /* VOID_BSD_FD_H */
