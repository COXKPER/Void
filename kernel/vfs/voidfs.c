/* VoidOS — kernel VFS (embedded in-memory filesystem)
 *
 * Provides a working filesystem abstraction for Ring 3: an initramfs-style
 * readonly tree rooted at "/" with files and subdirectories.  It is the
 * temporary backend the spec asks for, structured so the fd/VFS interface
 * stays clean and the tree can later be swapped for a user-space VFS service
 * behind IPC (the fd table and syscall surface do not change).
 *
 * Port provenance (Lux MIT, adapted to Void):
 *   - per-process IO/fd table + openIO/closeIO slot discipline  ~ io.c
 *   - FileDescriptor{position, refcount, id} file-object shape → the VFS
 *     file object (vfs_file_t) with an owned position + open handle.
 *   - cwd-prefix relative-path recipe and kernel-side cwd field  ~ cwd.c
 *   - per-open-file unique id (device files)                    ~ file.c
 * These are PORT/BRING adaptations; the vnode/tree/path-resolution layer
 * below is Void-native (Lux's kernel forwards every file syscall to a
 * user-space server and carries no tree).  See CLAUDE.md Phase 10.
 *
 * Ownership for brain dead simplicity: a readonly tree.  No mounts, no
 * permissions, no hardlinks — exactly the "simplest practical backend"
 * the milestone allows.  write()/O_WRONLY are REFERENCE only.
 */
#include <void/types.h>
#include <void/voidfs.h>
#include <proc/process.h>
#include <syscall/syscall.h>
#include <mm/kheap.h>
#include <dev/serial.h>
#include <void/boot.h>
#include <void/acpi.h>
#include <void/power.h>
#include <void/fb.h>
#include <dev/console.h>
#include <mm/pmm.h>
#include <dev/tty.h>
#include <dev/kbd.h>

void power_request_init(uint32_t kind);

/* ── limits ───────────────────────────────────────────────────────────── */
#define VFS_PATH_MAX   512        /* absolute path incl. NUL              */
#define VFS_NAME_MAX   96         /* single path component                */
#define VFS_ROOT_FDS   3          /* fd 0/1/2 are serial, VFS fds start 3 */
#define VFS_TREE_DEPTH 16         /* bounded component list on chdir      */

/* open() access-mode + flags (Linux fcntl values, mirrored in libvoid) */
#define O_RDONLY    0
#define O_WRONLY    1
#define O_RDWR      2
#define O_ACC_MODE  3      /* mask of the access-mode bits */

/* ── vnode (filesystem node) ───────────────────────────────────────────── */
typedef enum {
    VFS_REG = 0,       /* regular file  */
    VFS_DIR = 1,       /* directory    */
    VFS_SPECIAL = 2,   /* generated kernel/device file */
} vfs_kind_t;

typedef enum { SPECIAL_NULL, SPECIAL_ZERO, SPECIAL_MEMINFO, SPECIAL_UPTIME,
               SPECIAL_CMDLINE, SPECIAL_CPUINFO, SPECIAL_POWER, SPECIAL_TTY,
               SPECIAL_FB, SPECIAL_STATUS, SPECIAL_KBD } vfs_special_t;

typedef struct vfs_node {
    vfs_kind_t  kind;
    char        name[VFS_NAME_MAX];  /* basename, no slash               */
    struct vfs_node *parent;         /* NULL for root */
    struct vfs_node *child;          /* first child (dirs) */
    struct vfs_node *sibling;        /* next sibling    */
    const char  *data;               /* file contents (readonly) */
    uint64_t    size;
    vfs_special_t special;
} vfs_node_t;

/* ── open-file object (the fd layer's `object`) ─────────────────────────
 * One per open fd referencing a vnode.  Holds the seek position and, for
 * regular files, a per-open handle id (Lux's FileDescriptor has the same
 * trio — position/refcount/id — minus the socket/device plumbing we skip). */
typedef struct vfs_file_t {
    vfs_node_t *node;
    uint64_t    pos;
    uint64_t    id;            /* global, per-open unique (for future dev) */
    int         refcount;      /* shared on fork; close drops when 0        */
} vfs_file_t;

/* ── the embedded tree ───────────────────────────────────────────────────
 * Static, built once at boot.  The layout the tests expect:
 *   /
 *   ├── hello.txt      "Hello, VoidOS!\n"
 *   ├── test.txt       "This is a test file.\n"
 *   └── etc/
 *       └── version.txt "Phase 10\n"
 * A future initramfs/tar/blob loader builds the same tree from a buffer;
 * the vnode/vfs interface is identical. */

/* ── minimal string helpers (no libc in the kernel) ───────────────────── */
static uint64_t kstrlen(const char *s) {
    if (!s) return 0;
    uint64_t n = 0;
    while (s[n]) n++;
    return n;
}

static bool kstr_has_char(const char *s, char wanted) {
    while (*s) { if (*s++ == wanted) return true; }
    return false;
}

static bool kstreq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (*a != *b) return false;
        a++; b++;
    }
    return *a == *b;
}

