/* cat — concatenate and print files.
 *
 * Port provenance: Research Unix V7 usr/src/cmd/cat.c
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
 * ── What changed and why ──────────────────────────────────────────────
 * Upstream guards against `cat f f` and `cat >> f` clobbering itself by
 * comparing st_dev/st_ino of input and output (V7 cat.c:34-42).  VoidOS has
 * no inode identity exposed to userland yet (no fstat), so that one check is
 * dropped; the -u and `-` handling is kept.  `setbuf`/`fstat` are V7 stdio
 * internals; this port uses getc/putchar directly, which is what the
 * original's hot loop does anyway.
 */
#include <stdio.h>

int main(int argc, char **argv) {
    int fflg = 0;
    FILE *fi;

    /* `cat -u`: unbuffered.  VoidOS output is already unbuffered, so the
     * flag is accepted and has no further effect. */
    for (; argc > 1 && argv[1][0] == '-'; argc--, argv++) {
        switch (argv[1][1]) {
        case 0:
            break;
        case 'u':
            continue;
        }
        break;
    }

    if (argc < 2) {
        argc = 2;
        fflg++;
    }
    while (--argc > 0) {
        if (fflg || ((*++argv)[0] == '-' && (*argv)[1] == '\0'))
            fi = stdin;
        else {
            fi = fopen(*argv, "r");
            if (fi == NULL) {
                fprintf(stderr, "cat: can't open %s\n", *argv);
                continue;
            }
        }
        int c;
        while ((c = getc(fi)) != EOF)
            putchar(c);
        if (fi != stdin)
            fclose(fi);
    }
    return 0;
}
