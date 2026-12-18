/* VoidOS — the syscall ABI, written down once
 *
 * The dispatcher is a switch (each case has its own argument shape), but the
 * *name* of every syscall has exactly one home: this table.  Adding a syscall
 * is then a three-line change (define SYS_x in syscall.h, add one row here,
 * add its case in the dispatcher), and the table feeds the unknown-syscall
 * diagnostic so a mismatched number names itself instead of printing bare
 * digits.
 *
 * A number without a row is not a bug in the dispatcher, it just reports by
 * number.
 *
 * SPDX-License-Identifier: MIT OR GPL-2.0-only
 */
#include <syscall/syscall.h>
#include <svc/svc.h>          /* SYS_svc_* */
#include <void/signal.h>      /* SYS_kill/sigaction/sigprocmask/sigreturn */
#include <void/power.h>       /* SYS_reboot/poweroff/shutdown */
#include <void/types.h>

typedef struct {
    uint32_t nr;
    const char *name;
} syscall_name_t;

#define SY(n) { SYS_##n, #n }

static const syscall_name_t g_syscall_names[] = {
    /* Linux x86_64-compatible numbers */
    SY(read), SY(write), SY(open), SY(close), SY(lseek), SY(mmap), SY(munmap),
    SY(brk), SY(ioctl), SY(sched_yield), SY(nanosleep), SY(getpid), SY(dup),
    SY(dup2), SY(execve), SY(exit), SY(wait4), SY(fork), SY(fcntl),
    SY(getcwd), SY(chdir), SY(umask), SY(getuid), SY(getgid), SY(geteuid),
    SY(getegid), SY(setuid), SY(setgid),
    /* Void-native IPC / service registry / namespace / VFS extensions */
    SY(ipc_endpoint_create), SY(ipc_send), SY(ipc_recv), SY(ipc_close),
    SY(svc_name_register), SY(svc_name_unregister), SY(svc_lookup),
    SY(ns_bind), SY(ns_unbind),
    SY(time), SY(stat), SY(uname),
    SY(void_info), SY(fb_info), SY(fb_fill), SY(mem_info), SY(fs_info),
    SY(mkdir), SY(unlink), SY(rmdir), SY(rename), SY(mount), SY(umount),
    SY(sync), SY(mount_info),
    SY(pipe),
    SY(reboot), SY(poweroff), SY(shutdown),
    SY(kill), SY(sigaction), SY(sigprocmask), SY(sigreturn),
};
#undef SY

uint32_t syscall_count(void) {
    return (uint32_t)(sizeof(g_syscall_names) / sizeof(g_syscall_names[0]));
}

const char *syscall_name(uint32_t nr) {
    for (uint32_t i = 0; i < syscall_count(); i++)
        if (g_syscall_names[i].nr == nr) return g_syscall_names[i].name;
    return NULL;
}
