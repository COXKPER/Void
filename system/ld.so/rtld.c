/* VoidOS — userland dynamic linker (ld-void.so)
 *
 * ── how control gets here ───────────────────────────────────────────────
 * The kernel's ELF loader, seeing a PT_INTERP in a PIE, loads *both* images:
 * the PIE at ELF_DYN_BASE and this interpreter above it, then jumps here
 * with the System V initial stack the kernel seeded.  The auxiliary vector
 * is the whole interface:
 *
 *   AT_PHDR   → the main image's program-header table (already biased)
 *   AT_PHNUM  → its entry count
 *   AT_ENTRY  → the main image's real entry point (already biased)
 *   AT_BASE   → the main image's load bias  (ELF_DYN_BASE, or 0 for ET_EXEC)
 *
 * From AT_PHDR the rtld finds PT_DYNAMIC, from PT_DYNAMIC the relocation
 * and symbol tables, and it applies every relocation in place.  It then
 * returns AT_ENTRY to the assembly stub, which jumps there.
 *
 * ── deliberate scope ────────────────────────────────────────────────────
 * This is a *relocating* linker, not a loader: it does not open files, so
 * DT_NEEDED is reported and ignored rather than followed.  Void has no
 * writable filesystem and no file-backed mmap, so there is nothing to open
 * a DSO from — the shared objects a Void program needs are linked into the
 * same image, and every relocation the toolchain emits for that shape
 * (RELATIVE / GLOB_DAT / JUMP_SLOT / 64) is resolved here against the
 * image's own dynsym.
 *
 * ponytail: DT_NEEDED is parsed but not loaded — add real DSO loading when
 * file-backed mmap and a writable FS exist; the reloc loop needs no change,
 * only a symbol-lookup scope that spans more than one object.
 *
 * ponytail: no lazy binding — every JUMP_SLOT is bound eagerly at startup.
 * A _dl_runtime_resolve trampoline is the upgrade, and buys nothing until
 * programs are large enough for startup cost to matter.
 */
#include "rtld.h"

/* ── the syscalls the rtld needs ─────────────────────────────────────
 * Written inline rather than pulled from <void.h>: the rtld is linked on its
 * own and must not acquire a libc dependency to report an error. */
#define SYS_read   0
#define SYS_write  1
#define SYS_open   2
#define SYS_close  3
#define SYS_lseek  8
#define SYS_mmap   9
#define SYS_exit   60

#define O_RDONLY    0
#define PROT_READ   1
#define PROT_WRITE  2
#define PROT_EXEC   4
#define MAP_SHARED  0x01
#define MAP_PRIVATE 0x02
#define MAP_FIXED   0x10
#define MAP_ANON    0x20

static long sys_read(int fd, void *buf, unsigned long n) {
    long r;
    __asm__ volatile ("syscall"
                      : "=a"(r)
                      : "a"((long)SYS_read), "D"((long)fd), "S"(buf), "d"(n)
                      : "rcx", "r11", "memory");
    return r;
}

static long sys_open(const char *path, int flags) {
    long r;
    __asm__ volatile ("syscall"
                      : "=a"(r)
                      : "a"((long)SYS_open), "D"(path), "S"((long)flags)
                      : "rcx", "r11", "memory");
    return r;
}

static long sys_close(int fd) {
    long r;
    __asm__ volatile ("syscall"
                      : "=a"(r)
                      : "a"((long)SYS_close), "D"((long)fd)
                      : "rcx", "r11", "memory");
    return r;
}

static long sys_lseek(int fd, long offset, int whence) {
    long r;
    __asm__ volatile ("syscall"
                      : "=a"(r)
                      : "a"((long)SYS_lseek), "D"((long)fd), "S"(offset), "d"((long)whence)
                      : "rcx", "r11", "memory");
    return r;
}

static long sys_mmap(uint64_t addr, uint64_t len, int prot, int flags, int fd, uint64_t off) {
    long r;
    register uint64_t r10 __asm__("r10") = (uint64_t)flags;
    register uint64_t r8  __asm__("r8")  = (uint64_t)fd;
    register uint64_t r9  __asm__("r9")  = off;
    __asm__ volatile ("syscall"
                      : "=a"(r)
                      : "a"((long)SYS_mmap), "D"(addr), "S"(len), "d"((long)prot),
                        "r"(r10), "r"(r8), "r"(r9)
                      : "rcx", "r11", "memory");
    return r;
}

static long sys_write(int fd, const void *buf, unsigned long n) {
    long r;
    __asm__ volatile ("syscall"
                      : "=a"(r)
                      : "a"((long)SYS_write), "D"((long)fd), "S"(buf), "d"(n)
                      : "rcx", "r11", "memory");
    return r;
}

