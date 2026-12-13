/* VoidOS — PID 1 System Init & Service Manager
 *
 * Data-driven boot orchestration from /etc/boot.conf or /etc/test.conf:
 * - Reads /proc/cmdline to choose between production and test manifests.
 * - Parses entries:
 *     service <path>  : background daemon (e.g. calc, rhgdrv.dv)
 *     oneshot <path>  : synchronous command, waited on before proceeding
 *     respawn <path>  : supervised process restarted if it exits (e.g. simshell)
 * - Reaps zombie children and restarts respawn entries in the main loop.
 */

#include <void.h>

#define MAX_ENTRIES 32
#define PATH_LEN 64

enum entry_mode {
    MODE_UNUSED = 0,
    MODE_SERVICE,
    MODE_ONESHOT,
    MODE_RESPAWN
};

struct manifest_entry {
    enum entry_mode mode;
    char path[PATH_LEN];
    long pid;
};

static struct manifest_entry entries[MAX_ENTRIES];
static int num_entries = 0;

static unsigned long ustrlen(const char *s) {
    unsigned long n = 0;
    while (s[n]) n++;
    return n;
}

static void say(const char *s) {
    sys_write(1, s, ustrlen(s));
}

static void say_dec(const char *fmt, long v) {
    char buf[128];
    int i = 0;
    const char *p = fmt;
    while (*p && *p != '%') buf[i++] = *p++;
    if (*p) p++;
    char dec[24];
    int j = 0;
    unsigned long mag = (unsigned long)v;
    if (v < 0) { buf[i++] = '-'; mag = 0UL - mag; }
    if (mag == 0) dec[j++] = '0';
    while (mag && j < 23) { dec[j++] = (char)('0' + (mag % 10)); mag /= 10; }
    while (j > 0) buf[i++] = dec[--j];
    while (*p) buf[i++] = *p++;
    sys_write(1, buf, (unsigned long)i);
}

static void say_str_dec(const char *prefix, const char *s, const char *mid, long v, const char *suffix) {
    if (prefix) say(prefix);
    if (s) say(s);
    if (mid) say(mid);
    char dec[24];
    int j = 0;
    unsigned long mag = (unsigned long)v;
    if (v < 0) { say("-"); mag = 0UL - mag; }
    if (mag == 0) dec[j++] = '0';
    while (mag && j < 23) { dec[j++] = (char)('0' + (mag % 10)); mag /= 10; }
    char buf[32]; int bi = 0;
    while (j > 0) buf[bi++] = dec[--j];
    buf[bi] = '\0';
    say(buf);
    if (suffix) say(suffix);
}

static int streq(const char *a, const char *b) {
    while (*a && *b && *a == *b) { a++; b++; }
    return (*a == '\0' && *b == '\0');
}

static int strcontains(const char *haystack, const char *needle) {
    if (!needle[0]) return 1;
    for (int i = 0; haystack[i]; i++) {
        int match = 1;
        for (int j = 0; needle[j]; j++) {
            if (haystack[i + j] != needle[j]) { match = 0; break; }
        }
        if (match) return 1;
    }
    return 0;
}

static void parse_manifest(const char *conf_path) {
    long fd = sys_open(conf_path, O_RDONLY);
    if (fd < 0) {
        say_dec("[init] WARN: cannot open manifest %, using defaults\r\n", (long)conf_path);
        return;
    }

    char buf[2048];
    long n = sys_read((int)fd, buf, sizeof(buf) - 1);
    sys_close((int)fd);
    if (n <= 0) return;
    buf[n] = '\0';

    char *p = buf;
    while (*p && num_entries < MAX_ENTRIES) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (!*p) break;
        if (*p == '#') {
            while (*p && *p != '\n') p++;
            continue;
        }

        char verb[32];
        int vi = 0;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && vi < 31) {
            verb[vi++] = *p++;
        }
        verb[vi] = '\0';

        while (*p == ' ' || *p == '\t') p++;

        char path[PATH_LEN];
        int pi = 0;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && pi < PATH_LEN - 1) {
            path[pi++] = *p++;
        }
        path[pi] = '\0';

        while (*p && *p != '\n') p++;

        enum entry_mode mode = MODE_UNUSED;
        if (streq(verb, "service")) mode = MODE_SERVICE;
        else if (streq(verb, "oneshot")) mode = MODE_ONESHOT;
        else if (streq(verb, "respawn")) mode = MODE_RESPAWN;
        /* insmod loads a module image: on this kernel a module is an ELF
         * program, so it is the same fork+exec as a service, just named for
         * what it is.  The kernel's spawn path decides .dv/.elf by extension. */
        else if (streq(verb, "insmod")) mode = MODE_SERVICE;

        if (mode != MODE_UNUSED && path[0]) {
            entries[num_entries].mode = mode;
            for (int k = 0; k <= pi; k++) entries[num_entries].path[k] = path[k];
            entries[num_entries].pid = 0;
            num_entries++;
        }
    }
}