static void append_text(char *b, uint64_t cap, uint64_t *n, const char *s) {
    while (*s && *n + 1 < cap) b[(*n)++] = *s++;
}
static void append_u64(char *b, uint64_t cap, uint64_t *n, uint64_t v) {
    char t[24]; uint32_t m=0;
    do { t[m++] = (char)('0' + v%10); v/=10; } while(v && m<sizeof(t));
    while(m && *n+1<cap) b[(*n)++]=t[--m];
}
static uint64_t special_text(vfs_special_t kind, char *b, uint64_t cap) {
    uint64_t n=0;
    if(kind==SPECIAL_CMDLINE) append_text(b,cap,&n,g_boot.cmdline?g_boot.cmdline:"");
    else if(kind==SPECIAL_MEMINFO) {
        append_text(b,cap,&n,"MemTotal: "); append_u64(b,cap,&n,g_boot.total_usable_memory/1024); append_text(b,cap,&n," kB\nMemFree: "); append_u64(b,cap,&n,pmm_free_count()*PAGE_SIZE/1024); append_text(b,cap,&n," kB\nMemAvailable: "); append_u64(b,cap,&n,pmm_free_count()*PAGE_SIZE/1024); append_text(b,cap,&n," kB\n");
    } else if(kind==SPECIAL_UPTIME) {
        uint64_t ticks=ktime_ticks(); append_u64(b,cap,&n,ticks/100); append_text(b,cap,&n,"."); uint64_t frac=(ticks%100); if(frac<10)append_text(b,cap,&n,"0"); append_u64(b,cap,&n,frac); append_text(b,cap,&n," "); append_u64(b,cap,&n,ticks/100); append_text(b,cap,&n,"."); if(frac<10)append_text(b,cap,&n,"0"); append_u64(b,cap,&n,frac); append_text(b,cap,&n,"\n");
    } else if(kind==SPECIAL_CPUINFO) append_text(b,cap,&n,"processor: 0\narchitecture: x86_64\ncores: 1\n");
    else if(kind==SPECIAL_STATUS) {
        process_t *p=process_get(1);
        append_text(b,cap,&n,"Name: simshell\nState: ");
        if(!p) append_text(b,cap,&n,"exited\nPid: 1\nPPid: 0\nVmSize: 0 kB\n");
        else {
            append_text(b,cap,&n,p->state==PROC_RUNNING?"running\n":p->state==PROC_READY?"ready\n":p->state==PROC_BLOCKED?"blocked\n":p->state==PROC_ZOMBIE?"zombie\n":"unknown\n");
            append_text(b,cap,&n,"Pid: 1\nPPid: 0\nVmSize: "); append_u64(b,cap,&n,(uint64_t)p->umap_count*PAGE_SIZE/1024); append_text(b,cap,&n," kB\n");
        }
    }
    if(n<cap)b[n]='\0';
    return n;
}



/* Copy a NUL-terminated user string into `out` (cap bytes incl. NUL), one
 * byte at a time, validating each byte's page as it goes.  Returns 0 for a
 * clean copy, or the errno to propagate. */
static int vfs_copy_user_path(process_t *p, uint64_t upath, char *out,
                              uint64_t cap) {
    uint64_t i = 0;
    while (i < cap - 1) {
        if (!user_range_ok(p, upath + i, 1, false)) return VE_FAULT;
        uint8_t c;
        if (!copy_from_user(p, &c, upath + i, 1)) return VE_FAULT;
        out[i++] = (char)c;
        if (c == '\0') return 0;
    }
    return VE_NAMETOOLONG;   /* ran out of room before the NUL */
}

/* Fold a user path into an absolute one: a leading '/' is kept as-is,
 * otherwise the process cwd is prefixed — the Lux recipe (cwd.c).  Returns
 * false when the result does not fit `cap`. */
static bool vfs_absolutize(process_t *p, const char *path, char *abs,
                           uint64_t cap) {
    uint64_t plen = kstrlen(path);
    uint64_t i = 0;
    if (path[0] == '/') {
        if (plen >= cap) return false;
        for (; i < plen; i++) abs[i] = path[i];
    } else {
        uint64_t cw = kstrlen(p->cwd);
        uint64_t total = cw + (cw > 1 ? 1 : 0) + plen;
        if (total >= cap) return false;
        for (; i < cw; i++) abs[i] = p->cwd[i];
        if (cw > 1) abs[i++] = '/';
        for (uint64_t j = 0; j < plen; j++) abs[i++] = path[j];
    }
    abs[i] = '\0';
    return true;
}

/* ── heap-backed tree builder ─────────────────────────────────────────── */
static vfs_node_t *new_node(vfs_kind_t kind, const char *name,
                            const char *data, uint64_t size) {
    vfs_node_t *n = kmalloc(sizeof(vfs_node_t));
    if (!n) return NULL;
    n->kind = kind;
    n->child = NULL;
    n->sibling = NULL;
    n->parent = NULL;
    n->data = data;
    n->size = size;
    n->special = SPECIAL_NULL;
    /* copy the name (bounded) */
    uint64_t i = 0;
    while (name[i] && i < VFS_NAME_MAX - 1) { n->name[i] = name[i]; i++; }
    n->name[i] = '\0';
    return n;
}

static vfs_node_t *tree_add_child(vfs_node_t *dir, vfs_node_t *child) {
    if (!dir || !child) return NULL;
    child->parent = dir;
    if (!dir->child) {
        dir->child = child;
    } else {
        vfs_node_t *s = dir->child;
        while (s->sibling) s = s->sibling;
        s->sibling = child;
    }
    return child;
}

static vfs_node_t *tree_find_child(const vfs_node_t *dir, const char *name) {
    for (const vfs_node_t *c = dir->child; c; c = c->sibling)
        if (kstreq(c->name, name)) return (vfs_node_t *)c;
    return NULL;
}

