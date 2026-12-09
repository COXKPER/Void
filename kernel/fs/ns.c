/* VoidOS — per-process namespace: bind/mount union table
 *
 * Port provenance: 9front `sys/src/9/port/chan.c` (`cmount`, `cunmount`,
 * `Mhead`/`Mount` list maintenance) and `sys/src/9/port/sysfile.c`
 * (`bindmount`).  Plan 9 Foundation MIT licence; see fs/ns.h for the notice.
 *
 * The union rules are upstream's, unchanged:
 *   - MREPL replaces the members already mounted at the point;
 *   - MBEFORE inserts at the head of that point's member list;
 *   - MAFTER appends to the tail;
 *   - a point with no members is simply a directory, so the bottom-most
 *     (original) directory stays visible only when nothing replaced it.
 * Upstream hangs the list off a channel (Mhead); here the same ordering is
 * a packed array keyed by the mount point's normalized path.
 */
#include <fs/ns.h>
#include <proc/process.h>
#include <void/voidfs.h>
#include <mm/kheap.h>
#include <dev/serial.h>
#include <syscall/syscall.h>

/* ── string helpers (kernel has no libc) ──────────────────────────────── */
static uint64_t slen(const char *s) {
    uint64_t n = 0;
    if (!s) return 0;
    while (s[n]) n++;
    return n;
}

static bool seq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == *b;
}

/* Bounded copy incl. NUL; false when it does not fit. */
static bool scpy(char *dst, const char *src, uint64_t cap) {
    uint64_t n = slen(src);
    if (n >= cap) return false;
    for (uint64_t i = 0; i <= n; i++) dst[i] = src[i];
    return true;
}

/* ── path normalization ───────────────────────────────────────────────── */

bool ns_normalize(const char *abs, char *out, uint64_t cap) {
    if (!abs || !out || cap < 2 || abs[0] != '/') return false;

    uint64_t o = 0;
    const char *p = abs;

    while (*p) {
        while (*p == '/') p++;              /* collapse slash runs */
        if (!*p) break;

        const char *comp = p;
        while (*p && *p != '/') p++;
        uint64_t clen = (uint64_t)(p - comp);

        if (clen == 1 && comp[0] == '.') continue;      /* "." stays put */
        if (clen == 2 && comp[0] == '.' && comp[1] == '.') {
            /* ".." pops one component; at the root it is a no-op */
            while (o > 0 && out[o - 1] != '/') o--;
            if (o > 0) o--;                 /* drop the separating slash */
            continue;
        }

        if (o + 1 + clen >= cap) return false;
        out[o++] = '/';
        for (uint64_t i = 0; i < clen; i++) out[o++] = comp[i];
    }

    if (o == 0) {                           /* the root */
        if (cap < 2) return false;
        out[0] = '/';
        o = 1;
    }
    out[o] = '\0';
    return true;
}

bool ns_under(const char *path, const char *mp, const char **suffix) {
    if (!path || !mp || path[0] != '/' || mp[0] != '/') return false;
    if (suffix) *suffix = NULL;

    uint64_t ml = slen(mp);
    if (ml == 1) {                          /* mounted at the root */
        /* The root's own suffix is empty: "/" is exactly the mount point,
         * and everything below it is carried without the leading slash,
         * matching how the member join drops a redundant separator. */
        if (suffix) *suffix = (path[1] == '\0') ? "" : path;
        return true;
    }
    for (uint64_t i = 0; i < ml; i++)
        if (path[i] != mp[i]) return false;
    if (path[ml] != '\0' && path[ml] != '/') return false;
    if (suffix) *suffix = path + ml;
    return true;
}

/* ── table ────────────────────────────────────────────────────────────── */

ns_t *ns_create(void) {
    ns_t *ns = kmalloc(sizeof(ns_t));
    if (!ns) return NULL;
    for (uint64_t i = 0; i < sizeof(ns_t); i++) ((uint8_t *)ns)[i] = 0;
    ns->next_id = 1;
    return ns;
}

void ns_destroy(ns_t *ns) {
    if (ns) kfree(ns);
}

bool ns_copy(ns_t *dst, const ns_t *src) {
    if (!dst || !src) return false;
    for (uint64_t i = 0; i < sizeof(ns_t); i++)
        ((uint8_t *)dst)[i] = ((const uint8_t *)src)[i];
    return true;
}

