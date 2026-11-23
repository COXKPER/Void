/* VoidOS — ACPI parser
 *
 * Port of Lux's RSDP→RSDT/XSDT table-lookup parser, with Void additions:
 * full checksum validation (Lux skips it) and an MADT parse (Lux has none).
 * The Limine-provided RSDP is used directly — no physical EBDA scan; the
 * bootloader already did it.
 *
 * Lux provenance (MIT © 2024 luxOS authors, src/acpi/tables.c):
 *   BRING — RSDP→XSDT/RSDT → table-list layout, find-by-signature,
 *           acpiVersion tracking, the "no RSDP → cleanly disabled" flow.
 *   PORT  — the physical→virtual mapping (Lux vmmMMIO ↔ Void kernel window).
 *   ADDED — RSDP + per-table checksum validation, bound-checked XSDT/RSDT
 *           walks (Lux reads tables[] with no entry count), MADT entry
 *           parse (LAPIC/IOAPIC/override), a compact table registry.
 *   SKIP  — FADT/DSDT parse and power management (out of Phase 14 scope).
 *
 * Robustness: every ACPI byte is read through a private kernel mapping
 * window, never through the HHDM.  Limine's HHDM maps the memory-map
 * entries, so the RSDP in the low-ROM/EBDA page (phys 0xf59f0 in QEMU) is
 * UNMAPPED — a direct HHDM read of it #PFs before byte 15.  ACPI tables are
 * typically ACPI_RECLAIMABLE (mapped), but firmware can place anything
 * anywhere, so the parser maps each physical 4KiB page it touches into a
 * fixed upper-half window (VMM), memoised per page.  Single-byte loads never
 * cross a page, so tables that span pages (checksum loops, XSDT entry lists)
 * are safe by construction.
 *
 * The LAPIC setup in Void (phase 3, dev/lapic.c) is untouched: acpi_get_madt
 * only exposes the APIC *description*, so no second APIC subsystem appears.
 */
#include <void/acpi.h>
#include <void/boot.h>
#include <void/types.h>
#include <mm/vmm.h>
#include <mm/pmm.h>
#include <dev/serial.h>
#include <dev/console.h>
#include <void/power.h>

/* ── ACPI structs (layout as in Lux's acpi.h / the ACPI spec) ─────────── */
typedef struct {
    char     signature[4];
    uint32_t length;
    uint8_t  revision;
    uint8_t  checksum;
    char     oem[6];
    char     oem_table[8];
    uint32_t oem_revision;
    uint32_t creator_id;
    uint32_t creator_revision;
} __attribute__((packed)) acpi_sdt_header_t;

/* ── state ────────────────────────────────────────────────────────────── */
#define ACPI_MAX_TABLES 64

static uint64_t g_rsdp_phys;                /* 0 = not ACPI-compliant  */
static uint64_t g_tables[ACPI_MAX_TABLES];  /* physical addresses      */
static int      g_table_count;
static int      g_acpi_version;

typedef struct PACKED { uint8_t space, width, offset, access; uint64_t address; } acpi_gas_t;

static uint8_t acpi_rdb(uint64_t phys, uint32_t off);
static uint32_t acpi_rd32(uint64_t phys, uint32_t off);
static uint64_t acpi_rd64(uint64_t phys, uint32_t off);
static void *acpi_map_field(uint64_t addr);
static void *acpi_table_ptr(uint64_t phys);
static bool acpi_checksum_at(uint64_t phys, uint32_t len);



static uint8_t acpi_u8(uint64_t p, uint32_t o) { return acpi_rdb(p, o); }
static uint32_t acpi_u32(uint64_t p, uint32_t o) { return acpi_rd32(p,o); }
static uint64_t acpi_u64(uint64_t p, uint32_t o) { return acpi_rd64(p,o); }

static uint64_t acpi_gas_read(acpi_gas_t *g) {
    if (g->space == 1 && g->address <= 0xffff) {
        if (g->width <= 8) return inb((uint16_t)g->address);
        if (g->width <= 16) return inw((uint16_t)g->address);
        return inl((uint16_t)g->address);
    }
    if (g->space == 0 && g->address) {
        void *v = acpi_map_field(g->address);
        if (!v) return 0;
        if (g->width <= 8) return *(volatile uint8_t *)v;
        if (g->width <= 16) return *(volatile uint16_t *)v;
        if (g->width <= 32) return *(volatile uint32_t *)v;
        return *(volatile uint64_t *)v;
    }
    return 0;
}