static int kstreq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

#define MAX_DSOS 8

typedef struct {
    char             name[64];
    uint64_t         base;
    const Elf64_Sym *symtab;
    const char      *strtab;
    uint32_t         symcount;
} dso_t;

static dso_t     g_dsos[MAX_DSOS];
static int       g_num_dsos = 0;
static uint64_t  next_dso_base = 0x0000000050000000ULL;

__attribute__((noreturn))
static void sys_exit(int code) {
    __asm__ volatile ("syscall" :: "a"((long)SYS_exit), "D"((long)code) : "memory");
    __builtin_unreachable();
}

static unsigned long slen(const char *s) {
    unsigned long n = 0;
    while (s[n]) n++;
    return n;
}

static void say(const char *s) { sys_write(1, s, slen(s)); }

/* A fatal linking error kills this process; it never returns to the program
 * with a half-relocated image.  The kernel cannot help us here — the rtld is
 * ordinary Ring 3 code, so the only honest failure is exit(). */
__attribute__((noreturn))
static void fail(const char *why) {
    say("[rtld] fatal: ");
    say(why);
    say("\n");
    sys_exit(127);
}

/* ── auxv lookup ─────────────────────────────────────────────────────────
 * The initial frame is [argc][argv…][NULL][envp…][NULL][auxv pairs][AT_NULL].
 * Walking it means skipping two NUL-terminated vectors first — the rtld must
 * not assume the kernel's current one-argument shape, because execve() will
 * grow it. */
static const uint64_t *auxv_of(const uint64_t *frame) {
    uint64_t argc = frame[0];
    const uint64_t *p = frame + 1 + argc;   /* now at argv's NULL */
    if (*p != 0) return 0;                  /* malformed frame    */
    p++;
    while (*p) p++;                         /* skip envp          */
    return p + 1;                           /* first auxv pair    */
}

static uint64_t auxv_get(const uint64_t *auxv, uint64_t type, int *found) {
    *found = 0;
    if (!auxv) return 0;
    for (const uint64_t *a = auxv; a[0] != AT_NULL; a += 2)
        if (a[0] == type) { *found = 1; return a[1]; }
    return 0;
}

/* ── symbol resolution ───────────────────────────────────────────────────
 * Single-object scope: a symbol is resolved inside the image being relocated.
 * A defined symbol (st_shndx != SHN_UNDEF) resolves to base + st_value.  An
 * undefined one has no second object to search, so it is a hard error rather
 * than a silent zero — a NULL call would fault in Ring 3 much later, with no
 * indication of what went wrong. */
static uint64_t resolve(const Elf64_Sym *symtab, const char *strtab,
                        uint32_t idx, uint64_t base) {
    const Elf64_Sym *s = &symtab[idx];
    if (s->st_shndx != SHN_UNDEF) {
        return base + s->st_value;
    }

    const char *name = strtab + s->st_name;

    /* Search loaded DSOs */
    for (int d = 0; d < g_num_dsos; d++) {
        dso_t *dso = &g_dsos[d];
        if (!dso->symtab || !dso->strtab) continue;

        for (uint32_t i = 1; i < dso->symcount; i++) {
            const Elf64_Sym *ds = &dso->symtab[i];
            if (ds->st_shndx != SHN_UNDEF) {
                const char *dname = dso->strtab + ds->st_name;
                if (kstreq(name, dname)) {
                    return dso->base + ds->st_value;
                }
            }
        }
    }

    say("[rtld] undefined symbol: ");
    say(name);
    say("\n");
    fail("unresolved import");
}

/* ── apply one relocation table ──────────────────────────────────────────
 * Both DT_RELA and DT_JMPREL are RELA tables of identical shape, so one loop
 * serves both.  Writes go straight through the target VA: the rtld runs in
 * the same address space as the image, and the kernel already mapped every
 * PT_LOAD page writable-or-not per its flags.  A relocation into a read-only
 * page would fault here — which is the correct outcome, since the toolchain
 * only emits relocations into .data/.got. */
static void apply_rela(const Elf64_Rela *rela, uint64_t bytes, uint64_t ent,
                       const Elf64_Sym *symtab, const char *strtab,
                       uint64_t base, unsigned *counts);