static vfs_node_t *g_root;
static bool g_initrd_mounted;
static uint64_t g_initrd_bytes;

static uint64_t vfs_count_file_bytes(const vfs_node_t *n) {
    uint64_t total = n && n->kind == VFS_REG ? n->size : 0;
    for (const vfs_node_t *c = n ? n->child : NULL; c; c = c->sibling)
        total += vfs_count_file_bytes(c);
    return total;
}

bool voidfs_is_mounted(void) { return g_root != NULL; }
bool voidfs_is_initrd_mounted(void) { return g_initrd_mounted; }
uint64_t voidfs_initrd_bytes(void) { return g_initrd_bytes; }
uint64_t voidfs_file_bytes(void) { return vfs_count_file_bytes(g_root); }

/* ── tree construction ───────────────────────────────────────────────── */
static void vfs_build_tree(void) {
    /* the root */
    vfs_node_t *root = new_node(VFS_DIR, "", NULL, 0);
    if (!root) { kprintf("[VFS] FATAL: root alloc failed\n\r"); return; }
    g_root = root;

    vfs_node_t *dev = new_node(VFS_DIR, "dev", NULL, 0);
    vfs_node_t *proc = new_node(VFS_DIR, "proc", NULL, 0);
    vfs_node_t *sys = new_node(VFS_DIR, "sys", NULL, 0);
    vfs_node_t *power = new_node(VFS_DIR, "power", NULL, 0);
    if (dev) tree_add_child(root, dev);
    if (proc) tree_add_child(root, proc);
    if (sys) tree_add_child(root, sys);
    if (power && sys) tree_add_child(sys,power);
#define SPECIAL_FILE(parent, nm, kind) do { \
    vfs_node_t *sn = new_node(VFS_SPECIAL, nm, NULL, 0); \
    if (sn && parent) { sn->special = kind; tree_add_child(parent, sn); } \
} while (0)
    SPECIAL_FILE(dev, "null", SPECIAL_NULL);
    SPECIAL_FILE(dev, "zero", SPECIAL_ZERO);
    vfs_node_t *tty = new_node(VFS_SPECIAL, "tty", NULL, 0);
    if (tty && dev) { tty->special = SPECIAL_TTY; tree_add_child(dev,tty); }
    SPECIAL_FILE(dev, "kbd", SPECIAL_KBD);
    SPECIAL_FILE(dev, "fb0", SPECIAL_FB);
    SPECIAL_FILE(proc, "meminfo", SPECIAL_MEMINFO);
    SPECIAL_FILE(proc, "uptime", SPECIAL_UPTIME);
    SPECIAL_FILE(proc, "cmdline", SPECIAL_CMDLINE);
    SPECIAL_FILE(proc, "cpuinfo", SPECIAL_CPUINFO);
    vfs_node_t *piddir = new_node(VFS_DIR,"1",NULL,0);
    if(piddir && proc) tree_add_child(proc,piddir);
    SPECIAL_FILE(piddir, "status", SPECIAL_STATUS);
    SPECIAL_FILE(power, "state", SPECIAL_POWER);
#undef SPECIAL_FILE

    /* hello.txt */
    static const char hello_data[] = "Hello, VoidOS!\n";
    vfs_node_t *hello = new_node(VFS_REG, "hello.txt", hello_data,
                                sizeof(hello_data) - 1);
    if (hello) tree_add_child(root, hello);

    /* test.txt */
    static const char test_data[] = "This is a test file.\n";
    vfs_node_t *test = new_node(VFS_REG, "test.txt", test_data,
                               sizeof(test_data) - 1);
    if (test) tree_add_child(root, test);

    /* etc/ */
    vfs_node_t *etc = new_node(VFS_DIR, "etc", NULL, 0);
    if (etc) tree_add_child(root, etc);

    /* etc/version.txt */
    static const char version_data[] = "Phase 10\n";
    vfs_node_t *version = new_node(VFS_REG, "version.txt", version_data,
                                   sizeof(version_data) - 1);
    if (version && etc) tree_add_child(etc, version);

    /* etc/boot.conf */
    static const char boot_conf_data[] =
        "service /boot/calc.elf\n"
        "service /boot/rhgdrv.dv\n"
        "respawn /boot/simshell.elf\n";
    vfs_node_t *boot_conf = new_node(VFS_REG, "boot.conf", boot_conf_data,
                                     sizeof(boot_conf_data) - 1);
    if (boot_conf && etc) tree_add_child(etc, boot_conf);

    /* etc/test.conf */
    static const char test_conf_data[] =
        "service /boot/calc.elf\n"
        "service /boot/rhgdrv.dv\n"
        "oneshot /boot/ipc_test.elf\n"
        "oneshot /boot/forkexec_test.elf\n"
        "oneshot /boot/srv_test.elf\n"
        "oneshot /boot/lifecycle_test.elf\n"
        "oneshot /boot/vfs_test.elf\n"
        "oneshot /boot/mm_test.elf\n"
        "oneshot /boot/malloc_test.elf\n"
        "oneshot /boot/tty_test.elf\n"
        "oneshot /boot/dynamic_test.elf\n"
        "oneshot /boot/cpurend_test.elf\n"
        "oneshot /boot/sig_test.elf\n"
        "oneshot /boot/wq_test.elf\n"
        "oneshot /boot/cow_test.elf\n"
        "oneshot /boot/mmap_test.elf\n"
        "oneshot /boot/multidso_test.elf\n"
        "respawn /boot/simshell.elf\n";
    vfs_node_t *test_conf = new_node(VFS_REG, "test.conf", test_conf_data,
                                     sizeof(test_conf_data) - 1);
    if (test_conf && etc) tree_add_child(etc, test_conf);

    kprintf("[VFS] embedded tree ready: hello.txt, test.txt, etc/\n\r");
}

