/* VoidOS — Multi-DSO Dynamic Linking Regression Test (multidso_test)
 *
 * A position-independent dynamic executable with a PT_INTERP and DT_NEEDED [libc.so].
 * Functions like malloc, free, strlen, strcpy, memset, strcmp are NOT defined in this image;
 * they are undefined imports dynamically resolved from /lib/libc.so at load time by ld-void.so.
 */
#include <libc/malloc.h>
#include <libc/string.h>

#define SYS_write 1
#define SYS_exit  60
typedef unsigned long ulong;

static void say(const char *s) {
    ulong len = 0;
    while (s[len]) len++;
    __asm__ volatile ("syscall"
                      : : "a"((long)SYS_write), "D"(1L), "S"(s), "d"(len)
                      : "rcx", "r11", "memory");
}

__attribute__((noreturn))
static void report_and_exit(int code) {
    char b[48]; unsigned n = 0;
    static const char h[] = "[MULTIDSO] Done: ";
    static const char f[] = " fail";
    for (const char *p = h; *p; p++) b[n++] = *p;
    b[n++] = (char)('0' + (code == 0 ? 0 : 1));
    if (code) b[n++] = (char)('0' + (code % 10));
    for (const char *p = f; *p; p++) b[n++] = *p;
    b[n++] = '\n';

    __asm__ volatile ("syscall"
                      : : "a"((long)SYS_write), "D"(1L), "S"(b), "d"((ulong)n)
                      : "rcx", "r11", "memory");
    __asm__ volatile ("syscall" :: "a"((long)SYS_exit), "D"((long)(code ? 1 : 0))
                      : "memory");
    __builtin_unreachable();
}

/* Function pointers initialized to DSO functions (tests cross-DSO R_X86_64_64) */
char *(*fn_strcpy)(char *, const char *) = strcpy;
size_t (*fn_strlen)(const char *) = strlen;

int multidso_main(void) {
    say("[MULTIDSO test] Starting multi-DSO dynamic linking test...\n");

    /* 1. Cross-DSO PLT call to malloc */
    char *buf = (char *)malloc(64);
    if (!buf) report_and_exit(1);

    /* 2. Cross-DSO PLT call to memset */
    memset(buf, 0, 64);
    if (buf[0] != 0 || buf[63] != 0) report_and_exit(2);

    /* 3. Indirect call through function pointer (R_X86_64_64 cross-DSO relocation) */
    fn_strcpy(buf, "Hello from libc.so!");

    /* 4. Indirect call to strlen through function pointer */
    size_t len = fn_strlen(buf);
    if (len != 19) report_and_exit(3);

    /* 5. Cross-DSO call to strcmp */
    if (strcmp(buf, "Hello from libc.so!") != 0) report_and_exit(4);

    /* 6. Cross-DSO call to free */
    free(buf);

    report_and_exit(0);
}
