/* VoidOS — ELF64 user executable loader
 *
 * Loads ELF64 executables into a process address space.
 * Validates strictly; rejects malformed binaries cleanly.
 * Designed for integration with process/scheduler/syscall infrastructure.
 * Future execve() will reuse this layer without redesign.
 */
#ifndef VOID_ELF_H
#define VOID_ELF_H 1

#include <void/types.h>
#include <stdint.h>

/* ── ELF64 type definitions ──────────────────────────────────────────────
 * From System V AMD64 ABI / ELF64 specification. */

typedef struct {
    uint8_t  e_ident[16];      /* EI_MAG0..3: 0x7F,'E','L','F'; then class/endian/version/osabi/... */
    uint16_t e_type;           /* ET_EXEC (2) for executable */
    uint16_t e_machine;        /* EM_X86_64 (62) */
    uint32_t e_version;        /* should be 1 */
    uint64_t e_entry;          /* entry point address */
    uint64_t e_phoff;          /* program header table offset in file */
    uint64_t e_shoff;          /* section header table offset (ignored by loader) */
    uint32_t e_flags;          /* flags (x86_64 defines none) */
    uint16_t e_ehsize;         /* size of ELF header */
    uint16_t e_phentsize;      /* size of program header entry */
    uint16_t e_phnum;          /* number of program header entries */
    uint16_t e_shentsize;      /* size of section header entry (ignored) */
    uint16_t e_shnum;          /* number of section header entries (ignored) */
    uint16_t e_shstrndx;       /* section header string table index (ignored) */
} PACKED Elf64_Ehdr;

typedef struct {
    uint32_t p_type;           /* PT_LOAD (1), PT_DYNAMIC (2), PT_NOTE (4), etc. */
    uint32_t p_flags;          /* PF_X (1), PF_W (2), PF_R (4) */
    uint64_t p_offset;         /* offset in file */
    uint64_t p_vaddr;          /* virtual address */
    uint64_t p_paddr;          /* physical address (ignored in user ELF) */
    uint64_t p_filesz;         /* size in file (may be < p_memsz for BSS) */
    uint64_t p_memsz;          /* size in memory (includes BSS) */
    uint64_t p_align;          /* alignment (2^n) */
} PACKED Elf64_Phdr;

/* ── ELF magic / constants ────────────────────────────────────────────── */
#define EI_MAG0         0       /* e_ident[0] */
#define EI_MAG1         1       /* e_ident[1] */
#define EI_MAG2         2       /* e_ident[2] */
#define EI_MAG3         3       /* e_ident[3] */
#define EI_CLASS        4       /* e_ident[4]: ELFCLASS64 = 2 */
#define EI_DATA         5       /* e_ident[5]: ELFDATA2LSB = 1 (little-endian) */
#define EI_VERSION      6       /* e_ident[6]: EV_CURRENT = 1 */
#define EI_OSABI        7       /* e_ident[7]: ELFOSABI_SYSV = 0 */

#define ELFMAG0         0x7F
#define ELFMAG1         'E'
#define ELFMAG2         'L'
#define ELFMAG3         'F'

#define ELFCLASS64      2
#define ELFDATA2LSB     1       /* little-endian */
#define EV_CURRENT      1

#define ET_EXEC         2       /* executable */
#define ET_DYN          3       /* shared object / position-independent */
#define EM_X86_64       62      /* x86-64 */

#define PT_LOAD         1       /* loadable segment */
#define PT_DYNAMIC      2       /* dynamic linking info */
#define PT_INTERP       3       /* interpreter path (ld.so) */

#define PF_X            (1U << 0)       /* executable */
#define PF_W            (1U << 1)       /* writable */
#define PF_R            (1U << 2)       /* readable */

/* ── loader return codes ─────────────────────────────────────────────────
 * Mapped to -errno for syscalls, or standalone for kernel use. */
typedef enum {
    ELF_OK           =  0,
    ELF_ERR_NOMEM    = -12,    /* ENOMEM */
    ELF_ERR_FAULT    = -14,    /* EFAULT: malformed/bad pointer */
    ELF_ERR_NOEXEC   = -8,     /* ENOEXEC: not a valid ELF executable */
    ELF_ERR_INVAL    = -22,    /* EINVAL: invalid argument */
} elf_status_t;

/* Deterministic (non-ASLR) load base for ET_DYN images.  1 GiB — above every
 * existing test executable (0x400000), far below the stack (0x700000000000),
 * so no collision.  A fixed base is chosen because Void has no ASLR; the base
 * is the same on every boot by design. */
#define ELF_DYN_BASE   0x0000000040000000ULL

/* Refuse absurd program-header counts before iterating.  A real executable
 * has a handful; a large count is either corruption or an attempt to make
 * the kernel spin. */
#define ELF_MAX_PHNUM   64

/* ── captured argv ───────────────────────────────────────────────────────
 * execve must read argv out of the *calling* address space, because the
 * loader builds the initial stack for a brand-new one.  Capturing into a
 * kernel-side record first is what makes that ordering safe: the vectors are
 * bounded copies, taken while the old page tables are still live. */
#define ELF_ARGV_MAX      32
#define ELF_ARGV_STR_MAX  128
#define ELF_ARGV_MAX_LEN  1024     /* total bytes of all strings + NULs */
#define ELF_ENVP_MAX      ELF_ARGV_MAX     /* same ceiling for envp entries */

