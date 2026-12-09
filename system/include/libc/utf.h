/* VoidOS — libutf interface (Plan 9 rune codec)
 *
 * Port provenance: plan9port `include/utf.h`.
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
#ifndef LIBC_UTF_H
#define LIBC_UTF_H 1

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned int Rune;          /* 32 bits */

enum {
    UTFmax      = 4,                /* maximum bytes per rune        */
    Runesync    = 0x80,             /* cannot represent part of a UTF sequence */
    Runeself    = 0x80,             /* rune and UTF sequences are the same */
    Runeerror   = 0xFFFD,           /* decoding error in UTF         */
    Runemax     = 0x10FFFF,         /* maximum rune value            */
};

/* Decode one rune from str.  Returns the number of bytes consumed (1..4);
 * an invalid or truncated sequence yields Runeerror in 1 byte.  Reads up to
 * UTFmax bytes past the lead byte, so str must have that much readable. */
int chartorune(Rune *rune, const char *str);

/* Encode rune into str (up to UTFmax bytes).  Returns the byte count. */
int runetochar(char *str, const Rune *rune);

/* Number of bytes rune c needs; runelen is the single-rune case of
 * runenlen, which counts a whole Rune array. */
int runelen(long c);
int runenlen(const Rune *r, int nrune);

/* True when str[0..n) holds a complete UTF sequence. */
int fullrune(const char *str, int n);

/* Rune count of a NUL-terminated string / of the first m bytes of one.
 * utfnlen stops before a partial sequence at the end of the span. */
int utflen(const char *s);
int utfnlen(const char *s, long m);

#ifdef __cplusplus
}
#endif

#endif /* LIBC_UTF_H */
