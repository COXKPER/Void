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

        /* ── Deliverable 2 stress tests ───────────────────────────────
         * 1. refcount lifecycle: open -> unlink -> write -> final close
         *    must free blocks only at the last close, never double-free. */
        long rc = sys_open("/mnt/befs/stress_rc", O_CREAT|O_RDWR|O_TRUNC);
        check("befs refcount open", rc>=3);
        if (rc>=0) {
            check("befs refcount unlink while open", sys_unlink("/mnt/befs/stress_rc")==0);
            check("befs refcount write after unlink", sys_write((int)rc,"still-open",10)==10);
            check("befs refcount close", sys_close((int)rc)==0);
            check("befs refcount gone", sys_open("/mnt/befs/stress_rc",O_RDONLY)==-VE_NOENT);
        }

        /* 2. >80 KiB file: first run covers 16 blocks, so writes past it must
         *    land in indirect runs. Pattern is position-dependent so a stale
         *    or misdirected block cannot pass verification. */
        long big = sys_open("/mnt/befs/stress_big", O_CREAT|O_RDWR|O_TRUNC);
        check("befs big open", big>=3);
        if (big>=0) {
            static char pattern[4096];
            long total = 81920;                    /* 20 blocks, past the 16-block first run */
            long written = 0;
            while (written < total) {
                for (long i=0;i<4096;i++) pattern[i]=(char)('A'+((written+i)%26));
                long w = sys_write((int)big, pattern, 4096);
                if (w != 4096) break;
                written += w;
            }
            check("befs big write 80K+", written==total);
            check("befs big sync", sys_sync()==0);
            check("befs big close", sys_close((int)big)==0);
            /* Re-read and verify the pattern survives the indirect runs. */
            /* Read a whole block per syscall: each read re-walks the inode's
             * block run, so 64-byte reads cost 64x the virtio round trips. */
            static char bigbuf[4096];
            big = sys_open("/mnt/befs/stress_big", O_RDONLY);
            int ok = big>=0;
            long got = 0;
            while (ok && got < total) {
                memset(bigbuf,0,sizeof(bigbuf));
                long r = sys_read((int)big, bigbuf, sizeof(bigbuf));
                if (r <= 0) { ok = 0; break; }
                for (long i=0;i<r;i++)
                    if (bigbuf[i] != (char)('A'+((got+i)%26))) { ok = 0; break; }
                got += r;
            }
            check("befs big verify indirect", ok && got==total);
            if (big>=0) sys_close((int)big);
            check("befs big unlink", sys_unlink("/mnt/befs/stress_big")==0);
        }

        /* 3. >32-entry directory forces B+tree node splits; enumerate back.
         * /mnt/befs is a persistent volume, so a run that was killed mid-test
         * leaves its directory (and files) behind: clear those first, or the
         * mkdir below fails on the second boot and the suite is not repeatable.
         * ponytail: 40 fixed names, so the sweep is exact - a general
         * "empty this directory" helper is only needed when the count varies. */
        {
            char left[64];
            for (int i=0;i<40;i++) {
                unsigned long z=0; const char *pre="/mnt/befs/stress_dir/f";
                while(pre[z]){left[z]=pre[z];z++;}
                if(i>=10)left[z++]=(char)('0'+i/10);
                left[z++]=(char)('0'+i%10);left[z]=0;
                (void)sys_unlink(left);
            }
            (void)sys_rmdir("/mnt/befs/stress_dir");
        }
        check("befs split mkdir", sys_mkdir("/mnt/befs/stress_dir")==0);
        int splits_ok = 1;
        char nbuf[64];
        for (int i=0;i<40;i++) {
            nbuf[0]=0;
            const char *pre="/mnt/befs/stress_dir/f";
            unsigned long z=0; while(pre[z]){nbuf[z]=pre[z];z++;}
            if(i>=10)nbuf[z++]=(char)('0'+i/10);
            nbuf[z++]=(char)('0'+i%10);nbuf[z]=0;
            long f=sys_open(nbuf,O_CREAT|O_WRONLY|O_TRUNC);
            if(f<0){splits_ok=0;break;}
            if(sys_write((int)f,"x",1)!=1)splits_ok=0;
            if(sys_close((int)f)!=0)splits_ok=0;
        }
        check("befs split create 40", splits_ok);
        /* Every entry must still be findable after the tree rebuilt. */
        int found = 0;
        for (int i=0;i<40;i++) {
            nbuf[0]=0;
            const char *pre="/mnt/befs/stress_dir/f";
            unsigned long z=0; while(pre[z]){nbuf[z]=pre[z];z++;}
            if(i>=10)nbuf[z++]=(char)('0'+i/10);
            nbuf[z++]=(char)('0'+i%10);nbuf[z]=0;
            long f=sys_open(nbuf,O_RDONLY);
            if(f>=0){found++;sys_close((int)f);}
        }
        check("befs split find 40", found==40);
        check("befs split sync", sys_sync()==0);
        int removed = 0;
        for (int i=0;i<40;i++) {
            nbuf[0]=0;
            const char *pre="/mnt/befs/stress_dir/f";
            unsigned long z=0; while(pre[z]){nbuf[z]=pre[z];z++;}
            if(i>=10)nbuf[z++]=(char)('0'+i/10);
            nbuf[z++]=(char)('0'+i%10);nbuf[z]=0;
            if(sys_unlink(nbuf)==0)removed++;
        }
        check("befs split unlink 40", removed==40);
        check("befs split rmdir", sys_rmdir("/mnt/befs/stress_dir")==0);

        /* 4. edge-case semantics across all backends. */
        /* rmdir of a non-empty directory must be refused. (Mount roots are
         * handled by the parent's RO voidfs and return -VE_ACCES, so pin a
         * real subdirectory with a file in each backend.) */
        check("tmpfs ne mkdir", sys_mkdir("/tmp/ne")==0);
        fd=sys_open("/tmp/ne/pin",O_CREAT|O_WRONLY);if(fd>=0)sys_close((int)fd);
        check("tmpfs rmdir nonempty", sys_rmdir("/tmp/ne")==-VE_NOTEMPTY);
        check("tmpfs ne cleanup", sys_unlink("/tmp/ne/pin")==0&&sys_rmdir("/tmp/ne")==0);
        check("befs ne mkdir", sys_mkdir("/mnt/befs/ne")==0);
        fd=sys_open("/mnt/befs/ne/pin",O_CREAT|O_WRONLY);if(fd>=0)sys_close((int)fd);
        check("befs rmdir nonempty", sys_rmdir("/mnt/befs/ne")==-VE_NOTEMPTY);
        check("befs ne cleanup", sys_unlink("/mnt/befs/ne/pin")==0&&sys_rmdir("/mnt/befs/ne")==0);
        fd=sys_open("/tmp/xdev-src",O_CREAT|O_WRONLY);check("xdev-src create",fd>=3);if(fd>=0)sys_close((int)fd);
        check("rename cross-mount", sys_rename("/tmp/xdev-src","/mnt/befs/xdev-dst")==-VE_XDEV);
        check("rename within tmpfs", sys_rename("/tmp/xdev-src","/tmp/xdev-dst")==0);
        check("rename cross-mount back", sys_rename("/tmp/xdev-dst","/mnt/befs/xdev-dst")==-VE_XDEV);
        check("xdev-dst still in tmpfs", sys_unlink("/tmp/xdev-dst")==0);
        fd=sys_open("/tmp/trailing",O_CREAT|O_WRONLY);
        check("create normal",fd>=3);if(fd>=0)sys_close((int)fd);
        check("create trailing slash", sys_open("/tmp/slashed/",O_CREAT|O_WRONLY)==-VE_NOTDIR);
        check("befs create trailing slash", sys_open("/mnt/befs/slashed/",O_CREAT|O_WRONLY)==-VE_NOTDIR);
        check("trailing slash no inode", sys_open("/tmp/slashed",O_RDONLY)==-VE_NOENT);
        check("trailing slash befs no inode", sys_open("/mnt/befs/slashed",O_RDONLY)==-VE_NOENT);
        check("tmpfs cleanup", sys_unlink("/tmp/trailing")==0);
    }

    char line[64];unsigned long k=0;const char *head="[FS] Done: ";while(*head)line[k++]=*head++;line[k++]=(char)('0'+fails);const char *tail=" fail(s)\n";while(*tail)line[k++]=*tail++;sys_write(1,line,k);
    return fails?1:0;
}
