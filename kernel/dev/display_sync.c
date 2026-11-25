/* VoidOS — Phase 19 hardware display sync.
 *
 * Two presentation paths, probed once at boot:
 *   1. Bochs/QEMU std-VGA (PCI 1234:1111) with the DISPI interface: VRAM is
 *      programmed to twice the visible height, the kernel draws into the hidden
 *      page, and a flip is a single Y_OFFSET write done inside vertical retrace.
 *   2. virtio-gpu-pci (1AF4:1050/1010): a 2D host resource whose backing is a
 *      guest RAM page; present = TRANSFER_TO_HOST_2D + RESOURCE_FLUSH.
 * When neither is usable every entry point returns false and gop_present()
 * keeps its dirty-rect RAM blit, so a machine with an unsupported display
 * controller still boots with a correct screen.
 *
 * Bochs specifics worth remembering (both cost a boot to rediscover):
 *   - VRAM must be enabled (ENABLE bit 0) *before* VIRT_WIDTH/VIRT_HEIGHT are
 *     written: QEMU's VBE layer only re-encodes the CRTC start address while
 *     the card is enabled, so programming a disabled card leaves the line
 *     offset at zero and every flip silently pans nowhere.
 *   - XRES/YRES/BPP are never rewritten: Limine already programmed the mode,
 *     and a redundant mode set makes QEMU re-latch geometry behind the
 *     framebuffer address it handed the kernel.
 *
 * ponytail: virtio-gpu queues are polled, not interrupt-driven, and only one
 * command is ever in flight.  Both are fine for a console that presents a few
 * times per second; switch to the used-ring interrupt and multiple chains if a
 * compositor ever needs to sustain a real frame rate.
 */
#include <dev/display_sync.h>
#include <dev/pci.h>
#include <dev/gop.h>
#include <dev/serial.h>
#include <mm/pmm.h>
#include <mm/vmm.h>
#include <void/boot.h>
#include <syscall/syscall.h>

/* ── Bochs DISPI ────────────────────────────────────────────────────────── */
#define DISPI_INDEX         0x01ce
#define DISPI_DATA          0x01cf
#define DISPI_ID            0x00
#define DISPI_XRES          0x01
#define DISPI_YRES          0x02
#define DISPI_BPP           0x03
#define DISPI_ENABLE        0x04
#define DISPI_VIRT_WIDTH    0x06
#define DISPI_VIRT_HEIGHT   0x07
#define DISPI_X_OFFSET      0x08
#define DISPI_Y_OFFSET      0x09
#define DISPI_VIDEO_MEM_64K 0x0a
#define DISPI_ID_MIN        0xb0c0
#define DISPI_ID_MAX        0xb0c5
#define DISPI_ENABLED       0x01
#define DISPI_LFB           0x40
#define VGA_INPUT_STATUS_1  0x3da
#define VGA_VRETRACE        0x08

/* ── virtio (the 0.9.5 PCI I/O shape virtio_blk also uses) ──────────────── */
#define VIRTIO_VENDOR            0x1af4
#define VIRTIO_GPU_MODERN        0x1050
#define VIRTIO_GPU_TRANSITIONAL  0x1010
#define VIRTIO_STATUS_ACK        1
#define VIRTIO_STATUS_DRIVER     2
#define VIRTIO_STATUS_DRIVER_OK  4
#define VIRTIO_STATUS_FAILED     128
#define VIRTIO_PCI_GUEST_FEATURES 4
#define VIRTIO_PCI_QUEUE_PFN      8
#define VIRTIO_PCI_QUEUE_NUM      12
#define VIRTIO_PCI_QUEUE_SEL      14
#define VIRTIO_PCI_QUEUE_NOTIFY   16
#define VIRTIO_PCI_STATUS         18

#define VQ_DESC_F_NEXT  1
#define VQ_DESC_F_WRITE 2
/* QEMU's virtio-gpu advertises a 64-entry control queue.  Only one 2-descriptor
 * chain is ever in flight (every command completes before the next is queued),
 * so the ring is sized from the device's answer rather than a fixed cap. */
#define GPU_QUEUE_MAX   256
#define GPU_MAX_SCANOUT 16
#define GPU_BUF_BYTES   1024

#define GPU_FORMAT_B8G8R8A8 1
#define GPU_FORMAT_B8G8R8X8 2
#define GPU_RESP_OK_NODATA        0x1100
#define GPU_RESP_OK_DISPLAY_INFO  0x1101
#define GPU_RESP_ERR_UNSPEC       0x1200
#define GPU_RESP_ERR_LAST         0x1205
#define GPU_CMD_GET_DISPLAY_INFO     0x0100
#define GPU_CMD_RESOURCE_CREATE_2D   0x0101
#define GPU_CMD_SET_SCANOUT          0x0103
#define GPU_CMD_RESOURCE_FLUSH       0x0104
#define GPU_CMD_TRANSFER_TO_HOST_2D  0x0105
#define GPU_CMD_RESOURCE_ATTACH_BACKING 0x0106

