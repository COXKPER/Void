/* VoidOS — Console output routing implementation
 *
 * Unified kprintf that routes to the Limine framebuffer or COM1 serial,
 * depending on whether Limine handed us a usable GOP framebuffer.
 */
#include <dev/console.h>
#include <dev/font.h>
#include <dev/serial.h>
#include <void/boot.h>
#include <void/types.h>

/* ── module state ────────────────────────────────────────────────────────── */
static kout_backend_t kout_backend = KOUT_SERIAL;  /* serial until boot context is parsed */

/* ── VGA framebuffer text output ────────────────────────────────────────── */
static uint64_t console_fb_cursor_x = 0;
static uint64_t console_fb_cursor_y = 0;
static uint32_t console_fb_fg_color = 0xFFFFFF;   /* white */
static uint32_t console_fb_bg_color = 0x000000;   /* black */

static uint32_t console_fb_rgb(uint8_t r, uint8_t g, uint8_t b) {
    boot_fb_t *fb = g_boot.fb;
    if (fb && fb->red_mask_size > 0 && fb->red_mask_size <= 8 &&
        fb->green_mask_size > 0 && fb->green_mask_size <= 8 &&
        fb->blue_mask_size > 0 && fb->blue_mask_size <= 8) {
        return ((uint32_t)(r >> (8 - fb->red_mask_size)) << fb->red_mask_shift) |
               ((uint32_t)(g >> (8 - fb->green_mask_size)) << fb->green_mask_shift) |
               ((uint32_t)(b >> (8 - fb->blue_mask_size)) << fb->blue_mask_shift);
    }
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
}

static bool fb_usable(void) {
    boot_fb_t *fb = g_boot.fb;
    return fb && fb->base && fb->bpp == 32 && fb->width >= 8 && fb->height >= 8 &&
           fb->pitch >= fb->width * 4;
}

static inline uint32_t *fb_pixel(boot_fb_t *fb, uint64_t x, uint64_t y) {
    return (uint32_t *)((uint8_t *)fb->base + y * fb->pitch + x * 4);
}

static void fb_fill(boot_fb_t *fb, uint64_t y0, uint64_t y1) {
    if (y1 > fb->height) y1 = fb->height;
    for (uint64_t y = y0; y < y1; y++)
        for (uint64_t x = 0; x < fb->width; x++)
            *fb_pixel(fb, x, y) = console_fb_bg_color;
}

static void fb_clear_cell(boot_fb_t *fb, uint64_t x0, uint64_t y0) {
    for (uint64_t y = y0; y < y0 + FONT_H && y < fb->height; y++)
        for (uint64_t x = x0; x < x0 + FONT_W && x < fb->width; x++)
            *fb_pixel(fb, x, y) = console_fb_bg_color;
}

static void fb_scroll(boot_fb_t *fb) {
    uint64_t rows = fb->height / FONT_H;
    if (rows == 0) rows = 1;
    uint64_t shift = FONT_H * fb->pitch;
    uint8_t *p = (uint8_t *)fb->base;
    for (uint64_t off = 0; off < (fb->height - FONT_H) * fb->pitch; off++)
        p[off] = p[off + shift];
    fb_fill(fb, fb->height - FONT_H, fb->height);
    console_fb_cursor_y = (rows - 1) * FONT_H;
}

