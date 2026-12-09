/* VoidOS — 9P2000 wire codec implementation
 *
 * Port provenance: plan9port `src/lib9/convS2M.c`, `convM2S.c`, `convD2M.c`,
 * `convM2D.c`.
 *   Copyright (c) 2002-2006 by Lucent Technologies.
 *   Portions Copyright (c) 2004 Google Inc.
 *   (Lucent permissive licence; the notice is reproduced in fs/9p.h.)
 *
 * switch bodies follow upstream's order so a diff against plan9port stays
 * readable.  What changed: host `char*`/`uint` became fixed-width types,
 * memmove became a local bounded copy, and the decode path is in-place
 * aliasing (exactly what upstream gstring() already does).
 *
 * ponytail: no Topenfd/Ropenfd and no 9P2000.u fields. Add them if a server
 * ever needs fd passing or the .u errornum convention.
 */
#include <fs/9p.h>
#include <dev/serial.h>

/* ── byte order (9P is little-endian on the wire) ─────────────────────── */
static uint16_t gbit16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t gbit32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t gbit64(const uint8_t *p) {
    return (uint64_t)gbit32(p) | ((uint64_t)gbit32(p + 4) << 32);
}

static void pbit16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void pbit32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;         p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void pbit64(uint8_t *p, uint64_t v) {
    pbit32(p, (uint32_t)v);
    pbit32(p + 4, (uint32_t)(v >> 32));
}

static void kcopy(void *dst, const void *src, uint64_t n) {
    uint8_t *d = dst;
    const uint8_t *s = src;
    while (n--) *d++ = *s++;
}

static uint64_t kstrnlen(const char *s) {
    uint64_t n = 0;
    if (!s) return 0;
    while (s[n]) n++;
    return n;
}

/* ── encode ───────────────────────────────────────────────────────────── */

static uint8_t *put_string(uint8_t *p, const char *s) {
    if (!s) { pbit16(p, 0); return p + P9_BIT16SZ; }
    uint64_t n = kstrnlen(s);
    if (n > 0xFFFF) n = 0xFFFF;
    pbit16(p, (uint16_t)n);
    p += P9_BIT16SZ;
    kcopy(p, s, n);
    return p + n;
}

static uint8_t *put_qid(uint8_t *p, const p9_qid_t *q) {
    p[0] = q->type;
    pbit32(p + 1, q->vers);
    pbit64(p + 5, q->path);
    return p + P9_QIDSZ;
}

static uint32_t string_size(const char *s) {
    return s ? (uint32_t)(P9_BIT16SZ + kstrnlen(s)) : P9_BIT16SZ;
}

uint32_t p9_size(const p9_fcall_t *f) {
    uint32_t n;
    if (!f) return 0;

    n = P9_BIT32SZ + P9_BIT8SZ + P9_BIT16SZ;   /* size, type, tag */

    switch (f->type) {
    default: return 0;

    case P9_TVERSION:
        n += P9_BIT32SZ + string_size(f->version); break;
    case P9_TFLUSH:
        n += P9_BIT16SZ; break;
    case P9_TAUTH:
        n += P9_BIT32SZ + string_size(f->uname) + string_size(f->aname); break;
    case P9_TATTACH:
        n += P9_BIT32SZ + P9_BIT32SZ + string_size(f->uname)
           + string_size(f->aname); break;
    case P9_TWALK:
        n += P9_BIT32SZ + P9_BIT32SZ + P9_BIT16SZ;
        if (f->nwname > P9_MAXWELEM) return 0;
        for (uint32_t i = 0; i < f->nwname; i++) n += string_size(f->wname[i]);
        break;
    case P9_TOPEN:
        n += P9_BIT32SZ + P9_BIT8SZ; break;
    case P9_TCREATE:
        n += P9_BIT32SZ + string_size(f->name) + P9_BIT32SZ + P9_BIT8SZ; break;
    case P9_TREAD:
        n += P9_BIT32SZ + P9_BIT64SZ + P9_BIT32SZ; break;
    case P9_TWRITE:
        n += P9_BIT32SZ + P9_BIT64SZ + P9_BIT32SZ + f->count; break;
    case P9_TCLUNK:
    case P9_TREMOVE:
    case P9_TSTAT:
        n += P9_BIT32SZ; break;
    case P9_TWSTAT:
        n += P9_BIT32SZ + P9_BIT16SZ + f->nstat; break;

    case P9_RVERSION:
        n += P9_BIT32SZ + string_size(f->version); break;
    case P9_RERROR:
        n += string_size(f->ename); break;
    case P9_RFLUSH:
        break;
    case P9_RAUTH:
    case P9_RATTACH:
        n += P9_QIDSZ; break;
    case P9_RWALK:
        if (f->nwqid > P9_MAXWELEM) return 0;
        n += P9_BIT16SZ + (uint32_t)f->nwqid * P9_QIDSZ; break;
    case P9_ROPEN:
    case P9_RCREATE:
        n += P9_QIDSZ + P9_BIT32SZ; break;
    case P9_RREAD:
        n += P9_BIT32SZ + f->count; break;
    case P9_RWRITE:
        n += P9_BIT32SZ; break;
    case P9_RCLUNK:
    case P9_RREMOVE:
    case P9_RWSTAT:
        break;
    case P9_RSTAT:
        n += P9_BIT16SZ + f->nstat; break;
    }
    return n;
}

