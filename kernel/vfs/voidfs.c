/* VoidOS — read-only initramfs-backed voidfs backend.
 *
 * Port provenance: luxOS (MIT, Copyright (c) 2024 luxOS authors) — not a file
 * port, an architecture port.  Lux's kernel has no VFS: every file syscall in
 * its `file.c` forwards over IPC to a user-space server (lumen), so there is
 * no vnode/backend/path-walker to copy.  What came from Lux:
 *   kernel/io.c    openIO()/closeIO()  -> the fd-slot discipline below
 *   kernel/cwd.c   cwd-prefix resolution -> vfs resolve relative paths
 *   kernel/file.c  FileDescriptor{position,refcount,id} -> the per-open shape
 *                  (vfs_file_t holds position + refcount, never a copy)
 *   kernel/cwd.c   the kernel-side cwd field -> process_t.cwd
 * Lux is MIT; the fd-slot/refcount discipline is adapted, not translated.
 * Ported and adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only); the
 * upstream notice above still governs this port.  See LICENSE.
 */
#include <void/voidfs.h>
#include <void/vfs_internal.h>
#include <proc/process.h>
#include <sched/sched.h>
#include <arch/x86_64/idt.h>
#include <dev/virtio_blk.h>
#include <arch/x86_64/cpu.h>
#include <void/device.h>
#include <syscall/syscall.h>
#include <mm/kheap.h>
#include <mm/pmm.h>
#include <dev/serial.h>
#include <dev/tty.h>
#include <dev/kbd.h>
#include <void/boot.h>
#include <void/acpi.h>
#include <void/utsname.h>
#include <void/power.h>
#include <void/fb.h>
#include <void/vfs_internal.h>
#include <dev/console.h>
#include <void/kpanic.h>

void power_request_init(uint32_t kind);

#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define O_ACC_MODE 3

typedef enum { SPECIAL_NULL, SPECIAL_ZERO, SPECIAL_MEMINFO, SPECIAL_UPTIME,
    SPECIAL_CMDLINE, SPECIAL_CPUINFO, SPECIAL_POWER, SPECIAL_TTY, SPECIAL_BLOCK,
    SPECIAL_FB, SPECIAL_STATUS, SPECIAL_KBD, SPECIAL_MOUNTS, SPECIAL_SYSRQ,
    SPECIAL_VERSION } vfs_special_t;

typedef struct voidfs_node {
    vfs_node_t vfs;
    char name[VFS_NAME_MAX];
    struct voidfs_node *parent, *child, *sibling;
    const char *data;
    vfs_special_t special;
} voidfs_node_t;

static voidfs_node_t *g_root;
static bool g_initrd_mounted;
static uint64_t g_initrd_bytes;

static NO_RETURN void sysrq_crash(void) {
    panic_regs_t r = {0};
    __asm__ volatile("mov %%rax,%0; mov %%rbx,%1; mov %%rcx,%2; mov %%rdx,%3; mov %%rsi,%4; mov %%rdi,%5; mov %%rbp,%6; mov %%rsp,%7; mov %%r8,%8; mov %%r9,%9; mov %%r10,%10; mov %%r11,%11; mov %%r12,%12; mov %%r13,%13; mov %%r14,%14; mov %%r15,%15"
        : "=m"(r.rax),"=m"(r.rbx),"=m"(r.rcx),"=m"(r.rdx),"=m"(r.rsi),"=m"(r.rdi),"=m"(r.rbp),"=m"(r.rsp),"=m"(r.r8),"=m"(r.r9),"=m"(r.r10),"=m"(r.r11),"=m"(r.r12),"=m"(r.r13),"=m"(r.r14),"=m"(r.r15));
    __asm__ volatile("leaq 0(%%rip),%0" : "=r"(r.rip));
    __asm__ volatile("mov %%cr2,%0" : "=r"(r.cr2));
    __asm__ volatile("mov %%cr3,%0" : "=r"(r.cr3));
    __asm__ volatile("pushfq; pop %0" : "=r"(r.rflags));
    kpanic_regs(&r, "SysRq: Triggering a crash");
}