static void console_fb_putchar(char c) {
    boot_fb_t *fb = g_boot.fb;
    if (!fb_usable()) return;

    if (c == '\n') {
        console_fb_cursor_x = 0;
        console_fb_cursor_y += FONT_H;
        if (console_fb_cursor_y + FONT_H > fb->height) fb_scroll(fb);
        return;
    }
    if (c == '\r') {
        console_fb_cursor_x = 0;
        return;
    }
    if (c == '\b' || c == 0x7f) {          /* erase previous glyph cell */
        if (console_fb_cursor_x >= FONT_W) {
            console_fb_cursor_x -= FONT_W;
        } else if (console_fb_cursor_y >= FONT_H) {
            console_fb_cursor_y -= FONT_H;
            console_fb_cursor_x = ((fb->width / FONT_W) - 1) * FONT_W;
        } else {
            return;
        }
        fb_clear_cell(fb, console_fb_cursor_x, console_fb_cursor_y);
        return;
    }

    if (console_fb_cursor_x + FONT_W > fb->width) {
        console_fb_putchar('\n');
    }

    /* Snapshot the cursor: a nested writer (echo, scroll) must never move the
     * origin of a glyph that is half drawn. */
    const uint64_t x0 = console_fb_cursor_x;
    const uint64_t y0 = console_fb_cursor_y;

    /* font8x16_get maps 0x20-0x7E to glyphs and substitutes '?' otherwise */
    const uint8_t *glyph = font8x16_get((uint8_t)c);
    for (int row = 0; row < FONT_H; row++) {
        uint8_t bits = glyph[row];
        for (int col = 0; col < FONT_W; col++) {
            uint64_t px_x = x0 + (uint64_t)col;
            uint64_t px_y = y0 + (uint64_t)row;
            if (px_x < fb->width && px_y < fb->height)
                *fb_pixel(fb, px_x, px_y) =
                    (bits & (0x80 >> col)) ? console_fb_fg_color : console_fb_bg_color;
        }
    }

    console_fb_cursor_x = x0 + FONT_W;
}

/* ── shared formatting logic ─────────────────────────────────────────────── */

typedef void (*putchar_fn)(char);

static void put_ulong(putchar_fn out, uint64_t val, int base, int width, bool zero_pad) {
    char buf[64];
    static const char digits[] = "0123456789abcdef";
    int pos = 0;

    if (val == 0) {
        buf[pos++] = '0';
    } else {
        while (val) {
            buf[pos++] = digits[val % (unsigned)base];
            val /= (unsigned)base;
        }
    }

    while (pos < width) {
        buf[pos++] = zero_pad ? '0' : ' ';
    }

    for (int i = pos - 1; i >= 0; i--) {
        out(buf[i]);
    }
}

static void put_long(putchar_fn out, int64_t val) {
    uint64_t mag = (uint64_t)val;
    if (val < 0) {
        out('-');
        mag = (uint64_t)0 - mag;   /* INT64_MIN-safe negation */
    }
    put_ulong(out, mag, 10, 0, false);
}

static void puts_generic(putchar_fn out, const char *s) {
    if (!s) s = "(null)";
    while (*s) {
        out(*s++);
    }
}

static void vformat(putchar_fn out, const char *fmt, __builtin_va_list ap) {
    while (*fmt) {
        if (*fmt != '%') {
            out(*fmt++);
            continue;
        }
        fmt++;   /* skip '%' */

        /* flags */
        bool zero_pad = false;
        int  width    = 0;
        if (*fmt == '0') { zero_pad = true; fmt++; }
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10 + (*fmt - '0');
            fmt++;
        }

        switch (*fmt) {
        case 'd': case 'i':
            /* int is what callers pass; reading int64_t would pick up
             * garbage high bits for negative values. */
            put_long(out, (int64_t)__builtin_va_arg(ap, int));
            break;
        case 'u':
            put_ulong(out, __builtin_va_arg(ap, uint64_t), 10, width, zero_pad);
            break;
        case 'x':
            put_ulong(out, __builtin_va_arg(ap, uint64_t), 16, width, zero_pad);
            break;
        case 'p':
            puts_generic(out, "0x");
            put_ulong(out, __builtin_va_arg(ap, uint64_t), 16, 16, true);
            break;
        case 's': {
            const char *s = __builtin_va_arg(ap, const char *);
            puts_generic(out, s);
            break;
        }
        case 'c':
            out((char)__builtin_va_arg(ap, int));
            break;
        case '%':
            out('%');
            break;
        case '\0':                 /* trailing '%' — do not run off the string */
            out('%');
            return;
        default:
            out('%');
            out(*fmt);
            break;
        }
        fmt++;
    }
}

/* ── console routing ─────────────────────────────────────────────────────── */

/* Writers are re-entrant (kprintf, TTY echo, user write all funnel here), so
 * a depth-counted IRQ lock keeps each message's bytes contiguous.  One CPU
 * today; an SMP port swaps this for a spinlock. */
static int      console_lock_depth;
static uint64_t console_lock_flags;
static volatile uint64_t uptime_ticks;

uint64_t ktime_ticks(void) { return uptime_ticks; }
void ktime_tick(void) { uptime_ticks++; }

void console_lock(void) {
    if (console_lock_depth++ == 0)
        __asm__ volatile ("pushfq; pop %0; cli" : "=r"(console_lock_flags) : : "memory");
}

