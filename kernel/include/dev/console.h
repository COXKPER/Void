/* VoidOS — Console output routing layer
 *
 * One `kprintf` for the whole kernel.  Output goes to the GOP framebuffer
 * when Limine supplied a usable 32-bit one, otherwise to COM1.  The
 * framebuffer backend is also the target of the TTY device, so kernel log
 * lines, user writes and line echo all share a single terminal.
 */
#ifndef VOID_CONSOLE_H
#define VOID_CONSOLE_H 1

#include <stdint.h>

/* ── output backend selection ────────────────────────────────────────────── */
typedef enum {
    KOUT_SERIAL = 0,   /* COM1 UART */
    KOUT_VGA    = 1,   /* GOP framebuffer */
} kout_backend_t;

/* Pick the backend (VGA when the framebuffer is usable) and clear the screen. */
void console_init(void);

/* Get or force the current output backend (forcing is for debugging). */
kout_backend_t console_get_backend(void);
void console_set_backend(kout_backend_t backend);

/* Write one byte through the active backend.  '\n', '\r' and backspace are
 * interpreted by the framebuffer backend; the serial backend is raw. */
void console_putchar(char c);

/* Blank the screen (framebuffer only) and home the cursor. */
void console_clear(void);
void console_present(void);

/* Serialise a whole message so concurrent writers cannot interleave. */
void console_lock(void);
void console_unlock(void);
void console_force_acquire(void);
void console_write(const char *s, uint64_t n);

/* Monotonic uptime in 10 ms timer ticks. */
uint64_t ktime_ticks(void);
void ktime_tick(void);

/* Set the framebuffer background colour from 0xRRGGBB. */
void console_set_bg(uint32_t rgb);
/* Fill a clipped RGB rectangle on the framebuffer; returns -errno on failure. */
int console_fb_fill_rect(uint64_t x, uint64_t y, uint64_t width, uint64_t height,
                         uint32_t rgb);

/* ── kprintf — unified kernel printf ──────────────────────────────────────
 * Supported: %d %u %x %p %s %c %% with optional zero-padded field width.
 * `%d` reads an int, `%u`/`%x`/`%p` read uint64_t. */
void kprintf(const char *fmt, ...);
void kprintf_va(const char *fmt, __builtin_va_list ap);

#endif /* VOID_CONSOLE_H */