static void sysrq_dump_memory(void) {
    kprintf("[SysRq] MemTotal=%u KiB MemFree=%u KiB HeapUsed=%u bytes\n\r",
        g_boot.total_usable_memory / 1024, pmm_free_count() * PAGE_SIZE / 1024, kheap_used());
}
static void sysrq_dump_tasks(void) {
    process_t *items[MAX_PROCESSES];
    uint32_t n = process_snapshot(items, MAX_PROCESSES);
    for (uint32_t i = 0; i < n; i++) {
        process_t *p = items[i];
        thread_t *t = p->thread;
        uint64_t rip = 0;
        if (t && t->rsp) rip = ((isr_frame_t *)(uintptr_t)t->rsp)->rip;
        kprintf("[SysRq] PID=%d PPID=%d state=%u RIP=0x%016x\n\r", p->pid, p->ppid, p->state, rip);
    }
}
static int64_t sysrq_write(const void *buf, uint64_t n) {
    if (!buf || !n || n > 64) return -VE_INVAL;
    const char *s = buf;
    for (uint64_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '\n' || c == '\r' || c == ' ') continue;
        if (c == 'c') sysrq_crash();
        if (c == 's') { int e = vfs_sync_all(); kprintf("[SysRq] sync %s (%d)\n\r", e ? "failed" : "complete", e); }
        else if (c == 'b') x86_reboot();
        else if (c == 'o') acpi_poweroff();
        else if (c == 'm') sysrq_dump_memory();
        else if (c == 't') sysrq_dump_tasks();
        else return -VE_INVAL;
    }
    return (int64_t)n;
}

static bool kstr_has_char(const char *s, char wanted) {
    while (*s) if (*s++ == wanted) return true;
    return false;
}
static bool kstreq(const char *a, const char *b) { return vfs_streq(a, b); }
static void append_text(char *b, uint64_t cap, uint64_t *n, const char *s) {
    while (*s && *n + 1 < cap) b[(*n)++] = *s++;
}
static void append_u64(char *b, uint64_t cap, uint64_t *n, uint64_t v) {
    char t[24]; uint32_t m = 0;
    do { t[m++] = (char)('0' + v % 10); v /= 10; } while (v && m < sizeof(t));
    while (m && *n + 1 < cap) b[(*n)++] = t[--m];
}
static uint64_t special_text(vfs_special_t kind, char *b, uint64_t cap) {
    uint64_t n = 0;
    if (kind == SPECIAL_VERSION) {
        /* Same tuple SYS_uname hands out, in /proc/version prose. */
        append_text(b, cap, &n, g_utsname.sysname); append_text(b, cap, &n, " version ");
        append_text(b, cap, &n, g_utsname.release); append_text(b, cap, &n, " (");
        append_text(b, cap, &n, g_utsname.version); append_text(b, cap, &n, ") ");
        append_text(b, cap, &n, g_utsname.machine); append_text(b, cap, &n, "\n");
    }
    else if (kind == SPECIAL_CMDLINE) append_text(b, cap, &n, g_boot.cmdline ? g_boot.cmdline : "");
    else if (kind == SPECIAL_MEMINFO) {
        append_text(b, cap, &n, "MemTotal: "); append_u64(b, cap, &n, g_boot.total_usable_memory / 1024);
        append_text(b, cap, &n, " kB\nMemFree: "); append_u64(b, cap, &n, pmm_free_count() * PAGE_SIZE / 1024);
        append_text(b, cap, &n, " kB\nMemAvailable: "); append_u64(b, cap, &n, pmm_free_count() * PAGE_SIZE / 1024);
        append_text(b, cap, &n, " kB\n");
    } else if (kind == SPECIAL_UPTIME) {
        uint64_t ticks = ktime_ticks(), frac = ticks % 100;
        append_u64(b, cap, &n, ticks / 100); append_text(b, cap, &n, ".");
        if (frac < 10) append_text(b, cap, &n, "0");
        append_u64(b, cap, &n, frac);
        append_text(b, cap, &n, " "); append_u64(b, cap, &n, ticks / 100);
        append_text(b, cap, &n, "."); if (frac < 10) append_text(b, cap, &n, "0");
        append_u64(b, cap, &n, frac); append_text(b, cap, &n, "\n");
    } else if (kind == SPECIAL_CPUINFO) {
        uint32_t count = cpu_online_count();
        if (count > MAX_CPUS) count = MAX_CPUS;
        for (uint32_t i = 0; i < count; i++) {
            cpu_local_t *cpu = cpu_local_get(i);
            append_text(b, cap, &n, "processor: "); append_u64(b, cap, &n, i);
            append_text(b, cap, &n, "\nLAPIC ID: ");
            append_u64(b, cap, &n, cpu ? cpu->lapic_id : 0);
            append_text(b, cap, &n, "\narchitecture: x86_64\n");
        }
        append_text(b, cap, &n, "cores: "); append_u64(b, cap, &n, count); append_text(b, cap, &n, "\n");
    }
    else if (kind == SPECIAL_STATUS) {
        process_t *p = process_get(1); append_text(b, cap, &n, "Name: simshell\nState: ");
        if (!p) append_text(b, cap, &n, "exited\nPid: 1\nPPid: 0\nVmSize: 0 kB\n");
        else {
            append_text(b, cap, &n, p->state == PROC_RUNNING ? "running\n" : p->state == PROC_READY ? "ready\n" : p->state == PROC_BLOCKED ? "blocked\n" : p->state == PROC_ZOMBIE ? "zombie\n" : "unknown\n");
            append_text(b, cap, &n, "Pid: 1\nPPid: 0\nVmSize: "); append_u64(b, cap, &n, (uint64_t)p->umap_count * PAGE_SIZE / 1024); append_text(b, cap, &n, " kB\n");
        }
    } else if (kind == SPECIAL_MOUNTS) {
        void_mount_info_t *mounts=kmalloc(sizeof(*mounts)*VFS_MAX_MOUNTS);
        if(mounts){uint32_t count=vfs_mount_snapshot(mounts,VFS_MAX_MOUNTS);
            for(uint32_t i=0;i<count;i++){
                append_text(b,cap,&n,mounts[i].fstype);append_text(b,cap,&n," ");
                append_text(b,cap,&n,mounts[i].path);append_text(b,cap,&n,(mounts[i].flags&VFS_MNT_RO)?" ro\n":" rw\n");
            }
            kfree(mounts);
        }
    }
    if (n < cap) b[n] = 0;
    return n;
}