static dso_t *load_dso(const char *soname) {
    if (!soname || !*soname) return 0;

    for (int i = 0; i < g_num_dsos; i++) {
        if (kstreq(g_dsos[i].name, soname)) {
            return &g_dsos[i];
        }
    }

    if (g_num_dsos >= MAX_DSOS) fail("too many DSOs");

    /* Try paths: soname, /lib/soname, /boot/soname */
    int fd = (int)sys_open(soname, O_RDONLY);
    if (fd < 0) {
        char path[128];
        int p = 0;
        const char *prefix = "/lib/";
        while (*prefix) path[p++] = *prefix++;
        const char *s = soname;
        while (*s && p < 120) path[p++] = *s++;
        path[p] = '\0';
        fd = (int)sys_open(path, O_RDONLY);
    }
    if (fd < 0) {
        char path[128];
        int p = 0;
        const char *prefix = "/boot/";
        while (*prefix) path[p++] = *prefix++;
        const char *s = soname;
        while (*s && p < 120) path[p++] = *s++;
        path[p] = '\0';
        fd = (int)sys_open(path, O_RDONLY);
    }
    if (fd < 0) {
        say("[rtld] cannot find shared library: ");
        say(soname);
        say("\n");
        fail("missing DT_NEEDED library");
    }

    Elf64_Ehdr ehdr;
    if (sys_read(fd, &ehdr, sizeof(ehdr)) != sizeof(ehdr)) {
        fail("cannot read DSO ehdr");
    }
    if (ehdr.e_ident[0] != 0x7F || ehdr.e_ident[1] != 'E' ||
        ehdr.e_ident[2] != 'L'  || ehdr.e_ident[3] != 'F' ||
        ehdr.e_type != 3 /* ET_DYN */) {
        fail("invalid DSO ELF header");
    }

    Elf64_Phdr phdrs[16];
    if (ehdr.e_phnum > 16) fail("too many phdrs in DSO");
    sys_lseek(fd, (long)ehdr.e_phoff, 0);
    uint64_t phsz = ehdr.e_phnum * sizeof(Elf64_Phdr);
    if (sys_read(fd, phdrs, phsz) != (long)phsz) fail("cannot read DSO phdrs");

    /* Determine total memory span needed */
    uint64_t max_va = 0;
    for (uint64_t i = 0; i < ehdr.e_phnum; i++) {
        if (phdrs[i].p_type == PT_LOAD) {
            uint64_t top = phdrs[i].p_vaddr + phdrs[i].p_memsz;
            if (top > max_va) max_va = top;
        }
    }

    uint64_t dso_base = next_dso_base;
    next_dso_base += (max_va + 0xFFF) & ~0xFFFULL;
    next_dso_base += 0x100000; /* 1 MiB gap between DSOs */

    /* Map PT_LOAD segments via file-backed mmap */
    for (uint64_t i = 0; i < ehdr.e_phnum; i++) {
        if (phdrs[i].p_type != PT_LOAD) continue;

        uint64_t vstart = phdrs[i].p_vaddr;
        uint64_t vpage  = vstart & ~0xFFFULL;
        uint64_t off    = phdrs[i].p_offset & ~0xFFFULL;
        uint64_t f_end  = vstart + phdrs[i].p_filesz;
        uint64_t f_len  = (f_end - vpage + 0xFFF) & ~0xFFFULL;

        int prot = 0;
        if (phdrs[i].p_flags & 1) prot |= PROT_EXEC;
        if (phdrs[i].p_flags & 2) prot |= PROT_WRITE;
        if (phdrs[i].p_flags & 4) prot |= PROT_READ;

        if (f_len > 0) {
            long mr = sys_mmap(dso_base + vpage, f_len, prot, MAP_PRIVATE | MAP_FIXED, fd, off);
            if (mr < 0) fail("mmap PT_LOAD failed");
        }

        /* Handle BSS / trailing zero memory */
        if (phdrs[i].p_memsz > phdrs[i].p_filesz) {
            uint64_t bss_start = dso_base + vstart + phdrs[i].p_filesz;
            uint64_t bss_end   = dso_base + vstart + phdrs[i].p_memsz;
            uint64_t p_end     = (bss_start + 0xFFF) & ~0xFFFULL;

            /* Zero remainder of the last file page */
            if (bss_start < p_end) {
                uint8_t *zp = (uint8_t *)bss_start;
                while ((uint64_t)zp < p_end && (uint64_t)zp < bss_end) {
                    *zp++ = 0;
                }
            }

            /* Map anonymous pages for the rest of BSS if needed */
            if (bss_end > p_end) {
                uint64_t anon_len = (bss_end - p_end + 0xFFF) & ~0xFFFULL;
                long mr = sys_mmap(p_end, anon_len, prot,
                                   MAP_PRIVATE | MAP_FIXED | MAP_ANON, -1, 0);
                if (mr < 0) fail("mmap BSS failed");
            }
        }
    }

    sys_close(fd);

    /* Locate PT_DYNAMIC in DSO */
    const Elf64_Dyn *dso_dyn = 0;
    for (uint64_t i = 0; i < ehdr.e_phnum; i++) {
        if (phdrs[i].p_type == PT_DYNAMIC) {
            dso_dyn = (const Elf64_Dyn *)(dso_base + phdrs[i].p_vaddr);
            break;
        }
    }

    if (!dso_dyn) fail("DSO has no dynamic section");

    const Elf64_Rela *dso_rela = 0, *dso_jmprel = 0;
    uint64_t dso_relasz = 0, dso_relaent = 0, dso_pltrelsz = 0;
    const Elf64_Sym *dso_symtab = 0;
    const char *dso_strtab = 0;
    uint32_t dso_symcount = 0;

    for (const Elf64_Dyn *d = dso_dyn; d->d_tag != DT_NULL; d++) {
        switch (d->d_tag) {
        case DT_RELA:     dso_rela    = (const Elf64_Rela *)(dso_base + d->d_val); break;
        case DT_RELASZ:   dso_relasz  = d->d_val;                                  break;
        case DT_RELAENT:  dso_relaent = d->d_val;                                  break;
        case DT_JMPREL:   dso_jmprel  = (const Elf64_Rela *)(dso_base + d->d_val); break;
        case DT_PLTRELSZ: dso_pltrelsz= d->d_val;                                  break;
        case DT_SYMTAB:   dso_symtab  = (const Elf64_Sym *)(dso_base + d->d_val);  break;
        case DT_STRTAB:   dso_strtab  = (const char *)(dso_base + d->d_val);       break;
        case DT_HASH: {
            const uint32_t *h = (const uint32_t *)(dso_base + d->d_val);
            dso_symcount = h[1]; /* nchain = number of symbols in SysV hash table */
            break;
        }
        default: break;
        }
    }

    dso_t *dso = &g_dsos[g_num_dsos++];
    int name_i = 0;
    while (soname[name_i] && name_i < 63) {
        dso->name[name_i] = soname[name_i];
        name_i++;
    }
    dso->name[name_i] = '\0';
    dso->base = dso_base;
    dso->symtab = dso_symtab;
    dso->strtab = dso_strtab;
    dso->symcount = dso_symcount;

    /* Relocate DSO internally */
    unsigned dso_counts[4] = {0, 0, 0, 0};
    apply_rela(dso_rela, dso_relasz, dso_relaent, dso_symtab, dso_strtab, dso_base, dso_counts);
    apply_rela(dso_jmprel, dso_pltrelsz, dso_relaent, dso_symtab, dso_strtab, dso_base, dso_counts);

    return dso;
}

