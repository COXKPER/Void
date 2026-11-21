/* VoidOS — framebuffer metadata ABI. Kept byte-identical to kernel/include/void/fb.h. */
#ifndef LIBVOID_VOID_FB_H
#define LIBVOID_VOID_FB_H 1
#include <stdint.h>
#define SYS_fb_info 513
#define SYS_fb_fill 514
#define VOID_FB_GET_INFO 0x56460001UL
typedef struct {
    uint64_t width;
    uint64_t height;
    uint64_t pitch;
    uint16_t bpp;
    uint8_t red_mask_size, red_mask_shift;
    uint8_t green_mask_size, green_mask_shift;
    uint8_t blue_mask_size, blue_mask_shift;
    uint8_t available;
} void_fb_info_t;
#endif
