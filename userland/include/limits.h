/* VoidOS — <limits.h> for freestanding userland
 *
 * int is 32-bit and long/pointer are 64-bit on the x86_64 SysV ABI, so
 * these are the x86_64 LP64 values.  gcc's own stdint.h is the authority
 * for the exact widths; this header only spells out the POSIX names osh
 * and the ported utilities reference.
 *
 * Adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only).  See LICENSE.
 */
#ifndef VOID_USERLAND_LIMITS_H
#define VOID_USERLAND_LIMITS_H 1

#define CHAR_BIT   8
#define SCHAR_MIN  (-128)
#define SCHAR_MAX  127
#define UCHAR_MAX  255
#define CHAR_MIN   SCHAR_MIN
#define CHAR_MAX   SCHAR_MAX
#define SHRT_MIN   (-32768)
#define SHRT_MAX   32767
#define USHRT_MAX  65535
#define INT_MIN    (-2147483647 - 1)
#define INT_MAX    2147483647
#define UINT_MAX   4294967295U
#define LONG_MIN   (-9223372036854775807L - 1)
#define LONG_MAX   9223372036854775807L
#define ULONG_MAX  18446744073709551615UL
#define LLONG_MIN  LONG_MIN
#define LLONG_MAX  LONG_MAX
#define ULLONG_MAX ULONG_MAX

/* POSIX minima the shell relies on. */
#define PATH_MAX   512
#define NAME_MAX   96
#define ARG_MAX    4096
#define OPEN_MAX   16
#define PIPE_BUF   4096

#endif /* VOID_USERLAND_LIMITS_H */