static void apply_rela(const Elf64_Rela *rela, uint64_t bytes, uint64_t ent,
                       const Elf64_Sym *symtab, const char *strtab,
                       uint64_t base, unsigned *counts) {
    if (!rela || !bytes) return;
    if (ent == 0) ent = sizeof(Elf64_Rela);

    for (uint64_t off = 0; off + ent <= bytes; off += ent) {
        const Elf64_Rela *r = (const Elf64_Rela *)((const uint8_t *)rela + off);
        uint64_t *target = (uint64_t *)(base + r->r_offset);
        uint32_t type = ELF64_R_TYPE(r->r_info);
        uint32_t sym  = ELF64_R_SYM(r->r_info);

        switch (type) {
        case R_X86_64_RELATIVE:      /* B + A — no symbol involved */
            *target = base + (uint64_t)r->r_addend;
            counts[0]++;
            break;

        case R_X86_64_GLOB_DAT:      /* S — a GOT slot for a data symbol */
            if (!symtab || !strtab) fail("GLOB_DAT without a symbol table");
            *target = resolve(symtab, strtab, sym, base);
            counts[1]++;
            break;

        case R_X86_64_JUMP_SLOT:     /* S — a PLT slot, bound eagerly */
            if (!symtab || !strtab) fail("JUMP_SLOT without a symbol table");
            *target = resolve(symtab, strtab, sym, base);
            counts[2]++;
            break;

        case R_X86_64_64:            /* S + A */
            if (!symtab || !strtab) fail("R_X86_64_64 without a symbol table");
            *target = resolve(symtab, strtab, sym, base) + (uint64_t)r->r_addend;
            counts[3]++;
            break;

        default:
            /* Refuse rather than skip: an unapplied relocation leaves a
             * dangling slot the program would call into. */
            fail("unsupported relocation type");
        }
    }
}