static voidfs_node_t *new_node(uint32_t kind, const char *name, const char *data, uint64_t size) {
    voidfs_node_t *n = kmalloc(sizeof(*n));
    if (!n) return NULL;
    n->vfs.kind = kind; n->vfs.size = size; n->vfs.private_data = n;
    n->name[0] = 0; n->parent = n->child = n->sibling = NULL;
    n->data = data; n->special = SPECIAL_NULL;
    uint64_t i = 0;
    while (name[i] && i + 1 < sizeof(n->name)) { n->name[i] = name[i]; i++; }
    n->name[i] = 0;
    return n;
}
static int tree_add(voidfs_node_t *dir, voidfs_node_t *child) {
    if (!dir || !child || dir->vfs.kind != VFS_KIND_DIR || child->parent) return -VE_INVAL;
    for (voidfs_node_t *c = dir->child; c; c = c->sibling) if (kstreq(c->name, child->name)) return -VE_EXIST;
    child->parent = dir;
    if (!dir->child) dir->child = child;
    else { voidfs_node_t *c = dir->child; while (c->sibling) c = c->sibling; c->sibling = child; }
    return 0;
}
static voidfs_node_t *tree_find(const voidfs_node_t *dir, const char *name) {
    for (const voidfs_node_t *c = dir->child; c; c = c->sibling) if (kstreq(c->name, name)) return (voidfs_node_t *)c;
    return NULL;
}
static uint64_t count_bytes(const voidfs_node_t *n) {
    uint64_t total = n && n->vfs.kind == VFS_KIND_REG ? n->vfs.size : 0;
    for (const voidfs_node_t *c = n ? n->child : NULL; c; c = c->sibling) total += count_bytes(c);
    return total;
}
bool voidfs_is_mounted(void) { return g_root != NULL; }
bool voidfs_is_initrd_mounted(void) { return g_initrd_mounted; }
uint64_t voidfs_initrd_bytes(void) { return g_initrd_bytes; }
uint64_t voidfs_file_bytes(void) { return count_bytes(g_root); }

static int voidfs_lookup_path(const char *path, voidfs_node_t **out) {
    if (!path || path[0] != '/' || !out || !g_root) return -VE_INVAL;
    voidfs_node_t *cur = g_root; const char *p = path + 1;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *s = p; while (*p && *p != '/') p++;
        uint64_t len = (uint64_t)(p - s);
        if (len == 1 && s[0] == '.') continue;
        if (len == 2 && s[0] == '.' && s[1] == '.') { if (cur->parent) cur = cur->parent; continue; }
        if (len >= VFS_NAME_MAX) return -VE_NAMETOOLONG;
        if (cur->vfs.kind != VFS_KIND_DIR) return -VE_NOTDIR;
        char name[VFS_NAME_MAX]; for (uint64_t i = 0; i < len; i++) name[i] = s[i]; name[len] = 0;
        if (cur == g_root && kstreq(name, "Devices")) name[0] = 'd', name[1] = 'e', name[2] = 'v', name[3] = 0;
        cur = tree_find(cur, name); if (!cur) return -VE_NOENT;
    }
    const char *end = path; while (*end) end++;
    if (end > path && end[-1] == '/' && cur->vfs.kind != VFS_KIND_DIR) return -VE_NOTDIR;
    *out = cur; return 0;
}