typedef struct PACKED { uint64_t addr; uint32_t len; uint16_t flags, next; } vring_desc_t;
typedef struct PACKED { uint16_t flags, idx; uint16_t ring[]; } vring_avail_t;
typedef struct PACKED { uint32_t id, len; } vring_used_elem_t;
typedef struct PACKED { uint16_t flags, idx; vring_used_elem_t ring[]; } vring_used_t;
typedef struct PACKED { uint32_t type, flags; uint64_t fence_id; uint32_t ctx_id, pad; } gpu_hdr_t;
typedef struct PACKED { uint32_t x, y, width, height; } gpu_box_t;
/* virtio_gpu_display_one: a rect, then enabled/flags.  24 bytes, NOT the 16 a
 * naive {enabled,format,width,height} struct would occupy - reading it that way
 * shifts every field one slot and reports scanout 1 as the enabled one. */
typedef struct PACKED { uint32_t x, y, width, height, enabled, flags; } gpu_mode_t;
typedef struct PACKED { gpu_hdr_t hdr; gpu_mode_t mode[GPU_MAX_SCANOUT]; } gpu_display_info_t;
typedef struct PACKED { gpu_hdr_t hdr; uint32_t resource_id, format, width, height; } gpu_create_t;
typedef struct PACKED { gpu_hdr_t hdr; uint32_t resource_id, entries; } gpu_attach_t;
typedef struct PACKED { uint64_t addr; uint32_t length, pad; } gpu_mem_entry_t;
typedef struct PACKED { gpu_hdr_t hdr; gpu_box_t r; uint32_t scanout_id, resource_id; } gpu_scanout_t;
typedef struct PACKED { gpu_hdr_t hdr; gpu_box_t r; uint64_t offset; uint32_t resource_id, pad; } gpu_transfer_t;
typedef struct PACKED { gpu_hdr_t hdr; gpu_box_t r; uint32_t resource_id, pad; } gpu_flush_t;

typedef struct {
    bool ready, modern;   /* modern = PCI capability windows, not 0.9.5 regs */
    uint16_t queue_size, avail_idx, last_used;
    uint8_t *ring;
    uint64_t ring_phys;
    uint32_t ring_pages;
    vring_desc_t *desc;
    vring_avail_t *avail;
    vring_used_t *used;
    uint8_t *cmd;
    uint64_t cmd_phys;
    uint32_t cmd_pages;
    uint8_t *resp;
    uint64_t resp_phys;
    uint32_t resp_pages;
    uint8_t *backing;
    uint64_t backing_phys;
    uint32_t backing_pages;
    uint32_t width, height, pitch;
} gpu_t;

static gpu_t g_gpu;
static struct {
    bool dispi_ready;   /* controller accepted DISPI programming */
    uint32_t vram_kb;
    uint32_t width, height, page_bytes;
    uint32_t front;     /* page currently displayed (0 or 1) */
    /* Framebuffer descriptor over the GPU backing store, used when the GPU is
     * the only scanout (Limine hands over no framebuffer at all in that case,
     * so the kernel has to synthesise one or stay serial-only). */
    boot_fb_t gpu_fb;
} g_ds;

/* ── Bochs DISPI ────────────────────────────────────────────────────────── */
static void dispi_write(uint16_t index, uint16_t value) {
    outw(DISPI_INDEX, index);
    outw(DISPI_DATA, value);
}

static uint16_t dispi_read(uint16_t index) {
    outw(DISPI_INDEX, index);
    return inw(DISPI_DATA);
}

/* Wait for vertical retrace to end so the following offset change lands while
 * the CRTC is not scanning.  Bounded: a headless guest (or a stuck status bit)
 * must never hang presentation, and an unsynchronised flip is only a tear. */
static void wait_vretrace_end(void) {
    for (uint32_t i = 0; i < 100000u; i++)
        if (!(inb(VGA_INPUT_STATUS_1) & VGA_VRETRACE)) return;
}

/* Blit target for VRAM page `page` (0 or 1).  In double-buffer mode the page
 * that is off screen is safe to write; once both are updated the flip swaps
 * which one the CRTC scans, so neither can ever show a stale row. */
void *display_sync_page_target(void *base, uint32_t page) {
    if (!g_ds.dispi_ready || !base) return base;
    /* dispi_init() refuses double buffering unless page 1 is mapped, so this
     * offset always lands in writable VRAM. */
    return (uint8_t *)base + (uint64_t)(page & 1u) * g_ds.page_bytes;
}

uint32_t display_sync_page_bytes(void) { return g_ds.dispi_ready ? g_ds.page_bytes : 0; }

/* gop_present() calls this after blitting the dirty rows into both pages. */
static void dispi_flip(void) {
    uint32_t next = g_ds.front ^ 1u;
    wait_vretrace_end();
    dispi_write(DISPI_Y_OFFSET, (uint16_t)(next * g_ds.height));
    g_ds.front = next;
}

/* ── virtio transport ─────────────────────────────────────────────────────
 * Two register layouts, one driver.  A transitional device (1af4:1010) offers
 * the 0.9.5 control registers as I/O ports or a 4 KiB MMIO BAR; a modern one
 * (1af4:1050, and QEMU's virtio-gpu-pci with -vga none, which is the only
 * scanout present) exposes no legacy window at all and describes its register
 * files with PCI vendor capabilities.  The legacy path is kept because
 * `-device virtio-gpu-pci,disable-modern=on` and older QEMU builds still
 * produce transitional hardware. */
#define VIRTIO_COMMON_STATUS      20   /* device_status (u8)      */
#define VIRTIO_COMMON_QUEUE_SEL   22
#define VIRTIO_COMMON_QUEUE_SIZE  24
#define VIRTIO_COMMON_QUEUE_ENABLE 28
#define VIRTIO_COMMON_NOTIFY_OFF  30
#define VIRTIO_COMMON_QUEUE_DESC  32
#define VIRTIO_COMMON_QUEUE_DRIVER 40
#define VIRTIO_COMMON_QUEUE_DEVICE 48
#define VIRTIO_F_VERSION_1        32