/* First index whose member is mounted at `from`; count when absent. */
static uint32_t group_start(const ns_t *ns, const char *from) {
    for (uint32_t i = 0; i < ns->count; i++)
        if (seq(ns->m[i].from, from)) return i;
    return ns->count;
}

/* Exclusive end of the member group starting at `start`. */
static uint32_t group_end(const ns_t *ns, uint32_t start) {
    uint32_t i = start;
    while (i < ns->count && seq(ns->m[i].from, ns->m[start].from)) i++;
    return i;
}

static void remove_range(ns_t *ns, uint32_t at, uint32_t n) {
    for (uint32_t i = at; i + n < ns->count; i++)
        ns->m[i] = ns->m[i + n];
    ns->count -= n;
}

static bool insert_at(ns_t *ns, uint32_t at, const ns_mount_t *e) {
    if (ns->count >= NS_MAX_MOUNTS) return false;
    for (uint32_t i = ns->count; i > at; i--) ns->m[i] = ns->m[i - 1];
    ns->m[at] = *e;
    ns->count++;
    return true;
}

int ns_bind(ns_t *ns, const char *from, const char *to, int flags) {
    if (!ns) return -VE_INVAL;
    if (!from || !to) return -VE_INVAL;
    if (from[0] != '/' || to[0] != '/') return -VE_INVAL;

    char nfrom[NS_PATH_MAX], nto[NS_PATH_MAX];
    if (!ns_normalize(from, nfrom, sizeof nfrom)) return -VE_INVAL;
    if (!ns_normalize(to, nto, sizeof nto)) return -VE_INVAL;
    /* 9front splits the flag word: `o = flags & MORDER` picks replace/before/
     * after, and MCREATE is an independent bit carried alongside.  Reject
     * anything outside MMASK so a caller cannot smuggle in stray bits. */
    if (flags & ~NS_MMASK) return -VE_INVAL;
    int ord    = flags & 0x0003;                /* MORDER */
    int create = flags & NS_MCREATE;

    ns_mount_t e;
    for (uint64_t i = 0; i < sizeof e; i++) ((uint8_t *)&e)[i] = 0;
    if (!scpy(e.from, nfrom, sizeof e.from)) return -VE_INVAL;
    if (!scpy(e.to, nto, sizeof e.to)) return -VE_INVAL;
    e.order = ord | create;
    e.id = ns->next_id++;

    uint32_t start = group_start(ns, nfrom);
    uint32_t end = group_end(ns, start);

    /* 9front cmount(): mounting somewhere that has no mount head yet records
     * the mounted-on directory as the first member of the union unless the
     * flag is MREPL -- "if(m == nil){ ... if(order != MREPL) m->mount =
     * newmount(m, old, 0, 0); }".  Modelling that base as an ordinary member
     * keeps lookup uniform: the union list *is* the search order. */
    if (start == ns->count && ord != NS_MREPL) {
        ns_mount_t base;
        for (uint64_t i = 0; i < sizeof base; i++) ((uint8_t *)&base)[i] = 0;
        if (!scpy(base.from, nfrom, sizeof base.from)) return -VE_INVAL;
        if (!scpy(base.to, nfrom, sizeof base.to)) return -VE_INVAL;
        base.id = ns->next_id++;
        if (!insert_at(ns, start, &base)) return -VE_NOMEM;
        end = start + 1;
    }

    switch (ord) {
    case NS_MREPL:
        /* Replace the whole group in place: the new member takes the old
         * group's position so unrelated points keep their order. */
        remove_range(ns, start, end - start);
        if (!insert_at(ns, start, &e)) return -VE_NOMEM;
        break;
    case NS_MBEFORE:
        if (!insert_at(ns, start, &e)) return -VE_NOMEM;
        break;
    case NS_MAFTER:
        if (!insert_at(ns, end, &e)) return -VE_NOMEM;
        break;
    }
    return 0;
}

int ns_unbind(ns_t *ns, const char *from) {
    if (!ns || !from) return -VE_INVAL;
    char nfrom[NS_PATH_MAX];
    if (!ns_normalize(from, nfrom, sizeof nfrom)) return -VE_INVAL;

    uint32_t start = group_start(ns, nfrom);
    if (start == ns->count) return -VE_NOENT;
    uint32_t end = group_end(ns, start);
    remove_range(ns, start, end - start);
    return 0;
}