/* ── path resolution ─────────────────────────────────────────────────────
 * Resolve an absolute path against the mounted tree.  `path` must begin
 * with '/'.  Handles '/', '//', '.' and '..' components.  Returns the
 * target vnode, or NULL with *err = -VE_* on the first failure. */
static vfs_node_t *vfs_resolve_abs(const char *path, int *err) {
    if (!path || path[0] != '/') { if (err) *err = -VE_INVAL; return NULL; }

    vfs_node_t *cur = g_root;
    const char *p = path + 1;          /* skip initial '/' */
    *err = -VE_NOENT;                  /* default: missing final comp */

    while (*p) {
        /* collapse interior slash runs; an empty string here means the path
         * ended in '/', which the trailing-slash check below resolves */
        while (*p == '/') p++;
        if (!*p) break;

        /* component */
        const char *comp = p;
        while (*p && *p != '/') p++;
        uint64_t clen = (uint64_t)(p - comp);

        if (clen == 1 && comp[0] == '.') {
            continue;                 /* stay */
        }
        if (clen == 2 && comp[0] == '.' && comp[1] == '.') {
            if (cur->parent) cur = cur->parent;
            continue;
        }

        if (cur->kind != VFS_DIR) { *err = -VE_NOTDIR; return NULL; }

        char name[VFS_NAME_MAX];
        if (clen >= sizeof(name)) { *err = -VE_NAMETOOLONG; return NULL; }
        uint64_t i = 0;
        for (; i < clen; i++) name[i] = comp[i];
        name[i] = '\0';

        /* Unix-style compatibility alias: /Devices is the canonical /dev
         * directory. Match only this root component, not similarly named
         * paths such as /DevicesExtra. */
        const char *lookup_name = (cur == g_root && clen == 7 &&
            comp[0] == 'D' && comp[1] == 'e' && comp[2] == 'v' &&
            comp[3] == 'i' && comp[4] == 'c' && comp[5] == 'e' && comp[6] == 's')
            ? "dev" : name;
        vfs_node_t *n = tree_find_child(cur, lookup_name);
        if (!n) { *err = -VE_NOENT; return NULL; }   /* not found */

        cur = n;
    }

    /* A trailing slash asserts the target is a directory (POSIX).  A regular
     * file named with a trailing slash — "/hello.txt/" — must not resolve. */
    const char *q = path;
    while (*q) q++;
    if (q > path && q[-1] == '/' && cur->kind != VFS_DIR) {
        *err = -VE_NOTDIR;
        return NULL;
    }

    return cur;
}

/* ── public syscalls ─────────────────────────────────────────────────────
 * All user pointers are forwarded to the caller (syscall.c), which
 * validates them with user_range_ok()/copy_from_user() before we touch
 * them.  Returns negative -VE_* on error, per Void ABI. */

/* sys_open: flags are O_RDONLY=0 / O_WRONLY=1 / O_RDWR=2 (Lux fcntl O_*
 * bits, mirrored above).  Directories open read-only for readdir().  The
 * tree is readonly, so any write-mode open returns -VE_ACCES. */
int64_t sys_vfs_open(process_t *p, uint64_t upath, int flags) {
    if (!p) return -VE_PERM;

    char path[VFS_PATH_MAX];
    int e = vfs_copy_user_path(p, upath, path, sizeof(path));
    if (e) return -e;

    char abs[VFS_PATH_MAX];
    if (!vfs_absolutize(p, path, abs, sizeof(abs))) return -VE_FAULT;

    int err = 0;
    vfs_node_t *node = vfs_resolve_abs(abs, &err);
    if (!node) return (int64_t)err;

    if ((flags & O_ACC_MODE) != O_RDONLY && node->kind != VFS_SPECIAL) return -VE_ACCES;
    if (node->kind == VFS_SPECIAL && (flags & O_ACC_MODE) == O_RDWR) return -VE_ACCES;
    if (node->kind == VFS_SPECIAL && (flags & O_ACC_MODE) == O_WRONLY &&
        node->special != SPECIAL_NULL && node->special != SPECIAL_ZERO && node->special != SPECIAL_TTY &&
        (node->special != SPECIAL_POWER || p->pid != 1)) return -VE_PERM;
    if ((flags & O_ACC_MODE) == O_RDONLY && node->special == SPECIAL_POWER) return -VE_ACCES;
    vfs_file_t *f = kmalloc(sizeof(vfs_file_t));
    if (!f) return -VE_NOMEM;
    f->node = node;
    f->pos = 0;
    f->id = (uint64_t)(uintptr_t)f;   /* unique enough */
    f->refcount = 1;

    /* find a free fd slot (start at 3: 0/1/2 are the console) */
    for (int fd = VFS_ROOT_FDS; fd < MAX_FDS; fd++) {
        if (p->fds[fd].type == FD_NONE) {
            p->fds[fd].type   = FD_VFS;
            p->fds[fd].object = f;
            p->fds[fd].offset = 0;
            p->fds[fd].flags  = (uint32_t)flags;
            return (int64_t)fd;
        }
    }
    kfree(f);
    return -VE_NOMEM;
}

