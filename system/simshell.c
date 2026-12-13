/* VoidOS — simshell: the first interactive userland shell
 *
 * A deliberately small shell: it owns no parser library, no job control and
 * no pipes.  It reads cooked lines from fd 0 (the kernel TTY line
 * discipline), handles a handful of builtins in-process, and hands anything
 * else to fork() + execve() where execve resolves names against the mounted
 * filesystem (voidfs / initrd / bef), starting with PATH.
 *
 * Word splitting is whitespace-only (no quotes or escapes): the line is cut
 * in place into argv[], which the child receives through execve.  The
 * environment we hand a child is the one init gave us, plus our own PATH
 * entry, so `PATH=/x:y` affects the child's libc getenv as well as our search.
 *
 * Read semantics: fd 0 is NON-BLOCKING (Void has no sleep/wakeup and no
 * user-mode input interrupt), so the line read polls and yields.  When a real
 * blocking read lands in tty.c this loop simplifies to one call.
 */
#include <void.h>

#define LINE_MAX 256
#define PATH_MAX 96
#define ARG_MAX 16            /* words per command line, argv[0] included */
#define ENV_MAX 32            /* forwarded environment entries             */

static char line[LINE_MAX];
static char path_env[PATH_MAX] = "/binary:/system_binary:/boot";
static char *g_argv[ARG_MAX + 1];   /* the split command line, NULL-ended */
static int argcount;
/* The environment init handed us (argv[argc+1] .. NULL) plus our PATH entry.
 * Built once at startup: ktid_env[] holds the inherited strings verbatim and
 * child_env[] is what execve receives. */
static char *ktid_env[ENV_MAX];
static int ktid_envc;
static char *child_env[ENV_MAX + 2];
static int child_envc;
static char path_entry[PATH_MAX + 8] = "PATH=/binary:/system_binary:/boot";

/* ── tiny output helpers (no libc linked into this image) ──────────────── */
static unsigned long slen(const char *s) {
    unsigned long n = 0;
    while (s[n]) n++;
    return n;
}

static void outs(const char *s) { sys_write(1, s, (long)slen(s)); }

static void memcopy(char *d, const char *s, unsigned long n) {
    for (unsigned long i = 0; i < n; i++) d[i] = s[i];
}

static void outdec(long v) {
    vline_t l;
    vl_init(&l);
    vl_dec(&l, v);
    vl_emit(&l);
}

static void say_err(const char *cmd, const char *what) {
    outs("simshell: ");
    outs(cmd);
    outs(": ");
    outs(what);
    outs("\n");
}

static int seq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

/* ── cooked-line reader ────────────────────────────────────────────────── */
static long read_line(void) {
    long n = 0;
    for (;;) {
        char c;
        long r = sys_read(0, &c, 1);
        if (r <= 0) { sys_sched_yield(); continue; }
        if (c == '\r') continue;                 /* the TTY already ate CR */
        if (c == '\n') {
            if (n < LINE_MAX - 1) line[n++] = '\n';
            line[n] = '\0';
            return n;
        }
        if (n < LINE_MAX - 1) line[n++] = c;
    }
}

/* Split the cooked line in place.  `cmd` is argv[0]; `arg` is the raw
 * remainder (builtins like cd/cat want one path, echo wants every word).
 * g_argv/argcount hold the full split for the exec path.  Returns 0 when the
 * line is blank. */
static int tokenize(char **cmd, char **arg) {
    char *p = line;
    argcount = 0;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '\0' || *p == '\n') return 0;

    *cmd = p;
    while (*p && *p != ' ' && *p != '\t' && *p != '\n') p++;
    if (*p) *p++ = '\0';
    while (*p == ' ' || *p == '\t') p++;

    /* Trailing CR/LF belong to the TTY, not to the last word. */
    char *end = p;
    while (*end && *end != '\n' && *end != '\r') end++;
    *end = '\0';

    *arg = p;
    g_argv[argcount++] = *cmd;
    char *q = p;
    while (*q) {
        while (*q == ' ' || *q == '\t') q++;
        if (!*q) break;
        if (argcount < ARG_MAX) g_argv[argcount++] = q;
        while (*q && *q != ' ' && *q != '\t') q++;
        if (*q) *q++ = '\0';
    }
    g_argv[argcount] = 0;
    return 1;
}

/* ── prompt ────────────────────────────────────────────────────────────── */
static void prompt(void) {
    char cwd[128];
    long n = sys_getcwd(cwd, sizeof(cwd));
    outs("simshell:");
    outs(n > 0 ? cwd : "?");
    outs("$ ");
}

/* ── builtins ──────────────────────────────────────────────────────────── */
static void builtin_help(void) {
    outs("builtins: help echo pwd cd ls cat pid ver uname free df lsfs PATH shutdown reboot poweroff exit\n");
    outs("anything else is searched through PATH for an ELF image.\n");
    outs("  production PATH: /binary:/system_binary:/boot\n");
    outs("free, df, lsfs show memory, filesystem use, and mounts\n");
}