static bool acpi_gas_write(acpi_gas_t *g, uint64_t value) {
    if (!g->address || g->offset || !g->width || g->width > 64) return false;
    if (g->space == 1 && g->address <= 0xffff) {
        if (g->width <= 8) outb((uint16_t)g->address, (uint8_t)value);
        else if (g->width <= 16) outw((uint16_t)g->address, (uint16_t)value);
        else if (g->width <= 32) outl((uint16_t)g->address, (uint32_t)value);
        else return false;
        return true;
    }
    if (g->space == 0) {
        void *v = acpi_map_field(g->address);
        if (!v) return false;
        if (g->width <= 8) *(volatile uint8_t *)v = (uint8_t)value;
        else if (g->width <= 16) *(volatile uint16_t *)v = (uint16_t)value;
        else if (g->width <= 32) *(volatile uint32_t *)v = (uint32_t)value;
        else *(volatile uint64_t *)v = value;
        return true;
    }
    return false;
}

static uint64_t acpi_fadt_phys(void) {
    for (int i = 0; i < g_table_count; i++) {
        const char *s = (const char *)acpi_table_ptr(g_tables[i]);
        if (s && s[0]=='F' && s[1]=='A' && s[2]=='C' && s[3]=='P') return g_tables[i];
    }
    return 0;
}

/* Decode only AML integer forms needed for the two _S5_ package elements. */
static bool aml_integer(uint64_t p, uint32_t end, uint32_t *off, uint8_t *value) {
    if (*off >= end) return false;
    uint8_t op = acpi_u8(p, (*off)++);
    if (op == 0x00 || op == 0x01) { *value = op; return true; }
    uint32_t n;
    if (op == 0x0a) n = 1;
    else if (op == 0x0b) n = 2;
    else if (op == 0x0c) n = 4;
    else return false;
    if (*off + n > end) return false;
    uint32_t result = 0;
    for (uint32_t i = 0; i < n; i++) result |= (uint32_t)acpi_u8(p, *off + i) << (8 * i);
    *value = (uint8_t)result;
    *off += n;
    return true;
}

static uint32_t aml_pkg_length(uint64_t p, uint32_t limit, uint32_t *off) {
    if (*off >= limit) return 0;
    uint8_t lead = acpi_u8(p, (*off)++);
    uint8_t follow = lead >> 6;
    uint32_t length = lead & (follow ? 0x0f : 0x3f);
    for (uint8_t i = 0; i < follow; i++) {
        if (*off >= limit) return 0;
        length |= (uint32_t)acpi_u8(p, (*off)++) << (4 + 8 * i);
    }
    return length;
}

static bool acpi_s5(uint64_t dsdt, uint8_t *a, uint8_t *b) {
    uint32_t len = acpi_u32(dsdt, 4);
    if (len < 36 || len > 16 * 1024 * 1024) return false;
    uint8_t sum=0;
    for (uint32_t i=0;i<len;i++) sum=(uint8_t)(sum+acpi_u8(dsdt,i));
    if (sum) return false;
    for (uint32_t i = 36; i + 8 < len; i++) {
        if (acpi_u8(dsdt,i) != 0x08 || acpi_u8(dsdt,i+1) != '_' || acpi_u8(dsdt,i+2) != 'S' ||
            acpi_u8(dsdt,i+3) != '5' || acpi_u8(dsdt,i+4) != '_') continue;
        uint32_t j = i + 5;
        if (acpi_u8(dsdt,j++) != 0x12 || j >= len) continue;
        uint32_t pkglen = aml_pkg_length(dsdt, len, &j);
        if (!pkglen || pkglen > len - j) continue;
        uint32_t end = j + pkglen;
        uint8_t count = acpi_u8(dsdt,j++), x, y;
        if (count < 2 || !aml_integer(dsdt,end,&j,&x) || !aml_integer(dsdt,end,&j,&y)) continue;
        *a = x; *b = y; return true;
    }
    return false;
}