static vfs_node_t *voidfs_lookup(void *fs, vfs_node_t *dir, const char *name) {
    (void)fs; voidfs_node_t *d = dir ? dir->private_data : NULL;
    if (!d || d->vfs.kind != VFS_KIND_DIR) return NULL;
    return tree_find(d, name) ? &tree_find(d, name)->vfs : NULL;
}
static int64_t voidfs_read(void *fs, vfs_node_t *node, uint64_t pos, void *buf, uint64_t n, uint32_t flags) {
    (void)fs; voidfs_node_t *f = node ? node->private_data : NULL;
    if (!f) return -VE_BADF;
    if (f->vfs.kind == VFS_KIND_SPECIAL) {
        if (f->special == SPECIAL_NULL) return 0;
        if (f->special == SPECIAL_POWER) return -VE_ACCES;
        if (f->special == SPECIAL_SYSRQ) return 0;
        if (f->special == SPECIAL_TTY) return tty_read((uint64_t)(uintptr_t)buf, n > VFS_STAGING_SIZE ? VFS_STAGING_SIZE : n, flags);
        if (f->special == SPECIAL_KBD) { uint64_t done = 0; while (done < n) { int ch = kbd_getchar(); if (ch < 0) break; ((uint8_t *)buf)[done++] = (uint8_t)ch; } return (int64_t)done; }
        if (f->special == SPECIAL_FB) return -VE_IO;
        if (f->special == SPECIAL_ZERO) { for (uint64_t i = 0; i < n; i++) ((uint8_t *)buf)[i] = 0; return (int64_t)n; }
        char generated[256]; uint64_t size = special_text(f->special, generated, sizeof(generated));
        if (pos >= size) return 0;
        if (n > size - pos) n = size - pos;
        for (uint64_t i = 0; i < n; i++) ((uint8_t *)buf)[i] = (uint8_t)generated[pos + i];
        return (int64_t)n;
    }
    if (f->vfs.kind != VFS_KIND_REG) return -VE_ISDIR;
    if (f->special == SPECIAL_BLOCK) {
        uint64_t total = virtio_blk_sector_count() * 512;
        if (pos >= total) return 0;
        if (n > total - pos) n = total - pos;
        uint64_t first = pos / 512, sectors = (pos % 512 + n + 511) / 512;
        if (sectors > UINT32_MAX) return -VE_INVAL;
        uint8_t *tmp = kmalloc(sectors * 512);
        if (!tmp) return -VE_NOMEM;
        int e = virtio_blk_read_blocks(first, (uint32_t)sectors, tmp);
        if (!e) for (uint64_t i = 0; i < n; i++) ((uint8_t *)buf)[i] = tmp[pos % 512 + i];
        kfree(tmp);
        return e ? e : (int64_t)n;
    }
    if (pos >= f->vfs.size) return 0;
    if (n > f->vfs.size - pos) n = f->vfs.size - pos;
    for (uint64_t i = 0; i < n; i++) ((uint8_t *)buf)[i] = (uint8_t)f->data[pos + i];
    return (int64_t)n;
}
static void *voidfs_open(void *fs,vfs_node_t *node,int flags){(void)fs;(void)node;(void)flags;return node;}
static int voidfs_close(void *fs,vfs_node_t *node,void *handle){(void)fs;(void)node;(void)handle;return 0;}
static int64_t voidfs_write(void *fs, vfs_node_t *node, uint64_t pos, const void *buf, uint64_t n) {
    (void)fs; voidfs_node_t *f = node ? node->private_data : NULL;
    if (f && f->special == SPECIAL_SYSRQ) return sysrq_write(buf, n);
    if (!f || f->special != SPECIAL_BLOCK) return -VE_ACCES;
    uint64_t total = virtio_blk_sector_count() * 512;
    if (!n) return 0;
    if (pos > total || n > total - pos) return -VE_INVAL;
    uint64_t first = pos / 512, sectors = (pos % 512 + n + 511) / 512;
    if (sectors > UINT32_MAX) return -VE_INVAL;
    uint8_t *tmp = kmalloc(sectors * 512);
    if (!tmp) return -VE_NOMEM;
    int e = virtio_blk_read_blocks(first, (uint32_t)sectors, tmp);
    if (!e) {
        for (uint64_t i = 0; i < n; i++) tmp[pos % 512 + i] = ((const uint8_t *)buf)[i];
        e = virtio_blk_write_blocks(first, (uint32_t)sectors, tmp);
    }
    kfree(tmp);
    return e ? e : (int64_t)n;
}

