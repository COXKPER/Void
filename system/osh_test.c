/* VoidOS osh ring-3 compatibility regression. SPDX-License-Identifier: MIT OR GPL-2.0-only */
#include <void.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>

static int failures;
static void check(const char *name,int ok){printf("[OSH] %s: %s\n",name,ok?"PASS":"FAIL");if(!ok)failures++;}
int main(void){
 char tmpl[]="/tmp/osh-test-XXXXXX";int fd=mkstemp(tmpl);check("mkstemp",fd>=0);if(fd<0)return 1;
 FILE *f=fdopen(fd,"w+");check("fdopen",f!=0);if(!f){close(fd);unlink(tmpl);return 1;}
 const char text[]="compat";check("fwrite",fwrite(text,1,sizeof(text)-1,f)==sizeof(text)-1);rewind(f);char buf[16]={0};check("fread",fread(buf,1,sizeof(text)-1,f)==sizeof(text)-1&&memcmp(buf,text,sizeof(text)-1)==0);fclose(f);
 struct stat st;check("stat",stat(tmpl,&st)==0&&st.st_size==(off_t)(sizeof(text)-1));
 int a=open(tmpl,O_RDONLY);int b=dup(a);memset(buf,0,sizeof buf);check("dup offset",read(a,buf,2)==2&&read(b,buf+2,4)==4&&memcmp(buf,text,6)==0);close(a);close(b);
 DIR *d=opendir("/tmp");int found=0;if(d){struct dirent *e;while((e=readdir(d)))if(strcmp(e->d_name,tmpl+5)==0)found=1;closedir(d);}check("readdir",found);
 int pfd[2];check("pipe",sys_pipe(pfd,0)==0);if(pfd[0]>=0&&pfd[1]>=0){const char msg[]="pipe-ok";char got[8]={0};check("pipe write",sys_write(pfd[1],msg,sizeof(msg)-1)==(long)sizeof(msg)-1);check("pipe read",sys_read(pfd[0],got,sizeof(msg)-1)==(long)sizeof(msg)-1&&memcmp(got,msg,sizeof(msg)-1)==0);sys_close(pfd[0]);sys_close(pfd[1]);}else failures++;
 unlink(tmpl);
 char *args[]={"/boot/osh.elf","--self-test",0};long pid=sys_fork();if(pid==0){sys_execve("/boot/osh.elf",(long)args,0);sys_exit(127);}int status=0;if(pid>0)while(sys_wait4(pid,(long*)&status,0)==0)sys_sched_yield();check("osh self-test exec",pid>0&&status==0);
 printf("[OSH] %d failures\n",failures);return failures?1:0;
}
