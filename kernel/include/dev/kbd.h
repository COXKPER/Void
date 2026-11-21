/* VoidOS — PS/2 keyboard polling interface
 *
 * Non-blocking, mirroring serial_getchar(): the TTY line discipline pumps
 * both input sources so the same shell works on the framebuffer console
 * (PS/2) and over a serial console.
 */
#ifndef VOID_KBD_H
#define VOID_KBD_H 1

/* Enable the 8042 keyboard port and scanning, drop stale firmware bytes. */
void kbd_init(void);

/* Decoded ASCII byte, or -1 when no keystroke is pending. */
int kbd_getchar(void);

/* Drain the 8042 into the decoded ring.  Called from the timer IRQ so typing
 * is not lost while a child process owns the CPU. */
void kbd_poll(void);

#endif /* VOID_KBD_H */