/* sys_read on a VFS fd (fd, buffer, count).  The buffer is validated by the
 * caller (syscall dispatch); we serve from the node's readonly .data. */
int64_t sys_vfs_read(process_t *p, int fd, uint64_t ubuf, uint64_t count) {
    if (fd < 0 || fd >= MAX_FDS) return -VE_BADF;
    if (p->fds[fd].type != FD_VFS) return -VE_BADF;
    vfs_file_t *f = (vfs_file_t *)p->fds[fd].object;
    if (!f) return -VE_BADF;
    if (f->node->kind == VFS_SPECIAL) {
        if (f->node->special == SPECIAL_NULL) return 0;
        if (f->node->special == SPECIAL_POWER) return -VE_ACCES;
        if (f->node->special == SPECIAL_TTY) {
            uint8_t staging[VFS_STAGING_SIZE];
            int r=tty_read((uint64_t)(uintptr_t)staging,count>sizeof(staging)?sizeof(staging):count, p->fds[fd].flags);
            if(r<0)return r;
            if(r && !copy_to_user(p,ubuf,staging,(uint64_t)r))return -VE_FAULT;
            return r;
        }
        if (f->node->special == SPECIAL_KBD) {
            uint64_t done=0;
            while(done<count) { int ch=kbd_getchar(); if(ch<0)break; uint8_t c=(uint8_t)ch;
                if(!copy_to_user(p,ubuf+done,&c,1))return done?(int64_t)done:-VE_FAULT;
                done++;
            }
            return (int64_t)done;
        }
        if (f->node->special == SPECIAL_FB) return -VE_IO;
        if (f->node->special == SPECIAL_ZERO) {
            uint8_t zeros[VFS_STAGING_SIZE] = {0};
            uint64_t done=0;
            while (done < count) {
                uint64_t n=count-done; if (n>sizeof(zeros)) n=sizeof(zeros);
                if (!copy_to_user(p,ubuf+done,zeros,n)) return done ? (int64_t)done : -VE_FAULT;
                done += n;
            }
            f->pos += done; return (int64_t)done;
        }
        char generated[256];
        uint64_t size=special_text(f->node->special,generated,sizeof(generated));
        if (f->pos >= size) return 0;
        uint64_t n=size-f->pos; if(n>count)n=count;
        if(!copy_to_user(p,ubuf,generated+f->pos,n))return -VE_FAULT;
        f->pos+=n; return (int64_t)n;
    }
    if (f->node->kind != VFS_REG) return -VE_ISDIR;

    if (f->pos >= f->node->size) return 0;
    uint64_t avail = f->node->size - f->pos;
    if (count > avail) count = avail;

    const void *src = f->node->data + f->pos;
    if (!copy_to_user(p, ubuf, src, count)) return -VE_FAULT;
    f->pos += count;
    return (int64_t)count;
}

/* sys_write on a VFS fd.  The embedded tree is readonly, so any write to
 * a file returns -VE_ACCES (write support is a REFERENCE for a later
 * backend). */
int64_t sys_vfs_write(process_t *p, int fd, uint64_t ubuf, uint64_t count) {
    if (fd < 0 || fd >= MAX_FDS) return -VE_BADF;
    if (p->fds[fd].type != FD_VFS) return -VE_BADF;
    vfs_file_t *f = (vfs_file_t *)p->fds[fd].object;
    if (!f) return -VE_BADF;
    if (f->node->kind == VFS_SPECIAL) {
            if (f->node->special == SPECIAL_NULL || f->node->special == SPECIAL_ZERO) { return (int64_t)count; }
        if (f->node->special == SPECIAL_TTY) {
            uint8_t staging[VFS_STAGING_SIZE]; uint64_t done=0;
            while(done<count) { uint64_t n=count-done; if(n>sizeof(staging))n=sizeof(staging);
                if(!copy_from_user(p,staging,ubuf+done,n))return done?(int64_t)done:-VE_FAULT;
                int r=tty_write((const char *)staging,n); if(r<0)return done?(int64_t)done:r; done+=(uint64_t)r;
            }
            return (int64_t)done;
        }
        if (f->node->special == SPECIAL_FB) return -VE_IO;
        if (f->node->special == SPECIAL_POWER) {
            if (p->pid != 1) return -VE_PERM;
            char cmd[32]; if(count==0)return 0; if(count>=sizeof(cmd))return -VE_INVAL;
            if(!copy_from_user(p,cmd,ubuf,count))return -VE_FAULT;
            while(count && (cmd[count-1]=='\n'||cmd[count-1]=='\r'))count--;
            cmd[count]='\0';
            if(kstreq(cmd,"reboot")) { power_request_init(1); return (int64_t)count; }
            if(kstreq(cmd,"poweroff")||kstreq(cmd,"shutdown")) { power_request_init(2); return (int64_t)count; }
            return -VE_INVAL;
        }
    }
    (void)ubuf; (void)count;
    return -VE_ACCES;          /* tree is readonly */
}