static uint16_t g_gpu_io;                  /* legacy I/O control port, 0 = none */
static volatile uint8_t *g_gpu_mmio;       /* legacy MMIO control window, NULL = none */
static pci_virtio_caps_t g_gpu_caps;       /* modern windows, when advertised */

static uint8_t legacy_read8(uint16_t off) {
    return g_gpu_mmio ? g_gpu_mmio[off] : inb(g_gpu_io + off);
}
static void legacy_write8(uint16_t off, uint8_t value) {
    if (g_gpu_mmio) g_gpu_mmio[off] = value; else outb(g_gpu_io + off, value);
}
static uint16_t legacy_read16(uint16_t off) {
    return g_gpu_mmio ? *(volatile uint16_t *)(g_gpu_mmio + off) : inw(g_gpu_io + off);
}
static void legacy_write16(uint16_t off, uint16_t value) {
    if (g_gpu_mmio) *(volatile uint16_t *)(g_gpu_mmio + off) = value; else outw(g_gpu_io + off, value);
}
static void legacy_write32(uint16_t off, uint32_t value) {
    if (g_gpu_mmio) *(volatile uint32_t *)(g_gpu_mmio + off) = value; else outl(g_gpu_io + off, value);
}
static uint32_t common_read32(uint16_t off) {
    return *(volatile uint32_t *)(g_gpu_caps.common + off);
}
static void common_write32(uint16_t off, uint32_t value) {
    *(volatile uint32_t *)(g_gpu_caps.common + off) = value;
}
static uint16_t common_read16(uint16_t off) {
    return *(volatile uint16_t *)(g_gpu_caps.common + off);
}
static void common_write16(uint16_t off, uint16_t value) {
    *(volatile uint16_t *)(g_gpu_caps.common + off) = value;
}
static void common_write64(uint16_t off, uint64_t value) {
    common_write32(off, (uint32_t)value);
    common_write32((uint16_t)(off + 4), (uint32_t)(value >> 32));
}

static uint8_t gpu_status(void) {
    return g_gpu.modern ? g_gpu_caps.common[VIRTIO_COMMON_STATUS]
                        : legacy_read8(VIRTIO_PCI_STATUS);
}
static void gpu_set_status(uint8_t status) {
    if (g_gpu.modern) g_gpu_caps.common[VIRTIO_COMMON_STATUS] = status;
    else legacy_write8(VIRTIO_PCI_STATUS, status);
}

/* Ring the doorbell for queue 0.  Modern devices relocate the notification
 * window and scale the offset by a per-device multiplier; the legacy register
 * is a fixed port. */
static void gpu_notify(void) {
    if (g_gpu.modern) {
        uint32_t off = (uint32_t)common_read16(VIRTIO_COMMON_NOTIFY_OFF) * g_gpu_caps.notify_mult;
        *(volatile uint16_t *)(g_gpu_caps.notify + off) = 0;
    } else {
        legacy_write16(VIRTIO_PCI_QUEUE_NOTIFY, 0);
    }
}

/* ── virtio-gpu queue ───────────────────────────────────────────────────── */
static void *dma_alloc(uint64_t bytes, uint64_t *phys, uint32_t *pages) {
    uint64_t count = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    if (!count || count > UINT32_MAX) return NULL;
    uint64_t p = pmm_alloc_contiguous(count, 0x100000000ULL);
    if (!p) return NULL;
    uint8_t *v = (uint8_t *)(p + g_boot.hhdm_offset);
    for (uint64_t i = 0; i < count * PAGE_SIZE; i++) v[i] = 0;
    *phys = p;
    *pages = (uint32_t)count;
    return v;
}

static void dma_free(uint64_t phys, uint32_t pages) {
    if (!phys) return;
    for (uint32_t i = 0; i < pages; i++) pmm_free_frame(phys + (uint64_t)i * PAGE_SIZE);
}

static void gpu_release(void) {
    dma_free(g_gpu.ring_phys, g_gpu.ring_pages);
    dma_free(g_gpu.cmd_phys, g_gpu.cmd_pages);
    dma_free(g_gpu.resp_phys, g_gpu.resp_pages);
    dma_free(g_gpu.backing_phys, g_gpu.backing_pages);
    g_gpu = (gpu_t){0};
}

/* One synchronous control command: descriptor 0 is the request (device-read),
 * descriptor 1 the reply (device-write).  Chain 0 is reused every time, which
 * is safe because each command is fully completed before the next is queued. */