static int64_t voidfs_readdir(void *fs, vfs_node_t *node, uint64_t index, char *name, uint64_t cap, vfs_node_t **out) {
    (void)fs; voidfs_node_t *d = node ? node->private_data : NULL; if (!d || d->vfs.kind != VFS_KIND_DIR) return -VE_NOTDIR;
    uint64_t i = 0;
    for (voidfs_node_t *c = d->child; c; c = c->sibling) {
        /* Boot manifests are internal plumbing, not user-visible files. */
        if (kstreq(d->name, "etc") && (kstreq(c->name, "boot.conf") ||
            kstreq(c->name, "test.conf") || kstreq(c->name, "crash.conf"))) continue;
        if (i++ != index) continue;
        uint64_t len = vfs_strlen(c->name); if (len + 1 > cap) return -VE_NAMETOOLONG;
        for (uint64_t j = 0; j <= len; j++) name[j] = c->name[j];
        if (out) *out = &c->vfs;
        return (int64_t)len;
    }
    return 0;
}
static const void *voidfs_map_data(void *fs, vfs_node_t *node, uint64_t *size) {
    (void)fs; voidfs_node_t *f = node ? node->private_data : NULL; if (!f || f->vfs.kind != VFS_KIND_REG) return NULL;
    if (size) *size = f->vfs.size;
    return f->data;
}
static int voidfs_truncate(void *fs, vfs_node_t *node, uint64_t size) { (void)fs; (void)node; (void)size; return -VE_ACCES; }
const vfs_ops_t voidfs_vfs_ops = { .lookup=voidfs_lookup, .read=voidfs_read, .write=voidfs_write, .readdir=voidfs_readdir, .map_data=voidfs_map_data, .truncate=voidfs_truncate,.open=voidfs_open,.close=voidfs_close };

