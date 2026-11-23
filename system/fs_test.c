/* VoidOS Step 1 VFS + tmpfs regression. */
#include <void.h>
#include <libc/string.h>

static int fails;
static void check(const char *label, int ok) {
    char line[128]; unsigned long n=0; const char *p="[FS] ";
    while(*p)line[n++]=*p++;
    while(*label&&n<90)line[n++]=*label++;
    p=ok?": PASS\n":": FAIL\n";while(*p)line[n++]=*p++;
    sys_write(1,line,n);if(!ok)fails++;
}

static int same(const char *a,const char *b){while(*a&&*b&&*a==*b){a++;b++;}return *a==*b;}

int main(void){
    char buf[64]={0};
    long fd=sys_open("/hello.txt",O_RDONLY);
    check("voidfs root read",fd>=3);
    long wr=sys_open("/hello.txt",O_WRONLY);
    check("voidfs rejects write open",wr==-VE_ACCES);
    if(fd>=0)sys_close((int)fd);

    check("tmpfs mounted at /tmp",sys_open("/tmp",O_RDONLY|O_DIRECTORY)>=3);
    fd=sys_open("/tmp/fs-step1.txt",O_CREAT|O_WRONLY|O_TRUNC);
    check("tmpfs create/write open",fd>=3);
    if(fd>=0){long n=sys_write((int)fd,"alpha",5);check("tmpfs write",n==5);sys_close((int)fd);}
    fd=sys_open("/tmp/fs-step1.txt",O_RDONLY);
    long n=fd>=0?sys_read((int)fd,buf,5):-1;check("tmpfs read back",n==5&&same(buf,"alpha"));if(fd>=0)sys_close((int)fd);

    fd=sys_open("/tmp/fs-step1.txt",O_WRONLY|O_APPEND);
    long an=fd>=0?sys_write((int)fd,"+",1):-1;check("tmpfs append",an==1);if(fd>=0)sys_close((int)fd);
    fd=sys_open("/tmp/fs-step1.txt",O_WRONLY|O_TRUNC);
    check("tmpfs truncate",fd>=0);if(fd>=0)sys_close((int)fd);
    fd=sys_open("/tmp/fs-step1.txt",O_RDONLY);n=fd>=0?sys_read((int)fd,buf,5):-1;check("tmpfs trunc size",n==0);if(fd>=0)sys_close((int)fd);

    fd=sys_open("/tmp/exclusive",O_CREAT|O_EXCL|O_WRONLY);
    check("tmpfs create exclusive",fd>=3);
    check("tmpfs unlink open file busy",sys_unlink("/tmp/exclusive")==-VE_BUSY);
    check("tmpfs mount restricted to init",sys_umount("/tmp")==-VE_PERM);
    if(fd>=0)sys_close((int)fd);
    long ex=sys_open("/tmp/exclusive",O_CREAT|O_EXCL|O_WRONLY);
    check("tmpfs exclusive rejects existing",ex==-VE_EXIST);
    if(ex>=0)sys_close((int)ex);
    check("tmpfs remove exclusive",sys_unlink("/tmp/exclusive")==0);
    check("tmpfs mkdir",sys_mkdir("/tmp/dir")==0);
    fd=sys_open("/tmp/dir/file",O_CREAT|O_WRONLY);check("tmpfs nested create",fd>=3);if(fd>=0)sys_close((int)fd);
    check("tmpfs rename",sys_rename("/tmp/dir/file","/tmp/dir/renamed")==0);
    check("tmpfs unlink",sys_unlink("/tmp/dir/renamed")==0);
    check("tmpfs rmdir",sys_rmdir("/tmp/dir")==0);

    fd=sys_open("/tmp/map",O_CREAT|O_RDWR|O_TRUNC);
    if(fd>=0)sys_write((int)fd,"map",3);
    void *m=fd>=0?sys_mmap(0,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE, (int)fd,0):MAP_FAILED;
    check("tmpfs file mmap",m!=MAP_FAILED&&((char *)m)[0]=='m'&&((char *)m)[2]=='p');
    if(m!=MAP_FAILED)sys_munmap(m,4096);
    if(fd>=0)sys_close((int)fd);
    check("tmpfs unlink mapped file",sys_unlink("/tmp/map")==0);

    void_mount_info_t mi[8];long mc=sys_mount_info(mi,8);int saw_tmp=0,saw_home=0,saw_var=0;
    for(long i=0;i<mc;i++){if(same(mi[i].path,"/tmp"))saw_tmp=1;if(same(mi[i].path,"/home"))saw_home=1;if(same(mi[i].path,"/var"))saw_var=1;}
    check("mount table has defaults",mc>=4&&saw_tmp&&saw_home&&saw_var);
    fd=sys_open("/proc/mounts",O_RDONLY);memset(buf,0,sizeof(buf));n=fd>=0?sys_read((int)fd,buf,sizeof(buf)-1):-1;
    check("/proc/mounts visible",n>0);if(fd>=0)sys_close((int)fd);
    check("/proc/mounts reports tmpfs",buf[0]=='v');

    /* BeFS on a real virtio-blk disk, exercised through the syscall layer. */
    int saw_befs=0;
    for(long i=0;i<mc;i++)if(same(mi[i].path,"/mnt/befs"))saw_befs=1;
    check("befs mounted at /mnt/befs",saw_befs);
    if(saw_befs){
        fd=sys_open("/mnt/befs/user.txt",O_CREAT|O_RDWR|O_TRUNC);
        check("befs create",fd>=3);
        if(fd>=0){check("befs write",sys_write((int)fd,"disk",4)==4);sys_close((int)fd);}
        fd=sys_open("/mnt/befs/user.txt",O_RDONLY);
        memset(buf,0,sizeof(buf));n=fd>=0?sys_read((int)fd,buf,4):-1;
        check("befs read back",n==4&&same(buf,"disk"));
        if(fd>=0)sys_close((int)fd);
        check("befs sync",sys_sync()==0);
        check("befs unlink",sys_unlink("/mnt/befs/user.txt")==0);
        check("befs unlink gone",sys_open("/mnt/befs/user.txt",O_RDONLY)==-VE_NOENT);
        /* The kernel self-test leaves its boot counter on the volume. */
        fd=sys_open("/mnt/befs/selftest.log",O_RDONLY);
        memset(buf,0,sizeof(buf));n=fd>=0?sys_read((int)fd,buf,3):-1;
        check("befs persists across mounts",n>0&&buf[0]>='1'&&buf[0]<='9');
        if(fd>=0)sys_close((int)fd);
    }

    char line[64];unsigned long k=0;const char *head="[FS] Done: ";while(*head)line[k++]=*head++;line[k++]=(char)('0'+fails);const char *tail=" fail(s)\n";while(*tail)line[k++]=*tail++;sys_write(1,line,k);
    return fails?1:0;
}
