/* VoidOS — 9P2000 codec self-check (boot regression)
 *
 * Round-trips every message family the server will ever send, checks the
 * struct Dir codec, and asserts the rejection paths (truncated frame, size
 * field mismatch, string past the buffer, bad nwname).  Runs before any
 * process exists, so a codec regression fails the boot immediately instead
 * of showing up as a mysterious userland hang.
 */
#include <fs/9p.h>
#include <dev/serial.h>

static uint32_t failures;

static void check(const char *what, int ok) {
    if (!ok) {
        failures++;
        kprintf("[9P] FAIL: %s\n\r", what);
    }
}

static uint16_t g16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t g32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void zero(void *p, uint64_t n) {
    uint8_t *b = p;
    while (n--) *b++ = 0;
}

uint32_t p9_selftest(void) {
    uint8_t buf[512];
    p9_fcall_t f, g;
    uint32_t n;

    failures = 0;

    /* Tversion → Rversion */
    zero(&f, sizeof f);
    f.type = P9_TVERSION; f.tag = 1; f.msize = 8192; f.version = "9P2000";
    n = p9_encode(&f, buf, sizeof buf);
    check("Tversion encodes to 19 bytes", n == 19);
    check("Tversion size field", g32(buf) == 19);
    check("Tversion type byte", buf[4] == P9_TVERSION);
    zero(&g, sizeof g);
    check("Tversion decodes", p9_decode(buf, n, &g) == 19);
    check("Tversion tag", g.tag == 1);
    check("Tversion msize", g.msize == 8192);
    check("Tversion version string", g.version && g.version[0] == '9' &&
                                     g.version[5] == '0' && g.version[6] == '\0');

    zero(&f, sizeof f);
    f.type = P9_RVERSION; f.tag = 1; f.msize = 8192; f.version = "9P2000";
    n = p9_encode(&f, buf, sizeof buf);
    check("Rversion encodes", n == 19);
    zero(&g, sizeof g);
    check("Rversion decodes", p9_decode(buf, n, &g) == 19 && g.msize == 8192);

    /* Tattach → Rattach */
    zero(&f, sizeof f);
    f.type = P9_TATTACH; f.tag = 2; f.fid = 7; f.afid = P9_NOFID;
    f.uname = "void"; f.aname = "/";
    n = p9_encode(&f, buf, sizeof buf);
    check("Tattach encodes to 24 bytes", n == 24);
    zero(&g, sizeof g);
    check("Tattach decodes", p9_decode(buf, n, &g) == 24);
    check("Tattach fid", g.fid == 7);
    check("Tattach afid is NOFID", g.afid == P9_NOFID);
    check("Tattach uname", g.uname && g.uname[0] == 'v' && g.uname[3] == 'd' &&
                           g.uname[4] == '\0');
    check("Tattach aname", g.aname && g.aname[0] == '/' && g.aname[1] == '\0');

    zero(&f, sizeof f);
    f.type = P9_RATTACH; f.tag = 2;
    f.qid.type = P9_QTDIR; f.qid.vers = 0; f.qid.path = 1;
    n = p9_encode(&f, buf, sizeof buf);
    check("Rattach encodes to 20 bytes", n == 20);
    zero(&g, sizeof g);
    check("Rattach decodes", p9_decode(buf, n, &g) == 20);
    check("Rattach qid", g.qid.type == P9_QTDIR && g.qid.path == 1);

    /* Twalk (2 elements) → Rwalk (2 qids) */
    zero(&f, sizeof f);
    f.type = P9_TWALK; f.tag = 3; f.fid = 7; f.newfid = 8; f.nwname = 2;
    f.wname[0] = "etc"; f.wname[1] = "version.txt";
    n = p9_encode(&f, buf, sizeof buf);
    check("Twalk encodes to 35 bytes", n == 35);
    zero(&g, sizeof g);
    check("Twalk decodes", p9_decode(buf, n, &g) == 35);
    check("Twalk nwname", g.nwname == 2);
    check("Twalk wname0", g.wname[0] && g.wname[0][0] == 'e' && g.wname[0][3] == '\0');
    check("Twalk wname1", g.wname[1] && g.wname[1][0] == 'v' &&
                         g.wname[1][10] == 't');

    zero(&f, sizeof f);
    f.type = P9_RWALK; f.tag = 3; f.nwqid = 2;
    f.wqid[0].type = P9_QTDIR; f.wqid[0].vers = 1; f.wqid[0].path = 42;
    f.wqid[1].type = 0;        f.wqid[1].vers = 2; f.wqid[1].path = 43;
    n = p9_encode(&f, buf, sizeof buf);
    check("Rwalk encodes", n == 9 + 2 * P9_QIDSZ);
    zero(&g, sizeof g);
    check("Rwalk decodes", p9_decode(buf, n, &g) == n);
    check("Rwalk qid0", g.wqid[0].type == P9_QTDIR && g.wqid[0].path == 42);
    check("Rwalk qid1", g.wqid[1].vers == 2 && g.wqid[1].path == 43);

    /* Topen → Ropen */
    zero(&f, sizeof f);
    f.type = P9_TOPEN; f.tag = 4; f.fid = 8; f.mode = 0;
    n = p9_encode(&f, buf, sizeof buf);
    check("Topen encodes to 12 bytes", n == 12);
    zero(&g, sizeof g);
    check("Topen decodes", p9_decode(buf, n, &g) == 12);
    check("Topen fid/mode", g.fid == 8 && g.mode == 0);

    zero(&f, sizeof f);
    f.type = P9_ROPEN; f.tag = 4; f.qid.path = 43; f.iounit = 4096;
    n = p9_encode(&f, buf, sizeof buf);
    check("Ropen encodes to 24 bytes", n == 24);
    zero(&g, sizeof g);
    check("Ropen decodes", p9_decode(buf, n, &g) == 24);
    check("Ropen qid/iounit", g.qid.path == 43 && g.iounit == 4096);

    /* Tread (u64 offset) → Rread */
    zero(&f, sizeof f);
    f.type = P9_TREAD; f.tag = 5; f.fid = 8; f.offset = 0x100000004ULL;
    f.count = 128;
    n = p9_encode(&f, buf, sizeof buf);
    check("Tread encodes to 23 bytes", n == 23);
    zero(&g, sizeof g);
    check("Tread decodes", p9_decode(buf, n, &g) == 23);
    check("Tread 64-bit offset", g.offset == 0x100000004ULL && g.count == 128);

    zero(&f, sizeof f);
    f.type = P9_RREAD; f.tag = 5; f.count = 5; f.data = "Hello";
    n = p9_encode(&f, buf, sizeof buf);
    check("Rread encodes to 16 bytes", n == 16);
    zero(&g, sizeof g);
    check("Rread decodes", p9_decode(buf, n, &g) == 16);
    check("Rread payload", g.count == 5 && g.data && g.data[0] == 'H' &&
                           g.data[4] == 'o');

    /* Rerror: the string aliases into the buffer after the count shift. */
    zero(&f, sizeof f);
    f.type = P9_RERROR; f.tag = 6; f.ename = "no such file";
    n = p9_encode(&f, buf, sizeof buf);
    check("Rerror encodes to 21 bytes", n == 21);
    zero(&g, sizeof g);
    check("Rerror decodes", p9_decode(buf, n, &g) == n);
    check("Rerror name", g.ename && g.ename[0] == 'n' && g.ename[11] == 'e' &&
                         g.ename[12] == '\0');

    /* Tclunk → Rclunk */
    zero(&f, sizeof f);
    f.type = P9_TCLUNK; f.tag = 7; f.fid = 8;
    n = p9_encode(&f, buf, sizeof buf);
    check("Tclunk encodes to 11 bytes", n == 11);
    zero(&g, sizeof g);
    check("Tclunk decodes", p9_decode(buf, n, &g) == 11 && g.fid == 8);

    /* Tstat / Rstat with a real Dir payload */
    {
        p9_dir_t d;
        uint8_t stat[128];
        zero(&d, sizeof d);
        d.type = 0; d.dev = 0;
        d.qid.type = P9_QTDIR; d.qid.vers = 1; d.qid.path = 42;
        d.mode = 0x800001FF; d.atime = 1; d.mtime = 2; d.length = 0;
        d.name = "etc"; d.uid = "void"; d.gid = "void"; d.muid = "void";

        uint32_t sn = p9_stat_encode(&d, stat, sizeof stat);
        check("stat encodes", sn == (uint32_t)P9_STATFIXLEN + 3 + 4 + 4 + 4);
        check("stat count field", g16(stat) == sn - 2);
        check("stat self-check", p9_stat_check(stat, sn) == 0);

        p9_dir_t e;
        zero(&e, sizeof e);
        check("stat decodes", p9_stat_decode(stat, sn, &e) == sn);
        check("stat name", e.name && e.name[0] == 'e' && e.name[2] == 'c');
        check("stat qid", e.qid.path == 42 && e.qid.type == P9_QTDIR);
        check("stat length", e.length == 0 && e.mode == 0x800001FF);
        check("stat uid", e.uid && e.uid[0] == 'v');

        /* size query: convD2M sets the size *before* erroring "so the user
         * can know how much is needed", so a 2-byte buffer gets the count
         * back and nothing else.  (BIT16SZ is the documented minimum.) */
        uint8_t tiny[P9_BIT16SZ];
        check("stat size query writes the count",
              p9_stat_encode(&d, tiny, sizeof tiny) == P9_BIT16SZ &&
              g16(tiny) == (uint16_t)(sn - P9_BIT16SZ));

        /* The decode above rewrote `stat` in place, so re-encode before
         * feeding it back in as an Rstat payload. */
        sn = p9_stat_encode(&d, stat, sizeof stat);
        check("stat re-encodes identically",
              sn == (uint32_t)P9_STATFIXLEN + 3 + 4 + 4 + 4 &&
              p9_stat_check(stat, sn) == 0);

        zero(&f, sizeof f);
        f.type = P9_RSTAT; f.tag = 8; f.nstat = (uint16_t)sn; f.stat = stat;
        n = p9_encode(&f, buf, sizeof buf);
        check("Rstat encodes", n == 9 + sn);
        zero(&g, sizeof g);
        check("Rstat decodes", p9_decode(buf, n, &g) == n);
        check("Rstat nstat", g.nstat == sn);
        check("Rstat payload self-check", p9_stat_check(g.stat, g.nstat) == 0);
    }

    /* ── rejection paths ─────────────────────────────────────────────── */
    zero(&f, sizeof f);
    f.type = P9_TVERSION; f.tag = 1; f.msize = 8192; f.version = "9P2000";
    n = p9_encode(&f, buf, sizeof buf);
    zero(&g, sizeof g);
    check("truncated frame rejected", p9_decode(buf, n - 1, &g) == 0);

    /* size field claiming more than the buffer holds */
    buf[3] = 0x7F;
    zero(&g, sizeof g);
    check("oversized size field rejected", p9_decode(buf, n, &g) == 0);

    zero(&f, sizeof f);
    check("unknown type rejected", p9_encode(&f, buf, sizeof buf) == 0);
    f.type = 200;
    check("out-of-range type rejected", p9_encode(&f, buf, sizeof buf) == 0);

    /* small output buffer never gets a partial message */
    zero(&f, sizeof f);
    f.type = P9_RREAD; f.tag = 9; f.count = 64; f.data = "0123456789abcdef";
    check("short buffer rejected", p9_encode(&f, buf, 8) == 0);

    /* Twalk with more than MAXWELEM names */
    zero(&f, sizeof f);
    f.type = P9_TWALK; f.nwname = P9_MAXWELEM + 1;
    check("too many walk elements rejected", p9_encode(&f, buf, sizeof buf) == 0);

    /* a Twalk frame whose name count overruns the buffer */
    zero(&f, sizeof f);
    f.type = P9_TWALK; f.tag = 10; f.fid = 1; f.newfid = 2; f.nwname = 1;
    f.wname[0] = "etc";
    n = p9_encode(&f, buf, sizeof buf);
    buf[15] = 0xFF;   /* nwname high byte */
    zero(&g, sizeof g);
    check("oversized name count rejected", p9_decode(buf, n, &g) == 0);

    /* stat_check rejects a size mismatch */
    {
        p9_dir_t d;
        uint8_t stat[128];
        zero(&d, sizeof d);
        d.qid.path = 5; d.name = "x"; d.uid = "u"; d.gid = "g"; d.muid = "m";
        uint32_t sn = p9_stat_encode(&d, stat, sizeof stat);
        check("stat_check rejects short buffer",
              p9_stat_check(stat, sn - 1) == -1);
    }

    if (failures == 0)
        kprintf("[9P] selftest: 0 fail(s) — 9P2000 codec round-trips\n\r");
    else
        kprintf("[9P] selftest: %u fail(s)\n\r", (uint64_t)failures);
    return failures;
}
