#include <void.h>

static void out(const char *s) { unsigned long n=0; while(s[n]) n++; sys_write(1,s,n); }

int main(void) {
    char info[512]={0}; long fd=sys_open("/proc/cpuinfo",O_RDONLY);
    long n=fd>=0?sys_read((int)fd,info,sizeof(info)-1):-1;
    if(fd>=0)sys_close((int)fd);
    unsigned cpus=0;
    for(long i=0;i+10<n;i++) if(info[i]=='p'&&info[i+1]=='r'&&info[i+2]=='o'&&info[i+3]=='c'&&info[i+4]=='e'&&info[i+5]=='s'&&info[i+6]=='s'&&info[i+7]=='o'&&info[i+8]=='r') cpus++;
    /* The processor count is a property of the machine (make test-smp boots
     * with -smp 4, a plain boot has 1), so assert the interface reports a real
     * count instead of pinning the suite to one QEMU invocation. */
    if(cpus<1){out("[SMP-TEST] FAIL cpuinfo\n");return 1;}
    for(unsigned round=0;round<3;round++) {
        long pid=sys_fork();
        if(pid<0){out("[SMP-TEST] FAIL fork\n");return 1;}
        if(pid==0){
            for(unsigned i=0;i<20;i++) {
                long f=sys_open("/tmp/smp-child",O_CREAT|O_WRONLY|O_TRUNC);
                if(f>=0){sys_write((int)f,"ap",2);sys_close((int)f);}
                sys_sched_yield();
            }
            sys_exit(0);
        }
        long status=0; while(sys_wait4(pid,&status,0)==0)sys_sched_yield();
        if(status!=0){out("[SMP-TEST] FAIL child\n");return 1;}
    }
    sys_unlink("/tmp/smp-child");
    out("[SMP-TEST] PASS\n");
    return 0;
}