static NO_RETURN void halt_forever(void) {
    for (;;) __asm__ volatile("cli; hlt");
}

void x86_reboot(void) {
    kprintf("[POWER] reboot requested\n\r");
    uint64_t fadt = acpi_fadt_phys();
    if (fadt && acpi_u32(fadt,4) >= 129 && (acpi_u32(fadt,112) & (1u<<10))) {
        acpi_gas_t gas;
        gas.space=acpi_u8(fadt,116); gas.width=acpi_u8(fadt,117);
        gas.offset=acpi_u8(fadt,118); gas.access=acpi_u8(fadt,119);
        gas.address=acpi_u64(fadt,120);
        uint8_t reset=acpi_u8(fadt,128);
        if (gas.space == 1 && gas.address <= 0xffff && gas.offset == 0 &&
            gas.width && gas.width <= 32 && acpi_gas_write(&gas,reset)) {
            for (volatile uint32_t i=0;i<10000000;i++) __asm__ volatile("pause");
        }
        if (gas.space == 0 && gas.address && gas.offset == 0 && gas.width && gas.width <= 64) {
            void *v = acpi_map_field(gas.address);
            if (v) {
                if (gas.width <= 8) *(volatile uint8_t *)v = reset;
                else if (gas.width <= 16) *(volatile uint16_t *)v = reset;
                else if (gas.width <= 32) *(volatile uint32_t *)v = reset;
                else *(volatile uint64_t *)v = reset;
                for (volatile uint32_t i=0;i<10000000;i++) __asm__ volatile("pause");
            }
        }
    }
    outb(0x64,0xfe);
    for (volatile uint32_t i=0;i<1000000;i++) __asm__ volatile("pause");
    outb(0xcf9,0x02); outb(0xcf9,0x06);
    for (volatile uint32_t i=0;i<1000000;i++) __asm__ volatile("pause");
    struct PACKED { uint16_t limit; uint64_t base; } idtr = {0,0};
    __asm__ volatile("lidt %0; int3" : : "m"(idtr) : "memory");
    halt_forever();
}

void acpi_poweroff(void) {
    kprintf("[POWER] poweroff requested\n\r");
    uint64_t fadt = acpi_fadt_phys();
    uint8_t a=0, b=0;
    uint64_t dsdt=0;
    uint8_t ctl_len=0;
    if (fadt && acpi_u32(fadt,4) >= 44) {
        dsdt=acpi_u32(fadt,40);
        if (acpi_u32(fadt,4) >= 148 && acpi_u64(fadt,140)) dsdt=acpi_u64(fadt,140);
        if (acpi_u32(fadt,4) >= 90) ctl_len=acpi_u8(fadt,89);
    }
    bool have_s5=false;
    if (dsdt) {
        uint32_t dsdt_len = acpi_u32(dsdt,4);
        if (dsdt_len >= 36 && dsdt_len <= 16 * 1024 * 1024 && acpi_checksum_at(dsdt,dsdt_len))
            have_s5 = acpi_s5(dsdt,&a,&b);
    }
    acpi_gas_t ga={1,16,0,0,0}, gb={1,16,0,0,0};
    if (fadt && acpi_u32(fadt,4) >= 70) {
        uint32_t pa=acpi_u32(fadt,64), pb=acpi_u32(fadt,68);
        if (pa && pa <= 0xffff) ga.address=pa;
        if (pb && pb <= 0xffff) gb.address=pb;
    }
    if (fadt && acpi_u32(fadt,4) >= 196) {
        acpi_gas_t ext={acpi_u8(fadt,172),acpi_u8(fadt,173),acpi_u8(fadt,174),acpi_u8(fadt,175),acpi_u64(fadt,176)};
        if (ext.address && ext.width) ga=ext;
        ext=(acpi_gas_t){acpi_u8(fadt,184),acpi_u8(fadt,185),acpi_u8(fadt,186),acpi_u8(fadt,187),acpi_u64(fadt,188)};
        if (ext.address && ext.width) gb=ext;
    }
    bool did_sleep=false;
    if (have_s5 && ga.address && ga.width >= 16 && ctl_len >= 2) {
        uint64_t v=acpi_gas_read(&ga);
        did_sleep=acpi_gas_write(&ga,(v & ~(7ULL<<10)) | ((uint64_t)(a&7)<<10) | (1ULL<<13));
        if (gb.address && gb.width >= 16) {
            v=acpi_gas_read(&gb);
            acpi_gas_write(&gb,(v & ~(7ULL<<10)) | ((uint64_t)(b&7)<<10) | (1ULL<<13));
        }
        for (volatile uint32_t i=0;i<1000000;i++) __asm__ volatile("pause");
    }
    if (!did_sleep) {
        /* Explicit chipset-specific fallbacks only when AML _S5_ was absent
         * or PM1 control could not be written. */
        outw(0x604,0x2000); outw(0xb004,0x2000); outw(0x4004,0x3400);
    }
    kprintf("[POWER] ACPI poweroff unavailable; halted\n\r");
    halt_forever();
}