uint32_t ns_member_count(const ns_t *ns, const char *from) {
    if (!ns || !from) return 0;
    char nfrom[NS_PATH_MAX];
    if (!ns_normalize(from, nfrom, sizeof nfrom)) return 0;
    uint32_t start = group_start(ns, nfrom);
    return group_end(ns, start) - start;
}

uint32_t ns_members(const ns_t *ns, const char *from, ns_mount_t *out,
                    uint32_t max) {
    if (!ns || !from || !out || max == 0) return 0;
    char nfrom[NS_PATH_MAX];
    if (!ns_normalize(from, nfrom, sizeof nfrom)) return 0;

    uint32_t start = group_start(ns, nfrom);
    uint32_t end = group_end(ns, start);
    uint32_t n = 0;
    for (uint32_t i = start; i < end && n < max; i++) out[n++] = ns->m[i];
    return n;
}

bool ns_find_mount(const ns_t *ns, const char *abs, char *out, uint64_t cap,
                   const char **suffix) {
    if (!ns || !abs || !out || cap < 2) return false;

    char nabs[NS_PATH_MAX];
    if (!ns_normalize(abs, nabs, sizeof nabs)) return false;

    /* Deepest mount point wins; at equal depth any member matches, since a
     * member group is keyed by the point's path. */
    const ns_mount_t *best = NULL;
    uint64_t best_len = 0;
    for (uint32_t i = 0; i < ns->count; i++) {
        const char *sfx = NULL;
        if (!ns_under(nabs, ns->m[i].from, &sfx)) continue;
        uint64_t l = slen(ns->m[i].from);
        if (l > best_len) { best_len = l; best = &ns->m[i]; }
    }
    if (!best) return false;
    if (!scpy(out, best->from, cap)) return false;

    if (suffix) {
        const char *sfx = NULL;
        ns_under(nabs, best->from, &sfx);
        *suffix = sfx ? sfx : "";
    }
    return true;
}

/* ── syscall handlers ─────────────────────────────────────────────────── */

/* Copy a user NUL-terminated path (bounded, page-validated per byte) and
 * make it absolute against `p->cwd`. */
static int user_abs_path(process_t *p, uint64_t upath, char *out, uint64_t cap) {
    char raw[NS_PATH_MAX];
    uint64_t i = 0;
    while (i < sizeof(raw) - 1) {
        if (!user_range_ok(p, upath + i, 1, false)) return -VE_FAULT;
        uint8_t c;
        if (!copy_from_user(p, &c, upath + i, 1)) return -VE_FAULT;
        raw[i++] = (char)c;
        if (!c) break;
    }
    if (i == 0 || raw[i - 1] != '\0') return -VE_NAMETOOLONG;

    if (raw[0] == '/') return ns_normalize(raw, out, cap) ? 0 : -VE_INVAL;

    /* relative: prefix the cwd (which is always normalized) */
    uint64_t cl = slen(p->cwd);
    uint64_t rl = slen(raw);
    if (cl + 1 + rl >= cap) return -VE_NAMETOOLONG;
    char joined[NS_PATH_MAX];
    uint64_t o = 0;
    joined[0] = '/';   /* the cwd is absolute, so this is a floor, not a seed */
    for (uint64_t k = 0; k < cl; k++) joined[o++] = p->cwd[k];
    if (cl > 1 || joined[0] != '/') joined[o++] = '/';
    for (uint64_t k = 0; k < rl; k++) joined[o++] = raw[k];
    joined[o] = '\0';
    return ns_normalize(joined, out, cap) ? 0 : -VE_NAMETOOLONG;
}

/* bind(new, old, flags): the 9front/Plan 9 argument order — `new` is what
 * gets mounted, `old` is the mount point.  ns_bind() keeps the internal
 * (from = mount point, to = mounted thing) orientation, so the paths swap on
 * the way in. */
