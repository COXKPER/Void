/* VoidOS — stdio shim implementation for ported V7/BSD utilities.
 *
 * Adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only).  See LICENSE.
 *
 * Buffering policy: `fopen` returns a FILE with an empty read buffer; the
 * first getc() refills it with one sys_read.  Output is unbuffered (each
 * putc/printf is one sys_write) because VoidOS has no shared console
 * discipline and the tests compare exact byte streams.  That is the `-u`
 * behaviour of V7 cat, made the default here.  ponytail: an output buffer
 * would cut syscalls, but interleaving with other processes' console output
 * matters more than speed at this scale.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <void.h>
#include <libc/fmt.h>

static FILE g_stdin  = { .fd = 0 };
static FILE g_stdout = { .fd = 1 };
static FILE g_stderr = { .fd = 2 };

FILE *stdin  = &g_stdin;
FILE *stdout = &g_stdout;
FILE *stderr = &g_stderr;

/* One FILE plus its buffer per open() call.  A fixed table keeps this
 * freestanding (no malloc dependency for the common case). */
static FILE g_files[16];
static int  g_file_used[16];

FILE *fopen(const char *path, const char *mode) {
    int fd;
    if (mode[0] == 'r')
        fd = (int)sys_open(path, O_RDONLY);
    else if (mode[0] == 'w')
        fd = (int)sys_open(path, O_WRONLY | O_CREAT | O_TRUNC);
    else if (mode[0] == 'a')
        fd = (int)sys_open(path, O_WRONLY | O_CREAT | O_APPEND);
    else
        return 0;
    if (fd < 0) return 0;

    for (int i = 0; i < 16; i++) {
        if (g_file_used[i]) continue;
        g_file_used[i] = 1;
        FILE *f = &g_files[i];
        f->fd = fd;
        f->cnt = 0;
        f->ptr = f->buf;
        f->eof = 0;
        return f;
    }
    (void)sys_close(fd);
    return 0;
}

int fileno(FILE *f) { return f ? f->fd : -1; }

int fflush(FILE *f) {
    (void)f;                 /* output is unbuffered */
    return 0;
}

int fclose(FILE *f) {
    if (!f) return EOF;
    if (f->fd > 2) (void)sys_close(f->fd);
    for (int i = 0; i < 16; i++)
        if (f == &g_files[i]) g_file_used[i] = 0;
    return 0;
}

/* ── input ───────────────────────────────────────────────────────────── */

int getc(FILE *f) {
    if (!f) return EOF;
    if (f->cnt <= 0) {
        long n = sys_read(f->fd, f->buf, BUFSIZ);
        if (n <= 0) { f->eof = 1; return EOF; }
        f->cnt = (int)n;
        f->ptr = f->buf;
    }
    f->cnt--;
    return (unsigned char)*f->ptr++;
}

int fgetc(FILE *f) { return getc(f); }

/* One-byte pushback: rewind the buffer pointer while the byte belongs to
 * the current window.  Falls back to "nothing pushed" only at a boundary,
 * which no ported utility hits (they ungetc at most the byte they just read). */
int ungetc(int c, FILE *f) {
    if (!f || c == EOF) return EOF;
    if (f->ptr > f->buf && (unsigned char)f->ptr[-1] == (unsigned char)c) {
        f->ptr--;
        f->cnt++;
        return c;
    }
    return EOF;
}

/* ── output ──────────────────────────────────────────────────────────── */

int putc(int c, FILE *f) {
    if (!f) return EOF;
    unsigned char b = (unsigned char)c;
    return sys_write(f->fd, &b, 1) == 1 ? b : EOF;
}

int fputc(int c, FILE *f) { return putc(c, f); }

int putchar(int c) { return putc(c, stdout); }

int fputs(const char *s, FILE *f) {
    size_t n = strlen(s);
    if (!f || n == 0) return 0;
    return sys_write(f->fd, s, n) == (long)n ? 0 : EOF;
}

/* ── line input ──────────────────────────────────────────────────────── */

char *fgets(char *buf, int n, FILE *f) {
    if (!buf || n <= 0 || !f) return 0;
    int i = 0;
    while (i < n - 1) {
        int c = getc(f);
        if (c == EOF) break;
        buf[i++] = (char)c;
        if (c == '\n') break;
    }
    if (i == 0) return 0;
    buf[i] = '\0';
    return buf;
}

/* ── formatted output ────────────────────────────────────────────────── */

int vfprintf(FILE *f, const char *fmt, va_list ap) {
    if (!f) return EOF;
    char buf[1024];
    int n = vsnprint(buf, (int)sizeof(buf), (char *)fmt, ap);
    if (n > 0) (void)sys_write(f->fd, buf, (size_t)n);
    return n;
}

int fprintf(FILE *f, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vfprintf(f, fmt, ap);
    va_end(ap);
    return n;
}

int printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vfprintf(stdout, fmt, ap);
    va_end(ap);
    return n;
}