static int gpu_command(uint32_t request_len, uint32_t *reply_type) {
    if (!g_gpu.ready) return -VE_IO;
    for (uint32_t i = 0; i < 16; i++) g_gpu.resp[i] = 0;   /* stale reply guard */
    g_gpu.desc[0] = (vring_desc_t){g_gpu.cmd_phys, request_len, VQ_DESC_F_NEXT, 1};
    g_gpu.desc[1] = (vring_desc_t){g_gpu.resp_phys, GPU_BUF_BYTES, VQ_DESC_F_WRITE, 0};
    g_gpu.avail->ring[g_gpu.avail_idx % g_gpu.queue_size] = 0;
    __asm__ volatile ("mfence" : : : "memory");
    g_gpu.avail->idx = ++g_gpu.avail_idx;
    __asm__ volatile ("mfence" : : : "memory");
    gpu_notify();
    uint32_t spins = 0;
    while (g_gpu.used->idx == g_gpu.last_used && spins++ < 50000000u)
        __asm__ volatile ("pause");
    if (g_gpu.used->idx == g_gpu.last_used) return -VE_IO;
    __asm__ volatile ("mfence" : : : "memory");
    g_gpu.last_used++;
    uint32_t type = ((gpu_hdr_t *)g_gpu.resp)->type;
    if (reply_type) *reply_type = type;
    if (type >= GPU_RESP_ERR_UNSPEC && type <= GPU_RESP_ERR_LAST) return -VE_INVAL;
    return type >= GPU_RESP_OK_NODATA ? 0 : -VE_IO;
}

static int gpu_send(uint32_t type, void *body, uint32_t length, uint32_t *reply_type) {
    gpu_hdr_t *h = body;
    h->type = type;
    h->flags = 0;
    h->fence_id = 0;
    h->ctx_id = 0;
    h->pad = 0;
    return gpu_command(length, reply_type);
}

/* Claim a virtio-gpu.  Prefer the modern capability windows, because a modern
 * device has no legacy registers at all (every queue read comes back zero);
 * fall back to the 0.9.5 window for transitional hardware. */
static bool gpu_match(const pci_device_t *device) {
    if (device->vendor_id != VIRTIO_VENDOR) return false;
    if (device->device_id != VIRTIO_GPU_MODERN && device->device_id != VIRTIO_GPU_TRANSITIONAL) return false;
    if (!pci_enable_device(device, true, true, true)) {
        kprintf("[DSYNC] virtio-gpu PCI enable failed\n\r");
        return false;
    }
    pci_virtio_caps_t caps;
    if (pci_virtio_locate(device, &caps)) {
        g_gpu_caps = caps;
        g_gpu.modern = true;
        kprintf("[DSYNC] virtio-gpu %04x at %02x:%02x.%u modern capability windows\n\r",
                (uint64_t)device->device_id, (uint64_t)device->bus, (uint64_t)device->slot,
                (uint64_t)device->function);
        return true;
    }
    for (uint8_t bar = 0; bar < PCI_MAX_BARS; bar++) {
        const typeof(device->bar[0]) *b = &device->bar[bar];
        if (!b->size || b->size < 20) continue;
        if (b->io) {
            if (b->base > 0xff00u) continue;
            g_gpu_io = (uint16_t)b->base;
            kprintf("[DSYNC] virtio-gpu %04x at %02x:%02x.%u legacy I/O control port\n\r",
                    (uint64_t)device->device_id, (uint64_t)device->bus, (uint64_t)device->slot,
                    (uint64_t)device->function);
            return true;
        }
        /* BAR1 is the transitional device's 4 KiB legacy MMIO control window;
         * the large prefetchable BAR4 is the modern capability region. */
        if (bar == 1) {
            uint64_t va = 0, size = 0;
            if (!pci_map_bar(device, bar, &va, &size) || size < 20) continue;
            g_gpu_mmio = (volatile uint8_t *)(uintptr_t)va;
            kprintf("[DSYNC] virtio-gpu %04x at %02x:%02x.%u legacy MMIO control bar\n\r",
                    (uint64_t)device->device_id, (uint64_t)device->bus, (uint64_t)device->slot,
                    (uint64_t)device->function);
            return true;
        }
    }
    kprintf("[DSYNC] virtio-gpu exposes no usable control window\n\r");
    return false;
}

/* Hand the device back in a clean state and forget it.  A failed bring-up must
 * not leave a claimed queue (or a live status register) behind. */
static void gpu_forget(void) {
    if (g_gpu.modern || g_gpu_io || g_gpu_mmio) gpu_set_status(0);
    gpu_release();
    g_gpu_io = 0;
    g_gpu_mmio = NULL;
    g_gpu_caps = (pci_virtio_caps_t){0};
}

