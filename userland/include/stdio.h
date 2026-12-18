/* VoidOS — minimal stdio surface for ported V7/BSD userland utilities
 *
 * The ported utilities are genuine Vintage Unix code: they were written
 * against the stdio of their era (getc/putc/fgets/fprintf/stdin/stdout).
 * Rather than rewriting their logic, this shim supplies exactly that
 * vocabulary on top of VoidOS syscalls + libfmt.  The shape (a FILE
 * holding an fd plus a read buffer) follows 4.4BSD-Lite2
 * usr/src/sys/../include/stdio.h, reduced to what freestanding code needs.
 *
 * Adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only).  See LICENSE.
 */
#ifndef VOID_USERLAND_STDIO_H
#define VOID_USERLAND_STDIO_H 1

#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>

#define EOF     (-1)
#define BUFSIZ  512

typedef struct {
    int     fd;
    int     cnt;        /* bytes left in buf          */
    char   *ptr;        /* next byte to read          */
    int     eof;
    char    buf[BUFSIZ];
} FILE;

extern FILE *stdin;
extern FILE *stdout;
extern FILE *stderr;

/* ── open/close ──────────────────────────────────────────────────────── */
FILE *fopen(const char *path, const char *mode);
int   fclose(FILE *f);
int   fileno(FILE *f);
int   fflush(FILE *f);
FILE *fdopen(int fd, const char *mode);
FILE *tmpfile(void);
size_t fread(void *ptr, size_t size, size_t nmemb, FILE *f);
size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *f);
void rewind(FILE *f);
int sscanf(const char *s, const char *fmt, ...);
int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);

/* ── character input ─────────────────────────────────────────────────── */
int getc(FILE *f);
int fgetc(FILE *f);
int ungetc(int c, FILE *f);

/* ── character output ────────────────────────────────────────────────── */
int putc(int c, FILE *f);
int fputc(int c, FILE *f);
int putchar(int c);
int fputs(const char *s, FILE *f);

/* ── line input ──────────────────────────────────────────────────────── */
char *fgets(char *buf, int n, FILE *f);

/* ── formatted output (libfmt underneath) ────────────────────────────── */
int printf(const char *fmt, ...);
int fprintf(FILE *f, const char *fmt, ...);
int vfprintf(FILE *f, const char *fmt, va_list ap);
int snprintf(char *buf, size_t size, const char *fmt, ...);
int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
int sscanf(const char *s, const char *fmt, ...);

#endif /* VOID_USERLAND_STDIO_H */
