/* VoidOS -- Hardware display sync: Bochs DISPI page-flip + virtio-gpu 2D.
 * Falls back cleanly to the dirty-rect RAM backbuffer blit when neither
 * controller is detected. */
#ifndef VOID_DISPLAY_SYNC_H
#define VOID_DISPLAY_SYNC_H 1

#include <void/types.h>
#include <void/boot.h>

/* Probe PCI for Bochs VGA (1234:1111) and virtio-gpu (1AF4:1050/1010), then
 * program whichever one can actually present.  Call after pci_init() and
 * gop_init(); it logs one [DSYNC] line naming the active path. */
void display_sync_init(void);

/* True when a hardware present path (flip or host flush) is active. */
bool display_sync_available(void);

/* Push the dirty box [x0,x1) x [y0,y1) that the caller just blitted at
 * `scanout`.  Returns true when the hardware path consumed it; false means the
 * caller's own VRAM blit is the presentation. */
bool display_sync_present(void *backbuffer, void *scanout, uint64_t x0,
                          uint64_t y0, uint64_t x1, uint64_t y1,
                          uint64_t pitch, uint16_t bpp);

/* True when the hardware path reads the RAM backbuffer itself (virtio-gpu
 * copies it into the host resource), so the caller must not also blit into
 * the framebuffer. */
bool display_sync_copies_frame(void);

/* Framebuffer to render into when the display controller owns the scanout and
 * the firmware handed over no framebuffer (qemu -vga none).  NULL otherwise;
 * the caller installs it as g_boot.fb and re-inits the GOP console. */
boot_fb_t *display_sync_framebuffer(void);

/* VRAM page the kernel should draw into.  Without a flip this is `base`. */
void *display_sync_page_target(void *base, uint32_t page);

/* Bytes per VRAM page in double-buffer mode, 0 otherwise. */
uint32_t display_sync_page_bytes(void);

/* Boot self-check: hidden VRAM page writable + Y_OFFSET follows a flip. */
void display_sync_selftest(void);

#endif /* VOID_DISPLAY_SYNC_H */