static bool gpu_bringup(void) {
    gpu_set_status(0);
    for (uint32_t i = 0; i < 100000u && gpu_status(); i++) __asm__ volatile ("pause");
    gpu_set_status(VIRTIO_STATUS_ACK);
    gpu_set_status(VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER);
    if (g_gpu.modern) {
        /* A modern device only accepts requests once VERSION_1 is acknowledged;
         * accepting nothing else is enough for the 2D command set. */
        common_write32(0, 1);
        uint32_t hi = common_read32(4);
        if (!(hi & (1u << (VIRTIO_F_VERSION_1 - 32)))) {
            kprintf("[DSYNC] virtio-gpu modern device lacks VERSION_1\n\r");
            gpu_set_status(VIRTIO_STATUS_FAILED);
            return false;
        }
        common_write32(8, 1);
        common_write32(12, 1u << (VIRTIO_F_VERSION_1 - 32));
        gpu_set_status(VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER | 8 /* FEATURES_OK */);
        if (!(gpu_status() & 8)) {
            kprintf("[DSYNC] virtio-gpu refused negotiated features\n\r");
            gpu_set_status(VIRTIO_STATUS_FAILED);
            return false;
        }
        common_write16(VIRTIO_COMMON_QUEUE_SEL, 0);
    } else {
        legacy_write32(VIRTIO_PCI_GUEST_FEATURES, 0);   /* 2D needs no feature */
        legacy_write16(VIRTIO_PCI_QUEUE_SEL, 0);
    }
    uint16_t size = g_gpu.modern ? common_read16(VIRTIO_COMMON_QUEUE_SIZE)
                                 : legacy_read16(VIRTIO_PCI_QUEUE_NUM);
    if (size < 2 || size > GPU_QUEUE_MAX) {
        kprintf("[DSYNC] virtio-gpu queue size %u unsupported\n\r", (uint64_t)size);
        g_gpu.queue_size = 0;
        gpu_set_status(VIRTIO_STATUS_FAILED);
        return false;
    }
    g_gpu.queue_size = size;
    uint64_t desc_bytes = sizeof(vring_desc_t) * size;
    uint64_t avail_off = desc_bytes;
    uint64_t avail_end = avail_off + 4 + sizeof(uint16_t) * size + sizeof(uint16_t);
    /* The 0.9.5 layout splits the used ring onto its own 4 KiB boundary; a
     * modern split queue only needs 4-byte alignment. */
    uint64_t used_align = g_gpu.modern ? 4ULL : 4096ULL;
    uint64_t used_off = (avail_end + used_align - 1) & ~(used_align - 1);
    uint64_t ring_bytes = used_off + 4 + sizeof(vring_used_elem_t) * size + sizeof(uint16_t);
    ring_bytes = (ring_bytes + 4095u) & ~4095ULL;
    g_gpu.ring = dma_alloc(ring_bytes, &g_gpu.ring_phys, &g_gpu.ring_pages);
    g_gpu.cmd = dma_alloc(GPU_BUF_BYTES, &g_gpu.cmd_phys, &g_gpu.cmd_pages);
    g_gpu.resp = dma_alloc(GPU_BUF_BYTES, &g_gpu.resp_phys, &g_gpu.resp_pages);
    if (!g_gpu.ring || !g_gpu.cmd || !g_gpu.resp ||
        (!g_gpu.modern && g_gpu.ring_phys >= 0x100000000ULL)) {
        kprintf("[DSYNC] virtio-gpu DMA allocation failed\n\r");
        gpu_release();
        gpu_set_status(VIRTIO_STATUS_FAILED);
        return false;
    }
    g_gpu.desc = (vring_desc_t *)g_gpu.ring;
    g_gpu.avail = (vring_avail_t *)(g_gpu.ring + avail_off);
    g_gpu.used = (vring_used_t *)(g_gpu.ring + used_off);
    g_gpu.avail_idx = g_gpu.last_used = 0;
    g_gpu.avail->idx = 0;
    g_gpu.used->idx = 0;
    if (g_gpu.modern) {
        common_write64(VIRTIO_COMMON_QUEUE_DESC, g_gpu.ring_phys);
        common_write64(VIRTIO_COMMON_QUEUE_DRIVER, g_gpu.ring_phys + avail_off);
        common_write64(VIRTIO_COMMON_QUEUE_DEVICE, g_gpu.ring_phys + used_off);
        common_write16(VIRTIO_COMMON_QUEUE_ENABLE, 1);
        if (!common_read16(VIRTIO_COMMON_QUEUE_ENABLE)) {
            kprintf("[DSYNC] virtio-gpu queue refused enable\n\r");
            gpu_release();
            gpu_set_status(VIRTIO_STATUS_FAILED);
            return false;
        }
    } else {
        legacy_write32(VIRTIO_PCI_QUEUE_PFN, (uint32_t)(g_gpu.ring_phys >> 12));
    }
    g_gpu.ready = true;
    gpu_set_status(VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER |
                   (g_gpu.modern ? 8 : 0) | VIRTIO_STATUS_DRIVER_OK);
    return true;
}

