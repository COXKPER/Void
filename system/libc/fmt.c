/* VoidOS — libfmt core (Plan 9 formatted I/O)
 *
 * Port provenance: plan9port `src/lib9/fmt/{fmt,dofmt,fmtprint,fmtstr,fmtrune,
 * fmtlocale}.c` and their shared `fmtdef.h` macros.
 *   Copyright (c) 2002-2006 Lucent Technologies; see LICENSE below.
 *   Copyright (c) 2004 Google Inc.; see LICENSE below.
 *   The authors of this software are Rob Pike and Ken Thompson.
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
 * Changes from upstream, all mechanical:
 *   - `nil` -> 0 and `uchar/ushort/uint/ulong/uvlong/vlong` -> the stdint
 *     spelling, so no plan9.h shim is needed.
 *   - the conversion table is a plain array: userland is single-threaded and
 *     fmtinstall runs before any printing, so upstream's C11 atomics would
 *     buy nothing.
 *   - the float verbs (%e %f %g %E %F %G) are absent.  They need frexp plus
 *     the 520-line fmtstrtod, and this tree is built -mno-sse with no FPU
 *     save/restore in the kernel, so %f would be a correctness hazard rather
 *     than just dead weight.  They fall through to __badfmt and print as
 *     `%f%`.
 *     ponytail: ceiling is integer/string/pointer formatting; add fltfmt.c +
 *     fmtstrtod.c once there is an FPU context switch and a caller that wants
 *     decimal output.
 */
#include <stdarg.h>
#include <stdint.h>
#include <libc/fmt.h>
#include <libc/string.h>

#define FMTCHAR(f, t, s, c)                             \
    do {                                                \
        if (t + 1 > (char *)s) {                        \
            t = (char *)__fmtflush(f, t, 1);            \
            if (t != 0) s = (char *)f->stop;            \
            else return -1;                             \
        }                                               \
        *t++ = c;                                       \
    } while (0)

#define FMTRCHAR(f, t, s, c)                            \
    do {                                                \
        if (t + 1 > (Rune *)s) {                        \
            t = (Rune *)__fmtflush(f, t, sizeof(Rune)); \
            if (t != 0) s = (Rune *)f->stop;            \
            else return -1;                             \
        }                                               \
        *t++ = c;                                       \
    } while (0)

#define FMTRUNE(f, t, s, r)                             \
    do {                                                \
        Rune _rune;                                     \
        int _runelen;                                   \
        if (t + UTFmax > (char *)s &&                   \
            t + (_runelen = runelen(r)) > (char *)s) {  \
            t = (char *)__fmtflush(f, t, _runelen);     \
            if (t != 0) s = (char *)f->stop;            \
            else return -1;                             \
        }                                               \
        if (r < Runeself) *t++ = (char)(r);             \
        else { _rune = (Rune)(r); t += runetochar(t, &_rune); } \
    } while (0)

#define VA_COPY(a, b) va_copy(a, b)
#define VA_END(a) va_end(a)

typedef int (*Fmts)(Fmt *);

/* Verb implementations (upstream fmtdef.h prototypes). */
int __badfmt(Fmt *f);
int __charfmt(Fmt *f);
int __countfmt(Fmt *f);
int __errfmt(Fmt *f);
int __flagfmt(Fmt *f);
int __fmtpad(Fmt *f, int n);
int __rfmtpad(Fmt *f, int n);
int __fmtcpy(Fmt *f, const void *vm, int n, int sz);
int __fmtrcpy(Fmt *f, const void *vm, int n);
int __ifmt(Fmt *f);
int __needsep(int *ndig, char **grouping);
int __percentfmt(Fmt *f);
int __runefmt(Fmt *f);
int __runesfmt(Fmt *f);
int __strfmt(Fmt *f);

/* ── verb table ────────────────────────────────────────────────────── */

enum { Maxfmt = 128 };

typedef struct Convfmt Convfmt;
struct Convfmt {
    int c;
    Fmts fmt;
};

