/* VoidOS extra libc helpers for osh. SPDX-License-Identifier: MIT OR GPL-2.0-only */
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <sys/times.h>
#include <setjmp.h>
#include <stdarg.h>
#include <void.h>
#include <libc/fmt.h>

extern char **environ;
static char *env_copy[128];
static int env_ready;
static void *osh_malloc(unsigned long n) { return malloc((size_t)n); }
static void osh_free(void *p) { free(p); }

time_t time(time_t *out) { long v=sys_time(0); if(v<0){errno=(int)-v;return (time_t)-1;} if(out)*out=v; return v; }
clock_t clock(void) { return (clock_t)-1; }
static int leap(int y){return y%4==0&&(y%100!=0||y%400==0);}
struct tm *gmtime_r(const time_t *tp,struct tm *o){if(!tp||!o)return 0;long long x=*tp,days=x/86400,sec=x%86400;if(sec<0){sec+=86400;days--;}long long z=days+719468;long long era=(z>=0?z:z-146096)/146097;unsigned doe=(unsigned)(z-era*146097);unsigned yoe=(doe-doe/1460+doe/36524-doe/146096)/365;long long y=(long long)yoe+era*400;unsigned doy=doe-(365*yoe+yoe/4-yoe/100);unsigned mp=(5*doy+2)/153;unsigned d=doy-(153*mp+2)/5+1;unsigned m=mp+(mp<10?3:-9);y+=(m<=2);o->tm_year=(int)y-1900;o->tm_mon=(int)m-1;o->tm_mday=(int)d;o->tm_hour=(int)(sec/3600);o->tm_min=(int)(sec/60%60);o->tm_sec=(int)(sec%60);o->tm_wday=(int)((days+4)%7);if(o->tm_wday<0)o->tm_wday+=7;o->tm_yday=(int)(days-(365*(y-1970)+(y-1969)/4-(y-1901)/100+(y-1601)/400));o->tm_isdst=0;return o;}
struct tm *gmtime(const time_t*t){static struct tm o;return gmtime_r(t,&o);}
struct tm *localtime(const time_t*t){return gmtime(t);}
time_t mktime(struct tm*t){if(!t)return(time_t)-1;int y=t->tm_year+1900,m=t->tm_mon;while(m<0){m+=12;y--;}while(m>=12){m-=12;y++;}static const int md[]={31,28,31,30,31,30,31,31,30,31,30,31};long long days=0;for(int k=1970;k<y;k++)days+=365+leap(k);for(int k=1970;k>y;k--)days-=365+leap(k-1);for(int k=0;k<m;k++)days+=md[k]+(k==1&&leap(y));days+=t->tm_mday-1;time_t v=days*86400LL+t->tm_hour*3600LL+t->tm_min*60LL+t->tm_sec;gmtime_r(&v,t);return v;}