static int set_path(char *arg) {
    if (!arg || arg[0] != 'P' || arg[1] != 'A' || arg[2] != 'T' ||
        arg[3] != 'H' || arg[4] != '=' || !arg[5]) return 0;
    unsigned long n = slen(arg + 5);
    if (n >= sizeof(path_env)) { say_err("PATH", "value too long"); return 1; }
    for (unsigned long i = 0; i <= n; i++) path_env[i] = arg[5 + i];
    /* Keep the child's environment in step: `PATH=...` is a shell variable,
     * and a child that calls getenv("PATH") must see the new value. */
    memcopy(path_entry, "PATH=", 5);
    memcopy(path_entry + 5, path_env, n + 1);
    return 1;
}

static void builtin_power(char *cmd) {
    long r;
    if (seq(cmd, "reboot")) r = sys_reboot();
    else if (seq(cmd, "shutdown")) r = sys_shutdown();
    else r = sys_poweroff();
    if (r < 0) say_err(cmd, "power syscall denied or unavailable");
}

static void builtin_echo(void) {
    for (int i = 1; i < argcount; i++) {
        if (i > 1) outs(" ");
        outs(g_argv[i]);
    }
    outs("\n");
}

static void builtin_pwd(void) {
    char cwd[128];
    long n = sys_getcwd(cwd, sizeof(cwd));
    if (n < 0) { say_err("pwd", "cannot read cwd"); return; }
    outs(cwd);
    outs("\n");
}

static void builtin_cd(char *arg) {
    const char *target = (arg && *arg) ? arg : "/";
    long r = sys_chdir(target);
    if (r < 0) say_err("cd", "no such directory");
}

static void builtin_ls(char *arg) {
    const char *target = (arg && *arg) ? arg : ".";
    long fd = sys_open(target, O_RDONLY);
    if (fd < 0) { say_err("ls", "cannot open"); return; }

    char name[96];
    long n;
    while ((n = sys_readdir((int)fd, name)) > 0) {
        outs(name);
        outs("\n");
    }
    if (n < 0) say_err("ls", "not a directory");
    sys_close((int)fd);
}

static void builtin_cat(char *arg) {
    if (!arg || !*arg) { say_err("cat", "usage: cat <file>"); return; }
    long fd = sys_open(arg, O_RDONLY);
    if (fd < 0) { say_err("cat", "cannot open"); return; }

    char buf[256];
    long n;
    while ((n = sys_read((int)fd, buf, sizeof(buf))) > 0)
        sys_write(1, buf, (long)n);
    if (n < 0) say_err("cat", "read error");
    sys_close((int)fd);
}

static void builtin_pid(void) {
    outdec(sys_getpid());
    outs("\n");
}

static void builtin_ver(void) {
    long info = sys_void_info();
    outs("VoidOS ");
    outdec((info >> 16) & 0xFF);
    outs(".");
    outdec(info & 0xFFFF);
    outs(" ABI ");
    outdec((long)((unsigned long)info >> 32));
    outs("\n");
}

static void builtin_uname(void) {
    struct utsname u;
    if (sys_uname(&u) < 0) { say_err("uname", "identity unavailable"); return; }
    outs(u.sysname); outs(" ");
    outs(u.nodename); outs(" ");
    outs(u.release); outs(" ");
    outs(u.machine);
    outs("\n");
}

static void builtin_free(void) {
    long fd=sys_open("/proc/meminfo",O_RDONLY);
    if(fd<0){say_err("free","/proc/meminfo unavailable");return;}
    char buf[256]; long n=sys_read((int)fd,buf,sizeof(buf)-1);
    if(n>0){buf[n]='\0';outs(buf);} else say_err("free","cannot read /proc/meminfo");
    sys_close((int)fd);
}

static void builtin_df(void) {
    void_fs_info_t info;
    if (sys_fs_info(&info) < 0) { say_err("df", "filesystem statistics unavailable"); return; }
    outs("Filesystem      Used (KiB)  Capacity\n");
    outs("voidfs           "); outdec((long)(info.vfs_file_bytes / 1024));
    outs("       read-only, no disk capacity\n");
    if (info.flags & 2u) {
        outs("/boot initrd     "); outdec((long)(info.initrd_archive_bytes / 1024));
        outs("       archive bytes, not disk capacity\n");
    }
    outs("No block devices are mounted.\n");
}

static void builtin_lsfs(void) {
    void_fs_info_t info;
    if (sys_fs_info(&info) < 0) { say_err("lsfs", "filesystem statistics unavailable"); return; }
    outs("voidfs /: read-only in-memory VFS");
    if (!(info.flags & 1u)) outs(" (unavailable)");
    outs("\n");
    if (info.flags & 2u) {
        outs("newc initrd /boot: read-only archive, ");
        outdec((long)info.initrd_archive_bytes);
        outs(" bytes\n");
    }
    outs("devfs /dev: device registry (vda, serial, tty, kbd, fb0, null, zero)\n");
}

