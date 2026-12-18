/* VoidOS — minimal stdlib surface for ported V7/BSD userland utilities
 *
 * `strtol` and `exit` are the only two the vintage utilities needed that
 * libfmt/libvoid do not already provide.  The shape follows V7's
 * usr/src/libc/gen/atof.c/getenv.c conventions (a permissive numeric parse
 * that leaves *end pointing at the first unparsed byte), and exit() is the
 * classic "terminate with this status and never return".
 *
 * Adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only).  See LICENSE.
 */
#ifndef VOID_USERLAND_STDLIB_H
#define VOID_USERLAND_STDLIB_H 1

#include <stddef.h>

/* Parse a signed long from `s` in `base` (0 or 2..36; 0 auto-detects a 0x/0
 * prefix).  Skips leading whitespace, honours an optional sign, and stores
 * the first unconsumed byte in *end (when end is non-NULL).  Returns 0 when
 * no digits were consumed, exactly as the C standard requires. */
long strtol(const char *s, char **end, int base);
long long strtoll(const char *s, char **end, int base);
int atoi(const char *s);
long atol(const char *s);
long long atoll(const char *s);
void *malloc(size_t n);
char *mkdtemp(char *template);
int mkstemp(char *template);
void *realloc(void *p, size_t n);
void free(void *p);
int atexit(void (*fn)(void));
void qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *));
char *getenv(const char *name);
int setenv(const char *name, const char *value, int overwrite);
int unsetenv(const char *name);

/* Terminate the process with `status` (never returns). */
void exit(int status);
void __libc_set_environ(char **envp);

#endif /* VOID_USERLAND_STDLIB_H */
