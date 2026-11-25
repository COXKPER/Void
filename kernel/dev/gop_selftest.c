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
        .memory_model = 1,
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
    /* Restore whatever the boot context actually has - and with no firmware
     * framebuffer that means leaving the driver *uninitialised*.  Reporting
     * PASS without resetting it would leave `ready` bound to the 4x4 test
     * descriptor above, and gop_info() would then hand display_sync a phantom
     * "firmware framebuffer" that stops the GPU path from ever being taken. */
    result("restore boot framebuffer", gop_init(g_boot.fb) == (g_boot.fb != NULL));

    uint16_t rgb565[4] = {0};
    fb = (boot_fb_t){ .base = rgb565, .width = 2, .height = 2, .pitch = 4,
        .bpp = 16, .memory_model = 1, .red_mask_size = 5, .red_mask_shift = 11,
        .green_mask_size = 6, .green_mask_shift = 5, .blue_mask_size = 5, .blue_mask_shift = 0 };
    result("reject reduced-color RGB565", !gop_init(&fb));

    uint8_t rgb888[6] = {0};
    fb = (boot_fb_t){ .base = rgb888, .width = 2, .height = 1, .pitch = 6,
        .bpp = 24, .memory_model = 1, .red_mask_size = 8, .red_mask_shift = 16,
        .green_mask_size = 8, .green_mask_shift = 8, .blue_mask_size = 8, .blue_mask_shift = 0 };
    ok = gop_init(&fb);
    gop_put_pixel(1, 0, 0x123456);
    result("24-bit RGB888 conversion", ok && rgb888[3] == 0x56 && rgb888[4] == 0x34 && rgb888[5] == 0x12);
    boot_fb_t format = { .red_mask_size = 8, .red_mask_shift = 16,
        .green_mask_size = 8, .green_mask_shift = 8, .blue_mask_size = 8, .blue_mask_shift = 0 };
    bool colors_ok = gop_pack_rgb(&format, 0x123456) == 0x123456;
    format.red_mask_shift = 0; format.blue_mask_shift = 16;
    colors_ok = colors_ok && gop_pack_rgb(&format, 0x123456) == 0x563412;
    format.red_mask_shift = 24; format.green_mask_shift = 16; format.blue_mask_shift = 8;
    colors_ok = colors_ok && gop_pack_rgb(&format, 0x123456) == 0x12345600;
    format = (boot_fb_t){ .bpp = 32, .red_mask_size = 10, .red_mask_shift = 20,
        .green_mask_size = 10, .green_mask_shift = 10, .blue_mask_size = 10, .blue_mask_shift = 0 };
    colors_ok = colors_ok && gop_pack_rgb(&format, 0xffffff) == 0x3fffffff;
    result("full-spectrum RGB/BGR/XRGB packing", colors_ok);
    /* Restore whatever the boot context actually has - and with no firmware
     * framebuffer that means leaving the driver *uninitialised*.  Reporting
     * PASS without resetting it would leave `ready` bound to the 4x4 test
     * descriptor above, and gop_info() would then hand display_sync a phantom
     * "firmware framebuffer" that stops the GPU path from ever being taken. */
    result("restore boot framebuffer", gop_init(g_boot.fb) == (g_boot.fb != NULL));
}