typedef struct {
    uint32_t count;                         /* entries in str[]            */
    uint64_t bytes;                         /* total strlen+1             */
    char     str[ELF_ARGV_MAX][ELF_ARGV_STR_MAX];
} elf_argv_t;

/* envp uses the identical bounded shape: execve's argv and envp are both
 * "array of char*, NULL-terminated", so one capture routine serves both. */
typedef elf_argv_t elf_envp_t;

/* Copy the user argv vector `uargv` (an array of char* terminated by NULL,
 * as execve receives it) out of `from`'s address space into `av`.  Every
 * pointer and byte is validated; a bad pointer yields an empty capture
 * (av->count == 0), which the loader turns into the single-"program" default
 * rather than an -EFAULT — execve historically tolerates a missing argv. */
struct process;
void elf_argv_capture(struct process *from, uint64_t uargv, elf_argv_t *av);
/* Same for envp (execve's third argument).  An unreadable or empty vector
 * yields count 0, which the loader turns into an empty environment — the
 * historical behaviour when a caller passes envp == NULL. */
void elf_envp_capture(struct process *from, uint64_t uenvp, elf_envp_t *ep);

/* ── loader context ──────────────────────────────────────────────────────
 * Filled in by elf_validate() and consumed by elf_load_into_process().
 * `image` points at a kernel-owned buffer: the loader never dereferences
 * user memory, so a malformed header can only ever walk off inside this
 * bounded range, which every access is checked against. */
typedef struct {
    const uint8_t    *image;        /* kernel-resident ELF image           */
    uint64_t          image_size;   /* its length in bytes                 */
    const Elf64_Ehdr *ehdr;         /* == image, once validated            */
    uint64_t          entry;        /* validated e_entry (pre-bias)        */
    uint64_t          base;         /* load base: 0 for ET_EXEC, ELF_DYN_BASE
                                     * for ET_DYN (deterministic, non-ASLR) */
    /* PT_INTERP, when present (ET_DYN): byte range of the interpreter path
     * inside `image`, and its NUL-terminated copy.  Only ever set when the
     * kernel should hand control to a userland dynamic linker. */
    bool              has_interp;
    uint64_t          interp_off;   /* offset of interp string in image   */
    uint64_t          interp_len;   /* its byte length incl. NUL          */
    char              interp[64];   /* NUL-terminated path (validated)    */
    uint64_t          phdr;         /* PT_PHDR-ish: p_vaddr of phdr table
                                     * (pre-bias), for the auxv AT_PHDR     */
} elf_loader_t;

/* ── public API ──────────────────────────────────────────────────────── */

/* Enable EFER.NXE if the CPU supports it, so PTE bit 63 means
 * "no-execute" rather than "reserved bit set" (which would fault).
 * Call once during boot, before any ELF is loaded. */
void elf_init(void);

/* True when elf_init() found working NX support. */
bool elf_nx_enabled(void);

/* Validate an ELF64 executable held in a kernel buffer.  Checks identity,
 * header self-consistency, program-header table bounds, and every PT_LOAD
 * segment's file range, virtual range, alignment and target half.  Does not
 * touch the process.  On ELF_OK, `ctx` is ready for elf_load_into_process().
 * Any malformed input returns an error; none can fault the kernel. */
elf_status_t elf_validate(const void *image, uint64_t size, elf_loader_t *ctx);

/* Load a validated image into `p`'s address space: maps and populates every
 * PT_LOAD segment, zeroes BSS, applies per-page permissions, and maps an
 * initial user stack.  Writes the entry RIP and initial RSP through the out
 * params.  On failure the address space may be partly populated — the
 * caller owns cleanup (process_destroy tears down everything recorded).
 *
 * Shaped so a future execve() can call it against a fresh address space
 * without changing this interface.  `uargv` is the user-space argv vector
 * execve received (Linux arg order), or 0 for the single-"program" default. */
struct process;
elf_status_t elf_load_into_process(const elf_loader_t *ctx, struct process *p,
                                   const elf_argv_t *argv, const elf_envp_t *envp,
                                   uint64_t *out_entry, uint64_t *out_rsp);

/* Highest byte offset (vaddr + memsz) over the image's PT_LOAD segments,
 * not page-aligned.  Callers use this to place the initial heap break just
 * past the image.  Valid at any time after elf_validate() on the same ctx. */
uint64_t elf_load_end(const elf_loader_t *ctx);

/* When `ctx` carried a PT_INTERP, load the named dynamic linker into `p`'s
 * address space (its segments only — the main image's stack and auxv are
 * already in place) and return its entry point.  The interpreter relocates
 * the main binary in place and then jumps to its own AT_ENTRY.  Returns
 * ELF_ERR_INVAL when there is no interp; the resolution/validation errors
 * are elf_status_t shaped. */
struct process;
elf_status_t elf_load_interp(const elf_loader_t *ctx, struct process *p,
                             uint64_t *out_interp_entry);

/* Only the static dynamic linker remains kernel-embedded. Executable images
 * are loaded through the VFS from /boot or another mounted path. */
extern const uint8_t elf_ld_void_so_start[], elf_ld_void_so_end[];

#endif /* VOID_ELF_H */