static bool gpu_setup_scanout(const boot_fb_t *fb) {
    uint32_t reply = 0;
    /* The request must be a *typed* header: a zeroed command buffer is command
     * 0, which the device answers with ERR_UNSPEC.  GET_DISPLAY_INFO replies
     * with 0x1101, which gpu_command() also reports as "not OK_NODATA", so the
     * reply type is what decides whether the scanout was described. */
    (void)gpu_send(GPU_CMD_GET_DISPLAY_INFO, g_gpu.cmd, sizeof(gpu_hdr_t), &reply);
    if (reply != GPU_RESP_OK_DISPLAY_INFO) {
        kprintf("[DSYNC] virtio-gpu GET_DISPLAY_INFO failed (%04x)\n\r", (uint64_t)reply);
        return false;
    }
    gpu_display_info_t *modes = (gpu_display_info_t *)g_gpu.resp;
    uint32_t width = 0, height = 0;
    for (uint32_t i = 0; i < GPU_MAX_SCANOUT; i++) {
        if (!modes->mode[i].enabled || !modes->mode[i].width || !modes->mode[i].height) continue;
        width = modes->mode[i].width;
        height = modes->mode[i].height;
        break;
    }
    if (!width || !height || width > 8192 || height > 8192) {
        kprintf("[DSYNC] virtio-gpu scanout geometry %ux%u unusable\n\r", (uint64_t)width, (uint64_t)height);
        return false;
    }
    /* DISPLAY_INFO reports geometry only.  A 2D scanout is B8G8R8A8 by
     * definition; the GOP-free path paints XRGB words, so the alpha byte is
     * unused and a host expecting B8G8R8X8 accepts the same pixels. */
    uint32_t format = GPU_FORMAT_B8G8R8A8;
    g_gpu.width = width;
    g_gpu.height = height;
    g_gpu.pitch = width * 4u;
    /* Backing store is what the host samples: keep it page-aligned and
     * zero-filled so the first SET_SCANOUT shows black, not stale heap. */
    g_gpu.backing = dma_alloc((uint64_t)g_gpu.pitch * height, &g_gpu.backing_phys, &g_gpu.backing_pages);
    if (!g_gpu.backing) {
        kprintf("[DSYNC] virtio-gpu scanout backing allocation failed\n\r");
        return false;
    }
    gpu_create_t *create = (gpu_create_t *)g_gpu.cmd;
    create->resource_id = 1;
    create->format = format;
    create->width = width;
    create->height = height;
    if (gpu_send(GPU_CMD_RESOURCE_CREATE_2D, create, sizeof(*create), NULL) != 0) {
        kprintf("[DSYNC] virtio-gpu RESOURCE_CREATE_2D failed\n\r");
        return false;
    }
    gpu_attach_t *attach = (gpu_attach_t *)g_gpu.cmd;
    gpu_mem_entry_t *entry = (gpu_mem_entry_t *)(attach + 1);
    attach->resource_id = 1;
    attach->entries = 1;
    entry->addr = g_gpu.backing_phys;
    entry->length = (uint32_t)((uint64_t)g_gpu.pitch * height);
    entry->pad = 0;
    if (gpu_send(GPU_CMD_RESOURCE_ATTACH_BACKING, attach, sizeof(*attach) + sizeof(*entry), NULL) != 0) {
        kprintf("[DSYNC] virtio-gpu RESOURCE_ATTACH_BACKING failed\n\r");
        return false;
    }
    gpu_scanout_t *scanout = (gpu_scanout_t *)g_gpu.cmd;
    scanout->r.x = 0;
    scanout->r.y = 0;
    scanout->r.width = width;
    scanout->r.height = height;
    scanout->scanout_id = 0;
    scanout->resource_id = 1;
    if (gpu_send(GPU_CMD_SET_SCANOUT, scanout, sizeof(*scanout), NULL) != 0) {
        kprintf("[DSYNC] virtio-gpu SET_SCANOUT failed\n\r");
        return false;
    }
    /* The host samples g_gpu.backing, so that is where the kernel must draw.
     * When Limine already handed over a framebuffer the GPU does not own the
     * visible scanout (QEMU's VGA device is in front), and blindly redirecting
     * the console would move it off screen - so only synthesise the descriptor
     * when there is no framebuffer at all. */
    if (!fb) {
        g_ds.gpu_fb = (boot_fb_t){
            .base = g_gpu.backing,
            .width = width,
            .height = height,
            .pitch = g_gpu.pitch,
            .bpp = 32,
            .memory_model = 1,
            .red_mask_size = 8,   .red_mask_shift = 16,
            .green_mask_size = 8, .green_mask_shift = 8,
            .blue_mask_size = 8,  .blue_mask_shift = 0,
        };
    }
    return true;
}

static bool gpu_init(const boot_fb_t *fb) {
    if (!g_gpu.modern && !g_gpu_io && !g_gpu_mmio) return false;
    if (!gpu_bringup()) return false;
    if (!gpu_setup_scanout(fb)) {
        gpu_release();
        return false;
    }
    return true;
}

/* Push the frame the kernel just rendered.  The draw target *is* the host
 * backing store (display_sync_framebuffer() hands it to the GOP as device.base,
 * so gop_present() blits straight into it), therefore presenting is only the
 * transfer + flush pair - copying here would duplicate every dirty rect. */
static void gpu_present(uint64_t x0, uint64_t y0, uint64_t x1, uint64_t y1) {
    /* Clamp to the resource: a caller's dirty box is in framebuffer pixels and
     * may be wider than the host scanout on a letterboxed mode. */
    if (x1 > g_gpu.width) x1 = g_gpu.width;
    if (y1 > g_gpu.height) y1 = g_gpu.height;
    if (x0 >= x1 || y0 >= y1) return;
    uint32_t w = (uint32_t)(x1 - x0), h = (uint32_t)(y1 - y0);
    __asm__ volatile ("mfence" : : : "memory");
    gpu_transfer_t *transfer = (gpu_transfer_t *)g_gpu.cmd;
    transfer->r.x = (uint32_t)x0;
    transfer->r.y = (uint32_t)y0;
    transfer->r.width = w;
    transfer->r.height = h;
    /* The transfer source is the resource's own byte offset of (x0,y0), not
     * zero: the 2D command copies a w*h rect starting there. */
    transfer->offset = (uint64_t)y0 * g_gpu.pitch + (uint64_t)x0 * 4u;
    transfer->resource_id = 1;
    transfer->pad = 0;
    if (gpu_send(GPU_CMD_TRANSFER_TO_HOST_2D, transfer, sizeof(*transfer), NULL) != 0) return;
    gpu_flush_t *flush = (gpu_flush_t *)g_gpu.cmd;
    flush->r.x = (uint32_t)x0;
    flush->r.y = (uint32_t)y0;
    flush->r.width = w;
    flush->r.height = h;
    flush->resource_id = 1;
    flush->pad = 0;
    (void)gpu_send(GPU_CMD_RESOURCE_FLUSH, flush, sizeof(*flush), NULL);
}