/* ── rtld_main ───────────────────────────────────────────────────────────
 * Returns the address the stub should jump to.  `frame` is the untouched
 * initial RSP, so argc lives at frame[0]. */
uint64_t rtld_main(const uint64_t *frame) {
    const uint64_t *auxv = auxv_of(frame);
    if (!auxv) fail("malformed initial stack (no auxv)");

    int have_phdr, have_phnum, have_entry, have_base;
    uint64_t phdr_va = auxv_get(auxv, AT_PHDR,  &have_phdr);
    uint64_t phnum   = auxv_get(auxv, AT_PHNUM, &have_phnum);
    uint64_t entry   = auxv_get(auxv, AT_ENTRY, &have_entry);
    uint64_t base    = auxv_get(auxv, AT_BASE,  &have_base);

    if (!have_phdr || !have_phnum) fail("auxv lacks AT_PHDR/AT_PHNUM");
    if (!have_entry || !entry)     fail("auxv lacks AT_ENTRY");
    if (!have_base)                fail("auxv lacks AT_BASE");

    /* ── find PT_DYNAMIC ─────────────────────────────────────────────
     * The phdr table is already at its runtime address (the kernel biased
     * AT_PHDR), but p_vaddr inside each entry is still unbiased. */
    const Elf64_Phdr *ph = (const Elf64_Phdr *)phdr_va;
    const Elf64_Dyn  *dyn = 0;
    for (uint64_t i = 0; i < phnum; i++)
        if (ph[i].p_type == PT_DYNAMIC) {
            dyn = (const Elf64_Dyn *)(base + ph[i].p_vaddr);
            break;
        }

    if (!dyn) {
        /* A static image needs no relocation.  This is not an error: the
         * kernel runs the interp for anything that names one, and a
         * statically-linked program that names an interp is simply already
         * complete. */
        say("[rtld] static image, nothing to relocate\n");
        return entry;
    }

    /* ── walk DT_* ───────────────────────────────────────────────────── */
    const Elf64_Rela *rela = 0, *jmprel = 0;
    uint64_t relasz = 0, relaent = 0, pltrelsz = 0;
    const Elf64_Sym *symtab = 0;
    const char *strtab = 0;
    unsigned needed = 0;

    for (const Elf64_Dyn *d = dyn; d->d_tag != DT_NULL; d++) {
        switch (d->d_tag) {
        /* DT_* pointers are unbiased link-time addresses in a PIE, so each
         * needs the load base added — the same bias the relocations use. */
        case DT_RELA:     rela   = (const Elf64_Rela *)(base + d->d_val); break;
        case DT_RELASZ:   relasz = d->d_val;                              break;
        case DT_RELAENT:  relaent = d->d_val;                             break;
        case DT_JMPREL:   jmprel = (const Elf64_Rela *)(base + d->d_val); break;
        case DT_PLTRELSZ: pltrelsz = d->d_val;                            break;
        case DT_SYMTAB:   symtab = (const Elf64_Sym *)(base + d->d_val);  break;
        case DT_STRTAB:   strtab = (const char *)(base + d->d_val);       break;
        case DT_NEEDED:   needed++;                                       break;
        default: break;   /* hash tables, PLTGOT, SONAME: not needed here */
        }
    }

    /* ── load DT_NEEDED DSOs first ─────────────────────────────────── */
    for (const Elf64_Dyn *d = dyn; d->d_tag != DT_NULL; d++) {
        if (d->d_tag == DT_NEEDED && strtab) {
            const char *soname = strtab + d->d_val;
            load_dso(soname);
        }
    }

    /* counts: RELATIVE, GLOB_DAT, JUMP_SLOT, 64 */
    unsigned counts[4] = {0, 0, 0, 0};
    apply_rela(rela,   relasz,   relaent, symtab, strtab, base, counts);
    apply_rela(jmprel, pltrelsz, relaent, symtab, strtab, base, counts);

    /* One line, one write: other processes share COM1, and a torn marker
     * makes the boot regression nondeterministic (the Phase 13 lesson). */
    char buf[96];
    unsigned n = 0;
    const char *lead = "[rtld] relocated: ";
    for (const char *q = lead; *q; q++) buf[n++] = *q;
    for (int k = 0; k < 4; k++) {
        unsigned v = counts[k];
        char tmp[12]; int t = 0;
        do { tmp[t++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (t) buf[n++] = tmp[--t];
        buf[n++] = (k == 3) ? '\n' : '/';
    }
    sys_write(1, buf, n);

    return entry;
}
