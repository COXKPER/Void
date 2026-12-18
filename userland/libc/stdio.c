/* VoidOS — stdio shim implementation for ported V7/BSD utilities.
 *
 * Adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only).  See LICENSE.
 *
 * Buffering policy: `fopen` returns a FILE with an empty read buffer; the
 * first getc() refills it with one sys_read.  Output is unbuffered (each
 * putc/printf is one sys_write) because VoidOS has no shared console
 * discipline and the tests compare exact byte streams.  That is the `-u`
 * behaviour of V7 cat, made the default here.  ponytail: an output buffer
 * would cut syscalls, but interleaving with other processes' console output
 * matters more than speed at this scale.
 */
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <void.h>
#include <libc/fmt.h>

static FILE g_stdin  = { .fd = 0 };
static FILE g_stdout = { .fd = 1 };
static FILE g_stderr = { .fd = 2 };

FILE *stdin  = &g_stdin;
FILE *stdout = &g_stdout;
FILE *stderr = &g_stderr;

/* One FILE plus its buffer per open() call.  A fixed table keeps this
 * freestanding (no malloc dependency for the common case). */
static FILE g_files[16];
static int  g_file_used[16];
static int g_tmp_unlink[16];
static char g_tmp_path[16][32];

FILE *fopen(const char *path, const char *mode) {
    int fd;
    if (mode[0] == 'r')
        fd = (int)sys_open(path, O_RDONLY);
    else if (mode[0] == 'w')
        fd = (int)sys_open(path, O_WRONLY | O_CREAT | O_TRUNC);
    else if (mode[0] == 'a')
        fd = (int)sys_open(path, O_WRONLY | O_CREAT | O_APPEND);
    else
        return 0;
    if (fd < 0) return 0;

    for (int i = 0; i < 16; i++) {
        if (g_file_used[i]) continue;
        g_file_used[i] = 1;
        FILE *f = &g_files[i];
        f->fd = fd;
        f->cnt = 0;
        f->ptr = f->buf;
        f->eof = 0;
        g_tmp_unlink[i] = 0;
        return f;
    }
    (void)sys_close(fd);
    return 0;
}

int fileno(FILE *f) { return f ? f->fd : -1; }

FILE *fdopen(int fd, const char *mode) {
    (void)mode;
    for (int i = 0; i < 16; i++) {
        if (g_file_used[i]) continue;
        g_file_used[i] = 1;
        g_files[i].fd = fd;
        g_files[i].cnt = 0;
        g_files[i].ptr = g_files[i].buf;
        g_files[i].eof = 0;
        g_tmp_unlink[i] = 0;
        return &g_files[i];
    }
    return 0;
}

FILE *tmpfile(void) {
    static unsigned seq;
    char path[32] = "/tmp/osh000000";
    for (unsigned attempt=0; attempt<1000; attempt++) {
        unsigned v=seq++;
        for (int i=0;i<6;i++) { path[13-i]=(char)('0'+v%10); v/=10; }
        int fd=(int)sys_open(path,O_RDWR|O_CREAT|O_EXCL);
        if(fd<0) continue;
        FILE*f=fdopen(fd,"w+");
        if(!f){(void)sys_close(fd);(void)sys_unlink(path);return 0;}
        for(int i=0;i<16;i++)if(f==&g_files[i]){g_tmp_unlink[i]=1;strcpy(g_tmp_path[i],path);}
        return f;
    }
    return 0;
}


int fflush(FILE *f) {
    (void)f;                 /* output is unbuffered */
    return 0;
}

int fclose(FILE *f) {
    if (!f) return EOF;
    if (f->fd > 2) (void)sys_close(f->fd);
    for (int i = 0; i < 16; i++)
        if (f == &g_files[i]) { if(g_tmp_unlink[i]) (void)sys_unlink(g_tmp_path[i]); g_file_used[i] = 0; g_tmp_unlink[i] = 0; }
    return 0;
}

size_t fread(void *p, size_t z, size_t n, FILE *f) {
    if (!f || (z && n > (size_t)-1 / z)) return 0;
    size_t bytes = z * n, done = 0;
    while (done < bytes) { long r = sys_read(f->fd, (char *)p + done, bytes - done); if (r <= 0) { if (r == 0) f->eof = 1; break; } done += (size_t)r; }
    return z ? done / z : 0;
}
size_t fwrite(const void *p, size_t z, size_t n, FILE *f) {
    if (!f || (z && n > (size_t)-1 / z)) return 0;
    size_t bytes = z * n, done = 0;
    while (done < bytes) { long r = sys_write(f->fd, (const char *)p + done, bytes - done); if (r <= 0) break; done += (size_t)r; }
    return z ? done / z : 0;
}
void rewind(FILE *f) { if (f) { (void)sys_lseek(f->fd, 0, SEEK_SET); f->cnt=0; f->ptr=f->buf; f->eof=0; } }

/* ── input ───────────────────────────────────────────────────────────── */

int getc(FILE *f) {
    if (!f) return EOF;
    if (f->cnt <= 0) {
        long n = sys_read(f->fd, f->buf, BUFSIZ);
        if (n <= 0) { f->eof = 1; return EOF; }
        f->cnt = (int)n;
        f->ptr = f->buf;
    }
    f->cnt--;
    return (unsigned char)*f->ptr++;
}

