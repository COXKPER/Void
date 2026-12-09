/* VoidOS — per-process namespace (bind/mount table)
 *
 * Port provenance: Plan 9 `bind(2)` / 9front `sys/src/9/port/sysfile.c`
 * (`bindmount()`) and `sys/src/9/port/chan.c` (`cmount()` / `Mhead` /
 * `Mount` / `struct Mhead` in portdat.h).  Flag values are 9front's
 * `sys/include/libc.h`:
 *
 *      #define MREPL   0x0000   -- mount replaces object
 *      #define MBEFORE 0x0001   -- mount goes before others in the union dir
 *      #define MAFTER  0x0002   -- mount goes after others in the union dir
 *      #define MCREATE 0x0004   -- permit creation in the mounted directory
 *      #define MMASK   0x0017   -- all bits on
 *
 * Upstream models a mount point as a `Mhead` hung off the channel, holding a
 * chain of `Mount` records whose `to` channels are unioned in order.  VoidOS
 * has no channel objects, so the same information is kept as a per-process
 * table keyed by the *path* of the mount point: each record is one member of
 * the union at that point, and table order is union order.  This is the
 * whole of the change — path resolution then substitutes at the mount point.
 *
 * ponytail: mount points are matched by absolute path, not by inode, because
 * the Void VFS is a readonly tree without stable per-node identity in the fd
 * layer.  Add qid-keyed matching (a `p9_qid_t` on each vnode) when the tree
 * gains one; the bind flags and union rules do not change.
 */
#ifndef VOID_FS_NS_H
#define VOID_FS_NS_H 1

#include <void/types.h>

/* Forward declaration only: ns.h is included by process.h's own users, so it
 * must not include proc/process.h (that would be a cycle). */
struct process;

#define NS_PATH_MAX     512
#define NS_MAX_MOUNTS   8      /* union members per process, all mount points */

/* 9front bind flags (sys/include/libc.h). */
#define NS_MREPL    0x0000
#define NS_MBEFORE  0x0001
#define NS_MAFTER   0x0002
#define NS_MCREATE  0x0004
#define NS_MMASK    0x0017

typedef struct {
    char     from[NS_PATH_MAX];    /* mount point, normalized absolute  */
    char     to[NS_PATH_MAX];      /* what is bound there, absolute     */
    int      order;                /* flags & MMASK: MORDER | MCREATE      */
    uint32_t id;                   /* stable per-bind id (for diagnostics) */
} ns_mount_t;

/* Entries are packed: m[0 .. count-1] are live, in union order. */
typedef struct ns_table {
    ns_mount_t m[NS_MAX_MOUNTS];
    uint32_t   count;
    uint32_t   next_id;
} ns_t;

/* ── path helpers ─────────────────────────────────────────────────────── */

/* Lexically normalize an absolute path: collapse "//", drop ".", apply "..",
 * drop a trailing slash (except on the root).  Returns false when the result
 * does not fit `cap`, or when `abs` does not start with '/'.  Lexical only —
 * no filesystem access, so it never returns an error for a missing path. */
bool ns_normalize(const char *abs, char *out, uint64_t cap);

/* True when `path` is `mp` itself or lives underneath it, and when so sets
 * `*suffix` to the remainder ("" for an exact match, otherwise starting
 * with '/').  Both arguments must be normalized. */
bool ns_under(const char *path, const char *mp, const char **suffix);

/* ── table ────────────────────────────────────────────────────────────── */

/* Allocate an empty namespace table (heap; NULL on failure). */
ns_t *ns_create(void);

/* Free a table and release its slot. */
void ns_destroy(ns_t *ns);

/* Copy `src` into `dst` (fork).  Returns false when dst is too small, which
 * cannot happen with identical tables but keeps the call total. */
bool ns_copy(ns_t *dst, const ns_t *src);

/* Add one union member.  `from` and `to` are normalized here.  `flags` is
 * a 9front bind flag word: `flags & 3` is MREPL/MBEFORE/MAFTER and MCREATE
 * rides alongside; anything outside MMASK is rejected with -VE_INVAL.
 * MREPL replaces every member at `from`, MBEFORE inserts at the head of
 * that point's group, MAFTER appends to its tail.  Returns 0, or -VE_INVAL
 * (bad flag word, unnormalizable path) / -VE_NOMEM (table full). */
int ns_bind(ns_t *ns, const char *from, const char *to, int flags);

/* Remove every member mounted at `from`.  Returns 0 if something was
 * removed, -VE_NOENT otherwise. */
int ns_unbind(ns_t *ns, const char *from);

/* Number of members mounted at exactly `from` (0 = no mount there). */
uint32_t ns_member_count(const ns_t *ns, const char *from);

/* Fill `out` with the members at exactly `from`, in union order.  Returns
 * the count written (bounded by `max`). */
uint32_t ns_members(const ns_t *ns, const char *from, ns_mount_t *out,
                    uint32_t max);

/* Deepest mount point at or above `abs`, in union order.  On success sets
 * `out` to that mount point path (normalized) and `*suffix` to the remainder
 * of `abs` past it, returning true.  Returns false when `abs` lies under no
 * mount point. */
bool ns_find_mount(const ns_t *ns, const char *abs, char *out, uint64_t cap,
                   const char **suffix);

/* Translate `abs` into the ordered list of real paths to try, applying the
 * union at the deepest mount point above it: member 0 first, member 1 on
 * failure, and so on, then the unsubstituted original when no member
 * replaced it (9front keeps the mounted-on directory visible below the
 * union unless MREPL dropped it).  Writes at most `max` NUL-terminated
 * paths into `out` (each cap_bytes wide) and returns the count; 1 with the
 * original path when nothing is mounted above `abs`.  Returns 0 when `abs`
 * cannot be normalized or a path does not fit. */
uint32_t ns_candidates(const ns_t *ns, const char *abs, char *out,
                       uint32_t cap_bytes, uint32_t max);

/* ── syscall handlers ─────────────────────────────────────────────────
 * Both take user pointers and validate them through the same
 * user_range_ok()/copy_from_user() path as the VFS syscalls; a bad pointer
 * is -VE_FAULT and never a kernel fault.  `ufrom`/`uto` are resolved against
 * the calling process's cwd when relative, exactly like open(2).  Return 0,
 * or a negative -VE_*. */
/* Bind flags are the 9front word in fs/ns.h (NS_MREPL/MBEFORE/MAFTER plus
 * the optional MCREATE bit); anything outside NS_MMASK is -VE_INVAL. */
int64_t sys_ns_bind(struct process *p, uint64_t ufrom, uint64_t uto, int flags);
int64_t sys_ns_unbind(struct process *p, uint64_t upath);

/* Kernel self-check of the table + path helpers.  Returns failure count. */
uint32_t ns_selftest(void);

#endif /* VOID_FS_NS_H */