/* ── external command: fork, exec the embedded image, reap ─────────────── */
static void run_external(char *cmd) {
    long pid = sys_fork();
    if (pid < 0) { say_err(cmd, "fork failed"); return; }

    if (pid == 0) {
        /* argv[0] is the path we actually opened, so a child's own error
         * messages name a real file rather than a bare word. */
        g_argv[0] = cmd;
        long e = sys_execve(cmd, (long)g_argv, (long)child_env);
        if (e == -8)        say_err(cmd, "not found");
        else if (e == -14)  say_err(cmd, "bad image pointer");
        else                say_err(cmd, "exec failed");
        sys_exit(127);
    }

    long status = 0;
    for (;;) {
        long w = sys_wait4(pid, &status, 0);
        if (w == pid || w < 0) break;
        sys_sched_yield();               /* w == 0: still running */
    }
    if (status != 0) {
        outs("[exit ");
        outdec(status);
        outs("]\n");
    }
}

static void run_command(char *cmd) {
    if (cmd[0] == '/' || (cmd[0] == '.' && cmd[1] == '/') ||
        (cmd[0] == '.' && cmd[1] == '.' && cmd[2] == '/')) {
        run_external(cmd);
        return;
    }
    char candidate[PATH_MAX];
    unsigned long cmdlen = slen(cmd);
    int elf_suffix = cmdlen >= 4 && cmd[cmdlen - 4] == '.' &&
        cmd[cmdlen - 3] == 'e' && cmd[cmdlen - 2] == 'l' && cmd[cmdlen - 1] == 'f';
    const char *p = path_env;
    while (*p) {
        unsigned long n = 0;
        while (p[n] && p[n] != ':') n++;
        if (n + cmdlen + (elf_suffix ? 2 : 6) < sizeof(candidate)) {
            unsigned long k = 0;
            for (; k < n; k++) candidate[k] = p[k];
            candidate[k++] = '/';
            for (unsigned long j = 0; j < cmdlen; j++) candidate[k++] = cmd[j];
            if (!elf_suffix) {
                candidate[k++] = '.'; candidate[k++] = 'e';
                candidate[k++] = 'l'; candidate[k++] = 'f';
            }
            candidate[k] = '\0';
            long fd = sys_open(candidate, O_RDONLY);
            if (fd >= 0) {
                sys_close((int)fd);
                run_external(candidate);
                return;
            }
        }
        p += n;
        if (*p == ':') p++;
    }
    say_err(cmd, "not found in PATH");
}

/* ── one command line ──────────────────────────────────────────────────── */
static int dispatch(void) {
    char *cmd = 0, *arg = 0;
    if (!tokenize(&cmd, &arg)) return 1;
    if (set_path(arg)) return 1;

    if (seq(cmd, "exit") || seq(cmd, "quit")) return 0;
    else if (seq(cmd, "help")) builtin_help();
    else if (seq(cmd, "echo")) builtin_echo();
    else if (seq(cmd, "pwd"))  builtin_pwd();
    else if (seq(cmd, "cd"))   builtin_cd(arg);
    else if (seq(cmd, "ls"))   builtin_ls(arg);
    else if (seq(cmd, "cat"))  builtin_cat(arg);
    else if (seq(cmd, "pid"))  builtin_pid();
    else if (seq(cmd, "ver"))  builtin_ver();
    else if (seq(cmd, "uname")) builtin_uname();
    else if (seq(cmd, "free")) builtin_free();
    else if (seq(cmd, "df"))   builtin_df();
    else if (seq(cmd, "lsfs")) builtin_lsfs();
    else if (seq(cmd, "shutdown") || seq(cmd, "poweroff") || seq(cmd, "reboot")) builtin_power(cmd);
    else                       run_command(cmd);
    return 1;
}

int main(int argc, char **argv) {
    /* Inherited environment lives directly above argv: [argc][argv..][NULL]
     * [envp..][NULL].  Copy the entries so our own line buffer edits cannot
     * corrupt them, then append the PATH entry we manage. */
    char **envp = argv + argc + 1;
    for (; ktid_envc < ENV_MAX && envp[ktid_envc]; ktid_envc++)
        ktid_env[ktid_envc] = envp[ktid_envc];
    for (int i = 0; i < ktid_envc; i++) child_env[child_envc++] = ktid_env[i];
    child_env[child_envc++] = path_entry;
    child_env[child_envc] = 0;

    outs("\n[simshell] VoidOS simple shell. 'help' for commands.\n");
    for (;;) {
        prompt();
        long n = read_line();
        if (n > 0 && !dispatch()) break;
    }
    outs("[simshell] bye\n");
    return 0;
}