static struct {
    int nfmt;
    Convfmt fmt[Maxfmt];
} fmtalloc = {
    27,
    {
        {' ',  __flagfmt},
        {'#',  __flagfmt},
        {'%',  __percentfmt},
        {'\'', __flagfmt},
        {'+',  __flagfmt},
        {',',  __flagfmt},
        {'-',  __flagfmt},
        {'C',  __runefmt},      /* Plan 9 addition */
        {'S',  __runesfmt},     /* Plan 9 addition */
        {'X',  __ifmt},
        {'b',  __ifmt},         /* Plan 9 addition */
        {'c',  __charfmt},
        {'d',  __ifmt},
        {'h',  __flagfmt},
        {'l',  __flagfmt},
        {'n',  __countfmt},
        {'o',  __ifmt},
        {'p',  __ifmt},
        {'s',  __strfmt},
        {'x',  __ifmt},
        {'u',  __ifmt},
        {'i',  __ifmt},
        {'r',  __errfmt},
    },
};

static int fmtfmt_install(int c, Fmts f) {
    Convfmt *p;
    int i;

    if (c <= 0 || c >= 65536) return -1;
    if (!f) f = __badfmt;

    i = fmtalloc.nfmt;
    if (i == Maxfmt) return -1;
    p = &fmtalloc.fmt[i];
    p->c = c;
    p->fmt = f;
    fmtalloc.nfmt = i + 1;
    return 0;
}

int fmtinstall(int c, int (*f)(Fmt *)) {
    return fmtfmt_install(c, f);
}

static Fmts fmtfmt(int c) {
    Convfmt *p, *ep;

    ep = &fmtalloc.fmt[fmtalloc.nfmt];
    for (p = ep; p-- > fmtalloc.fmt;)
        if (p->c == c) return p->fmt;
    return __badfmt;
}

/* Locale defaults: '.' decimal, ',' thousands, groups of three. */
void fmtlocaleinit(Fmt *f, char *decimal, char *thousands, char *grouping) {
    if (decimal == 0 || decimal[0] == '\0') decimal = ".";
    if (thousands == 0) thousands = ",";
    if (grouping == 0) grouping = "\3";
    f->decimal = decimal;
    f->thousands = thousands;
    f->grouping = grouping;
}

/* ── dispatch ──────────────────────────────────────────────────────── */

void *__fmtdispatch(Fmt *f, void *fmt, int isrunes) {
    Rune rune, r;
    int i, n;

    f->flags = 0;
    f->width = f->prec = 0;

    for (;;) {
        if (isrunes) {
            r = *(Rune *)fmt;
            fmt = (Rune *)fmt + 1;
        } else {
            fmt = (char *)fmt + chartorune(&rune, (char *)fmt);
            r = rune;
        }
        f->r = r;
        switch (r) {
        case '\0':
            return 0;
        case '.':
            f->flags |= FmtWidth | FmtPrec;
            continue;
        case '0':
            if (!(f->flags & FmtWidth)) {
                f->flags |= FmtZero;
                continue;
            }
            /* fall through */
        case '1': case '2': case '3': case '4':
        case '5': case '6': case '7': case '8': case '9':
            i = 0;
            while (r >= '0' && r <= '9') {
                i = i * 10 + (int)r - '0';
                if (isrunes) {
                    r = *(Rune *)fmt;
                    fmt = (Rune *)fmt + 1;
                } else {
                    r = (Rune)*(char *)fmt;
                    fmt = (char *)fmt + 1;
                }
            }
            if (isrunes) fmt = (Rune *)fmt - 1;
            else fmt = (char *)fmt - 1;
        numflag:
            if (f->flags & FmtWidth) {
                f->flags |= FmtPrec;
                f->prec = i;
            } else {
                f->flags |= FmtWidth;
                f->width = i;
            }
            continue;
        case '*':
            i = va_arg(f->args, int);
            if (i < 0) {
                /* negative precision => ignore the precision */
                if (f->flags & FmtPrec) {
                    f->flags &= ~FmtPrec;
                    f->prec = 0;
                    continue;
                }
                i = -i;
                f->flags |= FmtLeft;
            }
            goto numflag;
        }
        n = (*fmtfmt((int)r))(f);
        if (n < 0) return 0;
        if (n == 0) return fmt;
    }
}

void *__fmtflush(Fmt *f, void *t, int len) {
    if (f->runes)
        f->nfmt += (int)((Rune *)t - (Rune *)f->to);
    else
        f->nfmt += (int)((char *)t - (char *)f->to);
    f->to = t;
    if (f->flush == 0 || (*f->flush)(f) == 0 ||
        (char *)f->to + len > (char *)f->stop) {
        f->stop = f->to;
        return 0;
    }
    return f->to;
}

