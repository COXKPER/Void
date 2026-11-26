/* VoidOS — global kernel boot context
 * Populated once by boot_init() from Limine responses; read-only thereafter.
 * Every subsystem reads from this instead of querying Limine structs directly,
 * so the Limine header is an implementation detail confined to boot.c.
 */
#ifndef VOID_BOOT_H
#define VOID_BOOT_H 1

#include <void/types.h>

/* ── framebuffer info ─────────────────────────────────────────────────── */
typedef struct {
    void    *base;          /* virtual address of pixel buffer   */
    uint64_t width;
    uint64_t height;
    uint64_t pitch;         /* bytes per scanline                */
    uint16_t bpp;           /* bits per pixel                    */
    uint8_t memory_model;
    uint8_t red_mask_size;
    uint8_t red_mask_shift;
    uint8_t green_mask_size;
    uint8_t green_mask_shift;
    uint8_t blue_mask_size;
    uint8_t blue_mask_shift;
} boot_fb_t;

/* ── memory map entry (normalised from Limine) ────────────────────────── */
typedef enum {
    BOOT_MEM_USABLE,
    BOOT_MEM_RESERVED,
    BOOT_MEM_ACPI_RECLAIMABLE,
    BOOT_MEM_ACPI_NVS,
    BOOT_MEM_BAD,
    BOOT_MEM_BOOTLOADER_RECLAIMABLE,
    BOOT_MEM_KERNEL_AND_MODULES,
} boot_mem_type_t;

typedef struct {
    uint64_t        base;
    uint64_t        length;
    boot_mem_type_t type;
} boot_mmap_entry_t;

/* ── module info ──────────────────────────────────────────────────────── */
typedef struct {
    void    *base;          /* virtual address of module data    */
    uint64_t length;
    const char *cmdline;    /* module command line               */
} boot_module_t;

/* Limine MP info, as far as the kernel needs it.  The BSP starts an AP by
 * writing its entry point into goto_address; Limine zero-initialises it and
 * the AP spins until it becomes non-zero. */
typedef struct {
    uint32_t processor_id;
    uint32_t lapic_id;
    uint64_t reserved;
    void (*volatile goto_address)(void *info);
    uint64_t extra_argument;
} boot_mp_info_t;

typedef struct {
    uint32_t processor_id;
    uint32_t lapic_id;
    boot_mp_info_t *info;
} boot_cpu_t;

/* ── aggregate boot context ───────────────────────────────────────────── */
typedef struct {
    /* HHDM offset: virt = phys + hhdm_offset */
    uint64_t hhdm_offset;

    /* framebuffer (may be NULL if unavailable) */
    boot_fb_t *fb;

    /* physical memory map */
    boot_mmap_entry_t *mmap;
    uint64_t           mmap_count;

    /* boot modules; the first module tagged type=initrd is the initrd archive */
    boot_module_t *modules;
    uint64_t       module_count;

    /* ACPI RSDP physical address, or 0 if the platform is not ACPI-compliant
     * (Limine fills this from the RSDP tag — no physical EBDA scan). */
    uint64_t acpi_rsdp;

    /* Kernel command line provided by Limine (empty when unavailable). */
    const char *cmdline;

    boot_cpu_t *cpus;
    uint64_t cpu_count;
    uint32_t bsp_lapic_id;
    uint32_t mp_flags;

    /* total usable physical memory (bytes, rounded to page boundary) */
    uint64_t total_usable_memory;
} boot_info_t;

/* User ABI for SYS_mem_info. All byte counts describe page-aligned ranges. */
typedef struct {
    uint64_t usable_bytes;
    uint64_t free_bytes;
    uint64_t managed_bytes;
} void_mem_info_t;

/* User ABI for SYS_fs_info. */
typedef struct {
    uint64_t initrd_archive_bytes;
    uint64_t vfs_file_bytes;
    uint32_t flags; /* bit 0: voidfs mounted, bit 1: initrd mounted */
    uint32_t reserved;
} void_fs_info_t;

/* ── global singleton ─────────────────────────────────────────────────── */
extern boot_info_t g_boot;

/* ── initializer (called once from kernel_main before anything else) ──── */
void boot_init(void);

#endif /* VOID_BOOT_H */