int64_t sys_ns_bind(process_t *p, uint64_t unew, uint64_t uold, int flags) {
    if (!p) return -VE_PERM;

    char src[NS_PATH_MAX], mp[NS_PATH_MAX];
    int e = user_abs_path(p, unew, src, sizeof src);
    if (e) return e;
    e = user_abs_path(p, uold, mp, sizeof mp);
    if (e) return e;

    /* The mount point must exist and match in kind — 9front cmount() errors
     * with Emount when the two differ, or when a non-directory is mounted
     * anywhere but with MREPL.  vfs_mount_point_ok() owns that check. */
    int64_t v = vfs_mount_point_ok(p, mp, src, flags);
    if (v < 0) return v;

    if (!p->ns) {
        p->ns = ns_create();
        if (!p->ns) return -VE_NOMEM;
    }
    int r = ns_bind(p->ns, mp, src, flags);
    return r < 0 ? r : 0;
}

int64_t sys_ns_unbind(process_t *p, uint64_t upath) {
    if (!p) return -VE_PERM;
    char path[NS_PATH_MAX];
    int e = user_abs_path(p, upath, path, sizeof path);
    if (e) return e;
    if (!p->ns) return -VE_NOENT;
    int r = ns_unbind(p->ns, path);
    return r < 0 ? r : 0;
}

uint32_t ns_candidates(const ns_t *ns, const char *abs, char *out,
                       uint32_t cap_bytes, uint32_t max) {
    char nabs[NS_PATH_MAX];
    if (!ns || !abs || !out || cap_bytes < 2 || max == 0) return 0;
    if (!ns_normalize(abs, nabs, sizeof nabs)) return 0;
    if (slen(nabs) >= cap_bytes) return 0;

    char mp[NS_PATH_MAX];
    uint32_t start = ns->count, end = ns->count;
    if (ns && ns->count) {
        if (ns_find_mount(ns, nabs, mp, sizeof mp, NULL)) {
            start = group_start(ns, mp);
            end   = group_end(ns, start);
        }
    }

    uint32_t n = 0;
    const char *sfx = NULL;
    for (uint32_t i = start; i < end && n < max; i++) {
        /* Rebuild "<member to><suffix>" as an absolute path. */
        ns_under(nabs, mp, &sfx);
        char *dst = out + (uint64_t)n * cap_bytes;
        uint64_t tl = slen(ns->m[i].to);
        uint64_t sl = sfx ? slen(sfx) : 0;
        if (tl + sl + 1 >= cap_bytes) return 0;
        uint64_t o = 0;
        for (uint64_t k = 0; k < tl; k++) dst[o++] = ns->m[i].to[k];
        /* The suffix always starts with '/' when it is non-empty, so exactly
         * one separator survives even when the member ends in '/'. */
        for (uint64_t k = 0; k < sl; k++) {
            if (sfx[k] == '/' && dst[o - 1] == '/') continue;
            dst[o++] = sfx[k];
        }
        dst[o] = '\0';
        n++;
    }

    if (n == 0) {
        /* nothing mounted above the path: the path is its own candidate */
        uint64_t l = slen(nabs);
        for (uint64_t k = 0; k <= l; k++) out[k] = nabs[k];
        return 1;
    }
    return n;
}

/* ── self-check ───────────────────────────────────────────────────────── */
static uint32_t failures;

static void check(const char *what, int ok) {
    if (!ok) { failures++; kprintf("[NS] FAIL: %s\n\r", what); }
}

