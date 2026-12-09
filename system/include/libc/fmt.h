/* VoidOS — libfmt interface (Plan 9 formatted I/O)
 *
 * Port provenance: plan9port `include/fmt.h`.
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
 */
#ifndef LIBC_FMT_H
#define LIBC_FMT_H 1

#include <stdarg.h>
#include <libc/utf.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Fmt Fmt;
struct Fmt {
    unsigned char runes;    /* output buffer is runes or chars?          */
    void *start;            /* of buffer                                 */
    void *to;               /* current place in the buffer               */
    void *stop;             /* end of the buffer; overwritten if flush fails */
    int (*flush)(Fmt *);    /* called when to == stop                    */
    void *farg;             /* to make flush a closure                   */
    int nfmt;               /* num chars formatted so far                */
    va_list args;           /* args passed to dofmt                      */
    Rune r;                 /* % format Rune                             */
    int width;
    int prec;
    unsigned long flags;
    char *decimal;          /* decimal point; cannot be ""               */
    char *thousands;        /* separator for thousands (%'d)             */
    char *grouping;         /* digits between separators                 */
};

enum {
    FmtWidth    = 1,
    FmtLeft     = FmtWidth << 1,
    FmtPrec     = FmtLeft << 1,
    FmtSharp    = FmtPrec << 1,
    FmtSpace    = FmtSharp << 1,
    FmtSign     = FmtSpace << 1,
    FmtApost    = FmtSign << 1,
    FmtZero     = FmtApost << 1,
    FmtUnsigned = FmtZero << 1,
    FmtShort    = FmtUnsigned << 1,
    FmtLong     = FmtShort << 1,
    FmtVLong    = FmtLong << 1,
    FmtComma    = FmtVLong << 1,
    FmtByte     = FmtComma << 1,
    FmtLDouble  = FmtByte << 1,
};

/* ── core ──────────────────────────────────────────────────────────── */
int dofmt(Fmt *f, char *fmt);
int fmtinstall(int c, int (*f)(Fmt *));
void *__fmtdispatch(Fmt *f, void *fmt, int isrunes);
void *__fmtflush(Fmt *f, void *t, int len);

/* ── buffer initialisers ───────────────────────────────────────────── */
int fmtstrinit(Fmt *f);          /* grows via realloc; needs fmtstrflush */
char *fmtstrflush(Fmt *f);
int fmtfdinit(Fmt *f, int fd, char *buf, int size);
int fmtfdflush(Fmt *f);
void fmtlocaleinit(Fmt *f, char *decimal, char *thousands, char *grouping);

/* ── emitters ──────────────────────────────────────────────────────── */
int fmtstrcpy(Fmt *f, char *s);
int fmtrunestrcpy(Fmt *f, Rune *s);
int fmtrune(Fmt *f, int r);
int fmtprint(Fmt *f, char *fmt, ...);
int fmtvprint(Fmt *f, char *fmt, va_list args);

/* ── the printf family ─────────────────────────────────────────────── */
int print(char *fmt, ...);
int fprint(int fd, char *fmt, ...);
int vfprint(int fd, char *fmt, va_list args);
int snprint(char *buf, int len, char *fmt, ...);
int vsnprint(char *buf, int len, char *fmt, va_list args);
int sprint(char *buf, char *fmt, ...);
char *seprint(char *buf, char *e, char *fmt, ...);
char *vseprint(char *buf, char *e, char *fmt, va_list args);
char *smprint(char *fmt, ...);
char *vsmprint(char *fmt, va_list args);

#ifdef __cplusplus
}
#endif

#endif /* LIBC_FMT_H */