/* ── dofmt ─────────────────────────────────────────────────────────── */

int dofmt(Fmt *f, char *fmt) {
    Rune rune, *rt, *rs;
    int r;
    char *t, *s;
    int n, nfmt;

    nfmt = f->nfmt;
    for (;;) {
        if (f->runes) {
            rt = (Rune *)f->to;
            rs = (Rune *)f->stop;
            while ((r = *(unsigned char *)fmt) && r != '%') {
                if (r < Runeself) fmt++;
                else {
                    fmt += chartorune(&rune, fmt);
                    r = (int)rune;
                }
                FMTRCHAR(f, rt, rs, (Rune)r);
            }
            fmt++;
            f->nfmt += (int)(rt - (Rune *)f->to);
            f->to = rt;
            if (!r) return f->nfmt - nfmt;
            f->stop = rs;
        } else {
            t = (char *)f->to;
            s = (char *)f->stop;
            while ((r = *(unsigned char *)fmt) && r != '%') {
                if (r < Runeself) {
                    FMTCHAR(f, t, s, (char)r);
                    fmt++;
                } else {
                    n = chartorune(&rune, fmt);
                    if (t + n > s) {
                        t = (char *)__fmtflush(f, t, n);
                        if (t != 0) s = (char *)f->stop;
                        else return -1;
                    }
                    while (n--) *t++ = *fmt++;
                }
            }
            fmt++;
            f->nfmt += (int)(t - (char *)f->to);
            f->to = t;
            if (!r) return f->nfmt - nfmt;
            f->stop = s;
        }

        fmt = (char *)__fmtdispatch(f, fmt, 0);
        if (fmt == 0) return -1;
    }
}

/* ── padding and block copy ────────────────────────────────────────── */

int __fmtpad(Fmt *f, int n) {
    char *t, *s;
    int i;

    t = (char *)f->to;
    s = (char *)f->stop;
    for (i = 0; i < n; i++) FMTCHAR(f, t, s, ' ');
    f->nfmt += (int)(t - (char *)f->to);
    f->to = t;
    return 0;
}

int __rfmtpad(Fmt *f, int n) {
    Rune *t, *s;
    int i;

    t = (Rune *)f->to;
    s = (Rune *)f->stop;
    for (i = 0; i < n; i++) FMTRCHAR(f, t, s, ' ');
    f->nfmt += (int)(t - (Rune *)f->to);
    f->to = t;
    return 0;
}

int __fmtcpy(Fmt *f, const void *vm, int n, int sz) {
    Rune *rt, *rs, r;
    char *t, *s, *m, *me;
    unsigned long fl;
    int nc, w;

    m = (char *)vm;
    me = m + sz;
    fl = f->flags;
    w = 0;
    if (fl & FmtWidth) w = f->width;
    if ((fl & FmtPrec) && n > f->prec) n = f->prec;
    if (f->runes) {
        if (!(fl & FmtLeft) && __rfmtpad(f, w - n) < 0) return -1;
        rt = (Rune *)f->to;
        rs = (Rune *)f->stop;
        for (nc = n; nc > 0; nc--) {
            r = *(unsigned char *)m;
            if (r < Runeself) m++;
            else if ((me - m) >= UTFmax || fullrune(m, (int)(me - m)))
                m += chartorune(&r, m);
            else break;
            FMTRCHAR(f, rt, rs, r);
        }
        f->nfmt += (int)(rt - (Rune *)f->to);
        f->to = rt;
        if (fl & FmtLeft && __rfmtpad(f, w - n) < 0) return -1;
    } else {
        if (!(fl & FmtLeft) && __fmtpad(f, w - n) < 0) return -1;
        t = (char *)f->to;
        s = (char *)f->stop;
        for (nc = n; nc > 0; nc--) {
            r = *(unsigned char *)m;
            if (r < Runeself) m++;
            else if ((me - m) >= UTFmax || fullrune(m, (int)(me - m)))
                m += chartorune(&r, m);
            else break;
            FMTRUNE(f, t, s, r);
        }
        f->nfmt += (int)(t - (char *)f->to);
        f->to = t;
        if (fl & FmtLeft && __fmtpad(f, w - n) < 0) return -1;
    }
    return 0;
}