uint32_t p9_encode(const p9_fcall_t *f, uint8_t *buf, uint32_t nbuf) {
    uint32_t size = p9_size(f);
    if (!buf || size == 0 || size > nbuf) return 0;

    uint8_t *p = buf;
    pbit32(p, size); p += P9_BIT32SZ;
    p[0] = f->type;  p += P9_BIT8SZ;
    pbit16(p, f->tag); p += P9_BIT16SZ;

    switch (f->type) {
    default: return 0;

    case P9_TVERSION:
        pbit32(p, f->msize); p += P9_BIT32SZ;
        p = put_string(p, f->version);
        break;
    case P9_TFLUSH:
        pbit16(p, f->oldtag); p += P9_BIT16SZ;
        break;
    case P9_TAUTH:
        pbit32(p, f->afid); p += P9_BIT32SZ;
        p = put_string(p, f->uname);
        p = put_string(p, f->aname);
        break;
    case P9_TATTACH:
        pbit32(p, f->fid);  p += P9_BIT32SZ;
        pbit32(p, f->afid); p += P9_BIT32SZ;
        p = put_string(p, f->uname);
        p = put_string(p, f->aname);
        break;
    case P9_TWALK:
        pbit32(p, f->fid);    p += P9_BIT32SZ;
        pbit32(p, f->newfid); p += P9_BIT32SZ;
        pbit16(p, f->nwname); p += P9_BIT16SZ;
        for (uint32_t i = 0; i < f->nwname; i++) p = put_string(p, f->wname[i]);
        break;
    case P9_TOPEN:
        pbit32(p, f->fid); p += P9_BIT32SZ;
        p[0] = f->mode;    p += P9_BIT8SZ;
        break;
    case P9_TCREATE:
        pbit32(p, f->fid); p += P9_BIT32SZ;
        p = put_string(p, f->name);
        pbit32(p, f->perm); p += P9_BIT32SZ;
        p[0] = f->mode;     p += P9_BIT8SZ;
        break;
    case P9_TREAD:
        pbit32(p, f->fid);    p += P9_BIT32SZ;
        pbit64(p, f->offset); p += P9_BIT64SZ;
        pbit32(p, f->count);  p += P9_BIT32SZ;
        break;
    case P9_TWRITE:
        pbit32(p, f->fid);    p += P9_BIT32SZ;
        pbit64(p, f->offset); p += P9_BIT64SZ;
        pbit32(p, f->count);  p += P9_BIT32SZ;
        if (f->count) kcopy(p, f->data, f->count);
        p += f->count;
        break;
    case P9_TCLUNK:
    case P9_TREMOVE:
    case P9_TSTAT:
        pbit32(p, f->fid); p += P9_BIT32SZ;
        break;
    case P9_TWSTAT:
        pbit32(p, f->fid);   p += P9_BIT32SZ;
        pbit16(p, f->nstat); p += P9_BIT16SZ;
        if (f->nstat) kcopy(p, f->stat, f->nstat);
        p += f->nstat;
        break;

    case P9_RVERSION:
        pbit32(p, f->msize); p += P9_BIT32SZ;
        p = put_string(p, f->version);
        break;
    case P9_RERROR:
        p = put_string(p, f->ename);
        break;
    case P9_RFLUSH:
        break;
    case P9_RAUTH:
        p = put_qid(p, &f->aqid);
        break;
    case P9_RATTACH:
        p = put_qid(p, &f->qid);
        break;
    case P9_RWALK:
        pbit16(p, f->nwqid); p += P9_BIT16SZ;
        for (uint32_t i = 0; i < f->nwqid; i++) p = put_qid(p, &f->wqid[i]);
        break;
    case P9_ROPEN:
    case P9_RCREATE:
        p = put_qid(p, &f->qid);
        pbit32(p, f->iounit); p += P9_BIT32SZ;
        break;
    case P9_RREAD:
        pbit32(p, f->count); p += P9_BIT32SZ;
        if (f->count) kcopy(p, f->data, f->count);
        p += f->count;
        break;
    case P9_RWRITE:
        pbit32(p, f->count); p += P9_BIT32SZ;
        break;
    case P9_RCLUNK:
    case P9_RREMOVE:
    case P9_RWSTAT:
        break;
    case P9_RSTAT:
        pbit16(p, f->nstat); p += P9_BIT16SZ;
        if (f->nstat) kcopy(p, f->stat, f->nstat);
        p += f->nstat;
        break;
    }

    if (size != (uint32_t)(p - buf)) return 0;
    return size;
}

