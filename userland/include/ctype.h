/* VoidOS — <ctype.h> for freestanding userland (C locale only)
 *
 * Implemented as macros over the ASCII range rather than a table: the
 * shell and the ported utilities only ever classify ASCII, and macros keep
 * the freestanding build free of an extra object.
 *
 * Adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only).  See LICENSE.
 */
#ifndef VOID_USERLAND_CTYPE_H
#define VOID_USERLAND_CTYPE_H 1

int isalpha(int c);
int isdigit(int c);
int isalnum(int c);
int isspace(int c);
int isupper(int c);
int islower(int c);
int isxdigit(int c);
int isprint(int c);
int iscntrl(int c);
int ispunct(int c);
int isgraph(int c);
int isblank(int c);
int toupper(int c);
int tolower(int c);

#endif /* VOID_USERLAND_CTYPE_H */
