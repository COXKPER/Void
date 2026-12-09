/* basename — strip directory and optional suffix from a pathname.
 *
 * Port provenance: Research Unix V7 usr/src/cmd/basename.c
 *   Copyright (c) 1979 The Regents of the University of California.
 *   All rights reserved.
 *
 *   Caldera Ancient Unix License (see /usr/src/LICENSE in the V7 tree):
 *   Permission to use, copy, modify, and distribute this software for any
 *   purpose with or without fee is hereby granted, provided that the above
 *   copyright notice and this permission notice appear in all copies.
 *
 * Ported and adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only); the
 * upstream notice above still governs this port.  See LICENSE.
 *
 * The pointer walk is upstream's verbatim: p2 trails the last '/' seen in
 * p1, and the optional suffix is stripped from the tail only if it matches
 * the end exactly.  p1/p2 are declared `char *` (not register/char-star) so
 * the loop reads exactly as V7 wrote it.
 */
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    char *p1, *p2, *p3;

    if (argc < 2) {
        putchar('\n');
        return 1;
    }
    p1 = argv[1];
    p2 = p1;
    while (*p1) {
        if (*p1++ == '/')
            p2 = p1;
    }
    if (argc > 2) {
        for (p3 = argv[2]; *p3; p3++)
            ;
        while (p1 > p2 && p3 > argv[2])
            if (*--p3 != *--p1)
                goto output;
        *p1 = '\0';
    }
output:
    fputs(p2, stdout);
    putchar('\n');
    return 0;
}