/* ── decode ───────────────────────────────────────────────────────────── */

/* Upstream gstring(): the 16-bit count is overwritten by the string body so
 * the NUL lands right after it.  That is why the caller's buffer must be
 * writable. */
static uint8_t *get_string(uint8_t *p, uint8_t *ep, char **s) {
    if (p + P9_BIT16SZ > ep) return NULL;
    uint32_t n = gbit16(p);
    p += P9_BIT16SZ - 1;                 /* drop the high count byte */
    if (p + n + 1 > ep) return NULL;
    kcopy(p, p + 1, n);                  /* shift down over the count */
    p[n] = '\0';
    *s = (char *)p;
    return p + n + 1;
}

static uint8_t *get_qid(uint8_t *p, uint8_t *ep, p9_qid_t *q) {
    if (p + P9_QIDSZ > ep) return NULL;
    q->type = p[0];
    q->vers = gbit32(p + 1);
    q->path = gbit64(p + 5);
    return p + P9_QIDSZ;
}

uint32_t p9_decode(uint8_t *buf, uint32_t nbuf, p9_fcall_t *f) {
    if (!buf || !f || nbuf < P9_BIT32SZ + P9_BIT8SZ + P9_BIT16SZ) return 0;

    uint8_t *p = buf;
    uint8_t *ep = buf + nbuf;

    uint32_t size = gbit32(p);
    p += P9_BIT32SZ;
    if (size < P9_BIT32SZ + P9_BIT8SZ + P9_BIT16SZ) return 0;
    if (size > nbuf) return 0;

    f->type = p[0]; p += P9_BIT8SZ;
    f->tag  = gbit16(p); p += P9_BIT16SZ;

    switch (f->type) {
    default: return 0;

    case P9_TVERSION:
        if (p + P9_BIT32SZ > ep) return 0;
        f->msize = gbit32(p); p += P9_BIT32SZ;
        p = get_string(p, ep, &f->version);
        break;
    case P9_TFLUSH:
        if (p + P9_BIT16SZ > ep) return 0;
        f->oldtag = gbit16(p); p += P9_BIT16SZ;
        break;
    case P9_TAUTH:
        if (p + P9_BIT32SZ > ep) return 0;
        f->afid = gbit32(p); p += P9_BIT32SZ;
        p = get_string(p, ep, &f->uname);
        if (!p) break;
        p = get_string(p, ep, &f->aname);
        break;
    case P9_TATTACH:
        if (p + P9_BIT32SZ > ep) return 0;
        f->fid = gbit32(p); p += P9_BIT32SZ;
        if (p + P9_BIT32SZ > ep) return 0;
        f->afid = gbit32(p); p += P9_BIT32SZ;
        p = get_string(p, ep, &f->uname);
        if (!p) break;
        p = get_string(p, ep, &f->aname);
        break;
    case P9_TWALK:
        if (p + P9_BIT32SZ + P9_BIT32SZ + P9_BIT16SZ > ep) return 0;
        f->fid    = gbit32(p); p += P9_BIT32SZ;
        f->newfid = gbit32(p); p += P9_BIT32SZ;
        f->nwname = gbit16(p); p += P9_BIT16SZ;
        if (f->nwname > P9_MAXWELEM) return 0;
        for (uint32_t i = 0; i < f->nwname; i++) {
            p = get_string(p, ep, &f->wname[i]);
            if (!p) break;
        }
        break;
    case P9_TOPEN:
        if (p + P9_BIT32SZ + P9_BIT8SZ > ep) return 0;
        f->fid  = gbit32(p); p += P9_BIT32SZ;
        f->mode = p[0];      p += P9_BIT8SZ;
        break;
    case P9_TCREATE:
        if (p + P9_BIT32SZ > ep) return 0;
        f->fid = gbit32(p); p += P9_BIT32SZ;
        p = get_string(p, ep, &f->name);
        if (!p) break;
        if (p + P9_BIT32SZ + P9_BIT8SZ > ep) return 0;
        f->perm = gbit32(p); p += P9_BIT32SZ;
        f->mode = p[0];      p += P9_BIT8SZ;
        break;
    case P9_TREAD:
        if (p + P9_BIT32SZ + P9_BIT64SZ + P9_BIT32SZ > ep) return 0;
        f->fid    = gbit32(p); p += P9_BIT32SZ;
        f->offset = gbit64(p); p += P9_BIT64SZ;
        f->count  = gbit32(p); p += P9_BIT32SZ;
        break;
    case P9_TWRITE:
        if (p + P9_BIT32SZ + P9_BIT64SZ + P9_BIT32SZ > ep) return 0;
        f->fid    = gbit32(p); p += P9_BIT32SZ;
        f->offset = gbit64(p); p += P9_BIT64SZ;
        f->count  = gbit32(p); p += P9_BIT32SZ;
        if (p + f->count > ep) return 0;
        f->data = (char *)p;
        p += f->count;
        break;
    case P9_TCLUNK:
    case P9_TREMOVE:
    case P9_TSTAT:
        if (p + P9_BIT32SZ > ep) return 0;
        f->fid = gbit32(p); p += P9_BIT32SZ;
        break;
    case P9_TWSTAT:
        if (p + P9_BIT32SZ + P9_BIT16SZ > ep) return 0;
        f->fid   = gbit32(p); p += P9_BIT32SZ;
        f->nstat = gbit16(p); p += P9_BIT16SZ;
        if (p + f->nstat > ep) return 0;
        f->stat = p;
        p += f->nstat;
        break;

    case P9_RVERSION:
        if (p + P9_BIT32SZ > ep) return 0;
        f->msize = gbit32(p); p += P9_BIT32SZ;
        p = get_string(p, ep, &f->version);
        break;
    case P9_RERROR:
        p = get_string(p, ep, &f->ename);
        break;
    case P9_RFLUSH:
        break;
    case P9_RAUTH:
        p = get_qid(p, ep, &f->aqid);
        break;
    case P9_RATTACH:
        p = get_qid(p, ep, &f->qid);
        break;
    case P9_RWALK:
        if (p + P9_BIT16SZ > ep) return 0;
        f->nwqid = gbit16(p); p += P9_BIT16SZ;
        if (f->nwqid > P9_MAXWELEM) return 0;
        for (uint32_t i = 0; i < f->nwqid; i++) {
            p = get_qid(p, ep, &f->wqid[i]);
            if (!p) break;
        }
        break;
    case P9_ROPEN:
    case P9_RCREATE:
        p = get_qid(p, ep, &f->qid);
        if (!p) break;
        if (p + P9_BIT32SZ > ep) return 0;
        f->iounit = gbit32(p); p += P9_BIT32SZ;
        break;
    case P9_RREAD:
        if (p + P9_BIT32SZ > ep) return 0;
        f->count = gbit32(p); p += P9_BIT32SZ;
        if (p + f->count > ep) return 0;
        f->data = (char *)p;
        p += f->count;
        break;
    case P9_RWRITE:
        if (p + P9_BIT32SZ > ep) return 0;
        f->count = gbit32(p); p += P9_BIT32SZ;
        break;
    case P9_RCLUNK:
    case P9_RREMOVE:
        break;
    case P9_RSTAT:
        if (p + P9_BIT16SZ > ep) return 0;
        f->nstat = gbit16(p); p += P9_BIT16SZ;
        if (p + f->nstat > ep) return 0;
        f->stat = p;
        p += f->nstat;
        break;
    case P9_RWSTAT:
        break;
    }

    if (!p || p > ep) return 0;
    /* The 9P size field counts itself, so a well-formed frame ends exactly
     * `size` bytes after its start (convM2S: `if(ap+size == p) return size;`). */
    if (buf + size == p) return size;
    return 0;
}