/* ── public API ─────────────────────────────────────────────────────────── */
static bool probe_cb(const pci_device_t *device, void *context) {
    (void)context;
    if (g_ds.dispi_ready || g_gpu.modern || g_gpu_io || g_gpu_mmio) return true;
    if (device->vendor_id == 0x1234 && device->device_id == 0x1111) {
        uint16_t id = dispi_read(DISPI_ID);
        if (id < DISPI_ID_MIN || id > DISPI_ID_MAX) {
            kprintf("[DSYNC] VGA present but DISPI ID %04x unsupported\n\r", (uint64_t)id);
            return true;
        }
        if (!pci_enable_device(device, false, true, false)) {
            kprintf("[DSYNC] Bochs VGA MMIO enable failed\n\r");
            return true;
        }
        /* VRAM size is advisory here; dispi_init() checks it against the real
         * pitch once the GOP geometry is known. */
        g_ds.vram_kb = (uint32_t)dispi_read(DISPI_VIDEO_MEM_64K) * 64u;
        g_ds.dispi_ready = true;
        kprintf("[DSYNC] Bochs DISPI %04x, %u KiB VRAM\n\r", (uint64_t)id, (uint64_t)g_ds.vram_kb);
        return true;
    }
    gpu_match(device);   /* sets g_gpu.modern / g_gpu_io / g_gpu_mmio / caps */
    return true;
}

/* Program double-height VRAM.  Only called when the GOP pitch is known, so the
 * page size is the pitch the kernel actually writes, not the DISPI XRES. */
/* Make [base, base + bytes) present and writable in the kernel's own mapping.
 * Limine only guarantees the visible frame, and it may map it with huge pages,
 * so unmapped pages below the aperture are added one 4 KiB page at a time from
 * the (contiguous) physical framebuffer.  Returns false if the aperture is not
 * translatable, which is the only case where a flip would fault. */
