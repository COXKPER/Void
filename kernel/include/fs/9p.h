/* VoidOS — 9P2000 wire codec (kernel side)
 *
 * Port provenance: Plan 9 / plan9port `include/fcall.h` and
 * `src/lib9/conv{S2M,M2S,D2M,M2D}.c`
 *   Copyright (c) 2002-2006 by Lucent Technologies.
 *   Portions Copyright (c) 2004 Google Inc.
 *   Permission to use, copy, modify, and distribute this software for any
 *   purpose without fee is hereby granted, provided that this entire notice
 *   is included in all copies of any software which is or includes a copy
 *   or modification of this software.
 *
 * The wire format is byte-for-byte 9P2000: every integer is little-endian
 * on the wire (9P is defined as little-endian regardless of host), strings
 * are a 16-bit byte count followed by that many bytes with no NUL, and each
 * message starts with its own total size (u32) not counting itself.
 *
 * Deliberate simplifications over upstream (each marked in 9p.c):
 *   - No 9P2000.u extension fields (errornum/uidnum/extension): 9P2000 only.
 *   - No Topenfd/Ropenfd (a Plan 9 private extension used for fd passing).
 *   - Decode aliases strings directly into the caller's buffer, exactly as
 *     convM2S does, so the buffer must outlive the Fcall.
 */
#ifndef VOID_FS_9P_H
#define VOID_FS_9P_H 1

#include <void/types.h>

/* ── sizes ────────────────────────────────────────────────────────────── */
#define P9_BIT8SZ   1
#define P9_BIT16SZ  2
#define P9_BIT32SZ  4
#define P9_BIT64SZ  8
#define P9_QIDSZ    (P9_BIT8SZ + P9_BIT32SZ + P9_BIT64SZ)   /* 13 */

/* After the leading 16-bit count: type/vers/path + mode/atime/mtime/length
 * and four 16-bit string counts (name/uid/gid/muid). */
#define P9_STATFIXLEN (P9_BIT16SZ + P9_QIDSZ + 5 * P9_BIT16SZ + 4 * P9_BIT32SZ + P9_BIT64SZ)

#define P9_MAXWELEM     16
#define P9_VERSION      "9P2000"
#define P9_NOTAG        ((uint16_t)~0U)
#define P9_NOFID        ((uint32_t)~0U)
#define P9_IOHDRSZ      24      /* ample room for Twrite/Rread header */

/* qid.type bits */
#define P9_QTDIR    0x80
#define P9_QTAPPEND 0x40
#define P9_QTEXCL   0x20
#define P9_QTMOUNT  0x10
#define P9_QTAUTH   0x08
#define P9_QTTMP    0x04
#define P9_QTSYMLINK 0x02
#define P9_QTFILE   0x00

/* ── message types ────────────────────────────────────────────────────── */
enum {
    P9_TVERSION = 100, P9_RVERSION,
    P9_TAUTH    = 102, P9_RAUTH,
    P9_TATTACH  = 104, P9_RATTACH,
    P9_TERROR   = 106, P9_RERROR,
    P9_TFLUSH   = 108, P9_RFLUSH,
    P9_TWALK    = 110, P9_RWALK,
    P9_TOPEN    = 112, P9_ROPEN,
    P9_TCREATE  = 114, P9_RCREATE,
    P9_TREAD    = 116, P9_RREAD,
    P9_TWRITE   = 118, P9_RWRITE,
    P9_TCLUNK   = 120, P9_RCLUNK,
    P9_TREMOVE  = 122, P9_RREMOVE,
    P9_TSTAT    = 124, P9_RSTAT,
    P9_TWSTAT   = 126, P9_RWSTAT,
};

typedef struct {
    uint8_t  type;
    uint32_t vers;
    uint64_t path;
} p9_qid_t;

/* Mirrors plan9port's struct Fcall field-for-field (minus the .u extras). */
typedef struct {
    uint8_t  type;
    uint32_t fid;
    uint16_t tag;
    uint32_t msize;         /* Tversion, Rversion            */
    char    *version;       /* Tversion, Rversion            */
    uint16_t oldtag;        /* Tflush                        */
    char    *ename;         /* Rerror                        */
    p9_qid_t qid;           /* Rattach, Ropen, Rcreate       */
    uint32_t iounit;        /* Ropen, Rcreate                */
    p9_qid_t aqid;          /* Rauth                         */
    uint32_t afid;          /* Tauth, Tattach                */
    char    *uname;         /* Tauth, Tattach                */
    char    *aname;         /* Tauth, Tattach                */
    uint32_t perm;          /* Tcreate                       */
    char    *name;          /* Tcreate                       */
    uint8_t  mode;          /* Tcreate, Topen                */
    uint32_t newfid;        /* Twalk                         */
    uint16_t nwname;        /* Twalk                         */
    char    *wname[P9_MAXWELEM];   /* Twalk                  */
    uint16_t nwqid;         /* Rwalk                         */
    p9_qid_t wqid[P9_MAXWELEM];    /* Rwalk                  */
    uint64_t offset;        /* Tread, Twrite                 */
    uint32_t count;         /* Tread, Twrite, Rread          */
    char    *data;          /* Twrite, Rread                 */
    uint16_t nstat;         /* Twstat, Rstat                 */
    uint8_t *stat;          /* Twstat, Rstat                 */
} p9_fcall_t;

/* struct Dir (plan9port include/libc.h): the Rstat payload. */
typedef struct {
    uint16_t  type;     /* server type  */
    uint32_t  dev;      /* server subtype */
    p9_qid_t  qid;
    uint32_t  mode;
    uint32_t  atime;
    uint32_t  mtime;
    uint64_t  length;
    char     *name;
    char     *uid;
    char     *gid;
    char     *muid;
} p9_dir_t;

/* ── codec ────────────────────────────────────────────────────────────── */

/* Bytes p9_encode() will write for `f`, or 0 if the type/fields are bad.
 * This is the frame's total length, which the 9P size field itself carries
 * (the size field counts itself). */
uint32_t p9_size(const p9_fcall_t *f);

/* Encode `f` into `buf`. Returns bytes written, or 0 when the buffer is too
 * small or the message is not encodable (never writes a partial message). */
uint32_t p9_encode(const p9_fcall_t *f, uint8_t *buf, uint32_t nbuf);

/* Decode one message from `buf`. Returns the frame's total length (the value
 * of its leading size field, which counts itself), or 0 if the message is
 * malformed or truncated. Strings are
 * aliased into `buf` — upstream's gstring() shifts each one over its own
 * length prefix to plant a NUL — so `buf` must be writable and must outlive
 * the decoded Fcall. */
uint32_t p9_decode(uint8_t *buf, uint32_t nbuf, p9_fcall_t *f);

/* struct Dir codec (convD2M / convM2D / statcheck analogues).
 * p9_stat_encode: returns bytes written or 0. p9_stat_decode: returns bytes
 * consumed or 0; strings alias into `buf`. p9_stat_check: 0 if `buf[0..nbuf]`
 * is a well-formed stat buffer (size field matches, string lengths add up). */
uint32_t p9_stat_encode(const p9_dir_t *d, uint8_t *buf, uint32_t nbuf);
uint32_t p9_stat_decode(uint8_t *buf, uint32_t nbuf, p9_dir_t *d);
int      p9_stat_check(const uint8_t *buf, uint32_t nbuf);

/* Kernel self-check over the codec.  Returns the number of failures (0 =
 * all checks passed) and prints an `[9P]` summary line. */
uint32_t p9_selftest(void);

#endif /* VOID_FS_9P_H */