char *strchr(const char*s,int c){for(;;s++){if(*s==(char)c)return (char*)s;if(!*s)return 0;}}
char *strrchr(const char*s,int c){const char*r=0;do{if(*s==(char)c)r=s;}while(*s++);return (char*)r;}
char *strstr(const char*h,const char*n){if(!*n)return (char*)h;for(;*h;h++){const char*a=h,*b=n;while(*a&&*b&&*a==*b){a++;b++;}if(!*b)return (char*)h;}return 0;}
int strcasecmp(const char*a,const char*b){while(*a&&*b){int x=tolower((unsigned char)*a++),y=tolower((unsigned char)*b++);if(x!=y)return x-y;}return (unsigned char)*a-(unsigned char)*b;}
void *memchr(const void*s,int c,size_t n){const unsigned char*p=s;while(n--){if(*p==(unsigned char)c)return(void*)p;p++;}return 0;}
char *strerror(int e){static char b[32];const char*s="unknown error";switch(e){case 0:s="success";break;case 2:s="no such file or directory";break;case 9:s="bad file descriptor";break;case 12:s="out of memory";break;case 13:s="permission denied";break;case 20:s="not a directory";break;case 21:s="is a directory";break;case 22:s="invalid argument";break;case 30:s="read-only filesystem";break;case 38:s="function not implemented";break;case 39:s="directory not empty";break;default:snprintf(b,sizeof b,"error %d",e);return b;}return(char*)s;}
int atoi(const char*s){return(int)strtol(s,0,10);}long atol(const char*s){return strtol(s,0,10);}long long atoll(const char*s){return strtoll(s,0,10);}long long strtoll(const char*s,char**e,int b){return(long long)strtol(s,e,b);}
static int env_eq(const char*a,const char*b,size_t n){return !strncmp(a,b,n)&&a[n]=='=';}
static void env_init(void){if(env_ready)return;env_ready=1;unsigned i=0;if(environ && (uintptr_t)environ>=0x1000 && (uintptr_t)environ<0x0000800000000000ULL)while(i<127&&environ[i]&&(uintptr_t)environ[i]>=0x1000&&(uintptr_t)environ[i]<0x0000800000000000ULL){env_copy[i]=environ[i];i++;}env_copy[i]=0;environ=env_copy;__libc_set_environ(env_copy);}
char *getenv(const char*n){if(!n)return 0;env_init();size_t z=strlen(n);for(int i=0;environ[i];i++)if(env_eq(environ[i],n,z))return strchr(environ[i],'=')+1;return 0;}
int setenv(const char*n,const char*v,int over){if(!n||!*n||!v||strchr(n,'=')){errno=EINVAL;return -1;}env_init();size_t z=strlen(n);int i=0;while(environ[i]&&!env_eq(environ[i],n,z))i++;if(environ[i]&&!over)return 0;if(i>=126){errno=ENOMEM;return -1;}size_t len=z+strlen(v)+2;char*p=osh_malloc(len);if(!p){errno=ENOMEM;return -1;}memcpy(p,n,z);p[z]='=';strcpy(p+z+1,v);environ[i]=p;if(!environ[i+1])environ[i+1]=0;return 0;}
int unsetenv(const char*n){if(!n||!*n||strchr(n,'=')){errno=EINVAL;return -1;}env_init();size_t z=strlen(n);for(int i=0;environ[i];)if(env_eq(environ[i],n,z)){do{environ[i]=environ[i+1];}while(environ[i++]);}else i++;return 0;}
int getchar(void){return fgetc(stdin);}
clock_t times(struct tms*t){if(t){t->tms_utime=t->tms_stime=t->tms_cutime=t->tms_cstime=0;}return 0;}
struct tm *localtime_r(const time_t*t,struct tm*out){return gmtime_r(t,out);}
size_t strftime(char*b,size_t n,const char*f,const struct tm*t){size_t w=0;for(size_t i=0;f[i]&&w+1<n;i++){if(f[i]=='%'&&f[i+1]){char tmp[32];int k=0;char c=f[++i];switch(c){case 'Y':k=snprintf(tmp,sizeof tmp,"%04d",t->tm_year+1900);break;case 'm':k=snprintf(tmp,sizeof tmp,"%02d",t->tm_mon+1);break;case 'd':k=snprintf(tmp,sizeof tmp,"%02d",t->tm_mday);break;case 'H':k=snprintf(tmp,sizeof tmp,"%02d",t->tm_hour);break;case 'M':k=snprintf(tmp,sizeof tmp,"%02d",t->tm_min);break;case 'S':k=snprintf(tmp,sizeof tmp,"%02d",t->tm_sec);break;case '%':tmp[0]='%';tmp[1]=0;k=1;break;default:tmp[0]='%';tmp[1]=c;tmp[2]=0;k=2;}if(w+(size_t)k>=n)break;memcpy(b+w,tmp,k);w+=k;}else b[w++]=f[i];}if(n)b[w]=0;return w;}
void qsort(void*b,size_t n,size_t z,int(*cmp)(const void*,const void*)){char*t=b,tmp[256];if(!z||z>sizeof tmp)return;for(size_t i=1;i<n;i++){memcpy(tmp,t+i*z,z);size_t j=i;while(j&&cmp(t+(j-1)*z,tmp)>0){memmove(t+j*z,t+(j-1)*z,z);j--;}memcpy(t+j*z,tmp,z);}}
void longjmp(jmp_buf env,int val){__void_jmp_buf*b=env;__asm__ volatile("mov %0, %%rbx\n\tmov %1, %%rbp\n\tmov %2, %%r12\n\tmov %3, %%r13\n\tmov %4, %%r14\n\tmov %5, %%r15\n\tmov %6, %%rsp\n\tjmp *%7"::"m"(b->rbx),"m"(b->rbp),"m"(b->r12),"m"(b->r13),"m"(b->r14),"m"(b->r15),"m"(b->rsp),"m"(b->rip),"a"(val?val:1):"memory");__builtin_unreachable();}
int cpp_regex_match_rematch(const char*s,const char*p,char***out,int*count){(void)s;(void)p;if(out)*out=0;if(count)*count=0;return 0;}
void cpp_regex_free_rematch(char**m,int n){(void)n;osh_free(m);}