int __fmtrcpy(Fmt *f, const void *vm, int n) {
    Rune r, *m, *me, *rt, *rs;
    char *t, *s;
    unsigned long fl;
    int w;

    m = (Rune *)vm;
    fl = f->flags;
    w = 0;
    if (fl & FmtWidth) w = f->width;
    if ((fl & FmtPrec) && n > f->prec) n = f->prec;
    if (f->runes) {
        if (!(fl & FmtLeft) && __rfmtpad(f, w - n) < 0) return -1;
        rt = (Rune *)f->to;
        rs = (Rune *)f->stop;
        for (me = m + n; m < me; m++) FMTRCHAR(f, rt, rs, *m);
        f->nfmt += (int)(rt - (Rune *)f->to);
        f->to = rt;
        if (fl & FmtLeft && __rfmtpad(f, w - n) < 0) return -1;
    } else {
        if (!(fl & FmtLeft) && __fmtpad(f, w - n) < 0) return -1;
        t = (char *)f->to;
        s = (char *)f->stop;
        for (me = m + n; m < me; m++) {
            r = *m;
            FMTRUNE(f, t, s, r);
        }
        f->nfmt += (int)(t - (char *)f->to);
        f->to = t;
        if (fl & FmtLeft && __fmtpad(f, w - n) < 0) return -1;
    }
    return 0;
}

/* ── verbs ─────────────────────────────────────────────────────────── */

int __charfmt(Fmt *f) {
    char x[1];

    x[0] = (char)va_arg(f->args, int);
    f->prec = 1;
    return __fmtcpy(f, (const char *)x, 1, 1);
}

int __runefmt(Fmt *f) {
    Rune x[1];

    x[0] = (Rune)va_arg(f->args, int);
    return __fmtrcpy(f, (const void *)x, 1);
}

int fmtstrcpy(Fmt *f, char *s) {
    int i, j;

    if (!s) return __fmtcpy(f, "<nil>", 5, 5);
    /* if precision is specified, make sure we don't wander off the end */
    if (f->flags & FmtPrec) {
        /* ANSI requires precision in bytes, not runes */
        for (i = 0; i < f->prec; i++)
            if (s[i] == 0) break;
        j = utfnlen(s, i);      /* won't print a partial rune at the end */
        return __fmtcpy(f, s, j, i);
    }
    return __fmtcpy(f, s, utflen(s), (int)strlen(s));
}

int __strfmt(Fmt *f) {
    char *s;

    s = va_arg(f->args, char *);
    return fmtstrcpy(f, s);
}

int fmtrunestrcpy(Fmt *f, Rune *s) {
    Rune *e;
    int n, p;

    if (!s) return __fmtcpy(f, "<nil>", 5, 5);
    if (f->flags & FmtPrec) {
        p = f->prec;
        for (n = 0; n < p; n++)
            if (s[n] == 0) break;
    } else {
        for (e = s; *e; e++)
            ;
        n = (int)(e - s);
    }
    return __fmtrcpy(f, s, n);
}

int __runesfmt(Fmt *f) {
    Rune *s;

    s = va_arg(f->args, Rune *);
    return fmtrunestrcpy(f, s);
}

int __percentfmt(Fmt *f) {
    Rune x[1];

    x[0] = f->r;
    f->prec = 1;
    return __fmtrcpy(f, (const void *)x, 1);
}

/* A digit is about to be emitted in e.g. %'d.  Report whether it would
 * overflow the current grouping so the caller emits a separator first. */
int __needsep(int *ndig, char **grouping) {
    int group;

    (*ndig)++;
    group = *(unsigned char *)*grouping;
    if (group == 0xFF || group == 0x7F || group == 0x00) return 0;
    if (*ndig > group) {
        if ((*grouping)[1] != '\0') (*grouping)++;
        *ndig = 1;
        return 1;
    }
    return 0;
}

