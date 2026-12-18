/* VoidOS — <pwd.h> for freestanding userland
 *
 * VoidOS is single-user: every process is uid 0 (kernel/include/proc/cred.h).
 * Rather than read /etc/passwd (which the initrd does not carry), the
 * lookups resolve against the process's own ids and the $HOME environment
 * variable, so `~` expansion and `cd ~` behave the way a user expects.
 * A uid/gid other than the caller's genuine id has no entry — that is the
 * honest answer, not a fabricated "root".
 *
 * Adapted to ISO C11 for VoidOS (MIT OR GPL-2.0-only).  See LICENSE.
 */
#ifndef VOID_USERLAND_PWD_H
#define VOID_USERLAND_PWD_H 1

#include <sys/types.h>

struct passwd {
    char  *pw_name;
    char  *pw_passwd;
    uid_t  pw_uid;
    gid_t  pw_gid;
    char  *pw_gecos;
    char  *pw_dir;
    char  *pw_shell;
};

struct passwd *getpwuid(uid_t uid);
struct passwd *getpwnam(const char *name);
struct passwd *getpwent(void);
void           setpwent(void);
void           endpwent(void);

#endif /* VOID_USERLAND_PWD_H */
