/* VoidOS — libfmt entry points (Plan 9 formatted I/O)
 *
 * Port provenance: plan9port `src/lib9/fmt/{snprint,vsnprint,sprint,seprint,
 * vseprint,smprint,vsmprint,print,fprint,vfprint,fmtstr,fmtfd,fmtfdflush}.c`.
 *   The authors of this software are Rob Pike and Ken Thompson.
 *              Copyright (c) 2002 by Lucent Technologies.
 *   Permission to use, copy, modify, and distribute this software for any
 *   purpose without fee is hereby granted, provided that this entire notice
 *   is included in all copies of any software which is or includes a copy
 *   or modification of this software.
 *   THIS SOFTWARE IS BEING PROVIDED "AS IS", WITHOUT ANY EXPRESS OR IMPLIED
 *   WARRANTY.  IN PARTICULAR, NEITHER THE AUTHORS NOR LUCENT TECHNOLOGIES
 *   MAKE ANY REPRESENTATION OR WARRANTY OF ANY KIND CONCERNING THE
 *   MERCHANTABILITY OF THIS SOFTWARE OR ITS FITNESS FOR ANY PARTICULAR
 *   PURPOSE.
 *
 * Changes from upstream: `write` is sys_write (no libc shim), `malloc/realloc/
 * free` are the in-tree heap allocator, and `sprint` gets its bound from
 * __builtin_object_size instead of upstream's 1<<30 guess (a wrong guess there
 * walks off the end of a fixed buffer).
 */
#include <stdarg.h>
#include <libc/fmt.h>
#include <libc/string.h>
#include <libc/malloc.h>
#include <void.h>

/* ── fixed buffers ─────────────────────────────────────────────────── */

int vsnprint(char *buf, int len, char *fmt, va_list args) {
    Fmt f;

    if (len <= 0) return -1;
    f.runes = 0;
    f.start = buf;
    f.to = buf;
    f.stop = buf + len - 1;
    f.flush = 0;
    f.farg = 0;
    f.nfmt = 0;
    f.flags = 0;
    f.width = 0;
    f.prec = 0;
    va_copy(f.args, args);
    fmtlocaleinit(&f, 0, 0, 0);
    dofmt(&f, fmt);
    va_end(f.args);
    *(char *)f.to = '\0';
    return (int)((char *)f.to - buf);
}

int snprint(char *buf, int len, char *fmt, ...) {
    int n;
    va_list args;

    va_start(args, fmt);
    n = vsnprint(buf, len, fmt, args);
    va_end(args);
    return n;
}

/* Bound the copy at the caller's static buffer size, falling back to
 * upstream's very large number when the object size is unknown. */
int sprint(char *buf, char *fmt, ...) {
    int n;
    unsigned long len;
    va_list args;

    len = __builtin_object_size(buf, 0);
    if (len == (unsigned long)-1) len = 1UL << 30;
    va_start(args, fmt);
    n = vsnprint(buf, (int)len, fmt, args);
    va_end(args);
    return n;
}

char *vseprint(char *buf, char *e, char *fmt, va_list args) {
    Fmt f;

    if (e <= buf) return 0;
    f.runes = 0;
    f.start = buf;
    f.to = buf;
    f.stop = e - 1;
    f.flush = 0;
    f.farg = 0;
    f.nfmt = 0;
    f.flags = 0;
    f.width = 0;
    f.prec = 0;
    va_copy(f.args, args);
    fmtlocaleinit(&f, 0, 0, 0);
    dofmt(&f, fmt);
    va_end(f.args);
    *(char *)f.to = '\0';
    return (char *)f.to;
}

char *seprint(char *buf, char *e, char *fmt, ...) {
    char *p;
    va_list args;

    va_start(args, fmt);
    p = vseprint(buf, e, fmt, args);
    va_end(args);
    return p;
}

/* ── growing buffer ────────────────────────────────────────────────── */

static int fmt_str_flush(Fmt *f) {
    char *s;
    int n;

    if (f->start == 0) return 0;
    n = (int)(long)f->farg;          /* current capacity */
    n *= 2;
    s = (char *)f->start;
    f->start = realloc(s, (size_t)n);
    if (f->start == 0) {
        f->farg = 0;
        f->to = 0;
        f->stop = 0;
        free(s);
        return 0;
    }
    f->farg = (void *)(long)n;
    f->to = (char *)f->start + ((char *)f->to - s);
    f->stop = (char *)f->start + n - 1;
    return 1;
}

int fmtstrinit(Fmt *f) {
    int n;

    memset(f, 0, sizeof *f);
    f->runes = 0;
    n = 32;
    f->start = malloc((size_t)n);
    if (f->start == 0) return -1;
    f->to = f->start;
    f->stop = (char *)f->start + n - 1;
    f->flush = fmt_str_flush;
    f->farg = (void *)(long)n;
    f->nfmt = 0;
    fmtlocaleinit(f, 0, 0, 0);
    return 0;
}

char *fmtstrflush(Fmt *f) {
    if (f->start == 0) return 0;
    *(char *)f->to = '\0';
    f->to = f->start;
    return (char *)f->start;
}

char *vsmprint(char *fmt, va_list args) {
    Fmt f;
    int n;

    if (fmtstrinit(&f) < 0) return 0;
    va_copy(f.args, args);
    n = dofmt(&f, fmt);
    va_end(f.args);
    if (n < 0) {
        free(f.start);
        return 0;
    }
    return fmtstrflush(&f);
}

char *smprint(char *fmt, ...) {
    va_list args;
    char *p;

    va_start(args, fmt);
    p = vsmprint(fmt, args);
    va_end(args);
    return p;
}

/* ── file descriptors ──────────────────────────────────────────────── */

int __fmtFdFlush(Fmt *f) {
    int n;

    n = (int)((char *)f->to - (char *)f->start);
    if (n && sys_write((int)(long)f->farg, f->start, (size_t)n) != n) return 0;
    f->to = f->start;
    return 1;
}

int fmtfdinit(Fmt *f, int fd, char *buf, int size) {
    f->runes = 0;
    f->start = buf;
    f->to = buf;
    f->stop = buf + size;
    f->flush = __fmtFdFlush;
    f->farg = (void *)(long)fd;
    f->flags = 0;
    f->width = 0;
    f->prec = 0;
    f->nfmt = 0;
    fmtlocaleinit(f, 0, 0, 0);
    return 0;
}

int fmtfdflush(Fmt *f) {
    if (__fmtFdFlush(f) <= 0) return -1;
    return f->nfmt;
}

int vfprint(int fd, char *fmt, va_list args) {
    Fmt f;
    char buf[256];
    int n;

    fmtfdinit(&f, fd, buf, (int)sizeof(buf));
    va_copy(f.args, args);
    n = dofmt(&f, fmt);
    va_end(f.args);
    if (n > 0 && __fmtFdFlush(&f) == 0) return -1;
    return n;
}

int fprint(int fd, char *fmt, ...) {
    int n;
    va_list args;

    va_start(args, fmt);
    n = vfprint(fd, fmt, args);
    va_end(args);
    return n;
}

int print(char *fmt, ...) {
    int n;
    va_list args;

    va_start(args, fmt);
    n = vfprint(1, fmt, args);
    va_end(args);
    return n;
}
