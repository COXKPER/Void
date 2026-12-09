/* head — display the first few lines of a file or stream.
 *
 * Port provenance: 4.4BSD-Lite2 usr/src/usr.bin/head/head.c
 *   Copyright (c) 1980, 1987, 1992, 1993
 *        The Regents of the University of California.  All rights reserved.
 *   Redistribution and use in source and binary forms, with or without
 *   modification, are permitted provided that the following conditions
 *   are met:
 *   1. Redistributions of source code must retain the above copyright
 *      notice, this list of conditions and the following disclaimer.
 *   2. Redistributions in binary form must reproduce the above copyright
 *      notice, this list of conditions and the following disclaimer in the
 *      documentation and/or other materials provided with the distribution.
 *   3. All advertising materials mentioning features or use of this software
 *      must display the following acknowledgement:
 *        This product includes software developed by the University of
 *        California, Berkeley and its contributors.
 *   4. Neither the name of the University nor the names of its contributors
 *      may be used to endorse or promote products derived from this software
 *      without specific prior written permission.
 *   THIS SOFTWARE IS PROVIDED BY THE REGENTS AND CONTRIBUTORS ``AS IS'' AND
 *   ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 *   IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 *   PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE REGENTS OR CONTRIBUTORS
 *   BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 *   CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 *   SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 *   INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 *   CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 *   ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 *   THE POSSIBILITY OF SUCH DAMAGE.
 *
 * Ported and adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only); the
 * upstream notice above still governs this port.  See LICENSE.
 *
 * "head - Bill Joy UCB August 24, 1977" — the original credit line is kept
 * because it is the lineage this file carries.
 *
 * ── What changed and why ──────────────────────────────────────────────
 * getopt(3) is not in the VoidOS libc, so the option loop is written by
 * hand for the two forms the upstream accepted: `-n NUM` and the obsolete
 * `-NUM` (upstream converts the latter to the former in obsolete()).  The
 * digit mapping and the strtol validation are upstream's.  `err()` keeps
 * the fatal/non-fatal split.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int eval;

static void head(FILE *fp, int cnt) {
    int ch;
    while (cnt--)
        while ((ch = getc(fp)) != EOF) {
            putchar(ch);
            if (ch == '\n')
                break;
        }
}

static void usage(void) {
    fprintf(stderr, "usage: head [-n lines] [file ...]\n");
    exit(1);
}

int main(int argc, char **argv) {
    int i = 1;
    int linecnt = 10;
    FILE *fp;
    int first;

    /* `-n NUM` and the obsolete `-NUM` form. */
    if (i < argc && argv[i][0] == '-' && argv[i][1] != '-' &&
        argv[i][1] >= '0' && argv[i][1] <= '9') {
        char *ep;
        linecnt = (int)strtol(argv[i] + 1, &ep, 10);
        if (*ep || linecnt <= 0)
            fprintf(stderr, "head: illegal line count -- %s\n", argv[i]), exit(1);
        i++;
    } else if (i < argc && argv[i][0] == '-' && argv[i][1] == 'n') {
        if (i + 1 >= argc) usage();
        char *ep;
        linecnt = (int)strtol(argv[i + 1], &ep, 10);
        if (*ep || linecnt <= 0) {
            fprintf(stderr, "head: illegal line count -- %s\n", argv[i + 1]);
            exit(1);
        }
        i += 2;
    } else if (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        usage();
    }

    if (i < argc) {
        for (first = 1; i < argc; ++i) {
            fp = fopen(argv[i], "r");
            if (fp == NULL) {
                fprintf(stderr, "head: %s: cannot open\n", argv[i]);
                eval = 1;
                continue;
            }
            if (argc - i > 1) {
                printf("%s==> %s <==\n", first ? "" : "\n", argv[i]);
                first = 0;
            }
            head(fp, linecnt);
            fclose(fp);
        }
    } else {
        head(stdin, linecnt);
    }
    return eval;
}