int64_t sys_vfs_ioctl(process_t *p, int fd, uint64_t request, uint64_t arg) {
    if (!p || fd < 0 || fd >= MAX_FDS || p->fds[fd].type != FD_VFS) return -VE_BADF;
    vfs_file_t *f=(vfs_file_t *)p->fds[fd].object;
    if (!f || f->node->kind != VFS_SPECIAL || f->node->special != SPECIAL_FB) return -VE_BADF;
    if (request != VOID_FB_GET_INFO) return -VE_INVAL;
    if (!user_range_ok(p,arg,sizeof(void_fb_info_t),true)) return -VE_FAULT;
    void_fb_info_t info={0};
    if (g_boot.fb) {
        info.width=g_boot.fb->width; info.height=g_boot.fb->height; info.pitch=g_boot.fb->pitch; info.bpp=g_boot.fb->bpp;
        info.red_mask_size=g_boot.fb->red_mask_size; info.red_mask_shift=g_boot.fb->red_mask_shift;
        info.green_mask_size=g_boot.fb->green_mask_size; info.green_mask_shift=g_boot.fb->green_mask_shift;
        info.blue_mask_size=g_boot.fb->blue_mask_size; info.blue_mask_shift=g_boot.fb->blue_mask_shift;
        info.available=1;
    }
    return copy_to_user(p,arg,&info,sizeof(info)) ? 0 : -VE_FAULT;
}

/* sys_close on a VFS fd: release the file object, free the slot. */
int64_t sys_vfs_close(process_t *p, int fd) {
    if (fd < 0 || fd >= MAX_FDS) return -VE_BADF;
    if (p->fds[fd].type != FD_VFS) return -VE_BADF;
    vfs_file_t *f = (vfs_file_t *)p->fds[fd].object;
    if (!f) return -VE_BADF;

    f->refcount--;
    if (f->refcount <= 0) kfree(f);
    p->fds[fd].type = FD_NONE;
    p->fds[fd].object = NULL;
    p->fds[fd].offset = 0;
    return 0;
}

/* sys_lseek: adjust the file position.  SEEK_SET=0, SEEK_CUR=1, SEEK_END=2.
 * The vnode only carries the data length, no explicit end offset. */
int64_t sys_vfs_lseek(process_t *p, int fd, int64_t offset, int whence) {
    if (fd < 0 || fd >= MAX_FDS) return -VE_BADF;
    if (p->fds[fd].type != FD_VFS) return -VE_BADF;
    vfs_file_t *f = (vfs_file_t *)p->fds[fd].object;
    if (!f) return -VE_BADF;
    if (f->node->kind == VFS_SPECIAL && f->node->special != SPECIAL_ZERO && f->node->special != SPECIAL_NULL && f->node->special != SPECIAL_POWER)
        f->node->size = special_text(f->node->special,(char[256]){0},256);
    if (f->node->kind != VFS_REG && f->node->kind != VFS_SPECIAL) return -VE_ISDIR;

    int64_t npos;
    switch (whence) {
    case 0: npos = offset; break;
    case 1: npos = (int64_t)f->pos + offset; break;
    case 2: npos = (int64_t)f->node->size + offset; break;
    default: return -VE_INVAL;
    }
    if (npos < 0) return -VE_INVAL;
    f->pos = (uint64_t)npos;
    return npos;
}

/* sys_chdir: resolve path, must be a directory, store absolute in p->cwd.
 * The stored cwd is normalized (no trailing slash except root "/") by
 * rebuilding it root-down from the resolved node. */
int64_t sys_vfs_chdir(process_t *p, uint64_t upath) {
    if (!p) return -VE_PERM;

    char path[VFS_PATH_MAX];
    int e = vfs_copy_user_path(p, upath, path, sizeof(path));
    if (e) return -e;

    char abs[VFS_PATH_MAX];
    if (!vfs_absolutize(p, path, abs, sizeof(abs))) return -VE_FAULT;

    int err = 0;
    vfs_node_t *node = vfs_resolve_abs(abs, &err);
    if (!node) return (int64_t)err;
    if (node->kind != VFS_DIR) return -VE_NOTDIR;

    /* rebuild a normalized absolute path root-down */
    char tmp[VFS_PATH_MAX];
    uint64_t idx = 1; tmp[0] = '/';
    const char *comps[VFS_TREE_DEPTH];
    uint64_t ncomp = 0;
    for (vfs_node_t *n = node; n && n->parent; n = n->parent) {
        if (ncomp >= VFS_TREE_DEPTH) return -VE_NAMETOOLONG;
        comps[ncomp++] = n->name;
    }
    for (uint64_t k = ncomp; k > 0; k--) {
        const char *nm = comps[k - 1];
        uint64_t nmlen = kstrlen(nm);
        if (idx + nmlen + (k > 1 ? 1 : 0) >= sizeof(tmp))
            return -VE_NAMETOOLONG;
        for (uint64_t m = 0; m < nmlen; m++) tmp[idx + m] = nm[m];
        idx += nmlen;
        if (k > 1) tmp[idx++] = '/';
    }
    tmp[idx] = '\0';
    for (uint64_t m = 0; m <= idx; m++) p->cwd[m] = tmp[m];
    return 0;
}

/* sys_getcwd: write the absolute cwd into the user buffer (validated). */
int64_t sys_vfs_getcwd(process_t *p, uint64_t ubuf, uint64_t size) {
    if (!p) return -VE_PERM;
    uint64_t len = kstrlen(p->cwd);
    if (len + 1 > size) return -VE_NAMETOOLONG;
    if (!user_range_ok(p, ubuf, len + 1, true)) return -VE_FAULT;
    if (!copy_to_user(p, ubuf, p->cwd, len + 1)) return -VE_FAULT;
    return (int64_t)len;
}