void voidfs_init(void) {
    g_root = NULL; g_initrd_mounted = false; g_initrd_bytes = 0;
    kprintf("[VFS] voidfs init\n\r");
    voidfs_node_t *root = new_node(VFS_KIND_DIR, "", NULL, 0); if (!root) { kprintf("[VFS] FATAL: root alloc failed\n\r"); return; } g_root = root;
    voidfs_node_t *dev = new_node(VFS_KIND_DIR, "dev", NULL, 0), *proc = new_node(VFS_KIND_DIR, "proc", NULL, 0), *sys = new_node(VFS_KIND_DIR, "sys", NULL, 0), *power = new_node(VFS_KIND_DIR, "power", NULL, 0), *etc = new_node(VFS_KIND_DIR, "etc", NULL, 0), *mnt = new_node(VFS_KIND_DIR, "mnt", NULL, 0);
    if (!dev || !proc || !sys || !power || !etc || !mnt || tree_add(root, dev) || tree_add(root, proc) || tree_add(root, sys) || tree_add(sys, power) || tree_add(root, etc) || tree_add(root, mnt)) { kprintf("[VFS] FATAL: tree init failed\n\r"); return; }
#define NODE(parent, kind, name, data, size) do { voidfs_node_t *n = new_node(kind,name,data,size); if (!n || tree_add(parent,n)) { kprintf("[VFS] FATAL: node init failed\n\r"); return; } } while (0)
#define SPECIAL(parent,name,sp) do { voidfs_node_t *n=new_node(VFS_KIND_SPECIAL,name,NULL,0); if(!n){kprintf("[VFS] FATAL: special init failed\n\r");return;} n->special=sp; n->vfs.flags=(uint32_t)sp; if(tree_add(parent,n)){kprintf("[VFS] FATAL: special init failed\n\r");return;} } while (0)
    SPECIAL(dev,"null",SPECIAL_NULL); SPECIAL(dev,"zero",SPECIAL_ZERO); SPECIAL(dev,"tty",SPECIAL_TTY); SPECIAL(dev,"kbd",SPECIAL_KBD); SPECIAL(dev,"fb0",SPECIAL_FB);
    if(virtio_blk_present()){SPECIAL(dev,"vda",SPECIAL_BLOCK);voidfs_node_t *disk=tree_find(dev,"vda");disk->vfs.kind=VFS_KIND_REG;disk->vfs.size=virtio_blk_sector_count()*512;}
    SPECIAL(proc,"meminfo",SPECIAL_MEMINFO); SPECIAL(proc,"uptime",SPECIAL_UPTIME); SPECIAL(proc,"cmdline",SPECIAL_CMDLINE); SPECIAL(proc,"cpuinfo",SPECIAL_CPUINFO);
    SPECIAL(proc,"mounts",SPECIAL_MOUNTS);
    SPECIAL(proc,"version",SPECIAL_VERSION);
    SPECIAL(proc,"sysrq",SPECIAL_SYSRQ); SPECIAL(proc,"sysrq-trigger",SPECIAL_SYSRQ);
    voidfs_node_t *piddir = new_node(VFS_KIND_DIR,"1",NULL,0); if(!piddir||tree_add(proc,piddir)){kprintf("[VFS] FATAL: proc init failed\n\r");return;} SPECIAL(piddir,"status",SPECIAL_STATUS); SPECIAL(power,"state",SPECIAL_POWER);
    static const char hello[]="Hello, VoidOS!\n", test[]="This is a test file.\n", ver[]="Phase 10\n";
    NODE(root,VFS_KIND_REG,"hello.txt",hello,sizeof(hello)-1); NODE(root,VFS_KIND_REG,"test.txt",test,sizeof(test)-1); NODE(etc,VFS_KIND_REG,"version.txt",ver,sizeof(ver)-1);
    static const char bootconf[]="service /boot/calc.elf\nservice /boot/rhgdrv.dv\nrespawn /boot/simshell.elf\n";
    NODE(etc,VFS_KIND_REG,"boot.conf",bootconf,sizeof(bootconf)-1);
    /* sysrq_crash is deliberately NOT in this manifest: it panics the kernel on
     * purpose, so a manifest that ran it could never reach the shell (and would
     * hide every suite queued behind it).  tools/test_sysrq.py launches it. */
    static const char testconf[]="service /boot/calc.elf\nservice /boot/rhgdrv.dv\noneshot /boot/ipc_test.elf\noneshot /boot/forkexec_test.elf\noneshot /boot/srv_test.elf\noneshot /boot/lifecycle_test.elf\noneshot /boot/vfs_test.elf\noneshot /boot/fs_test.elf\noneshot /boot/mm_test.elf\noneshot /boot/malloc_test.elf\noneshot /boot/tty_test.elf\noneshot /boot/dynamic_test.elf\noneshot /boot/cpurend_test.elf\noneshot /boot/sig_test.elf\noneshot /boot/wq_test.elf\noneshot /boot/cow_test.elf\noneshot /boot/mmap_test.elf\noneshot /boot/smp_test.elf\noneshot /boot/sysrq_test.elf\noneshot /boot/multidso_test.elf\noneshot /boot/ns_test.elf\noneshot /boot/unix_dna_test.elf\noneshot /boot/argv_test.elf\noneshot /boot/uname_test.elf\nrespawn /boot/simshell.elf\n";
    NODE(etc,VFS_KIND_REG,"test.conf",testconf,sizeof(testconf)-1);
    /* The intentional-panic oneshot lives in its own manifest so the boot
     * suite can reach the shell and tools/test_sysrq.py can request it. */
    static const char crashconf[]="service /boot/calc.elf\nservice /boot/rhgdrv.dv\noneshot /boot/sysrq_crash.elf\nrespawn /boot/simshell.elf\n";
    NODE(etc,VFS_KIND_REG,"crash.conf",crashconf,sizeof(crashconf)-1);
#undef NODE
#undef SPECIAL
    kprintf("[VFS] embedded tree ready: hello.txt, test.txt, etc/\n\r");
}

static bool cpio_hex8(const uint8_t *p, uint32_t *out) {
    uint32_t v=0; for (unsigned i=0;i<8;i++) { uint8_t c=p[i]; uint32_t d;
        if(c>='0'&&c<='9')d=c-'0'; else if(c>='a'&&c<='f')d=c-'a'+10; else if(c>='A'&&c<='F')d=c-'A'+10; else return false; v=(v<<4)|d; }
    *out=v; return true;
}
/* Resolve one archive path ("lib`, `boot/simshell.elf`) inside the voidfs root,
 * creating intermediate directories as needed.  Returns NULL on any malformed
 * component or allocation failure. */
