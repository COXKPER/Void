/* Limine GOP framebuffer driver: validated, clipped linear-buffer access.
 * Limine hands over the firmware-selected scanout after boot services end.
 * UEFI Runtime Services are intentionally not called: this kernel does not
 * request/map a runtime-services table or perform SetVirtualAddressMap.
 * GOP's linear framebuffer has no vblank/page-flip controls. */
#include <dev/gop.h>

static boot_fb_t device;
static bool ready;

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
    ready = true;
    return true;
}

bool gop_available(void) { return ready; }
const boot_fb_t *gop_info(void) { return ready ? &device : NULL; }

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
    uintptr_t address = (uintptr_t)device.base + y * device.pitch + x * (device.bpp == 24 ? 3 : 4);
    volatile uint8_t *p = (volatile uint8_t *)address;
    p[0] = pixel & 0xff;
    p[1] = (pixel >> 8) & 0xff;
    if (device.bpp >= 24) p[2] = (pixel >> 16) & 0xff;
    if (device.bpp != 24) p[3] = (pixel >> 24) & 0xff;
}

void gop_put_pixel(uint64_t x, uint64_t y, uint32_t rgb) {
    if (!ready || x >= device.width || y >= device.height) return;
    store(x, y, pack(rgb));
}

void gop_scroll(uint64_t pixel_rows) {
    if (!ready || !pixel_rows || pixel_rows >= device.height) return;
    uint8_t *base = (uint8_t *)device.base;
    uint64_t bytes = device.width * (device.bpp == 24 ? 3 : 4);
    /* Source rows are below destination rows: ascending traversal is
     * overlap-safe and requires no allocation or fixed-size line buffer. */
    for (uint64_t y = 0; y < device.height - pixel_rows; ++y) {
        uint8_t *dst = base + y * device.pitch;
        const uint8_t *src = base + (y + pixel_rows) * device.pitch;
        for (uint64_t i = 0; i < bytes; ++i) dst[i] = src[i];
    }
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
}