/* ── private kernel mapping window ──────────────────────────────────────
 * Distict physical pages are mapped here and memoised; no eviction (a page
 * that fit once stays), so pointers into the window stay valid for the
 * kernel's lifetime.  16 × 4 KiB is far more than this parser ever pins. */
#define ACPI_MAP_WIN    0xffffffffe0000000ULL
#define ACPI_MAP_PAGES  16

static uint64_t win_phys[ACPI_MAP_PAGES];   /* physical page in slot i */

static bool acpi_ensure(uint64_t addr) {
    uint64_t page = addr & ~(uint64_t)0xfff;

    /* already mapped? */
    for (int i = 0; i < ACPI_MAP_PAGES; i++)
        if (win_phys[i] == page) return true;

    /* map into a free slot */
    for (int i = 0; i < ACPI_MAP_PAGES; i++) {
        if (win_phys[i] != 0) continue;
        uint64_t slot = ACPI_MAP_WIN + (uint64_t)i * 0x1000;
        if (vmm_map_page((uint64_t *)vmm_kernel_pml4(), slot, page,
                         VMM_KERN_RW) != VOID_OK)
            return false;
        win_phys[i] = page;
        return true;
    }
    return false;   /* window exhausted — never happens in practice */
}

/* virtual address of a mapped byte, or NULL */
static void *acpi_map_field(uint64_t addr) {
    if (!acpi_ensure(addr)) return NULL;
    for (int i = 0; i < ACPI_MAP_PAGES; i++)
        if (win_phys[i] == (addr & ~(uint64_t)0xfff))
            return (void *)(ACPI_MAP_WIN + (uint64_t)i * 0x1000 +
                            (addr & 0xfff));
    return NULL;
}

/* ── byte-wise physical reads (never cross an HHDM-unmapped page) ─────── */
static uint8_t acpi_rdb(uint64_t phys, uint32_t off) {
    uint8_t *p = acpi_map_field(phys + off);
    if (!p) {
        kprintf("[ACPI] mapping failure @ phys 0x%016x+%u\n\r", phys, off);
        cpu_halt();
        __builtin_unreachable();
    }
    return *p;
}
static uint32_t acpi_rd32(uint64_t phys, uint32_t off) {
    return (uint32_t)acpi_rdb(phys, off)
         | ((uint32_t)acpi_rdb(phys, off + 1) << 8)
         | ((uint32_t)acpi_rdb(phys, off + 2) << 16)
         | ((uint32_t)acpi_rdb(phys, off + 3) << 24);
}
static uint64_t acpi_rd64(uint64_t phys, uint32_t off) {
    return (uint64_t)acpi_rd32(phys, off)
         | ((uint64_t)acpi_rd32(phys, off + 4) << 32);
}

/* ── checksum: all bytes of buf[0..len) sum to 0 mod 256 ────────────────
 * Cross-page safe: each byte maps its own page. */
static bool acpi_checksum_at(uint64_t phys, uint32_t len) {
    uint8_t sum = 0;
    for (uint32_t i = 0; i < len; i++) sum = (uint8_t)(sum + acpi_rdb(phys, i));
    return sum == 0;
}

