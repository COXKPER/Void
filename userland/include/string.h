/* VoidOS — <string.h> for ported userland utilities
 *
 * The ported V7/BSD sources include <string.h> (or <strings.h> in the oldest
 * ones) and use only strlen/strcmp/strcpy/strncpy/memset/memcpy.  The
 * implementations live in system/libc/mem.c, shared by every userland
 * binary; this header is the name the vintage sources expect.
 *
 * Adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only).  See LICENSE.
 */
#ifndef VOID_USERLAND_STRING_H
#define VOID_USERLAND_STRING_H 1

#include <libc/string.h>
int strcasecmp(const char *a, const char *b);
char *strchr(const char *s, int c);
char *strrchr(const char *s, int c);
char *strstr(const char *haystack, const char *needle);
void *memchr(const void *s, int c, size_t n);
char *strerror(int errnum);

#endif /* VOID_USERLAND_STRING_H */
