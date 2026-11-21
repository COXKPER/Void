/* VoidOS — validated GOP framebuffer handoff driver.
 * Limine provides the firmware-selected linear framebuffer; this module
 * validates and owns its geometry, not UEFI runtime services or scanout. */
#ifndef VOID_GOP_H
#define VOID_GOP_H 1

#include <void/boot.h>

bool gop_init(const boot_fb_t *fb);
bool gop_available(void);
const boot_fb_t *gop_info(void);
bool gop_enable_backbuffer(void);
void gop_present(void);
bool gop_backbuffer_enabled(void);
void gop_put_pixel(uint64_t x, uint64_t y, uint32_t rgb);
/* Input and stored color are full 24-bit RGB; channel masks adapt to 16/24/32bpp. */
void gop_scroll(uint64_t pixel_rows);
void gop_fill_rect(uint64_t x, uint64_t y, uint64_t width,
                   uint64_t height, uint32_t rgb);
uint32_t gop_pack_rgb(const boot_fb_t *format, uint32_t rgb);

#endif