static voidfs_node_t *initrd_path(voidfs_node_t *root, const char *path,
                                  bool want_dir) {
    voidfs_node_t *cur = root;
    const char *p = path;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *s = p;
        while (*p && *p != '/') p++;
        uint64_t len = (uint64_t)(p - s);
        if (!len || len == 1) { if (len == 1 && s[0] == '.') continue; return NULL; }
        if (len >= VFS_NAME_MAX) return NULL;
        char name[VFS_NAME_MAX];
        for (uint64_t i = 0; i < len; i++) name[i] = s[i];
        name[len] = 0;
        bool last = (*p == 0);
        voidfs_node_t *c = tree_find(cur, name);
        if (!last || want_dir) {
            if (!c) {
                c = new_node(VFS_KIND_DIR, name, NULL, 0);
                if (!c || tree_add(cur, c)) return NULL;
            }
            if (c->vfs.kind != VFS_KIND_DIR) return NULL;
            if (last) return c;
            cur = c;
        } else {
            if (c) return NULL;          /* duplicate entry */
            return cur;                  /* caller creates the leaf here */
        }
    }
    return cur;
}

bool voidfs_mount_initrd(const void *archive, uint64_t size) {
    if (!archive || !g_root || g_initrd_mounted) return false;
    const uint8_t *bytes=archive; uint64_t off=0;
    bool trailer=false;
    while(off<size) {
        if(size-off<110 || bytes[off]!='0'||bytes[off+1]!='7'||bytes[off+2]!='0'||bytes[off+3]!='7'||bytes[off+4]!='0'||bytes[off+5]!='1')return false;
        const uint8_t *h=bytes+off+6; uint32_t mode,fsz,nsz,check;
        if(!cpio_hex8(h+8,&mode)||!cpio_hex8(h+48,&fsz)||!cpio_hex8(h+88,&nsz)||!cpio_hex8(h+96,&check)||check||!nsz||nsz>VFS_NAME_MAX)return false;
        if(nsz>size-off-110)return false;
        const char *name=(const char *)(bytes+off+110);
        if(name[nsz-1])return false;
        off=(off+110+nsz+3)&~3ULL; if(off>size||fsz>size-off)return false; const uint8_t *data=bytes+off; off=(off+fsz+3)&~3ULL; if(off>size)return false;
        if(kstreq(name,"TRAILER!!!")){trailer=!fsz&&off==size;break;}
        if(vfs_strlen(name)!=nsz-1)return false;
        /* Leading "./" is the archive root, not a path component. */
        while(name[0]=='.'&&name[1]=='/')name+=2;
        if(kstreq(name,".")||!*name)continue;
        if((mode&0170000)==0040000){
            /* Directory record: create the chain down to it.  The tree it
             * builds is what keeps `ls /lib` from showing /boot's contents. */
            if(!initrd_path(g_root,name,true))return false;
            continue;
        }
        if((mode&0170000)!=0100000)continue;
        const char *base=name; for(const char *c=name;*c;c++)if(*c=='/')base=c+1;
        if(!*base||*base=='.'||vfs_strlen(base)>=VFS_NAME_MAX)return false;
        voidfs_node_t *dir=initrd_path(g_root,name,false);
        if(!dir)return false;
        voidfs_node_t *n=new_node(VFS_KIND_REG,base,(const char *)data,fsz); if(!n||tree_add(dir,n))return false;
    }
    if(!trailer)return false;
    /* Compatibility aliases: the shell's PATH and the exec fallback still look
     * for programs under /binary and /system_binary, so every /boot image is
     * reachable there too.  /lib is real (the archive wrote it). */
    voidfs_node_t *boot=tree_find(g_root,"boot");
    if(!boot)return false;
    voidfs_node_t *binary=new_node(VFS_KIND_DIR,"binary",NULL,0),*sbin=new_node(VFS_KIND_DIR,"system_binary",NULL,0);
    if(!binary||!sbin||tree_add(g_root,binary)||tree_add(g_root,sbin))return false;
    for(voidfs_node_t *src=boot->child;src;src=src->sibling) {
        if(src->vfs.kind!=VFS_KIND_REG)continue;
        voidfs_node_t *a=new_node(VFS_KIND_REG,src->name,src->data,src->vfs.size),*b=new_node(VFS_KIND_REG,src->name,src->data,src->vfs.size);
        if(!a||!b||tree_add(binary,a)||tree_add(sbin,b))return false;
    }
    g_initrd_mounted=true; g_initrd_bytes=size; kprintf("[VFS] mounted newc initrd at /boot\n\r"); return true;
}

