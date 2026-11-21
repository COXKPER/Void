/* VoidOS — PS/2 keyboard (8042) polling driver
 *
 * The console is a GOP framebuffer, so the person at the display types on the
 * emulated PS/2 keyboard — not on COM1.  Without this the shell can print a
 * prompt but can never read a line.
 *
 * Polled, not interrupt-driven: the 8259 PIC is masked and IRQ1 would need an
 * IOAPIC route, which this kernel does not have yet.  `kbd_getchar()` is the
 * same non-blocking shape as `serial_getchar()`, so the TTY line discipline
 * pumps both sources and nothing else changes.
 *
 * Scancode set 1 (the 8042 default QEMU boots with), US layout, shift + caps
 * lock.  Escape sequences for arrows/F-keys are decoded only far enough to be
 * swallowed rather than typed as punctuation.
 */
#include <dev/kbd.h>
#include <void/types.h>

#define KBD_DATA   0x60
#define KBD_STATUS 0x64

#define ST_OUT_FULL 0x01   /* a byte is waiting in the output buffer */
#define ST_AUX_DATA 0x20   /* that byte came from the mouse port      */

/* set 1 scancodes → ASCII, unshifted / shifted */
static const char map_lo[128] = {
    0,   27,  '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b', '\t',
    'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n', 0,  'a', 's',
    'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0,  '\\', 'z', 'x', 'c', 'v',
    'b', 'n', 'm', ',', '.', '/', 0,   '*', 0,   ' ', 0,   0,   0,   0,   0,   0,
};

static const char map_hi[128] = {
    0,   27,  '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b', '\t',
    'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n', 0,  'A', 'S',
    'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0,  '|', 'Z', 'X', 'C', 'V',
    'B', 'N', 'M', '<', '>', '?', 0,   '*', 0,   ' ', 0,   0,   0,   0,   0,   0,
};

static bool shift_down;
static bool caps_lock;
static bool extended;      /* previous byte was the 0xE0 prefix */

/* ── decoded-byte ring ───────────────────────────────────────────────────
 * The 8042 output buffer holds ONE byte.  Nothing polls it while a child
 * process runs (the shell is blocked in wait4), so without this ring every
 * keystroke typed during a command is lost.  The timer IRQ drains the 8042
 * into the ring at 100 Hz; kbd_getchar() then pops from it at leisure. */
#define KBD_RING 64
static char     ring[KBD_RING];
static uint32_t ring_head, ring_tail;

/* Short critical sections: the writer runs in IRQ context, the reader in
 * syscall context, and this is a single CPU.  cli/restore is cheaper and
 * more honest than pretending the two-byte index updates are atomic. */
static inline uint64_t irq_save(void) {
    uint64_t f;
    __asm__ volatile ("pushfq; pop %0; cli" : "=r"(f) : : "memory");
    return f;
}
static inline void irq_restore(uint64_t f) {
    __asm__ volatile ("push %0; popfq" : : "r"(f) : "memory", "cc");
}

static void ring_push(char c) {
    uint32_t next = (ring_head + 1) % KBD_RING;
    if (next == ring_tail) return;         /* full: drop, never overwrite */
    ring[ring_head] = c;
    ring_head = next;
}

static int ring_pop(void) {
    if (ring_tail == ring_head) return -1;
    char c = ring[ring_tail];
    ring_tail = (ring_tail + 1) % KBD_RING;
    return (int)(uint8_t)c;
}

/* ── init: drain whatever the firmware left behind, then enable scanning ── */
void kbd_init(void) {
    for (int i = 0; i < 32 && (inb(KBD_STATUS) & ST_OUT_FULL); i++)
        (void)inb(KBD_DATA);

    while (inb(KBD_STATUS) & 0x02)      /* wait for the input buffer */
        __asm__ volatile ("pause");
    outb(KBD_STATUS, 0xAE);             /* enable the keyboard port   */

    while (inb(KBD_STATUS) & 0x02)
        __asm__ volatile ("pause");
    outb(KBD_DATA, 0xF4);               /* enable scanning            */

    shift_down = caps_lock = extended = false;
    ring_head = ring_tail = 0;
}

/* ── kbd_poll: drain the 8042 into the ring, one decoded byte at a time ──
 * Called from the timer IRQ so keystrokes survive while another process owns
 * the CPU. */
void kbd_poll(void) {
    uint64_t flags = irq_save();
    for (int spins = 0; spins < 32; spins++) {
        uint8_t st = inb(KBD_STATUS);
        if (!(st & ST_OUT_FULL)) break;

        uint8_t sc = inb(KBD_DATA);
        if (st & ST_AUX_DATA) continue;   /* mouse byte: not ours */

        if (sc == 0xE0) { extended = true; continue; }

        bool released = (sc & 0x80) != 0;
        uint8_t code  = sc & 0x7F;

        if (extended) {
            /* Arrows/Home/End/Del arrive as E0 xx.  Del (E0 53) is the one
             * byte a line editor needs; everything else is swallowed so it
             * cannot turn into stray letters. */
            extended = false;
            if (released) continue;
            if (code == 0x53) ring_push(0x7F);     /* Delete → DEL */
            continue;
        }

        if (code == 0x2A || code == 0x36) {        /* shift make/break */
            shift_down = !released;
            continue;
        }
        if (code == 0x3A && !released) {           /* caps lock toggles */
            caps_lock = !caps_lock;
            continue;
        }
        if (released) continue;
        if (code >= 128) continue;

        char c = (shift_down ? map_hi : map_lo)[code];
        if (!c) continue;

        /* caps lock inverts the letter case, exactly as a PC keyboard does */
        if (caps_lock && !shift_down && c >= 'a' && c <= 'z') c = (char)(c - 32);
        else if (caps_lock && shift_down && c >= 'A' && c <= 'Z') c = (char)(c + 32);
        ring_push(c);
    }
    irq_restore(flags);
}

/* ── kbd_getchar: one queued byte, or -1 when nothing is pending ──────── */
int kbd_getchar(void) {
    uint64_t flags = irq_save();
    int c = ring_pop();
    irq_restore(flags);
    if (c >= 0) return c;

    /* Nothing queued and maybe no timer yet (early boot): poll directly. */
    kbd_poll();
    flags = irq_save();
    c = ring_pop();
    irq_restore(flags);
    return c;
}