/* ── struct Dir codec (convD2M / convM2D / statcheck) ─────────────────── */

uint32_t p9_stat_encode(const p9_dir_t *d, uint8_t *buf, uint32_t nbuf) {
    const char *sv[4];
    uint32_t nsv[4], ns = 0, ss;
    uint8_t *p, *ep;

    if (!d || !buf || nbuf < P9_BIT16SZ) return 0;

    sv[0] = d->name; sv[1] = d->uid; sv[2] = d->gid; sv[3] = d->muid;
    for (uint32_t i = 0; i < 4; i++) {
        nsv[i] = (uint32_t)kstrnlen(sv[i]);
        if (nsv[i] > 0xFFFF) nsv[i] = 0xFFFF;
        ns += nsv[i];
    }

    ss = (uint32_t)P9_STATFIXLEN + ns;
    if (ss > 0xFFFF) return 0;

    p = buf;
    ep = buf + nbuf;

    pbit16(p, (uint16_t)(ss - P9_BIT16SZ));   /* count excludes itself */
    p += P9_BIT16SZ;
    if (ss > nbuf) return P9_BIT16SZ;         /* caller learns the size */

    pbit16(p, d->type);  p += P9_BIT16SZ;
    pbit32(p, d->dev);   p += P9_BIT32SZ;
    p = put_qid(p, &d->qid);
    pbit32(p, d->mode);  p += P9_BIT32SZ;
    pbit32(p, d->atime); p += P9_BIT32SZ;
    pbit32(p, d->mtime); p += P9_BIT32SZ;
    pbit64(p, d->length); p += P9_BIT64SZ;

    for (uint32_t i = 0; i < 4; i++) {
        uint32_t n = nsv[i];
        if (p + n + P9_BIT16SZ > ep) return 0;
        pbit16(p, (uint16_t)n);
        p += P9_BIT16SZ;
        if (n) kcopy(p, sv[i], n);
        p += n;
    }

    if (ss != (uint32_t)(p - buf)) return 0;
    return (uint32_t)(p - buf);
}