int __ifmt(Fmt *f) {
    char buf[140], *p, *conv;
    uint64_t vu;
    unsigned long u;
    int neg, base, i, n, fl, w, isv;
    int ndig, len, excess, bytelen;
    char *grouping;
    char *thousands;

    neg = 0;
    fl = f->flags;
    isv = 0;
    vu = 0;
    u = 0;

    /* unsigned verbs for ANSI C */
    switch (f->r) {
    case 'o':
    case 'p':
    case 'u':
    case 'x':
    case 'X':
        fl |= FmtUnsigned;
        fl &= ~(FmtSign | FmtSpace);
        break;
    }

    if (f->r == 'p') {
        u = (unsigned long)va_arg(f->args, void *);
        f->r = 'x';
        fl |= FmtUnsigned;
    } else if (fl & FmtVLong) {
        isv = 1;
        if (fl & FmtUnsigned) vu = va_arg(f->args, uint64_t);
        else vu = (uint64_t)va_arg(f->args, int64_t);
    } else if (fl & FmtLong) {
        if (fl & FmtUnsigned) u = va_arg(f->args, unsigned long);
        else u = (unsigned long)va_arg(f->args, long);
    } else if (fl & FmtByte) {
        if (fl & FmtUnsigned) u = (unsigned char)va_arg(f->args, int);
        else u = (unsigned long)(char)va_arg(f->args, int);
    } else if (fl & FmtShort) {
        if (fl & FmtUnsigned) u = (unsigned short)va_arg(f->args, int);
        else u = (unsigned long)(short)va_arg(f->args, int);
    } else {
        if (fl & FmtUnsigned) u = va_arg(f->args, unsigned int);
        else u = (unsigned long)va_arg(f->args, int);
    }
    conv = "0123456789abcdef";
    grouping = "\4";        /* for hex, octal etc. */
    thousands = f->thousands;
    switch (f->r) {
    case 'd':
    case 'i':
    case 'u':
        base = 10;
        grouping = f->grouping;
        break;
    case 'X':
        conv = "0123456789ABCDEF";
        /* fall through */
    case 'x':
        base = 16;
        thousands = ":";
        break;
    case 'b':
        base = 2;
        thousands = ":";
        break;
    case 'o':
        base = 8;
        break;
    default:
        return -1;
    }
    if (!(fl & FmtUnsigned)) {
        if (isv && (int64_t)vu < 0) {
            vu = (uint64_t)(-(int64_t)vu);
            neg = 1;
        } else if (!isv && (long)u < 0) {
            u = (unsigned long)(-(long)u);
            neg = 1;
        }
    }
    p = buf + sizeof buf - 1;
    n = 0;          /* in runes */
    excess = 0;     /* bytes > runes */
    ndig = 0;
    len = utflen(thousands);
    bytelen = (int)strlen(thousands);
    if (isv) {
        while (vu) {
            i = (int)(vu % (uint64_t)base);
            vu /= (uint64_t)base;
            if ((fl & FmtComma) && n % 4 == 3) {
                *p-- = ',';
                n++;
            }
            if ((fl & FmtApost) && __needsep(&ndig, &grouping)) {
                n += len;
                excess += bytelen - len;
                p -= bytelen;
                memmove(p + 1, thousands, (size_t)bytelen);
            }
            *p-- = conv[i];
            n++;
        }
    } else {
        while (u) {
            i = (int)(u % (unsigned long)base);
            u /= (unsigned long)base;
            if ((fl & FmtComma) && n % 4 == 3) {
                *p-- = ',';
                n++;
            }
            if ((fl & FmtApost) && __needsep(&ndig, &grouping)) {
                n += len;
                excess += bytelen - len;
                p -= bytelen;
                memmove(p + 1, thousands, (size_t)bytelen);
            }
            *p-- = conv[i];
            n++;
        }
    }
    if (n == 0) {
        /* "The result of converting a zero value with a precision of zero
         * is no characters."  ANSI */
        if (!(fl & FmtPrec) || f->prec != 0 ||
            (f->r == 'o' && (fl & FmtSharp))) {
            *p-- = '0';
            n = 1;
            if (fl & FmtApost) __needsep(&ndig, &grouping);
        }
        /* zero values don't get 0x */
        if (f->r == 'x' || f->r == 'X') fl &= ~FmtSharp;
    }
    for (w = f->prec; n < w && p > buf + 3; n++) {
        if ((fl & FmtApost) && __needsep(&ndig, &grouping)) {
            n += len;
            excess += bytelen - len;
            p -= bytelen;
            memmove(p + 1, thousands, (size_t)bytelen);
        }
        *p-- = '0';
    }
    if (neg || (fl & (FmtSign | FmtSpace))) n++;
    if (fl & FmtSharp) {
        if (base == 16) n += 2;
        else if (base == 8) {
            if (p[1] == '0') fl &= ~FmtSharp;
            else n++;
        }
    }
    if ((fl & FmtZero) && !(fl & (FmtLeft | FmtPrec))) {
        w = 0;
        if (fl & FmtWidth) w = f->width;
        for (; n < w && p > buf + 3; n++) {
            if ((fl & FmtApost) && __needsep(&ndig, &grouping)) {
                n += len;
                excess += bytelen - len;
                p -= bytelen;
                memmove(p + 1, thousands, (size_t)bytelen);
            }
            *p-- = '0';
        }
        f->flags &= ~FmtWidth;
    }
    if (fl & FmtSharp) {
        if (base == 16) *p-- = (char)f->r;
        if (base == 16 || base == 8) *p-- = '0';
    }
    if (neg) *p-- = '-';
    else if (fl & FmtSign) *p-- = '+';
    else if (fl & FmtSpace) *p-- = ' ';
    f->flags &= ~FmtPrec;
    return __fmtcpy(f, p + 1, n, n + excess);
}