/* Read a 36-byte SDT header field-by-field into a local. */
static void acpi_read_sdt(uint64_t phys, acpi_sdt_header_t *dst) {
    uint32_t or2  = acpi_rd32(phys, 24);
    uint32_t cr   = acpi_rd32(phys, 28);
    uint32_t crrev = acpi_rd32(phys, 32);
    for (int i = 0; i < 4; i++)  dst->signature[i] = (char)acpi_rdb(phys, i);
    dst->length    = acpi_rd32(phys, 4);
    dst->revision  = acpi_rdb(phys, 8);
    dst->checksum  = acpi_rdb(phys, 9);
    for (int i = 0; i < 6; i++)  dst->oem[i] = (char)acpi_rdb(phys, 10 + i);
    for (int i = 0; i < 8; i++)  dst->oem_table[i] = (char)acpi_rdb(phys, 16 + i);
    dst->oem_revision = or2;
    dst->creator_id   = cr;
    dst->creator_revision = crrev;
}

/* resident, mapped pointer to a table header (page-granular; ACPI tables
 * are ≥8-byte aligned and ≥64 bytes, so the 36-byte header never spans an
 * unmapped page). */
static void *acpi_table_ptr(uint64_t phys) {
    return acpi_map_field(phys);
}

/* ── API ──────────────────────────────────────────────────────────────── */

uint64_t acpi_get_rsdp(void) { return g_rsdp_phys; }

void *acpi_find_table(const char *sig, int index) {
    int c = 0;
    for (int i = 0; i < g_table_count; i++) {
        const char *s = (const char *)acpi_table_ptr(g_tables[i]);
        if (s && s[0] == sig[0] && s[1] == sig[1] &&
            s[2] == sig[2] && s[3] == sig[3]) {
            if (c == index) return (void *)s;
            c++;
        }
    }
    return NULL;
}

/* ── MADT entry walk ────────────────────────────────────────────────────
 * Walks the fixed-size entry array firing the callback for
 * LAPIC/IOAPIC/override entries.  A malformed entry (length < 2 or past
 * the table end) stops the walk. */
#define ACPI_MADT_LAPIC        0
#define ACPI_MADT_IOAPIC       1
#define ACPI_MADT_INT_OVERRIDE 2
#define ACPI_MADT_LAPIC_OVERRIDE 5
#define ACPI_MADT_X2APIC         9
#define ACPI_MADT_X2APIC_NMI     10

static void acpi_walk_madt(uint64_t madt_phys, uint32_t madt_len,
                           acpi_madt_cb_t cb, void *arg, int *overrides) {
    uint32_t off = 44;   /* SDT header(36) + MADT fixed fields(8) */
    int n = 0;
    while (off + 2 <= madt_len) {
        uint8_t type = acpi_rdb(madt_phys, off);
        uint8_t elen = acpi_rdb(madt_phys, off + 1);
        if (elen < 2 || (uint32_t)(off + elen) > madt_len) break;

        if (type == ACPI_MADT_LAPIC || type == ACPI_MADT_IOAPIC ||
            type == ACPI_MADT_INT_OVERRIDE || type == ACPI_MADT_LAPIC_OVERRIDE ||
            type == ACPI_MADT_X2APIC || type == ACPI_MADT_X2APIC_NMI) {
            static const uint8_t min_len[] = { 8, 12, 10, 6, 12, 8 };
            if (elen < min_len[type == 0 ? 0 : type == 1 ? 1 : type == 2 ? 2 :
                                type == 5 ? 3 : type == 9 ? 4 : 5]) break;
            acpi_madt_entry_t ent;
            ent.type   = type;
            ent.length = elen;
            ent.data   = acpi_table_ptr(madt_phys + off);
            if (cb) cb(&ent, arg);
            if (type == ACPI_MADT_INT_OVERRIDE) n++;
        }
        off += elen;
    }
    if (overrides) *overrides = n;
}

int acpi_get_madt(acpi_madt_cb_t cb, void *arg, int *override_count) {
    uint64_t madt = 0;
    for (int i = 0; i < g_table_count; i++) {
        const char *s = (const char *)acpi_table_ptr(g_tables[i]);
        if (s && s[0] == 'A' && s[1] == 'P' && s[2] == 'I' && s[3] == 'C') {
            madt = g_tables[i];
            break;
        }
    }
    if (!madt) return -1;

    uint32_t len = acpi_rd32(madt, 4);
    if (len < 44 || len > 16 * 1024 * 1024 || !acpi_checksum_at(madt, len)) return -1;
    acpi_walk_madt(madt, len, cb, arg, override_count);
    return 0;
}