uint32_t ns_selftest(void) {
    failures = 0;
    char buf[NS_PATH_MAX];

    /* normalization */
    check("normalize /", ns_normalize("/", buf, sizeof buf) && seq(buf, "/"));
    check("normalize //a///b",
          ns_normalize("//a///b", buf, sizeof buf) && seq(buf, "/a/b"));
    check("normalize /a/./b",
          ns_normalize("/a/./b", buf, sizeof buf) && seq(buf, "/a/b"));
    check("normalize /a/b/..",
          ns_normalize("/a/b/..", buf, sizeof buf) && seq(buf, "/a"));
    check("normalize /.. ", ns_normalize("/../..", buf, sizeof buf) &&
                            seq(buf, "/"));
    check("normalize /a/. ",
          ns_normalize("/a/.", buf, sizeof buf) && seq(buf, "/a"));
    check("normalize rejects relative",
          !ns_normalize("a/b", buf, sizeof buf));
    check("normalize rejects empty", !ns_normalize("", buf, sizeof buf));

    /* prefix relations */
    const char *sfx = NULL;
    check("under exact", ns_under("/a/b", "/a/b", &sfx) && seq(sfx, ""));
    check("under child", ns_under("/a/b/c", "/a/b", &sfx) && seq(sfx, "/c"));
    check("under deep", ns_under("/a/b/c/d", "/a/b", &sfx) &&
                        seq(sfx, "/c/d"));
    check("under rejects prefix-only", !ns_under("/a/bc", "/a/b", &sfx));
    check("under root", ns_under("/x/y", "/", &sfx) && seq(sfx, "/x/y"));
    check("under root exact", ns_under("/", "/", &sfx) && seq(sfx, ""));

    /* union order */
    ns_t *ns = ns_create();
    check("ns_create", ns != NULL);
    if (ns) {
        check("bind MREPL /a", ns_bind(ns, "/a", "/srv/one", NS_MREPL) == 0);
        check("bind MAFTER /a", ns_bind(ns, "/a", "/srv/two", NS_MAFTER) == 0);
        check("bind MBEFORE /a", ns_bind(ns, "/a", "/srv/zero", NS_MBEFORE) == 0);
        check("three members at /a", ns_member_count(ns, "/a") == 3);
        check("unrelated point clean", ns_member_count(ns, "/b") == 0);

        ns_mount_t got[NS_MAX_MOUNTS];
        uint32_t n = ns_members(ns, "/a", got, NS_MAX_MOUNTS);
        check("members count", n == 3);
        check("union order zero first", seq(got[0].to, "/srv/zero"));
        check("union order one second", seq(got[1].to, "/srv/one"));
        check("union order two last", seq(got[2].to, "/srv/two"));
        check("order flags kept", got[0].order == NS_MBEFORE &&
                                  got[1].order == NS_MREPL &&
                                  got[2].order == NS_MAFTER);
        check("bind ids unique", got[0].id != got[1].id &&
                                 got[1].id != got[2].id);

        /* MREPL collapses the group back to one member */
        check("bind MREPL again", ns_bind(ns, "/a", "/srv/three", NS_MREPL) == 0);
        check("MREPL replaced all", ns_member_count(ns, "/a") == 1);
        n = ns_members(ns, "/a", got, NS_MAX_MOUNTS);
        check("MREPL survivor", n == 1 && seq(got[0].to, "/srv/three"));

        /* normalize on the way in: "/a/./" collides with "/a" */
        check("bind normalizes from",
              ns_bind(ns, "/a/./", "/srv/four", NS_MAFTER) == 0);
        check("normalized from joins group", ns_member_count(ns, "/a") == 2);

        /* deepest mount point lookup */
        check("bind /a/b/c", ns_bind(ns, "/a/b/c", "/srv/deep", NS_MREPL) == 0);
        char mp[NS_PATH_MAX];
        check("find deepest", ns_find_mount(ns, "/a/b/c/d/e", mp, sizeof mp,
                                            &sfx) && seq(mp, "/a/b/c"));
        check("deepest suffix", sfx && seq(sfx, "/d/e"));
        check("find shallower", ns_find_mount(ns, "/a/x", mp, sizeof mp, &sfx) &&
                                seq(mp, "/a"));
        check("shallow suffix", sfx && seq(sfx, "/x"));
        check("find exact mount", ns_find_mount(ns, "/a", mp, sizeof mp, &sfx) &&
                                  seq(mp, "/a") && seq(sfx, ""));
        check("find none", !ns_find_mount(ns, "/zzz", mp, sizeof mp, &sfx));

        /* unbind */
        check("unbind /a", ns_unbind(ns, "/a") == 0);
        check("unbind clears group", ns_member_count(ns, "/a") == 0);
        check("unbind leaves deeper", ns_member_count(ns, "/a/b/c") == 1);
        check("unbind twice is NOENT", ns_unbind(ns, "/a") == -VE_NOENT);

        /* MCREATE rides alongside the order bits (9front bindmount) */
        check("MCREATE alone behaves as MREPL",
              ns_bind(ns, "/mc", "/srv/a", NS_MCREATE) == 0 &&
              ns_bind(ns, "/mc", "/srv/b", NS_MCREATE) == 0 &&
              ns_member_count(ns, "/mc") == 1);
        n = ns_members(ns, "/mc", got, NS_MAX_MOUNTS);
        check("MCREATE kept on the member",
              n == 1 && (got[0].order & NS_MCREATE) != 0);
        check("MCREATE|MAFTER appends",
              ns_bind(ns, "/mc", "/srv/c", NS_MCREATE | NS_MAFTER) == 0 &&
              ns_member_count(ns, "/mc") == 2);
        n = ns_members(ns, "/mc", got, NS_MAX_MOUNTS);
        check("MCREATE|MAFTER order bits",
              n == 2 && (got[1].order & 0x0003) == NS_MAFTER &&
              (got[1].order & NS_MCREATE) != 0);
        check("stray flag bit rejected",
              ns_bind(ns, "/mc", "/srv/d", NS_MAFTER | 0x0100) == -VE_INVAL);

        /* bad arguments */
        check("reject relative from",
              ns_bind(ns, "a", "/srv/x", NS_MREPL) == -VE_INVAL);
        check("reject bad order",
              ns_bind(ns, "/q", "/srv/x", 9) == -VE_INVAL);

        /* fork copy is independent */
        ns_t *copy = ns_create();
        check("copy table", copy && ns_copy(copy, ns));
        if (copy) {
            check("copy kept mounts", ns_member_count(copy, "/a/b/c") == 1);
            check("unbind in copy", ns_unbind(copy, "/a/b/c") == 0);
            check("original untouched", ns_member_count(ns, "/a/b/c") == 1);
            ns_destroy(copy);
        }

        /* 9front cmount(): a first MAFTER/MBEFORE bind keeps the mounted-on
         * directory visible as the union's first member. */
        ns_t *base = ns_create();
        if (base) {
            check("first MAFTER bind", ns_bind(base, "/u", "/srv/a", NS_MAFTER) == 0);
            check("base directory kept in union",
                  ns_member_count(base, "/u") == 2);
            n = ns_members(base, "/u", got, NS_MAX_MOUNTS);
            check("base is first member", n == 2 && seq(got[0].to, "/u"));
            check("bound dir is second", seq(got[1].to, "/srv/a"));

            /* path translation through the union: both members, in order */
            char cand[4 * NS_PATH_MAX];
            uint32_t nc = ns_candidates(base, "/u/file", cand, NS_PATH_MAX, 4);
            check("candidates count", nc == 2);
            check("candidate 0 keeps base", seq(cand, "/u/file"));
            check("candidate 1 redirects",
                  seq(cand + NS_PATH_MAX, "/srv/a/file"));

            nc = ns_candidates(base, "/u/", cand, NS_PATH_MAX, 4);
            check("candidates for the point", nc == 2);
            check("point candidate 0", seq(cand, "/u"));
            check("point candidate 1", seq(cand + NS_PATH_MAX, "/srv/a"));

            nc = ns_candidates(base, "/elsewhere/x", cand, NS_PATH_MAX, 4);
            check("unmounted path passes through", nc == 1 &&
                                                   seq(cand, "/elsewhere/x"));
            check("candidates normalizes",
                  ns_candidates(base, "/u//./x", cand, NS_PATH_MAX, 4) == 2 &&
                  seq(cand + NS_PATH_MAX, "/srv/a/x"));

            /* MREPL on top of that drops the base member */
            check("MREPL drops base", ns_bind(base, "/u", "/srv/b", NS_MREPL) == 0 &&
                                      ns_member_count(base, "/u") == 1);
            nc = ns_candidates(base, "/u/file", cand, NS_PATH_MAX, 4);
            check("MREPL leaves one candidate", nc == 1 &&
                                                seq(cand, "/srv/b/file"));
            ns_destroy(base);
        }

        /* table-full cap */
        ns_t *full = ns_create();
        if (full) {
            uint32_t ok = 0;
            for (uint32_t i = 0; i < NS_MAX_MOUNTS; i++) {
                char p[32];
                p[0] = '/'; p[1] = 'm';
                p[2] = (char)('0' + (i % 10));
                p[3] = '\0';
                if (ns_bind(full, p, "/srv/x", NS_MREPL) == 0) ok++;
            }
            check("table fills to cap", ok == NS_MAX_MOUNTS);
            check("cap rejects further bind",
                  ns_bind(full, "/n", "/srv/x", NS_MREPL) == -VE_NOMEM);
            ns_destroy(full);
        }

        ns_destroy(ns);
    }

    if (failures == 0)
        kprintf("[NS] selftest: 0 fail(s) — bind/union table\n\r");
    else
        kprintf("[NS] selftest: %u fail(s)\n\r", (uint64_t)failures);
    return failures;
}
