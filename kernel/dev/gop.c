/* Limine GOP framebuffer driver: validated, clipped linear-buffer access. */
#include <dev/gop.h>

static boot_fb_t device;
static bool ready;

bool gop_init(const boot_fb_t *fb) {
    ready = false;
    uint64_t pixel_bytes;
    if (!fb || !fb->base || fb->bpp != 32 || !fb->width || !fb->height ||
        fb->width > UINT64_MAX / 4 || fb->pitch < fb->width * 4 ||
        fb->height > UINT64_MAX / fb->pitch) return false;
    pixel_bytes = fb->height * fb->pitch;
    if ((uintptr_t)fb->base > UINTPTR_MAX - pixel_bytes ||
        fb->red_mask_size > 8 || fb->green_mask_size > 8 || fb->blue_mask_size > 8 ||
        fb->red_mask_shift > 24 || fb->green_mask_shift > 24 || fb->blue_mask_shift > 24 ||
        (fb->red_mask_size && fb->red_mask_shift + fb->red_mask_size > 32) ||
        (fb->green_mask_size && fb->green_mask_shift + fb->green_mask_size > 32) ||
        (fb->blue_mask_size && fb->blue_mask_shift + fb->blue_mask_size > 32)) return false;
    device = *fb;
    ready = true;
    return true;
}

bool gop_available(void) { return ready; }
const boot_fb_t *gop_info(void) { return ready ? &device : NULL; }

static uint32_t pack(uint32_t rgb) {
    uint32_t r = (rgb >> 16) & 0xff, g = (rgb >> 8) & 0xff, b = rgb & 0xff;
    if (device.red_mask_size && device.red_mask_size <= 8 &&
        device.green_mask_size && device.green_mask_size <= 8 &&
        device.blue_mask_size && device.blue_mask_size <= 8) {
        return ((r >> (8 - device.red_mask_size)) << device.red_mask_shift) |
               ((g >> (8 - device.green_mask_size)) << device.green_mask_shift) |
               ((b >> (8 - device.blue_mask_size)) << device.blue_mask_shift);
    }
    return rgb;
}

void gop_put_pixel(uint64_t x, uint64_t y, uint32_t rgb) {
    if (!ready || x >= device.width || y >= device.height) return;
    uint64_t offset = y * device.pitch + x * 4;
    *(volatile uint32_t *)((uintptr_t)device.base + offset) = pack(rgb);
}

void gop_scroll(uint64_t pixel_rows) {
    if (!ready || !pixel_rows || pixel_rows >= device.height) return;
    uint8_t *base = (uint8_t *)device.base;
    uint64_t bytes = device.width * 4;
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
        volatile uint32_t *row = (volatile uint32_t *)((uintptr_t)device.base + py * device.pitch);
        for (uint64_t px = x; px < x_end; ++px) row[px] = pixel;
    }
}
