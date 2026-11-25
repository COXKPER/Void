/* Limine GOP framebuffer driver: validated, clipped linear-buffer access.
 * Limine hands over the firmware-selected scanout after boot services end.
 * UEFI Runtime Services are intentionally not called: this kernel does not
 * request/map a runtime-services table or perform SetVirtualAddressMap.
 * GOP's linear framebuffer has no vblank/page-flip controls. */
#include <dev/gop.h>
#include <dev/display_sync.h>
#include <mm/kheap.h>

static boot_fb_t device;
static void *scanout_base;
static void *draw_base;
static bool ready;
static uint8_t *backbuffer;
static bool dirty;
static uint64_t dirty_x0, dirty_y0, dirty_x1, dirty_y1;

static void mark_dirty(uint64_t x, uint64_t y, uint64_t width, uint64_t height) {
    /* Damage is tracked for every presentation mode: the DISPI flip uses it to
     * bound the VRAM blit, the virtio-gpu path to bound its host transfer. */
    if (!ready || !width || !height) return;
    uint64_t x1 = width > device.width - x ? device.width : x + width;
    uint64_t y1 = height > device.height - y ? device.height : y + height;
    if (!dirty) { dirty_x0 = x; dirty_y0 = y; dirty_x1 = x1; dirty_y1 = y1; dirty = true; }
    else {
        if (x < dirty_x0) dirty_x0 = x;
        if (y < dirty_y0) dirty_y0 = y;
        if (x1 > dirty_x1) dirty_x1 = x1;
        if (y1 > dirty_y1) dirty_y1 = y1;
    }
}

static uint8_t channel_bits(uint8_t size, uint8_t shift) {
    if (size >= 8 && size <= 10 && shift + size <= 32) return size;
    return 0;
}

static bool valid_masks(const boot_fb_t *fb) {
    uint8_t rs = channel_bits(fb->red_mask_size, fb->red_mask_shift);
    uint8_t gs = channel_bits(fb->green_mask_size, fb->green_mask_shift);
    uint8_t bs = channel_bits(fb->blue_mask_size, fb->blue_mask_shift);
    return rs >= 8 && gs >= 8 && bs >= 8 &&
        fb->red_mask_shift + rs <= (fb->bpp == 24 ? 24 : 32) &&
        fb->green_mask_shift + gs <= (fb->bpp == 24 ? 24 : 32) &&
        fb->blue_mask_shift + bs <= (fb->bpp == 24 ? 24 : 32) &&
        !(fb->red_mask_shift < fb->green_mask_shift + gs && fb->green_mask_shift < fb->red_mask_shift + rs) &&
        !(fb->red_mask_shift < fb->blue_mask_shift + bs && fb->blue_mask_shift < fb->red_mask_shift + rs) &&
        !(fb->green_mask_shift < fb->blue_mask_shift + bs && fb->blue_mask_shift < fb->green_mask_shift + gs);
}

bool gop_init(const boot_fb_t *fb) {
    ready = false;
    uint64_t pixel_bytes;
    uint8_t bytes_per_pixel;
    if (!fb || !fb->base || (fb->bpp != 24 && fb->bpp != 30 && fb->bpp != 32) ||
        fb->memory_model != 1 || !fb->width || !fb->height) return false;
    bytes_per_pixel = fb->bpp == 24 ? 3 : 4;
    if (fb->width > UINT64_MAX / bytes_per_pixel ||
        fb->pitch < fb->width * bytes_per_pixel ||
        fb->height > UINT64_MAX / fb->pitch) return false;
    if (!valid_masks(fb)) return false;
    pixel_bytes = fb->height * fb->pitch;
    if (pixel_bytes > UINTPTR_MAX || (uintptr_t)fb->base > UINTPTR_MAX - (uintptr_t)pixel_bytes)
        return false;
    device = *fb;
    scanout_base = fb->base;
    draw_base = (backbuffer && fb == g_boot.fb) ? (void *)backbuffer : fb->base;
    ready = true;
    return true;
}

bool gop_available(void) { return ready; }
bool gop_backbuffer_enabled(void) { return ready && backbuffer != NULL; }
const boot_fb_t *gop_info(void) { return ready ? &device : NULL; }

bool gop_enable_backbuffer(void) {
    if (!ready || backbuffer) return ready && backbuffer;
    if (device.height > UINT64_MAX / device.pitch) return false;
    uint64_t size = device.height * device.pitch;
    uint8_t *buffer = kmalloc(size);
    if (!buffer) return false;
    const uint8_t *old = (const uint8_t *)draw_base;
    for (uint64_t i = 0; i < size; ++i) buffer[i] = old[i];
    backbuffer = buffer;
    draw_base = buffer;
    dirty = true;
    dirty_x0 = dirty_y0 = 0;
    dirty_x1 = device.width;
    dirty_y1 = device.height;
    return true;
}

