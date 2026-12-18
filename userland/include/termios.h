/* VoidOS — <termios.h> for freestanding userland
 *
 * The kernel terminal has NO termios: tty_ioctl accepts only
 * VOID_TTY_ECHO_ON/OFF (kernel/dev/tty.c:47) and tty_read is always cooked
 * canonical input with echo.  So raw mode cannot be honoured, and this
 * header says so instead of pretending.
 *
 * The shape still exists because osh's editor probes it: tcgetattr()
 * returns -1 (ENOTTY) unless fd 0 is a terminal, and tcsetattr() with
 * anything other than the current settings returns -1.  The editor's
 * `raw_on()` therefore declines and edit_getline() falls back to
 * fgets()/getchar(), which is the honest degraded mode for this kernel.
 * ponytail: implement real raw mode in tty.c (byte-at-a-time delivery with
 * the ICANON flag off) when the shell needs cursor editing.
 *
 * Adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only).  See LICENSE.
 */
#ifndef VOID_USERLAND_TERMIOS_H
#define VOID_USERLAND_TERMIOS_H 1

#include <sys/types.h>

typedef unsigned char cc_t;
typedef unsigned int  speed_t;
typedef unsigned int  tcflag_t;

#define NCCS 32

/* c_cc indices.  Only VMIN/VTIME are meaningful, and only for the raw
 * mode this kernel cannot enter. */
#define VINTR    0
#define VQUIT    1
#define VERASE   2
#define VKILL    3
#define VEOF     4
#define VTIME    5
#define VMIN     6

/* c_iflag */
#define IGNBRK  0000001
#define BRKINT  0000002
#define ICRNL   0000400
#define IXON    0002000
#define IXOFF   0010000

/* c_oflag */
#define OPOST   0000001

/* c_lflag */
#define ISIG    0000001
#define ICANON  0000002
#define ECHO    0000010
#define ECHOE   0000020
#define ECHOK   0000040
#define ECHONL  0000100
#define IEXTEN  0100000

/* c_cflag */
#define CS8     0000060

#define TCSANOW   0
#define TCSADRAIN 1
#define TCSAFLUSH 2

struct termios {
    tcflag_t c_iflag;
    tcflag_t c_oflag;
    tcflag_t c_cflag;
    tcflag_t c_lflag;
    cc_t     c_line;
    cc_t     c_cc[NCCS];
    speed_t  c_ispeed;
    speed_t  c_ospeed;
};

int tcgetattr(int fd, struct termios *t);
int tcsetattr(int fd, int actions, const struct termios *t);
pid_t tcgetpgrp(int fd);
int tcsetpgrp(int fd, pid_t pgrp);

#endif /* VOID_USERLAND_TERMIOS_H */