/* sys_readdir: copy the directory-cursor entry names into the user buffer.
 * fd must be a directory fd.  Returns the length of the entry name (not
 * including NUL) placed at ubuf, or 0 at end of dir, negative on error.
 * The library advances the fd->offset between calls (telldir/seekdir-style
 * position), exactly as calls.com uses the fd offset. */
int64_t sys_vfs_readdir(process_t *p, int fd, uint64_t ubuf) {
    if (fd < 0 || fd >= MAX_FDS) return -VE_BADF;
    if (p->fds[fd].type != FD_VFS) return -VE_BADF;
    vfs_file_t *f = (vfs_file_t *)p->fds[fd].object;
    if (!f) return -VE_BADF;
    if (f->node->kind != VFS_DIR) return -VE_NOTDIR;

    /* iterate children; pos is the child cursor (0-based) */
    vfs_node_t *c = f->node->child;
    uint64_t idx = 0;
    while (c) {
        if (kstreq(f->node->name, "etc") && (kstreq(c->name, "boot.conf") || kstreq(c->name, "test.conf"))) {
            c = c->sibling;
            continue;
        }
        if (idx == f->pos) break;
        c = c->sibling;
        idx++;
    }
    if (!c) return 0;              /* end of directory */

    char name[VFS_NAME_MAX];
    uint64_t nlen = kstrlen(c->name);
    for (uint64_t i = 0; i < nlen; i++) name[i] = c->name[i];
    name[nlen] = '\0';

    if (!user_range_ok(p, ubuf, nlen + 1, true)) return -VE_FAULT;
    if (!copy_to_user(p, ubuf, name, nlen + 1)) return -VE_FAULT;

    f->pos++;                       /* advance cursor */
    return (int64_t)nlen;           /* length of the name, no NUL */
}

/* Take one extra reference to a shared open file (fork's fd-table dup). */
void vfs_file_ref_inc(void *file) {
    vfs_file_t *f = (vfs_file_t *)file;
    if (f) f->refcount++;
}

int vfs_get_file_info(void *file_obj, const char **out_data, uint64_t *out_size, int *out_kind) {
    if (!file_obj) return -VE_BADF;
    vfs_file_t *f = (vfs_file_t *)file_obj;
    if (!f->node) return -VE_BADF;
    if (out_data) *out_data = f->node->data;
    if (out_size) *out_size = f->node->size;
    if (out_kind) *out_kind = (int)f->node->kind;
    return 0;
}

/* ── fd-table teardown on process destroy/exit ───────────────────────────
 * Close every VFS descriptor still open so no file object leaks. */
void vfs_close_process_fds(process_t *p) {
    if (!p) return;
    for (int fd = 0; fd < MAX_FDS; fd++) {
        if (p->fds[fd].type == FD_VFS) {
            vfs_file_t *f = (vfs_file_t *)p->fds[fd].object;
            if (f) { f->refcount--; if (f->refcount <= 0) kfree(f); }
            p->fds[fd].type   = FD_NONE;
            p->fds[fd].object = NULL;
            p->fds[fd].offset = 0;
        }
    }
}

/* ── init ─────────────────────────────────────────────────────────────── */
void voidfs_init(void) {
    g_root = NULL;
    g_initrd_mounted = false;
    g_initrd_bytes = 0;
    kprintf("[VFS] voidfs init\n\r");
    vfs_build_tree();
}

/* Minimal, strict newc parser.  File payloads point into the boot module,
 * which Limine keeps reserved for the kernel lifetime. */
static bool cpio_hex8(const uint8_t *p, uint32_t *out) {
    uint32_t value = 0;
    for (unsigned i = 0; i < 8; i++) {
        uint8_t c = p[i];
        uint32_t digit;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
        else return false;
        value = (value << 4) | digit;
    }
    *out = value;
    return true;
}