void gop_present(void) {
    if (!ready) return;
    /* When the display controller samples our own draw buffer (virtio-gpu),
     * there is no VRAM to fill and no RAM backbuffer to track: every present
     * is just the host transfer+flush of what was drawn in place. */
    if (display_sync_copies_frame()) {
        if (!dirty) return;
        display_sync_present(NULL, device.base, dirty_x0, dirty_y0, dirty_x1, dirty_y1,
                             device.pitch, device.bpp);
        dirty = false;
        return;
    }
    if (!backbuffer || draw_base != backbuffer || !dirty) return;
    uint64_t bytes_pp = device.bpp == 24 ? 3 : 4;
    uint64_t row_bytes = (dirty_x1 - dirty_x0) * bytes_pp;
    /* Every dirty row must reach *both* VRAM pages: a flip alternately shows
     * each one, so writing only the page that is about to be displayed leaves
     * the other one a frame stale, and its next appearance misses whatever was
     * drawn in between (a typed character, a scrolled line).  Without a
     * double buffer there is a single page and this is one pass. */
    uint32_t pages = display_sync_page_bytes() ? 2u : 1u;
    for (uint32_t page = 0; page < pages; page++) {
        void *target = scanout_base;
        if (display_sync_page_bytes()) target = display_sync_page_target(scanout_base, page);
        for (uint64_t y = dirty_y0; y < dirty_y1; ++y) {
            const uint8_t *src = backbuffer + y * device.pitch + dirty_x0 * bytes_pp;
            volatile uint8_t *dst = (volatile uint8_t *)target + y * device.pitch + dirty_x0 * bytes_pp;
            uint64_t i = 0;
            for (; i + 8 <= row_bytes; i += 8)
                *(volatile uint64_t *)(dst + i) = *(const uint64_t *)(src + i);
            for (; i < row_bytes; ++i) dst[i] = src[i];
        }
    }
    __asm__ volatile ("sfence" : : : "memory");
    dirty = false;
    /* Flip (DISPI) or transfer+flush (virtio-gpu).  Falls through silently when
     * neither controller is usable: the RAM blit above is already on screen. */
    if (display_sync_available()) display_sync_present(backbuffer, scanout_base,
        dirty_x0, dirty_y0, dirty_x1, dirty_y1, device.pitch, device.bpp);
}

uint32_t gop_pack_rgb(const boot_fb_t *format, uint32_t rgb) {
    if (!format) return 0;
    uint32_t r = (rgb >> 16) & 0xff, g = (rgb >> 8) & 0xff, b = rgb & 0xff;
    uint8_t rs = channel_bits(format->red_mask_size, format->red_mask_shift);
    uint8_t gs = channel_bits(format->green_mask_size, format->green_mask_shift);
    uint8_t bs = channel_bits(format->blue_mask_size, format->blue_mask_shift);
    if (!rs || !gs || !bs) return 0;
    uint32_t rv = (r * ((1u << rs) - 1) + 127) / 255;
    uint32_t gv = (g * ((1u << gs) - 1) + 127) / 255;
    uint32_t bv = (b * ((1u << bs) - 1) + 127) / 255;
    return (rv << format->red_mask_shift) | (gv << format->green_mask_shift) |
           (bv << format->blue_mask_shift);
}

static uint32_t pack(uint32_t rgb) { return gop_pack_rgb(&device, rgb); }

static void store(uint64_t x, uint64_t y, uint32_t pixel) {
    uintptr_t address = (uintptr_t)draw_base + y * device.pitch + x * (device.bpp == 24 ? 3 : 4);
    volatile uint8_t *p = (volatile uint8_t *)address;
    p[0] = pixel & 0xff;
    p[1] = (pixel >> 8) & 0xff;
    if (device.bpp >= 24) p[2] = (pixel >> 16) & 0xff;
    if (device.bpp != 24) p[3] = (pixel >> 24) & 0xff;
    mark_dirty(x, y, 1, 1);
}

void gop_put_pixel(uint64_t x, uint64_t y, uint32_t rgb) {
    if (!ready || x >= device.width || y >= device.height) return;
    store(x, y, pack(rgb));
}

void gop_scroll(uint64_t pixel_rows) {
    if (!ready || !pixel_rows || pixel_rows >= device.height) return;
    uint8_t *base = (uint8_t *)draw_base;
    uint64_t bytes = device.width * (device.bpp == 24 ? 3 : 4);
    /* Source rows are below destination rows: ascending traversal is
     * overlap-safe and requires no allocation or fixed-size line buffer. */
    for (uint64_t y = 0; y < device.height - pixel_rows; ++y) {
        uint8_t *dst = base + y * device.pitch;
        const uint8_t *src = base + (y + pixel_rows) * device.pitch;
        for (uint64_t i = 0; i < bytes; ++i) dst[i] = src[i];
    }
    mark_dirty(0, 0, device.width, device.height);
}

void gop_fill_rect(uint64_t x, uint64_t y, uint64_t width,
                   uint64_t height, uint32_t rgb) {
    if (!ready || !width || !height || x >= device.width || y >= device.height) return;
    uint64_t x_end = width > device.width - x ? device.width : x + width;
    uint64_t y_end = height > device.height - y ? device.height : y + height;
    uint32_t pixel = pack(rgb);
    for (uint64_t py = y; py < y_end; ++py) {
        for (uint64_t px = x; px < x_end; ++px) store(px, py, pixel);
    }
    mark_dirty(x, y, x_end - x, y_end - y);
}
