/* VoidOS — user ABI wrapper for read-only framebuffer metadata. */
#ifndef LIBVOID_FB_H
#define LIBVOID_FB_H 1
#include <void/fb.h>

static inline long sys_fb_info(void_fb_info_t *out) {
    long fd=sys_open("/dev/fb0",O_RDONLY);
    if(fd<0)return fd;
    long r=sys_ioctl((int)fd,VOID_FB_GET_INFO,out);
    sys_close((int)fd);
    return r;
}

static inline long sys_fb_fill_rect(uint32_t x, uint32_t y, uint32_t width,
                                    uint32_t height, uint32_t rgb) {
    uint32_t rect[5] = { x, y, width, height, rgb };
    long ret;
    __asm__ volatile ("syscall" : "=a"(ret)
                     : "a"(SYS_fb_fill), "D"((long)rect)
                     : "rcx", "r11", "memory");
    return ret;
}
#endif