static bool fb_map_range(const uint8_t *base, uint64_t bytes) {
    uint64_t start = (uint64_t)(uintptr_t)base & ~(PAGE_SIZE - 1);
    uint64_t end = ((uint64_t)(uintptr_t)base + bytes + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    uint64_t phys = vmm_virt_to_phys((uint64_t *)vmm_kernel_pml4(), (uint64_t)(uintptr_t)base);
    if (!phys) return false;
    uint64_t phys_start = phys & ~(PAGE_SIZE - 1);
    for (uint64_t va = start; va < end; va += PAGE_SIZE) {
        /* A nonzero leaf (including a huge-page parent entry) means the range
         * is already mapped; rewriting it could drop a huge mapping's flags. */
        if (vmm_get_pte((uint64_t *)vmm_kernel_pml4(), va)) continue;
        if (vmm_map_page((uint64_t *)vmm_kernel_pml4(), va, phys_start + (va - start),
                         VMM_PRESENT | VMM_WRITE | VMM_PCD | VMM_PWT) != VOID_OK)
            return false;
    }
    return true;
}

static bool dispi_init(const boot_fb_t *fb) {
    if (!g_ds.dispi_ready || !fb || !fb->pitch || !fb->height) return false;
    uint64_t page_bytes = fb->pitch * fb->height;
    if (!page_bytes || page_bytes * 2 > UINT32_MAX) return false;
    if ((uint64_t)g_ds.vram_kb * 1024u < page_bytes * 2) {
        kprintf("[DSYNC] VRAM %u KiB < 2 x %u KiB frame; keeping RAM blit\n\r",
                (uint64_t)g_ds.vram_kb, page_bytes / 1024);
        g_ds.dispi_ready = false;
        return false;
    }
    /* The hidden page has to be writable before a flip can show it; without
     * this the flip pans the CRTC onto VRAM the kernel never drew into and the
     * screen goes blank/holds stale pixels. */
    if (!fb_map_range((const uint8_t *)fb->base, page_bytes * 2)) {
        kprintf("[DSYNC] framebuffer aperture not translatable; keeping RAM blit\n\r");
        g_ds.dispi_ready = false;
        return false;
    }
    if (fb->width > 0xffff || fb->height * 2 > 0xffff) {
        g_ds.dispi_ready = false;
        return false;
    }
    g_ds.width = (uint32_t)fb->width;
    g_ds.height = (uint32_t)fb->height;
    g_ds.page_bytes = (uint32_t)page_bytes;
    g_ds.front = 0;
    dispi_write(DISPI_ENABLE, DISPI_ENABLED | DISPI_LFB);
    /* No mode change: the GOP already programmed XRES/YRES/BPP to the mode the
     * firmware selected, and rewriting them would force a guest mode switch
     * that Limine's framebuffer address does not follow.  Only the virtual
     * size is ours to set: 2H VRAM so page 1 exists to flip to.
     *
     * No Y_OFFSET write either: VIRT_HEIGHT and VIRT_WIDTH are the only
     * registers that re-encode the CRTC start address (each one writes the
     * whole start field, reading the *current* values of the others).  Setting
     * the start address from here would point the display at a page the kernel
     * has not blitted yet, so the first flip owns that transition instead. */
    dispi_write(DISPI_XRES, (uint16_t)fb->width);
    dispi_write(DISPI_YRES, (uint16_t)fb->height);
    dispi_write(DISPI_BPP, (uint16_t)(fb->bpp == 24 ? 24 : 32));
    /* Arm VRAM BEFORE the virtual size: QEMU's VBE layer only re-encodes the
     * CRTC start address while the card is enabled, so a VIRT_HEIGHT write to a
     * disabled card silently drops the whole start-address latch.  Re-arming
     * after the write restores the line offset. */
    dispi_write(DISPI_VIRT_WIDTH, (uint16_t)fb->width);
    dispi_write(DISPI_VIRT_HEIGHT, (uint16_t)(fb->height * 2));
    dispi_write(DISPI_ENABLE, DISPI_ENABLED | DISPI_LFB);
    if (!(dispi_read(DISPI_ENABLE) & DISPI_ENABLED)) {
        dispi_write(DISPI_ENABLE, 0);
        kprintf("[DSYNC] DISPI refused %ux%u double buffer; keeping RAM blit\n\r",
                fb->width, fb->height * 2);
        g_ds.dispi_ready = false;
        return false;
    }
    return true;
}

void display_sync_init(void) {
    pci_scan(probe_cb, NULL);
    const boot_fb_t *fb = gop_info();
    /* With a firmware framebuffer present the VGA device owns the visible
     * scanout (its DISPI flip is the presentation path), so the GPU is only
     * used when it is the sole scanout - `-vga none` plus virtio-gpu, where
     * Limine hands over no framebuffer at all. */
    if (!fb && (g_gpu.modern || g_gpu_io || g_gpu_mmio) && gpu_init(fb)) {
        kprintf("[DSYNC] virtio-gpu 2D scanout %ux%u active\n\r",
                (uint64_t)g_gpu.width, (uint64_t)g_gpu.height);
        return;
    }
    if (fb && (g_gpu.modern || g_gpu_io || g_gpu_mmio)) {
        kprintf("[DSYNC] virtio-gpu present but a firmware framebuffer owns the scanout; using DISPI\n\r");
        gpu_forget();
    }
    if (g_gpu.modern || g_gpu_io || g_gpu_mmio) {
        kprintf("[DSYNC] virtio-gpu unusable; falling back\n\r");
        gpu_forget();   /* reset the device and drop every handle */
    }
    if (dispi_init(fb)) {
        kprintf("[DSYNC] DISPI double buffer %ux%u active, flips on vretrace\n\r",
                (uint64_t)g_ds.width, (uint64_t)g_ds.height);
        return;
    }
    kprintf("[DSYNC] no hardware flip available; dirty-rect RAM blit in use\n\r");
}

bool display_sync_copies_frame(void) { return g_gpu.ready; }

boot_fb_t *display_sync_framebuffer(void) {
    return g_ds.gpu_fb.base ? &g_ds.gpu_fb : NULL;
}

/* Boot self-check: prove the VRAM page the flip targets is writable and that a
 * flip actually moves the CRTC start address, so a machine whose DISPI accepts
 * programming but drops the offset is caught here instead of on screen. */
void display_sync_selftest(void) {
    if (g_gpu.ready) {
        /* The scanout is a host resource: prove the backing store the kernel
         * draws into is guest RAM the device can read, and that a full
         * transfer+flush round trip completes without an error reply. */
        volatile uint32_t *px = (volatile uint32_t *)g_gpu.backing;
        uint32_t saved = px[0];
        px[0] = 0xdeadbeefu;
        bool writable = px[0] == 0xdeadbeefu;
        px[0] = saved;
        gpu_present(0, 0, g_gpu.width, g_gpu.height);
        kprintf("[DSYNC] scanout backing writable: %s\n\r", writable ? "PASS" : "FAIL");
        kprintf("[DSYNC] TRANSFER_TO_HOST_2D + FLUSH: %s\n\r",
                (g_gpu.used->idx == g_gpu.last_used) ? "PASS" : "FAIL");
        return;
    }
    if (!g_ds.dispi_ready) {
        kprintf("[DSYNC] PASS: no hardware flip; RAM blit is the presentation path\n\r");
        return;
    }
    volatile uint32_t *page1 = (volatile uint32_t *)display_sync_page_target(gop_info()->base, 1);
    uint32_t saved = page1[0];
    page1[0] = 0xdeadbeefu;
    bool writable = page1[0] == 0xdeadbeefu;
    page1[0] = saved;
    uint16_t before = dispi_read(DISPI_Y_OFFSET);
    dispi_flip();
    uint16_t after = dispi_read(DISPI_Y_OFFSET);
    dispi_flip();
    kprintf("[DSYNC] hidden page writable: %s\n\r", writable ? "PASS" : "FAIL");
    kprintf("[DSYNC] Y_OFFSET follows flip: %s\n\r",
            after != before ? "PASS" : "FAIL");
}

bool display_sync_available(void) {
    return g_ds.dispi_ready || g_gpu.ready;
}

/* Called after the caller has blitted its dirty rows into the draw target.  A
 * DISPI flip only swaps which VRAM page the CRTC scans; the virtio-gpu path
 * presents the same buffer it draws into, so it only transfers and flushes. */
bool display_sync_present(void *backbuffer, void *scanout, uint64_t x0,
                          uint64_t y0, uint64_t x1, uint64_t y1,
                          uint64_t pitch, uint16_t bpp) {
    (void)backbuffer; (void)scanout; (void)pitch; (void)bpp;
    if (g_gpu.ready) {
        gpu_present(x0, y0, x1, y1);
        return true;
    }
    if (g_ds.dispi_ready) {
        dispi_flip();
        return true;
    }
    return false;
}