uint32_t p9_stat_decode(uint8_t *buf, uint32_t nbuf, p9_dir_t *d) {
    uint8_t *p, *ep, *start;
    char *sv[4];

    if (!buf || !d || nbuf < P9_STATFIXLEN) return 0;

    start = buf;
    p = buf;
    ep = buf + nbuf;
    p += P9_BIT16SZ;                 /* ignore the count */

    d->type = gbit16(p); p += P9_BIT16SZ;
    d->dev  = gbit32(p); p += P9_BIT32SZ;
    d->qid.type = p[0];  p += P9_BIT8SZ;
    d->qid.vers = gbit32(p); p += P9_BIT32SZ;
    d->qid.path = gbit64(p); p += P9_BIT64SZ;
    d->mode  = gbit32(p); p += P9_BIT32SZ;
    d->atime = gbit32(p); p += P9_BIT32SZ;
    d->mtime = gbit32(p); p += P9_BIT32SZ;
    d->length = gbit64(p); p += P9_BIT64SZ;

    for (uint32_t i = 0; i < 4; i++) {
        p = get_string(p, ep, &sv[i]);
        if (!p) return 0;
    }
    d->name = sv[0]; d->uid = sv[1]; d->gid = sv[2]; d->muid = sv[3];

    return (uint32_t)(p - start);
}

int p9_stat_check(const uint8_t *buf, uint32_t nbuf) {
    const uint8_t *p, *ep;

    if (!buf || nbuf < P9_STATFIXLEN) return -1;
    if (nbuf != (uint32_t)P9_BIT16SZ + gbit16(buf)) return -1;

    p = buf + P9_STATFIXLEN - 4 * P9_BIT16SZ;
    ep = buf + nbuf;
    for (uint32_t i = 0; i < 4; i++) {
        if (p + P9_BIT16SZ > ep) return -1;
        p += P9_BIT16SZ + gbit16(p);
    }
    return (p == ep) ? 0 : -1;
}