int __countfmt(Fmt *f) {
    void *p;
    unsigned long fl;

    fl = f->flags;
    p = va_arg(f->args, void *);
    if (fl & FmtVLong) *(int64_t *)p = f->nfmt;
    else if (fl & FmtLong) *(long *)p = f->nfmt;
    else if (fl & FmtByte) *(char *)p = (char)f->nfmt;
    else if (fl & FmtShort) *(short *)p = (short)f->nfmt;
    else *(int *)p = f->nfmt;
    return 0;
}

int __flagfmt(Fmt *f) {
    switch (f->r) {
    case ',': f->flags |= FmtComma; break;
    case '-': f->flags |= FmtLeft; break;
    case '+': f->flags |= FmtSign; break;
    case '#': f->flags |= FmtSharp; break;
    case '\'': f->flags |= FmtApost; break;
    case ' ': f->flags |= FmtSpace; break;
    case 'u': f->flags |= FmtUnsigned; break;
    case 'h':
        if (f->flags & FmtShort) f->flags |= FmtByte;
        f->flags |= FmtShort;
        break;
    case 'L': f->flags |= FmtLDouble; break;
    case 'l':
        if (f->flags & FmtLong) f->flags |= FmtVLong;
        f->flags |= FmtLong;
        break;
    }
    return 1;
}

int __badfmt(Fmt *f) {
    char x[2 + UTFmax];
    int n;

    x[0] = '%';
    n = 1 + runetochar(x + 1, &f->r);
    x[n++] = '%';
    f->prec = n;
    __fmtcpy(f, (const void *)x, n, n);
    return 0;
}

int __errfmt(Fmt *f) {
    /* Upstream prints the per-process errstr; this libc has no errstr, so
     * an unhandled %r renders as `%r%` rather than lying.
     * ponytail: replace with strerror(errno) once errno exists here. */
    return __badfmt(f);
}

/* ── nested formatting into an existing Fmt ────────────────────────── */

int fmtrune(Fmt *f, int r) {
    Rune *rt;
    char *t;
    int n;

    if (f->runes) {
        rt = (Rune *)f->to;
        FMTRCHAR(f, rt, f->stop, (Rune)r);
        f->to = rt;
        n = 1;
    } else {
        t = (char *)f->to;
        FMTRUNE(f, t, f->stop, r);
        n = (int)(t - (char *)f->to);
        f->to = t;
    }
    f->nfmt += n;
    return 0;
}

int fmtprint(Fmt *f, char *fmt, ...) {
    va_list va;
    int n;

    f->flags = 0;
    f->width = 0;
    f->prec = 0;
    VA_COPY(va, f->args);
    VA_END(f->args);
    va_start(f->args, fmt);
    n = dofmt(f, fmt);
    va_end(f->args);
    f->flags = 0;
    f->width = 0;
    f->prec = 0;
    VA_COPY(f->args, va);
    VA_END(va);
    if (n >= 0) return 0;
    return n;
}

int fmtvprint(Fmt *f, char *fmt, va_list args) {
    va_list va;
    int n;

    f->flags = 0;
    f->width = 0;
    f->prec = 0;
    VA_COPY(va, f->args);
    VA_END(f->args);
    VA_COPY(f->args, args);
    n = dofmt(f, fmt);
    f->flags = 0;
    f->width = 0;
    f->prec = 0;
    VA_END(f->args);
    VA_COPY(f->args, va);
    VA_END(va);
    if (n >= 0) return 0;
    return n;
}