void console_unlock(void) {
    if (--console_lock_depth == 0)
        __asm__ volatile ("push %0; popfq" : : "r"(console_lock_flags) : "memory", "cc");
}

void console_init(void) {
    if (fb_usable()) {
        console_fb_fg_color = console_fb_rgb(0xff, 0xff, 0xff);
        console_fb_bg_color = console_fb_rgb(0x00, 0x00, 0x00);
        kout_backend = KOUT_VGA;
        console_clear();
    } else {
        kout_backend = KOUT_SERIAL;
    }
}

kout_backend_t console_get_backend(void) {
    return kout_backend;
}

void console_set_backend(kout_backend_t backend) {
    kout_backend = backend;
}

void console_clear(void) {
    boot_fb_t *fb = g_boot.fb;
    console_fb_cursor_x = 0;
    console_fb_cursor_y = 0;
    if (fb_usable()) fb_fill(fb, 0, fb->height);
}

void console_set_bg(uint32_t rgb) {
    console_fb_bg_color = console_fb_rgb((uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8), (uint8_t)rgb);
}

int console_fb_fill_rect(uint64_t x, uint64_t y, uint64_t width,
                         uint64_t height, uint32_t rgb) {
    boot_fb_t *fb = g_boot.fb;
    if (!fb_usable() || kout_backend != KOUT_VGA) return -5;
    if (!width || !height) return 0;
    if (x >= fb->width || y >= fb->height) return 0;
    uint64_t x_end = width > fb->width - x ? fb->width : x + width;
    uint64_t y_end = height > fb->height - y ? fb->height : y + height;
    uint32_t color = console_fb_rgb((uint8_t)(rgb >> 16),
                                    (uint8_t)(rgb >> 8), (uint8_t)rgb);
    console_lock();
    for (uint64_t py = y; py < y_end; py++)
        for (uint64_t px = x; px < x_end; px++)
            *fb_pixel(fb, px, py) = color;
    console_unlock();
    return 0;
}

void console_putchar(char c) {
    if (kout_backend == KOUT_VGA) console_fb_putchar(c);
    else serial_putchar(c);
}

void console_write(const char *s, uint64_t n) {
    console_lock();
    for (uint64_t i = 0; i < n; i++) {
        if (kout_backend == KOUT_VGA) {
            console_fb_putchar(s[i]);
            /* Mirror to COM1 so a headless serial log stays complete.  User
             * output ends lines with '\n' alone; add the CR for the log. */
            if (s[i] == '\n') serial_putchar('\r');
        }
        serial_putchar(s[i]);
    }
    console_unlock();
}

/* ── kprintf — unified implementation ──────────────────────────────────────
 * Framebuffer output is mirrored to COM1 so a serial log is always available
 * as ground truth for what the kernel printed. */
void kprintf_va(const char *fmt, __builtin_va_list ap) {
    console_lock();
    uint64_t ticks = ktime_ticks();
    char stamp[32];
    uint64_t sec = ticks / 100, ms = (ticks % 100) * 10;
    int n = 0;
    stamp[n++] = '[';
    char tmp[20]; int t = 0;
    do { tmp[t++] = (char)('0' + sec % 10); sec /= 10; } while (sec && t < 20);
    while (t) stamp[n++] = tmp[--t];
    stamp[n++] = '.';
    stamp[n++] = (char)('0' + ms / 100);
    stamp[n++] = (char)('0' + (ms / 10) % 10);
    stamp[n++] = (char)('0' + ms % 10);
    stamp[n++] = ']'; stamp[n++] = ' ';
    if (kout_backend == KOUT_VGA) {
        __builtin_va_list mirror;
        __builtin_va_copy(mirror, ap);
        for (int i = 0; i < n; ++i) { console_fb_putchar(stamp[i]); serial_putchar(stamp[i]); }
        vformat(console_fb_putchar, fmt, ap);
        vformat(serial_putchar, fmt, mirror);
        __builtin_va_end(mirror);
    } else {
        for (int i = 0; i < n; ++i) serial_putchar(stamp[i]);
        vformat(serial_putchar, fmt, ap);
    }
    console_unlock();
}

void kprintf(const char *fmt, ...) {
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    kprintf_va(fmt, ap);
    __builtin_va_end(ap);
}