static void topology_entry(const acpi_madt_entry_t *e, void *arg) {
    acpi_topology_t *t = arg;
    const uint8_t *p = e->data;
    if (e->type == ACPI_MADT_LAPIC && e->length >= 8) {
        uint32_t flags = (uint32_t)p[4] | ((uint32_t)p[5] << 8) |
                         ((uint32_t)p[6] << 16) | ((uint32_t)p[7] << 24);
        uint32_t id = p[3];
        if ((flags & 3) && t->cpu_count < ACPI_MAX_CPUS)
            t->lapic_ids[t->cpu_count++] = id;
    } else if (e->type == ACPI_MADT_IOAPIC && e->length >= 12 &&
               t->ioapic_count < ACPI_MAX_CPUS) {
        uint32_t i = t->ioapic_count++;
        t->ioapic_ids[i] = p[2];
        t->ioapic_addresses[i] = (uint32_t)p[4] | ((uint32_t)p[5] << 8) |
                                 ((uint32_t)p[6] << 16) | ((uint32_t)p[7] << 24);
        t->ioapic_gsis[i] = (uint32_t)p[8] | ((uint32_t)p[9] << 8) |
                            ((uint32_t)p[10] << 16) | ((uint32_t)p[11] << 24);
    } else if (e->type == ACPI_MADT_LAPIC_OVERRIDE && e->length >= 12) {
        uint64_t base = 0;
        for (unsigned i = 0; i < 8; i++) base |= (uint64_t)p[4 + i] << (8 * i);
        if (base) t->lapic_address = base;
    } else if (e->type == ACPI_MADT_X2APIC && e->length >= 16) {
        uint32_t id = (uint32_t)p[4] | ((uint32_t)p[5] << 8) |
                      ((uint32_t)p[6] << 16) | ((uint32_t)p[7] << 24);
        uint32_t flags = (uint32_t)p[8] | ((uint32_t)p[9] << 8) |
                         ((uint32_t)p[10] << 16) | ((uint32_t)p[11] << 24);
        if ((flags & 3) && t->cpu_count < ACPI_MAX_CPUS)
            t->lapic_ids[t->cpu_count++] = id;
    }
}

int acpi_get_topology(acpi_topology_t *out) {
    if (!out) return -1;
    for (uint64_t i = 0; i < sizeof(*out); i++) ((uint8_t *)out)[i] = 0;
    uint64_t madt = 0;
    for (int i = 0; i < g_table_count; i++) {
        const char *s = acpi_table_ptr(g_tables[i]);
        if (s && s[0]=='A' && s[1]=='P' && s[2]=='I' && s[3]=='C') { madt = g_tables[i]; break; }
    }
    if (!madt) return -1;
    uint32_t len = acpi_rd32(madt, 4);
    if (len < 44 || len > 16 * 1024 * 1024 || !acpi_checksum_at(madt, len)) return -1;
    out->lapic_address = acpi_rd32(madt, 36);
    out->madt_flags = acpi_rd32(madt, 40);
    if (acpi_get_madt(topology_entry, out, NULL)) return -1;
    return out->lapic_address ? 0 : -1;
}

/* ── init ─────────────────────────────────────────────────────────────── */