bool voidfs_find_file(const char *path,const void **data,uint64_t *size) {
    if(!path||!data||!size)return false;
    voidfs_node_t *n=NULL;
    if(voidfs_lookup_path(path,&n)||n->vfs.kind!=VFS_KIND_REG)return false;
    *data=n->data;*size=n->vfs.size;return true;
}
void *voidfs_read_file_alloc(const char *path,uint64_t *size_out) {
    if(!path||!size_out)return NULL;
    *size_out=0;
    voidfs_node_t *n=NULL;
    if(voidfs_lookup_path(path,&n)||n->vfs.kind!=VFS_KIND_REG||!n->vfs.size)return NULL;
    uint8_t *copy=kmalloc(n->vfs.size);if(!copy)return NULL;for(uint64_t i=0;i<n->vfs.size;i++)copy[i]=(uint8_t)n->data[i];*size_out=n->vfs.size;return copy;
}
int64_t voidfs_exec_file(process_t *p,uint64_t upath,void **image,uint64_t *size_out) {
    if(!p||!image||!size_out)return -VE_INVAL;
    char user[VFS_PATH_MAX];int e=vfs_copy_user_path(p,upath,user,sizeof(user));if(e)return -e;if(!user[0])return -VE_NOENT;
    char path[VFS_PATH_MAX];if(user[0]!='/'&&!kstr_has_char(user,'/')){const char prefix[]="/boot/";uint64_t n=sizeof(prefix)-1;for(uint64_t i=0;i<n;i++)path[i]=prefix[i];uint64_t len=vfs_strlen(user);bool ext=len>=4&&user[len-4]=='.'&&user[len-3]=='e'&&user[len-2]=='l'&&user[len-1]=='f';if(n+len+(ext?0:4)>=sizeof(path))return -VE_NAMETOOLONG;for(uint64_t i=0;i<len;i++)path[n++]=user[i];if(!ext){path[n++]='.';path[n++]='e';path[n++]='l';path[n++]='f';}path[n]=0;}else{uint64_t len=vfs_strlen(user);for(uint64_t i=0;i<=len;i++)path[i]=user[i];}
    char abs[VFS_PATH_MAX];if(!vfs_absolutize(p,path,abs,sizeof(abs)))return -VE_NAMETOOLONG;
    /* Resolve through the mount table, not the voidfs tree: /tmp, /sys and
     * anything bound later are only visible this way.  The image is copied
     * into a heap buffer because a backend's map_data may return storage
     * the mount can move (tmpfs returns a copy, genfs regenerates on read),
     * and the ELF loader keeps reading it while the address space is
     * swapped.  The caller owns the buffer. */
    vfs_mount_t *m=NULL;vfs_node_t *n=NULL;int r=vfs_resolve_in(p,abs,&m,&n);
    if(r)return r;
    if(n->kind==VFS_KIND_DIR)return -VE_ISDIR;
    if(n->kind!=VFS_KIND_REG||!m->ops->read)return -VE_NOEXEC;
    uint64_t cap=n->size;
    if(!cap){const void *d=m->ops->map_data?m->ops->map_data(m->fs,n,&cap):NULL;if(d){uint8_t *copy=kmalloc(cap);if(!copy)return -VE_NOMEM;for(uint64_t i=0;i<cap;i++)copy[i]=((const uint8_t *)d)[i];*image=copy;*size_out=cap;return 0;}}
    if(!cap)return -VE_NOEXEC;
    uint8_t *buf=kmalloc(cap);if(!buf)return -VE_NOMEM;
    uint64_t got=0;
    while(got<cap){int64_t k=m->ops->read(m->fs,n,got,buf+got,cap-got,0);if(k<0){kfree(buf);return k;}if(!k)break;got+=(uint64_t)k;}
    if(!got){kfree(buf);return -VE_NOEXEC;}   /* elf_validate judges the bytes */
    *image=buf;*size_out=got;return 0;
}

int voidfs_backend_init(vfs_node_t **root_out) {
    if(!root_out||!g_root)return -VE_NOMEM;
    *root_out=&g_root->vfs; return 0;
}
