/* echo — write arguments to standard output.
 *
 * Port provenance: Research Unix V7 usr/src/cmd/echo.c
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
 * Upstream's own comment (V7 echo.c) records that `-n` was later superseded
 * by the escape-honouring BSD echo; the V7 body is kept verbatim, `-n`
 * included, because it is the behaviour the V7 manual page documents.
 */
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    int i, nflg = 0;

    if (argc > 1 && argv[1][0] == '-' && argv[1][1] == 'n') {
        nflg++;
        argc--;
        argv++;
    }
    for (i = 1; i < argc; i++) {
        fputs(argv[i], stdout);
        if (i < argc - 1)
            putchar(' ');
    }
    if (nflg == 0)
        putchar('\n');
    return 0;
}
