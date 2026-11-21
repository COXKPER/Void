/* Safe in-memory checks for GOP framebuffer descriptor and clipping logic. */
#include <dev/gop.h>
#include <dev/console.h>

static void result(const char *name, bool pass) {
    kprintf("[GOP] %s: %s\n\r", name, pass ? "PASS" : "FAIL");
}

void gop_selftest(void) {
    uint32_t pixels[16] = {0};
    boot_fb_t fb = {
        .base = pixels, .width = 4, .height = 4, .pitch = 16, .bpp = 32,
        .red_mask_size = 8, .red_mask_shift = 16,
        .green_mask_size = 8, .green_mask_shift = 8,
        .blue_mask_size = 8, .blue_mask_shift = 0,
    };
    bool ok = gop_init(&fb) && gop_available() && gop_info()->width == 4;
    result("initialize valid descriptor", ok);
    gop_fill_rect(3, 3, 9, 9, 0x123456);
    result("clip fill at right/bottom", pixels[15] == 0x123456 && pixels[14] == 0);
    gop_put_pixel(UINT64_MAX, 0, 0xffffff);
    result("reject out-of-range pixel", pixels[15] == 0x123456);
    gop_fill_rect(1, 1, 2, 2, 0xabcdef);
    result("fill interior rectangle", pixels[5] == 0xabcdef && pixels[10] == 0xabcdef && pixels[4] == 0);
    fb.pitch = 1;
    result("reject malformed pitch", !gop_init(&fb) && !gop_available());
    result("restore boot framebuffer", gop_init(g_boot.fb));
}