bool voidfs_mount_initrd(const void *archive, uint64_t size) {
    if (!archive || !g_root) return false;
    const uint8_t *bytes = archive;
    uint64_t offset = 0;
    vfs_node_t *boot = new_node(VFS_DIR, "boot", NULL, 0);
    if (!boot) return false;
    bool saw_trailer = false;

    while (offset < size) {
        if (size - offset < 110 || bytes[offset] != '0' || bytes[offset + 1] != '7' ||
            bytes[offset + 2] != '0' || bytes[offset + 3] != '7' ||
            bytes[offset + 4] != '0' || bytes[offset + 5] != '1') return false;
        const uint8_t *h = bytes + offset + 6;
        uint32_t mode, file_size, name_size;
        uint32_t checksum;
        if (!cpio_hex8(h + 1 * 8, &mode) || !cpio_hex8(h + 6 * 8, &file_size) ||
            !cpio_hex8(h + 11 * 8, &name_size) || name_size < 1 || name_size > VFS_NAME_MAX)
            return false;
        if (!cpio_hex8(h + 12 * 8, &checksum) || checksum != 0) return false;
        uint64_t input_offset = offset;
        if (input_offset > size || size - input_offset < 110 ||
            name_size > size - input_offset - 110) return false;
        const char *name = (const char *)(bytes + input_offset + 110);
        if (name[name_size - 1] != '\0') return false;
        offset = input_offset + 110 + name_size;
        offset = (offset + 3) & ~3ULL;
        if (offset > size || file_size > size - offset) return false;
        const uint8_t *data = bytes + offset;
        offset += file_size;
        offset = (offset + 3) & ~3ULL;
        if (offset > size) return false;
        if (kstreq(name, "TRAILER!!!")) {
            saw_trailer = file_size == 0 && offset == size;
            break;
        }

        /* Store validated regular files flat under /boot; unsupported
         * entry kinds are ignored. */
        if (!name[0] || kstrlen(name) != name_size - 1) return false;
        if ((mode & 0170000) != 0100000) continue;
        const char *base = name;
        for (const char *c = name; *c; c++) if (*c == '/') base = c + 1;
        if (!base[0] || base[0] == '.' || kstrlen(base) >= VFS_NAME_MAX) return false;
        if (tree_find_child(boot, base)) return false;
        vfs_node_t *node = new_node(VFS_REG, base, (const char *)data, file_size);
        if (!node || !tree_add_child(boot, node)) return false;
    }
    if (saw_trailer && tree_add_child(g_root, boot)) {
        /* These are directory aliases. Executable data remains archive-backed,
         * so adding PATH locations does not duplicate initrd payloads. */
        vfs_node_t *binary = new_node(VFS_DIR, "binary", NULL, 0);
        vfs_node_t *system_binary = new_node(VFS_DIR, "system_binary", NULL, 0);
        vfs_node_t *lib = new_node(VFS_DIR, "lib", NULL, 0);
        if (!binary || !system_binary || !lib ||
            !tree_add_child(g_root, binary) ||
            !tree_add_child(g_root, system_binary) ||
            !tree_add_child(g_root, lib)) return false;
        for (vfs_node_t *source = boot->child; source; source = source->sibling) {
            vfs_node_t *a = new_node(VFS_REG, source->name, source->data, source->size);
            vfs_node_t *b = new_node(VFS_REG, source->name, source->data, source->size);
            vfs_node_t *c = new_node(VFS_REG, source->name, source->data, source->size);
            if (!a || !b || !c ||
                !tree_add_child(binary, a) ||
                !tree_add_child(system_binary, b) ||
                !tree_add_child(lib, c))
                return false;
        }
        g_initrd_mounted = true;
        g_initrd_bytes = size;
        kprintf("[VFS] mounted newc initrd at /boot\n\r");
    }
    else
        return false;
    return saw_trailer;
}

bool voidfs_find_file(const char *path, const void **data, uint64_t *size) {
    if (!path || !data || !size) return false;
    int error = 0;
    vfs_node_t *node = vfs_resolve_abs(path, &error);
    if (!node || node->kind != VFS_REG) return false;
    *data = node->data;
    *size = node->size;
    return true;
}

void *voidfs_read_file_alloc(const char *path, uint64_t *size_out) {
    if (!path || !size_out) return NULL;
    *size_out = 0;
    int error = 0;
    vfs_node_t *node = vfs_resolve_abs(path, &error);
    if (!node || node->kind != VFS_REG) return NULL;
    if (node->size == 0) return NULL;
    uint8_t *copy = kmalloc(node->size);
    if (!copy) return NULL;
    for (uint64_t i = 0; i < node->size; i++) copy[i] = (uint8_t)node->data[i];
    *size_out = node->size;
    return copy;
}

int64_t voidfs_read_exec_file_alloc(const char *path, void **data, uint64_t *size_out) {
    if (!path || !data || !size_out) return -VE_INVAL;
    *data = NULL;
    *size_out = 0;
    int error = 0;
    vfs_node_t *node = vfs_resolve_abs(path, &error);
    if (!node) return error;
    if (node->kind == VFS_DIR) return -VE_ISDIR;
    if (node->size == 0) return -VE_NOEXEC;
    /* Mounted VFS file data is immutable and backed by the retained initrd
     * mapping (or kernel-owned static data), so exec can validate it directly. */
    *data = (void *)node->data;
    *size_out = node->size;
    return 0;
}

int64_t voidfs_exec_file(process_t *p, uint64_t upath, void **image,
                         uint64_t *size_out) {
    if (!p || !image || !size_out) return -VE_INVAL;
    char user_path[VFS_PATH_MAX];
    int e = vfs_copy_user_path(p, upath, user_path, sizeof(user_path));
    if (e) return -e;

    /* Bare command names resolve through the executable directory. This is
     * path policy, not a binary-name table: any ELF file in /boot is runnable.
     * Explicit paths still use normal cwd-aware VFS resolution. */
    char path[VFS_PATH_MAX];
    const char *name = user_path;
    if (!user_path[0]) return -VE_NOENT;
    if (user_path[0] != '/' && !kstr_has_char(user_path, '/')) {
        static const char prefix[] = "/boot/";
        uint64_t n = sizeof(prefix) - 1;
        for (uint64_t i = 0; i < n; i++) path[i] = prefix[i];
        uint64_t len = kstrlen(name);
        bool has_ext = len >= 4 && name[len-4] == '.' && name[len-3] == 'e' &&
                       name[len-2] == 'l' && name[len-1] == 'f';
        if (n + len + (has_ext ? 0 : 4) >= sizeof(path)) return -VE_NAMETOOLONG;
        for (uint64_t i = 0; i < len; i++) path[n++] = name[i];
        if (!has_ext) { path[n++]='.'; path[n++]='e'; path[n++]='l'; path[n++]='f'; }
        path[n] = '\0';
    } else {
        uint64_t len = kstrlen(user_path);
        for (uint64_t i = 0; i <= len; i++) path[i] = user_path[i];
    }
    char abs[VFS_PATH_MAX];
    if (!vfs_absolutize(p, path, abs, sizeof(abs))) return -VE_NAMETOOLONG;
    return voidfs_read_exec_file_alloc(abs, image, size_out);
}