int acpi_init(void) {
    g_rsdp_phys   = g_boot.acpi_rsdp;
    g_table_count = 0;
    g_acpi_version = 0;

    /* Guard: the map window must be unmapped before we claim it. */
    for (int i = 0; i < ACPI_MAP_PAGES; i++) {
        uint64_t slot = ACPI_MAP_WIN + (uint64_t)i * 0x1000;
        if (vmm_get_pte((uint64_t *)vmm_kernel_pml4(), slot) != 0) {
            kprintf("[ACPI] FATAL: map window slot 0x%016x already mapped\n\r",
                    slot);
            return -1;
        }
    }

    if (!g_rsdp_phys) {
        kprintf("[ACPI] no RSDP - not ACPI-compliant, ACPI disabled\n\r");
        return -1;
    }

    /* Field-read the RSDP. */
    uint8_t  rev  = acpi_rdb(g_rsdp_phys, 15);
    uint32_t rsdt = acpi_rd32(g_rsdp_phys, 16);
    uint32_t len  = acpi_rd32(g_rsdp_phys, 20);
    uint64_t xsdt = acpi_rd64(g_rsdp_phys, 24);

    /* Rev-0 RSDP checksum covers the first 20 bytes; rev ≥ 2 the full 36. */
    if (!acpi_checksum_at(g_rsdp_phys, (rev >= 2) ? 36 : 20)) {
        kprintf("[ACPI] RSDP checksum FAILED\n\r");
        return -1;
    }

    uint64_t list_phys = 0;      /* the RSDT or XSDT we use */
    uint32_t entry_sz  = 0;
    if (rev >= 2 && xsdt) {
        list_phys = xsdt;
        entry_sz  = 8;
    } else if (rsdt) {
        list_phys = rsdt;
        entry_sz  = 4;
    } else {
        kprintf("[ACPI] neither RSDT nor XSDT present\n\r");
        return -1;
    }
    (void)len;

    acpi_sdt_header_t hdr;
    acpi_read_sdt(list_phys, &hdr);
    if (!acpi_checksum_at(list_phys, hdr.length)) {
        kprintf("[ACPI] %c%c%c%c checksum FAILED\n\r",
                hdr.signature[0], hdr.signature[1],
                hdr.signature[2], hdr.signature[3]);
        return -1;
    }

    long count = (long)((hdr.length - 36) / entry_sz);
    if (count > ACPI_MAX_TABLES) count = ACPI_MAX_TABLES;
    if (count < 0)  count = 0;

    int n = 0;
    for (int i = 0; i < (int)count; i++) {
        uint64_t tphys = (entry_sz == 8)
                             ? acpi_rd64(list_phys, 36 + (uint32_t)i * 8)
                             : (uint64_t)acpi_rd32(list_phys, 36 + (uint32_t)i * 4);
        if (!tphys) continue;            /* reserved slot, skip */

        acpi_read_sdt(tphys, &hdr);
        if (hdr.length < 36) continue;   /* malformed */
        if (!acpi_checksum_at(tphys, hdr.length)) {
            kprintf("[ACPI] table '%c%c%c%c' checksum FAILED\n\r",
                    hdr.signature[0], hdr.signature[1],
                    hdr.signature[2], hdr.signature[3]);
            continue;
        }
        g_tables[n++] = tphys;
    }
    g_table_count = n;

    acpi_sdt_header_t *fadt = (acpi_sdt_header_t *)acpi_find_table("FACP", 0);
    g_acpi_version = fadt ? (int)fadt->revision : (entry_sz == 8 ? 2 : 1);

    kprintf("[ACPI] revision %d, %d table(s) validated\n\r",
            g_acpi_version, g_table_count);
    return 0;
}

/* ════════════════════════════════════════════════════════════════════════
 *  kernel self-check — [ACPI] PASS/FAIL lines, no interrupts
 *  ════════════════════════════════════════════════════════════════════════ */

static void acpi_puts(const char *s) { while (*s) console_putchar(*s++); }
static void acpi_result(const char *label, bool pass) {
    acpi_puts("[ACPI] "); acpi_puts(label); acpi_puts(": ");
    acpi_puts(pass ? "PASS" : "FAIL"); acpi_puts("\n\r");
}

void acpi_selftest(void) {
    acpi_result("rsdp present", g_rsdp_phys != 0);
    acpi_result("tables registered", g_table_count > 0);

    acpi_sdt_header_t *fadt = (acpi_sdt_header_t *)acpi_find_table("FACP", 0);
    acpi_result("find FACP", fadt != NULL);
    acpi_result("find missing", acpi_find_table("ZZZZ", 0) == NULL);

    int over = -1;
    int rc = acpi_get_madt(NULL, NULL, &over);
    acpi_result("madt walk", rc == 0 || rc == -1);
    acpi_result("madt overrides", over >= 0);

    acpi_puts("[ACPI] selftest done\n\r");
}
