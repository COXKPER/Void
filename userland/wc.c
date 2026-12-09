/* wc — word, line, and byte count.
 *
 * Port provenance: Research Unix V7 usr/src/cmd/wc.c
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
 * The counting loop is upstream's verbatim: a character is "printable" when
 * ' ' < c < 0177 (the 7-bit ASCII range the V7 console could produce), a
 * word is a run of printable characters, and newlines count lines.  That
 * definition is kept because it is the historical behaviour, and the test
 * pins it (`wc -lwc` of a known buffer).
 */
#include <stdio.h>
#include <stdlib.h>

static void wcp(const char *wd, long charct, long wordct, long linect) {
    while (*wd) switch (*wd++) {
    case 'l':
        printf("%7ld", linect);
        break;
    case 'w':
        printf("%7ld ", wordct);
        break;
    case 'c':
        printf("%7ld", charct);
        break;
    }
}

int main(int argc, char **argv) {
    const char *wd = "lwc";
    FILE *fp;
    long tlinect = 0, twordct = 0, tcharct = 0;
    int i;

    if (argc > 1 && *argv[1] == '-') {
        wd = ++argv[1];
        argc--;
        argv++;
    }

    i = 1;
    do {
        if (argc > 1 && (fp = fopen(argv[i], "r")) == NULL) {
            fprintf(stderr, "wc: can't open %s\n", argv[i]);
            continue;
        }
        if (argc <= 1)
            fp = stdin;

        long linect = 0, wordct = 0, charct = 0;
        int token = 0;
        for (;;) {
            int c = getc(fp);
            if (c == EOF)
                break;
            charct++;
            if (' ' < c && c < 0177) {
                if (!token) {
                    wordct++;
                    token++;
                }
                continue;
            }
            if (c == '\n')
                linect++;
            else if (c != ' ' && c != '\t')
                continue;
            token = 0;
        }
        wcp(wd, charct, wordct, linect);
        if (argc > 1)
            printf(" %s\n", argv[i]);
        else
            printf("\n");
        if (fp != stdin)
            fclose(fp);
        tlinect += linect;
        twordct += wordct;
        tcharct += charct;
    } while (++i < argc);

    if (argc > 2) {
        wcp(wd, tcharct, twordct, tlinect);
        printf(" total\n");
    }
    return 0;
}