int main(void) {
    long pid = sys_getpid();
    say_dec("[init] VoidOS init supervisor (PID %) starting...\r\n", pid);

    char cmdline[256];
    long cmd_fd = sys_open("/proc/cmdline", O_RDONLY);
    int is_test = 0;
    if (cmd_fd >= 0) {
        long cn = sys_read((int)cmd_fd, cmdline, sizeof(cmdline) - 1);
        sys_close((int)cmd_fd);
        if (cn > 0) {
            cmdline[cn] = '\0';
            if (strcontains(cmdline, "test=1")) is_test = 1;
        }
    }

    const char *manifest = is_test ? "/etc/test.conf" : "/etc/boot.conf";
    /* crash=1 selects the manifest whose only oneshot is the intentional
     * panic trigger, so a normal boot (and the whole regression suite) can
     * never be aborted by it. */
    if (strcontains(cmdline, "crash=1")) manifest = "/etc/crash.conf";
    say("[init] Loading manifest ");
    say(manifest);
    say("\r\n");
    parse_manifest(manifest);

    /* Execute manifest entries in sequence */
    for (int i = 0; i < num_entries; i++) {
        if (entries[i].mode == MODE_ONESHOT) {
            say("[init] Spawning ");
            say(entries[i].path);
            say("...\r\n");
            long c = sys_fork();
            if (c < 0) {
                say_dec("[init] ERROR: fork failed for %\r\n", (long)entries[i].path);
                continue;
            }
            if (c == 0) {
                sys_execve(entries[i].path, 0, 0);
                sys_exit(127);
            }
            long st = 0;
            long r = 0;
            while ((r = sys_wait4(c, &st, 0)) == 0) {
                sys_sched_yield();
            }
            say_str_dec("[init] oneshot ", entries[i].path, " exited with status ", st, "\r\n");
        } else if (entries[i].mode == MODE_SERVICE || entries[i].mode == MODE_RESPAWN) {
            if (streq(entries[i].path, "/boot/simshell.elf") || streq(entries[i].path, "simshell")) {
                say("\n[init] Starting simshell...\r\n");
            } else {
                say("[init] Spawning ");
                say(entries[i].path);
                say("...\r\n");
            }
            long c = sys_fork();
            if (c < 0) {
                say_str_dec("[init] ERROR: fork failed for ", entries[i].path, "\r\n", 0, 0);
                continue;
            }
            if (c == 0) {
                sys_execve(entries[i].path, 0, 0);
                sys_exit(127);
            }
            entries[i].pid = c;
            if (streq(entries[i].path, "/boot/simshell.elf") || streq(entries[i].path, "simshell")) {
                say_dec("[init] simshell pid % running.\r\n", c);
            } else {
                say_str_dec("[init] ", entries[i].path, " pid ", c, " running.\r\n");
            }
            /* Yield so background service can register or set up */
            for (int y = 0; y < 4; y++) sys_sched_yield();
        }
    }

    /* Main supervisor loop */
    for (;;) {
        long status = 0;
        long reaped = sys_wait4(-1, &status, 0);
        if (reaped > 0) {
            for (int i = 0; i < num_entries; i++) {
                if (entries[i].mode == MODE_RESPAWN && entries[i].pid == reaped) {
                    say_str_dec("[init] respawn ", entries[i].path, " exited (status ", status, "), restarting...\r\n");
                    long c = sys_fork();
                    if (c == 0) {
                        sys_execve(entries[i].path, 0, 0);
                        sys_exit(127);
                    }
                    entries[i].pid = c;
                    if (streq(entries[i].path, "/boot/simshell.elf") || streq(entries[i].path, "simshell")) {
                        say_dec("[init] simshell restarted, pid %.\r\n", c);
                    }
                    break;
                }
            }
        }
        sys_sched_yield();
    }

    return 0;
}