int fgetc(FILE *f) { return getc(f); }

/* One-byte pushback: rewind the buffer pointer while the byte belongs to
 * the current window.  Falls back to "nothing pushed" only at a boundary,
 * which no ported utility hits (they ungetc at most the byte they just read). */
int ungetc(int c, FILE *f) {
    if (!f || c == EOF) return EOF;
    if (f->ptr > f->buf && (unsigned char)f->ptr[-1] == (unsigned char)c) {
        f->ptr--;
        f->cnt++;
        return c;
    }
    return EOF;
}

/* ── output ──────────────────────────────────────────────────────────── */

int putc(int c, FILE *f) {
    if (!f) return EOF;
    unsigned char b = (unsigned char)c;
    return sys_write(f->fd, &b, 1) == 1 ? b : EOF;
}

int fputc(int c, FILE *f) { return putc(c, f); }

int putchar(int c) { return putc(c, stdout); }

int fputs(const char *s, FILE *f) {
    size_t n = strlen(s);
    if (!f || n == 0) return 0;
    return sys_write(f->fd, s, n) == (long)n ? 0 : EOF;
}

/* ── line input ──────────────────────────────────────────────────────── */

char *fgets(char *buf, int n, FILE *f) {
    if (!buf || n <= 0 || !f) return 0;
    int i = 0;
    while (i < n - 1) {
        int c = getc(f);
        if (c == EOF) break;
        buf[i++] = (char)c;
        if (c == '\n') break;
    }
    if (i == 0) return 0;
    buf[i] = '\0';
    return buf;
}

/* ── formatted output ────────────────────────────────────────────────── */

typedef struct {
    char  *buf;
    size_t size;
    size_t written;
    char   scratch[64];
} VsnpCtx;

static int vsnp_flush(Fmt *f) {
    VsnpCtx *ctx = (VsnpCtx *)f->farg;
    size_t n = (size_t)((char *)f->to - (char *)f->start);
    if (ctx->buf && ctx->size && ctx->written + 1 < ctx->size) {
        size_t avail = ctx->size - 1 - ctx->written;
        size_t copy = n < avail ? n : avail;
        memcpy(ctx->buf + ctx->written, f->start, copy);
        ctx->written += copy;
    }
    f->to = f->start;
    return 1;
}

int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap) {
    VsnpCtx ctx = { .buf = buf, .size = size, .written = 0 };
    Fmt f;
    memset(&f, 0, sizeof f);
    f.start = ctx.scratch;
    f.to = ctx.scratch;
    f.stop = ctx.scratch + sizeof(ctx.scratch);
    f.flush = vsnp_flush;
    f.farg = &ctx;
    va_copy(f.args, ap);
    fmtlocaleinit(&f, 0, 0, 0);
    int n = dofmt(&f, (char *)fmt);
    va_end(f.args);
    if (n >= 0) vsnp_flush(&f);
    if (buf && size) buf[ctx.written < size ? ctx.written : size - 1] = 0;
    return n;
}
int snprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); int n = vsnprintf(buf, size, fmt, ap); va_end(ap); return n;
}
int sscanf(const char *s, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); int n = 0;
    while (*fmt) {
        if (*fmt != '%') { if (*s != *fmt) break; s++; fmt++; continue; }
        fmt++;
        if (*fmt == '%') { if (*s != '%') break; s++; fmt++; continue; }
        int width = 0; while (*fmt >= '0' && *fmt <= '9') width = width * 10 + *fmt++ - '0';
        while (*s == ' ' || *s == '\t' || *s == '\n') s++;
        char c = *fmt++;
        if (c == 's') { char *d=va_arg(ap,char*); int i=0; while(*s&&*s!=' '&&*s!='\t'&&*s!='\n'&&(!width||i<width))d[i++]=*s++; d[i]=0; if(!i)break; n++; }
        else if (c == 'c') { char *d=va_arg(ap,char*); if(!*s)break; int k=width?width:1; while(k--&&*s)*d++=*s++; n++; }
        else if (c == 'p' || c == 'd' || c == 'i' || c == 'u' || c == 'x' || c == 'o') { char *e; int b=c=='x'||c=='p'?16:c=='o'?8:10; long v=strtol(s,&e,b); if(e==s)break; s=e; if(c=='p')*va_arg(ap,void**)=(void*)(unsigned long)v; else if(c=='u')*va_arg(ap,unsigned*)=(unsigned)v; else *va_arg(ap,int*)=(int)v; n++; }
        else break;
    }
    va_end(ap); return n;
}

int vfprintf(FILE *f, const char *fmt, va_list ap) {
    if (!f) return EOF;
    char buf[1024];
    int n = vsnprint(buf, (int)sizeof(buf), (char *)fmt, ap);
    if (n > 0) (void)sys_write(f->fd, buf, (size_t)n);
    return n;
}

int fprintf(FILE *f, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vfprintf(f, fmt, ap);
    va_end(ap);
    return n;
}

int printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vfprintf(stdout, fmt, ap);
    va_end(ap);
    return n;
}
