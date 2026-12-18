/* VoidOS POSIX compatibility for osh. SPDX-License-Identifier: MIT OR GPL-2.0-only */
#include <void.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <pwd.h>
#include <signal.h>
#include <termios.h>
#include <string.h>
#include <stdlib.h>
#include <limits.h>

static int libc_errno;
char **environ;
void __libc_set_environ(char **envp) { if (envp && (uintptr_t)envp>=0x1000 && (uintptr_t)envp<0x0000800000000000ULL) environ=envp; }
int *__errno_location(void) { return &libc_errno; }

static int cvt(long r) { if (r < 0) { libc_errno = (int)-r; return -1; } return (int)r; }
int open(const char *p, int f, ...) { long r=sys_open(p,f & ~O_CLOEXEC); if(r<0)return cvt(r); if(f&O_CLOEXEC)sys_fcntl((int)r,F_SETFD,FD_CLOEXEC); return (int)r; }
ssize_t read(int f, void *b, size_t n) { long r=sys_read(f,b,n); if(r<0){cvt(r);return -1;} return r; }
ssize_t write(int f,const void*b,size_t n){long r=sys_write(f,b,n);if(r<0){cvt(r);return -1;}return r;}
int close(int f){return cvt(sys_close(f));}
off_t lseek(int f,off_t o,int w){long r=sys_lseek(f,o,w);if(r<0)return cvt(r);return r;}
int dup(int f){return cvt(sys_dup(f));}
int dup2(int a,int b){return cvt(sys_dup2(a,b));}
int fcntl(int fd,int cmd,...){ __builtin_va_list ap; __builtin_va_start(ap,cmd); long arg=0; if(cmd==F_DUPFD||cmd==F_SETFD||cmd==F_SETFL)arg=__builtin_va_arg(ap,int); __builtin_va_end(ap); return cvt(sys_fcntl(fd,cmd,arg)); }
int pipe(int fds[2]){if(!fds){libc_errno=EINVAL;return -1;}return cvt(sys_pipe(fds,0));}
int mkdir(const char*p,mode_t m){(void)m;return cvt(sys_mkdir(p));}
int mkstemp(char*t){if(!t){libc_errno=EINVAL;return -1;}size_t n=strlen(t);if(n<6||memcmp(t+n-6,"XXXXXX",6)){libc_errno=EINVAL;return -1;}static unsigned seed;for(unsigned attempt=0;attempt<1000;attempt++){unsigned x=seed++;for(int i=0;i<6;i++){t[n-1-i]=(char)('a'+x%26);x=x/26+attempt+1;}int fd=open(t,O_RDWR|O_CREAT|O_EXCL,0600);if(fd>=0)return fd;if(libc_errno!=EEXIST)return -1;}libc_errno=EEXIST;return -1;}
char *mkdtemp(char*t){if(!t){libc_errno=EINVAL;return 0;}size_t n=strlen(t);if(n<6||memcmp(t+n-6,"XXXXXX",6)){libc_errno=EINVAL;return 0;}static unsigned seed;for(unsigned attempt=0;attempt<1000;attempt++){unsigned x=seed++;for(int i=0;i<6;i++){t[n-1-i]=(char)('a'+x%26);x=x/26+attempt+1;}if(mkdir(t,0700)==0)return t;if(libc_errno!=EEXIST)return 0;}libc_errno=EEXIST;return 0;}
int unlink(const char*p){return cvt(sys_unlink(p));}
int rmdir(const char*p){return cvt(sys_rmdir(p));}
int chdir(const char*p){return cvt(sys_chdir(p));}
char *getcwd(char*b,size_t n){long r=sys_getcwd(b,n);return r<0?(cvt(r),(char*)0):b;}
int access(const char*p,int m){(void)m;long f=sys_open(p,O_RDONLY);if(f<0)return cvt(f);sys_close((int)f);return 0;}
int isatty(int fd){if(fd<0||fd>2)return 0;long r=sys_ioctl(fd,VOID_TTY_ECHO_ON,0);if(r==0)return 1;libc_errno=(int)-r;return 0;}
int gethostname(char*b,size_t n){struct utsname u;if(!b||!n){libc_errno=EINVAL;return -1;}if(sys_uname(&u)<0){libc_errno=EIO;return -1;}size_t i=0;while(i+1<n&&u.nodename[i]){b[i]=u.nodename[i];i++;}b[i]=0;if(u.nodename[i]){libc_errno=ENAMETOOLONG;return -1;}return 0;}
int uname(struct utsname*out){long r=sys_uname(out);return cvt(r);}
int sysconf(int n){if(n==_SC_CLK_TCK)return 100;libc_errno=EINVAL;return -1;}
pid_t fork(void){return (pid_t)cvt(sys_fork());}
pid_t getpid(void){return (pid_t)sys_getpid();}
pid_t getppid(void){return 1;}
pid_t getpgrp(void){return getpid();}
uid_t getuid(void){return (uid_t)sys_getuid();}
uid_t geteuid(void){return (uid_t)sys_geteuid();}
int execve(const char*p,char *const a[],char *const e[]){long r=sys_execve(p,(long)a,(long)e);return cvt(r);}
int execvp(const char*f,char *const a[]){if(!f||!*f){libc_errno=ENOENT;return -1;}if(__builtin_strchr(f,'/'))return execve(f,a,environ);char path[PATH_MAX];const char *env=getenv("PATH");if(!env)env="/bin:/usr/bin:/boot";while(*env){size_t n=0;while(env[n]&&env[n]!=':'&&n<PATH_MAX/2-1)n++;size_t i=0;while(i<n){path[i]=env[i];i++;}if(i)path[i++]='/';for(size_t j=0;f[j]&&i<PATH_MAX-1;j++)path[i++]=f[j];path[i]=0;execve(path,a,environ);if(libc_errno==ENOENT&&i+4<PATH_MAX&&!__builtin_strchr(f,'.')){path[i]='.';path[i+1]='e';path[i+2]='l';path[i+3]='f';path[i+4]=0;execve(path,a,environ);}if(libc_errno!=ENOENT&&libc_errno!=ENOTDIR)return -1;env+=n;if(*env==':')env++;}if(!__builtin_strchr(f,'.')){size_t fl=strlen(f);if(6+fl+5<=PATH_MAX){char bp[PATH_MAX];memcpy(bp,"/boot/",6);memcpy(bp+6,f,fl);memcpy(bp+6+fl,".elf",5);execve(bp,a,environ);}}libc_errno=ENOENT;return -1;}
void _exit(int s){sys_exit(s);}
int waitpid(pid_t p,int*s,int opt){for(;;){long raw=0;long r=sys_wait4(p,s?&raw:0,opt);if(r>0){if(s)*s=((int)raw&0xff)<<8;return (int)r;}if(r<0)return cvt(r);if(opt&WNOHANG)return 0;sys_sched_yield();}}
pid_t wait(int*s){return waitpid(-1,s,0);}
int kill(pid_t p,int s){return cvt(sys_kill(p,s));}
mode_t umask(mode_t m){return (mode_t)sys_umask(m);}
int sigprocmask(int h,const sigset_t*s,sigset_t*o){return cvt(sys_sigprocmask(h,(const uint64_t*)s,(uint64_t*)o));}
static void (*signal_handlers[NSIG])(int);
int sigaction(int sig,const struct sigaction *a,struct sigaction *old){if(sig<1||sig>=NSIG){libc_errno=EINVAL;return -1;}if(old){old->sa_handler=signal_handlers[sig];old->sa_mask=0;old->sa_flags=0;}if(a){struct void_sigaction va={0};va.handler=(uint64_t)(uintptr_t)a->sa_handler;va.mask=a->sa_mask;va.flags=(uint64_t)a->sa_flags;long r=sys_sigaction(sig,&va,0);if(r<0)return cvt(r);signal_handlers[sig]=a->sa_handler;}return 0;}
void (*signal(int sig,void(*h)(int)))(int){if(sig<1||sig>=NSIG||sig==SIGKILL||sig==SIGSTOP){libc_errno=EINVAL;return SIG_ERR;}struct sigaction a,old;a.sa_handler=h;a.sa_mask=0;a.sa_flags=0;if(sigaction(sig,&a,&old)<0)return SIG_ERR;return old.sa_handler;}
int sigemptyset(sigset_t*s){if(!s){libc_errno=EINVAL;return -1;}*s=0;return 0;}
int sigfillset(sigset_t*s){if(!s){libc_errno=EINVAL;return -1;}*s=~(sigset_t)0;return 0;}
int sigaddset(sigset_t*s,int n){if(!s||n<1||n>64){libc_errno=EINVAL;return -1;}*s|=(sigset_t)1<<(n-1);return 0;}
int sigdelset(sigset_t*s,int n){if(!s||n<1||n>64){libc_errno=EINVAL;return -1;}*s&=~((sigset_t)1<<(n-1));return 0;}
int sigismember(const sigset_t*s,int n){if(!s||n<1||n>64){libc_errno=EINVAL;return -1;}return !!(*s&((sigset_t)1<<(n-1)));}
int stat(const char*p,struct stat*s){if(!p||!s){libc_errno=EFAULT;return -1;}long fd=sys_open(p,O_RDONLY|O_DIRECTORY);int dir=fd>=0;if(!dir){int err=(int)-fd;fd=sys_open(p,O_RDONLY);if(fd<0)return cvt(fd);if(err==VE_NOTDIR)libc_errno=0;}s->st_mode=dir?S_IFDIR|0555:S_IFREG|0444;s->st_uid=s->st_gid=0;s->st_ino=(ino_t)fd;s->st_dev=0;s->st_size=0;if(!dir){long end=sys_lseek((int)fd,0,SEEK_END);if(end>=0)s->st_size=end;}sys_close((int)fd);return 0;}
int lstat(const char*p,struct stat*s){return stat(p,s);}
int fstat(int fd,struct stat*s){if(!s){libc_errno=EFAULT;return -1;}long cur=sys_lseek(fd,0,SEEK_CUR);if(cur<0){long r=sys_ioctl(fd,VOID_TTY_ECHO_ON,0);if(r<0)return cvt(cur);sys_ioctl(fd,VOID_TTY_ECHO_OFF,0);s->st_mode=0020000|0666;s->st_uid=s->st_gid=0;s->st_size=0;s->st_ino=(ino_t)fd;s->st_dev=0;return 0;}long end=sys_lseek(fd,0,SEEK_END);if(end<0)return cvt(end);sys_lseek(fd,cur,SEEK_SET);s->st_mode=S_IFREG|0444;s->st_uid=s->st_gid=0;s->st_size=end;s->st_ino=(ino_t)fd;s->st_dev=0;return 0;}
int chmod(const char*p,mode_t m){(void)p;(void)m;libc_errno=EROFS;return -1;}
int fchmod(int f,mode_t m){(void)f;(void)m;libc_errno=EROFS;return -1;}
DIR *opendir(const char*p){int fd=open(p,O_RDONLY|O_DIRECTORY);if(fd<0)return 0;DIR*d=malloc(sizeof(*d));if(!d){close(fd);libc_errno=ENOMEM;return 0;}d->fd=fd;d->eof=0;return d;}
struct dirent *readdir(DIR*d){if(!d||d->eof)return 0;long r=sys_readdir(d->fd,d->ent.d_name);if(r<0){cvt(r);d->eof=1;return 0;}if(r==0){d->eof=1;return 0;}d->ent.d_name[NAME_MAX]=0;d->ent.d_ino=0;d->ent.d_type=DT_UNKNOWN;return &d->ent;}
int closedir(DIR*d){if(!d){libc_errno=EINVAL;return -1;}int r=close(d->fd);free(d);return r;}
void rewinddir(DIR*d){if(d){d->eof=0;sys_lseek(d->fd,0,SEEK_SET);}}
static struct passwd rootpw={"root","x",0,0,"root","/","/bin/osh"};
struct passwd *getpwuid(uid_t u){if(u)return 0;return &rootpw;}
struct passwd *getpwnam(const char*n){return n&&strcmp(n,"root")==0?&rootpw:0;}
int tcgetattr(int fd,struct termios*t){if(fd<0||fd>2||!t){libc_errno=ENOTTY;return -1;}if(!isatty(fd))return -1;memset(t,0,sizeof(*t));t->c_lflag=ICANON|ECHO|ISIG;return 0;}
int tcsetattr(int fd,int a,const struct termios*t){(void)a;if(!t||!isatty(fd)){libc_errno=ENOTTY;return -1;}if((t->c_lflag&(ICANON|ECHO))!=(ICANON|ECHO)){libc_errno=ENOTTY;return -1;}return 0;}
pid_t tcgetpgrp(int fd){(void)fd;return getpid();}
int tcsetpgrp(int fd,pid_t p){(void)fd;(void)p;return 0;}
int session_id_ok(const char *id){if(!id||!*id)return 0;size_t n=0;for(;id[n];n++)if(n>=64||!((id[n]>='a'&&id[n]<='z')||(id[n]>='A'&&id[n]<='Z')||(id[n]>='0'&&id[n]<='9')||id[n]=='-'||id[n]=='_'||id[n]=='.'))return 0;return strcmp(id,".")&&strcmp(id,"..");}
int session_client(const char *id){(void)id;libc_errno=ENOSYS;return 125;}
int session_list(void){libc_errno=ENOSYS;return 125;}
int session_kill(const char *id){(void)id;libc_errno=ENOSYS;return 125;}
