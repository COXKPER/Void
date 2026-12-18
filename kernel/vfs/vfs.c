/* VoidOS VFS mount table and syscall dispatch. */
#include <void/vfs_internal.h>
#include <syscall/syscall.h>
#include <mm/kheap.h>
#include <mm/pmm.h>
#include <dev/tty.h>
#include <dev/kbd.h>
#include <void/boot.h>
#include <void/fb.h>
#include <dev/console.h>
#include <void/power.h>
#include <fs/ns.h>
#include <void/pseudo_fs.h>

#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define O_ACCMODE 3
#define O_CREAT 0x40
#define O_EXCL 0x80
#define O_TRUNC 0x200
#define O_APPEND 0x400
#define O_DIRECTORY 0x10000
#define VFS_ROOT_FDS 3

void power_request_init(uint32_t kind);

static vfs_mount_t g_mounts[VFS_MAX_MOUNTS];
static uint32_t g_mount_count;
static uint64_t g_file_id;
#define MAX_FSTYPES 8
typedef struct { char name[16]; vfs_fs_mount_fn fn; } fstype_t;
static fstype_t g_fstypes[MAX_FSTYPES];
static uint32_t g_fstype_count;

struct vfs_file_t { vfs_node_t *node; vfs_mount_t *mount; uint64_t pos, id; int refcount; int flags; void *backend_handle; };

/* Implemented by the writable in-memory backend in tmpfs.c. */
int tmpfs_mount(const char *source, const char *target);

uint64_t vfs_strlen(const char *s) { uint64_t n=0; if(s)while(s[n])n++; return n; }
bool vfs_streq(const char *a,const char *b) { if(!a||!b)return false;while(*a&&*a==*b){a++;b++;}return *a==*b; }
static void str_copy(char *d,const char *s,uint64_t cap) { uint64_t i=0;if(!cap)return;while(s&&s[i]&&i+1<cap){d[i]=s[i];i++;}d[i]=0; }

int vfs_normalize(const char *in,char *out,uint64_t cap) {
    if(!in||!out||cap<2||in[0]!='/')return -VE_INVAL;
    uint64_t starts[VFS_PATH_MAX/2],depth=0,pos=1;out[0]='/';
    const char *p=in+1;
    while(*p){while(*p=='/')p++;if(!*p)break;const char *s=p;while(*p&&*p!='/')p++;uint64_t n=(uint64_t)(p-s);
        uint64_t begin=pos;
        if(n==1&&s[0]=='.')continue;
        if(n==2&&s[0]=='.'&&s[1]=='.'){if(depth)pos=starts[--depth];continue;}
        if(n>=VFS_NAME_MAX||depth>=sizeof(starts)/sizeof(starts[0]))return -VE_NAMETOOLONG;
        if(pos>1){if(pos+1>=cap)return -VE_NAMETOOLONG;out[pos++]='/';}
        if(pos+n>=cap)return -VE_NAMETOOLONG;
        for(uint64_t i=0;i<n;i++)out[pos++]=s[i];
        starts[depth++]=begin;
    }
    out[pos]=0;return 0;
}
static void normalize_devices_alias(char *path){if(vfs_streq(path,"/Devices")){path[1]='d';path[2]='e';path[3]='v';path[4]=0;}}
int vfs_copy_user_path(process_t *p,uint64_t upath,char *out,uint64_t cap) {
    if(!p||!out||cap<2)return VE_INVAL;
    for(uint64_t i=0;i+1<cap;i++){if(upath>UINT64_MAX-i||!user_range_ok(p,upath+i,1,false))return VE_FAULT;uint8_t c;if(!copy_from_user(p,&c,upath+i,1))return VE_FAULT;out[i]=(char)c;if(!c)return 0;}
    return VE_NAMETOOLONG;
}
bool vfs_absolutize(process_t *p,const char *path,char *out,uint64_t cap) {
    if(!p||!path||!out||!cap)return false;
    if(path[0]=='/'){uint64_t n=vfs_strlen(path);if(n>=cap)return false;for(uint64_t i=0;i<=n;i++)out[i]=path[i];return true;}
    uint64_t c=vfs_strlen(p->cwd),n=vfs_strlen(path),extra=c>1?1:0;if(c+extra+n>=cap)return false;
    uint64_t i=0;for(;i<c;i++)out[i]=p->cwd[i];if(extra)out[i++]='/';for(uint64_t j=0;j<n;j++)out[i++]=path[j];out[i]=0;return true;
}

int vfs_register_fstype(const char *name,vfs_fs_mount_fn fn) {
    if(!name||!fn)return -VE_INVAL;
    uint64_t n=vfs_strlen(name);
    if(!n||n>=sizeof(g_fstypes[0].name))return -VE_INVAL;
    for(uint32_t i=0;i<g_fstype_count;i++)if(vfs_streq(name,g_fstypes[i].name))return -VE_EXIST;
    if(g_fstype_count>=MAX_FSTYPES)return -VE_NOMEM;
    str_copy(g_fstypes[g_fstype_count].name,name,sizeof(g_fstypes[0].name));
    g_fstypes[g_fstype_count++].fn=fn;
    return 0;
}
static vfs_fs_mount_fn lookup_fstype(const char *name){for(uint32_t i=0;i<g_fstype_count;i++)if(vfs_streq(name,g_fstypes[i].name))return g_fstypes[i].fn;return NULL;}
int vfs_mount(const char *path,const char *fstype,const vfs_ops_t *ops,void *fs,vfs_node_t *root,uint32_t flags) {
    if(!path||!fstype||!ops||!root)return -VE_INVAL;
    char norm[VFS_PATH_MAX];int e=vfs_normalize(path,norm,sizeof(norm));if(e)return e;normalize_devices_alias(norm);
    uint64_t flen=vfs_strlen(fstype);if(!flen||flen>=sizeof(g_mounts[0].fstype))return -VE_INVAL;
    if(!vfs_streq(norm,"/")){char parent[VFS_PATH_MAX];uint64_t n=vfs_strlen(norm),cut=n;while(cut>1&&norm[cut-1]!='/')cut--;uint64_t plen=cut>1?cut-1:1;for(uint64_t j=0;j<plen;j++)parent[j]=norm[j];parent[plen]=0;vfs_mount_t *pm;vfs_node_t *pn;if(vfs_resolve(parent,&pm,&pn)||pn->kind!=VFS_KIND_DIR)return -VE_NOENT;}
    for(uint32_t i=0;i<VFS_MAX_MOUNTS;i++)if(g_mounts[i].inuse&&vfs_streq(g_mounts[i].path,norm))return -VE_BUSY;
    if(g_mount_count>=VFS_MAX_MOUNTS)return -VE_NOMEM;
    for(uint32_t i=0;i<VFS_MAX_MOUNTS;i++)if(g_mounts[i].inuse&&vfs_streq(g_mounts[i].path,norm))return -VE_BUSY;
    for(uint32_t i=0;i<VFS_MAX_MOUNTS;i++)if(!g_mounts[i].inuse){vfs_mount_t *m=&g_mounts[i];str_copy(m->path,norm,sizeof(m->path));str_copy(m->fstype,fstype,sizeof(m->fstype));m->ops=ops;m->fs=fs;m->root=root;m->flags=flags;m->capacity_bytes=m->used_bytes=0;m->inuse=true;g_mount_count++;return (int)i;}
    return -VE_NOMEM;
}
int vfs_umount(const char *path) {
    if(!path)return -VE_INVAL;
    char norm[VFS_PATH_MAX];int e=vfs_normalize(path,norm,sizeof(norm));if(e)return e;if(vfs_streq(norm,"/"))return -VE_BUSY;
    for(uint32_t i=0;i<VFS_MAX_MOUNTS;i++)if(g_mounts[i].inuse&&vfs_streq(g_mounts[i].path,norm)){
            for(uint32_t j=0;j<VFS_MAX_MOUNTS;j++)if(j!=i&&g_mounts[j].inuse){uint64_t n=vfs_strlen(norm);if(n<vfs_strlen(g_mounts[j].path)){bool prefix=true;for(uint64_t k=0;k<n;k++)if(norm[k]!=g_mounts[j].path[k])prefix=false;if(prefix&&g_mounts[j].path[n]=='/')return -VE_BUSY;}}
            for(int j=0;j<MAX_PROCESSES;j++){process_t *p=process_get(j);if(!p)continue;for(int fd=VFS_ROOT_FDS;fd<MAX_FDS;fd++)if(p->fds[fd].type==FD_VFS){vfs_file_t *f=p->fds[fd].object;if(f&&f->mount==&g_mounts[i])return -VE_BUSY;}}
            if(g_mounts[i].ops->destroy)g_mounts[i].ops->destroy(g_mounts[i].fs,g_mounts[i].root);
            g_mounts[i].inuse=false;g_mount_count--;return 0;
    }
    return -VE_NOENT;
}
vfs_mount_t *vfs_mount_at(const char *path){if(!path)return NULL;char norm[VFS_PATH_MAX];if(vfs_normalize(path,norm,sizeof(norm)))return NULL;normalize_devices_alias(norm);for(uint32_t i=0;i<VFS_MAX_MOUNTS;i++)if(g_mounts[i].inuse&&vfs_streq(g_mounts[i].path,norm))return &g_mounts[i];return NULL;}
uint32_t vfs_mount_count(void){return g_mount_count;}
uint32_t vfs_mount_snapshot(void_mount_info_t *out,uint32_t cap){if(!out)return 0;uint32_t n=0;for(uint32_t i=0;i<VFS_MAX_MOUNTS&&n<cap;i++)if(g_mounts[i].inuse){str_copy(out[n].path,g_mounts[i].path,sizeof(out[n].path));str_copy(out[n].fstype,g_mounts[i].fstype,sizeof(out[n].fstype));out[n].flags=g_mounts[i].flags;out[n].reserved=0;out[n].capacity_bytes=g_mounts[i].capacity_bytes;out[n].used_bytes=g_mounts[i].ops->used_bytes?g_mounts[i].ops->used_bytes(g_mounts[i].fs):g_mounts[i].used_bytes;out[n].capacity_bytes=g_mounts[i].ops->capacity_bytes?g_mounts[i].ops->capacity_bytes(g_mounts[i].fs):g_mounts[i].capacity_bytes;n++;}return n;}

static vfs_mount_t *mount_for(const char *path,const char **rest) {
    vfs_mount_t *best=NULL;uint64_t bestlen=0;
    for(uint32_t i=0;i<VFS_MAX_MOUNTS;i++){vfs_mount_t *m=&g_mounts[i];if(!m->inuse)continue;uint64_t n=vfs_strlen(m->path);bool match=true;for(uint64_t j=0;j<n;j++)if(path[j]!=m->path[j]){match=false;break;}
        if(match&&(path[n]==0||path[n]=='/'||n==1)&&n>=bestlen){best=m;bestlen=n;}}
    if(!best)return NULL;
    const char *r=path+bestlen;while(*r=='/')r++;*rest=r;return best;
}
int vfs_resolve(const char *path,vfs_mount_t **mount,vfs_node_t **node) {
    if(!path||!mount||!node)return -VE_INVAL;
    uint64_t path_len=vfs_strlen(path);bool trailing_slash=path_len>1&&path[path_len-1]=='/';
    char norm[VFS_PATH_MAX];int e=vfs_normalize(path,norm,sizeof(norm));if(e)return e;normalize_devices_alias(norm);
    const char *rest;vfs_mount_t *m=mount_for(norm,&rest);if(!m)return -VE_NOENT;
    vfs_mount_t *exact=vfs_mount_at(norm);if(exact){*mount=exact;*node=exact->root;return trailing_slash&&exact->root->kind!=VFS_KIND_DIR?-VE_NOTDIR:0;}
    if(!*rest){*mount=m;*node=m->root;return 0;}
    vfs_node_t *cur=m->root;const char *p=rest;
    while(*p){
        const char *s=p;while(*p&&*p!='/')p++;uint64_t n=(uint64_t)(p-s);
        if(n>=VFS_NAME_MAX)return -VE_NAMETOOLONG;
        char name[VFS_NAME_MAX];for(uint64_t i=0;i<n;i++)name[i]=s[i];name[n]=0;
        if(cur->kind!=VFS_KIND_DIR)return -VE_NOTDIR;
        if(!m->ops->lookup)return -VE_NOENT;
        cur=m->ops->lookup(m->fs,cur,name);
        if(!cur)return -VE_NOENT;
        while(*p=='/')p++;
    }
    if(trailing_slash&&cur->kind!=VFS_KIND_DIR)return -VE_NOTDIR;
    *mount=m;*node=cur;return 0;
}

/* ── namespace-aware resolution ─────────────────────────────────────────
 * Walk `path` through the calling process's bind table: every candidate the
 * union produces is tried in order and the first one that exists wins.  A
 * process with no binds (every process at boot, and most after) gets exactly
 * one candidate — the path itself — so this defers to vfs_resolve().
 *
 * ponytail: candidates are tried by *existence*, not merged per directory
 * entry.  A union directory therefore shows the first member that has the
 * requested name; full readdir merging (9front's duplicate suppression across
 * members) needs an iterator that spans members.  Add it when a caller needs
 * it: the table already holds the ordered member list. */
int vfs_resolve_in(process_t *p, const char *path, vfs_mount_t **mount,
                   vfs_node_t **node) {
    if (!p || !p->ns || p->ns->count == 0) return vfs_resolve(path, mount, node);

    char cand[NS_MAX_MOUNTS * VFS_PATH_MAX];
    uint32_t n = ns_candidates(p->ns, path, cand, VFS_PATH_MAX, NS_MAX_MOUNTS);
    if (n == 0) {
        /* the path did not fit the candidate buffer: resolve it raw and let
         * vfs_resolve() report the real reason */
        return vfs_resolve(path, mount, node);
    }

    int first_err = -VE_NOENT;
    for (uint32_t i = 0; i < n; i++) {
        int e = vfs_resolve(cand + (uint64_t)i * VFS_PATH_MAX, mount, node);
        if (e == 0) return 0;
        if (i == 0) first_err = e;
    }
    return first_err;
}

/* mount-point validation (9front cmount's Emount rules)
 *   if(QTDIR & (old->qid.type^(*newp)->qid.type)) error(Emount);
 *   if((old->qid.type&QTDIR)==0 && order != MREPL) error(Emount);
 * i.e. a file may only be mounted over a file, and only with MREPL.  Both
 * paths must already exist: bind(2) does not create them. */
int64_t vfs_mount_point_ok(process_t *p, const char *from, const char *to,
                           int flags) {
    if (!p || !from || !to) return -VE_INVAL;

    vfs_mount_t *am = NULL, *bm = NULL;
    vfs_node_t *a = NULL, *b = NULL;
    int e = vfs_resolve_in(p, from, &am, &a);
    if (e) return e;
    e = vfs_resolve_in(p, to, &bm, &b);
    if (e) return e;

    bool adir = (a->kind == VFS_KIND_DIR);
    bool bdir = (b->kind == VFS_KIND_DIR);
    if (adir != bdir) return -VE_INVAL;                       /* Emount */
    if (!adir && (flags & 0x0003) != NS_MREPL) return -VE_INVAL;
    return 0;
}

void vfs_init_defaults(void) {
    for(uint32_t i=0;i<VFS_MAX_MOUNTS;i++)g_mounts[i].inuse=false;
    g_mount_count=0;g_fstype_count=0;
    vfs_node_t *root=NULL;if(voidfs_backend_init(&root)||!root){kprintf("[VFS] fatal: voidfs root unavailable\n\r");return;}
    if(vfs_mount("/","voidfs",&voidfs_vfs_ops,NULL,root,VFS_MNT_RO)<0){kprintf("[VFS] fatal: root mount failed\n\r");return;}
    vfs_register_fstype("tmpfs",tmpfs_mount);tmpfs_mount("none","/tmp");tmpfs_mount("none","/var");tmpfs_mount("none","/home");
    /* /proc is generated: the voidfs /proc nodes are the fallback shape and
     * this mount shadows them with the live generator tree. */
    int pe=procfs_mount("/proc");if(pe)kprintf("[VFS] procfs mount failed (%d); using embedded /proc\n\r",(uint64_t)(int64_t)pe);
}

static vfs_file_t *get_file(process_t *p,int fd){if(!p||fd<0||fd>=MAX_FDS||p->fds[fd].type!=FD_VFS)return NULL;return p->fds[fd].object;}
static void release_file(vfs_file_t *f){if(!f)return;if(--f->refcount>0)return;if(f->mount&&f->mount->ops->close&&f->backend_handle)f->mount->ops->close(f->mount->fs,f->node,f->backend_handle);if(f->mount&&f->mount->ops->release)f->mount->ops->release(f->mount->fs,f->node);if(f->node&&f->node->open_count)f->node->open_count--;kfree(f);}
void vfs_file_ref_inc(void *obj){vfs_file_t *f=obj;if(f)f->refcount++;}
int vfs_get_file_info(void *obj,const char **data,uint64_t *size,int *kind){vfs_file_t *f=obj;if(!f||!f->node)return -VE_BADF;if(data)*data=f->mount->ops->map_data?f->mount->ops->map_data(f->mount->fs,f->node,size):NULL;else if(size&&f->mount->ops->map_data)f->mount->ops->map_data(f->mount->fs,f->node,size);if(kind)*kind=(int)f->node->kind;if(f->node->kind==VFS_KIND_SPECIAL)return -VE_ACCES;return 0;}
void vfs_put_file_data(const char *data){if(data)kfree((void *)data);}

/* The caller's fd flags travel into ops->read so backends that care (the TTY
 * line discipline, O_NONBLOCK) see them without a node-side special case. */
static int64_t special_read(process_t *p,vfs_file_t *f,uint64_t ubuf,uint64_t count){uint8_t stage[VFS_STAGING_SIZE];uint64_t n=count>sizeof(stage)?sizeof(stage):count;int64_t r=f->mount->ops->read(f->mount->fs,f->node,f->pos,stage,n,(uint32_t)f->flags);if(r<=0)return r;if(!copy_to_user(p,ubuf,stage,(uint64_t)r))return -VE_FAULT;f->pos+=(uint64_t)r;return r;}
int64_t sys_vfs_open(process_t *p,uint64_t upath,int flags){
    if(!p)return -VE_PERM;
    char path[VFS_PATH_MAX],abs[VFS_PATH_MAX];int e=vfs_copy_user_path(p,upath,path,sizeof(path));if(e)return -e;if(!path[0])return -VE_NOENT;if(!vfs_absolutize(p,path,abs,sizeof(abs)))return -VE_NAMETOOLONG;
    uint64_t abs_len=vfs_strlen(abs);bool trailing_slash=abs_len>1&&abs[abs_len-1]=='/';
    char norm[VFS_PATH_MAX];e=vfs_normalize(abs,norm,sizeof(norm));if(e)return e;
    /* A trailing slash names a directory, never a creatable file: reject
     * BEFORE the O_CREAT branch can instantiate an inode. */
    if(trailing_slash&&(flags&O_CREAT)&&!(flags&O_DIRECTORY))return -VE_NOTDIR;
    vfs_mount_t *m=NULL;vfs_node_t *node=NULL;bool created=false;e=vfs_resolve_in(p,norm,&m,&node);
    if(e==-VE_NOENT&&(flags&O_CREAT)){
        uint64_t n=vfs_strlen(norm),cut=n;while(cut>1&&norm[cut-1]!='/')cut--;char leaf[VFS_NAME_MAX];uint64_t ll=n-cut;if(!ll||ll>=sizeof(leaf))return -VE_NAMETOOLONG;for(uint64_t i=0;i<ll;i++)leaf[i]=norm[cut+i];leaf[ll]=0;
        char parent[VFS_PATH_MAX];uint64_t pl=cut>1?cut-1:1;for(uint64_t i=0;i<pl;i++)parent[i]=norm[i];parent[pl]=0;
        vfs_node_t *dir=NULL;e=vfs_resolve_in(p,parent,&m,&dir);if(e)return e;if(m->flags&VFS_MNT_RO)return -VE_ACCES;if(!m->ops->create)return -VE_ACCES;
        e=m->ops->create(m->fs,dir,leaf,&node);if(e)return e;created=true;
    }else if(e)return e;
    if(trailing_slash&&node->kind!=VFS_KIND_DIR)return -VE_NOTDIR;
    if((flags&O_EXCL)&&(flags&O_CREAT)&&!created)return -VE_EXIST;
    if((flags&O_DIRECTORY)&&node->kind!=VFS_KIND_DIR)return -VE_NOTDIR;
    if(node->kind==VFS_KIND_DIR&&(flags&O_ACCMODE)!=O_RDONLY)return -VE_ISDIR;
    /* Writable special nodes (e.g. /proc/sysrq) live on the read-only root
     * mount by design; the node itself authorises writes via ops->write. */
    if((flags&O_ACCMODE)!=O_RDONLY&&(m->flags&VFS_MNT_RO)&&node->kind!=VFS_KIND_SPECIAL)return -VE_ACCES;
    if((flags&O_TRUNC)&&node->kind==VFS_KIND_REG&&(flags&O_ACCMODE)!=O_RDONLY){if(!m->ops->truncate)return -VE_ACCES;e=m->ops->truncate(m->fs,node,0);if(e)return e;}
    void *backend_handle=m->ops->open?m->ops->open(m->fs,node,flags):NULL;if(m->ops->open&&!backend_handle)return -VE_IO;
    vfs_file_t *f=kmalloc(sizeof(*f));if(!f){if(backend_handle&&m->ops->close)m->ops->close(m->fs,node,backend_handle);return -VE_NOMEM;}f->node=node;f->mount=m;f->pos=(flags&O_APPEND)?node->size:0;f->id=++g_file_id;f->refcount=1;f->flags=flags;f->backend_handle=backend_handle;node->open_count++;
    for(int fd=VFS_ROOT_FDS;fd<MAX_FDS;fd++)if(p->fds[fd].type==FD_NONE){p->fds[fd]=(fd_entry_t){.type=FD_VFS,.object=f,.offset=0,.flags=(uint32_t)flags};return fd;}
    node->open_count--;if(backend_handle&&m->ops->close)m->ops->close(m->fs,node,backend_handle);kfree(f);return -VE_NOMEM;
}
int64_t sys_vfs_read(process_t *p,int fd,uint64_t ubuf,uint64_t count){vfs_file_t *f=get_file(p,fd);if(!f)return -VE_BADF;if(f->node->kind==VFS_KIND_DIR)return -VE_ISDIR;if(!count)return 0;if(ubuf>UINT64_MAX-count)return -VE_FAULT;if(f->mount->ops->read_file){uint8_t stage[VFS_STAGING_SIZE];uint64_t n=count>sizeof(stage)?sizeof(stage):count;if(!user_range_ok(p,ubuf,n,true))return -VE_FAULT;int64_t r=f->mount->ops->read_file(f->mount->fs,f->node,f->backend_handle,f->pos,stage,n);if(r>0&&copy_to_user(p,ubuf,stage,(uint64_t)r)){f->pos+=(uint64_t)r;return r;}return r>0?-VE_FAULT:r;}if(f->node->kind==VFS_KIND_SPECIAL)return special_read(p,f,ubuf,count);
    uint8_t stage[VFS_STAGING_SIZE];uint64_t done=0;while(done<count){uint64_t n=count-done;if(n>sizeof(stage))n=sizeof(stage);int64_t r=f->mount->ops->read?f->mount->ops->read(f->mount->fs,f->node,f->pos,stage,n,(uint32_t)f->flags):-VE_NOSYS;if(r<0)return done?(int64_t)done:r;if(!r)break;if((uint64_t)r>n)return done?(int64_t)done:-VE_IO;if(!copy_to_user(p,ubuf+done,stage,(uint64_t)r))return done?(int64_t)done:-VE_FAULT;done+=(uint64_t)r;f->pos+=(uint64_t)r;if((uint64_t)r<n)break;}return (int64_t)done;}
int64_t sys_vfs_write(process_t *p,int fd,uint64_t ubuf,uint64_t count){vfs_file_t *f=get_file(p,fd);if(!f)return -VE_BADF;if(!count)return 0;if(ubuf>UINT64_MAX-count)return -VE_FAULT;if((f->flags&O_ACCMODE)==O_RDONLY)return -VE_BADF;if(f->mount->flags&VFS_MNT_RO&&f->node->kind!=VFS_KIND_SPECIAL)return -VE_ACCES;if(f->mount->ops->write_file){uint8_t stage[VFS_STAGING_SIZE];uint64_t n=count>sizeof(stage)?sizeof(stage):count;if(!user_range_ok(p,ubuf,n,false)||!copy_from_user(p,stage,ubuf,n))return -VE_FAULT;int64_t w=f->mount->ops->write_file(f->mount->fs,f->node,f->backend_handle,f->pos,stage,n);if(w>0)f->pos+=(uint64_t)w;return w;}if(f->node->kind==VFS_KIND_SPECIAL){if(!p)return -VE_PERM;uint8_t stage[VFS_STAGING_SIZE];uint64_t done=0;while(done<count){uint64_t n=count-done;if(n>sizeof(stage))n=sizeof(stage);if(!copy_from_user(p,stage,ubuf+done,n))return done?(int64_t)done:-VE_FAULT;if(f->node->private_data){int64_t w=f->mount->ops->write?f->mount->ops->write(f->mount->fs,f->node,f->pos,stage,n):-VE_ACCES;if(w<0)return done?(int64_t)done:w;done+=(uint64_t)w;}}return (int64_t)done;}
    if(!f->mount->ops->write)return -VE_ACCES;
    if(f->flags&O_APPEND)f->pos=f->node->size;
    uint8_t stage[VFS_STAGING_SIZE];uint64_t done=0;while(done<count){uint64_t n=count-done;if(n>sizeof(stage))n=sizeof(stage);if(!copy_from_user(p,stage,ubuf+done,n))return done?(int64_t)done:-VE_FAULT;int64_t w=f->mount->ops->write(f->mount->fs,f->node,f->pos,stage,n);if(w<0)return done?(int64_t)done:w;if((uint64_t)w>n)return done?(int64_t)done:-VE_IO;done+=(uint64_t)w;f->pos+=(uint64_t)w;if((uint64_t)w<n)break;}return (int64_t)done;}
int64_t sys_vfs_ioctl(process_t *p,int fd,uint64_t req,uint64_t arg){vfs_file_t *f=get_file(p,fd);if(!f||f->node->kind!=VFS_KIND_SPECIAL)return -VE_BADF;if(req!=VOID_FB_GET_INFO)return -VE_INVAL;if(!user_range_ok(p,arg,sizeof(void_fb_info_t),true))return -VE_FAULT;void_fb_info_t i={0};if(g_boot.fb){i.width=g_boot.fb->width;i.height=g_boot.fb->height;i.pitch=g_boot.fb->pitch;i.bpp=g_boot.fb->bpp;i.red_mask_size=g_boot.fb->red_mask_size;i.red_mask_shift=g_boot.fb->red_mask_shift;i.green_mask_size=g_boot.fb->green_mask_size;i.green_mask_shift=g_boot.fb->green_mask_shift;i.blue_mask_size=g_boot.fb->blue_mask_size;i.blue_mask_shift=g_boot.fb->blue_mask_shift;i.available=1;}return copy_to_user(p,arg,&i,sizeof(i))?0:-VE_FAULT;}
int64_t sys_vfs_close(process_t *p,int fd){vfs_file_t *f=get_file(p,fd);if(!f)return -VE_BADF;p->fds[fd].type=FD_NONE;p->fds[fd].object=NULL;p->fds[fd].offset=0;release_file(f);return 0;}
int64_t sys_vfs_lseek(process_t *p,int fd,int64_t off,int whence){vfs_file_t *f=get_file(p,fd);if(!f)return -VE_BADF;if(f->node->kind==VFS_KIND_DIR)return -VE_ISDIR;uint64_t size=f->node->size;int64_t base=whence==0?0:whence==1?(int64_t)f->pos:whence==2?(int64_t)size:-1;if(base<0||off>INT64_MAX-base||off< -base)return -VE_INVAL;int64_t pos=base+off;if(pos<0)return -VE_INVAL;f->pos=(uint64_t)pos;return pos;}
int64_t sys_vfs_chdir(process_t *p,uint64_t upath){if(!p)return -VE_PERM;char path[VFS_PATH_MAX],abs[VFS_PATH_MAX],norm[VFS_PATH_MAX];int e=vfs_copy_user_path(p,upath,path,sizeof(path));if(e)return -e;if(!vfs_absolutize(p,path,abs,sizeof(abs)))return -VE_NAMETOOLONG;e=vfs_normalize(abs,norm,sizeof(norm));if(e)return e;normalize_devices_alias(norm);vfs_mount_t *m;vfs_node_t *n;e=vfs_resolve_in(p,norm,&m,&n);if(e)return e;if(n->kind!=VFS_KIND_DIR)return -VE_NOTDIR;str_copy(p->cwd,norm,sizeof(p->cwd));return 0;}
int64_t sys_vfs_getcwd(process_t *p,uint64_t ubuf,uint64_t size){if(!p)return -VE_PERM;uint64_t n=vfs_strlen(p->cwd);if(n+1>size)return -VE_NAMETOOLONG;if(!user_range_ok(p,ubuf,n+1,true)||!copy_to_user(p,ubuf,p->cwd,n+1))return -VE_FAULT;return (int64_t)n;}
int64_t sys_vfs_readdir(process_t *p,int fd,uint64_t ubuf){vfs_file_t *f=get_file(p,fd);if(!f)return -VE_BADF;if(f->node->kind!=VFS_KIND_DIR)return -VE_NOTDIR;if(!f->mount->ops->readdir)return -VE_NOSYS;char name[VFS_NAME_MAX];int64_t n=f->mount->ops->readdir(f->mount->fs,f->node,f->pos,name,sizeof(name),NULL);if(n<=0)return n;if(!user_range_ok(p,ubuf,(uint64_t)n+1,true)||!copy_to_user(p,ubuf,name,(uint64_t)n+1))return -VE_FAULT;f->pos++;return n;}

static int64_t mutate(process_t *p,uint64_t upath,bool directory,bool remove){if(!p)return -VE_PERM;char path[VFS_PATH_MAX],abs[VFS_PATH_MAX],norm[VFS_PATH_MAX];int e=vfs_copy_user_path(p,upath,path,sizeof(path));if(e)return -e;if(!vfs_absolutize(p,path,abs,sizeof(abs)))return -VE_NAMETOOLONG;e=vfs_normalize(abs,norm,sizeof(norm));if(e)return e;if(vfs_streq(norm,"/Devices")){str_copy(norm,"/dev",sizeof(norm));}uint64_t n=vfs_strlen(norm),cut=n;while(cut>1&&norm[cut-1]!='/')cut--;char leaf[VFS_NAME_MAX];uint64_t l=n-cut;if(!l||l>=sizeof(leaf))return -VE_NAMETOOLONG;for(uint64_t i=0;i<l;i++)leaf[i]=norm[cut+i];leaf[l]=0;char par[VFS_PATH_MAX];uint64_t plen=cut>1?cut-1:1;for(uint64_t i=0;i<plen;i++)par[i]=norm[i];par[plen]=0;vfs_mount_t *m;vfs_node_t *dir;e=vfs_resolve_in(p,par,&m,&dir);if(e)return e;if(m->flags&VFS_MNT_RO)return -VE_ACCES;if(directory&&!remove)return m->ops->mkdir?m->ops->mkdir(m->fs,dir,leaf,NULL):-VE_ACCES;if(remove){vfs_node_t *target=m->ops->lookup?m->ops->lookup(m->fs,dir,leaf):NULL;if(!target)return -VE_NOENT;if(directory!=(target->kind==VFS_KIND_DIR))return directory?-VE_NOTDIR:-VE_ISDIR;return directory?(m->ops->rmdir?m->ops->rmdir(m->fs,dir,leaf):-VE_ACCES):(m->ops->unlink?m->ops->unlink(m->fs,dir,leaf):-VE_ACCES);}return -VE_INVAL;}
int64_t sys_vfs_mkdir(process_t *p,uint64_t path){return mutate(p,path,true,false);}
int64_t sys_vfs_unlink(process_t *p,uint64_t path){return mutate(p,path,false,true);}
int64_t sys_vfs_rmdir(process_t *p,uint64_t path){return mutate(p,path,true,true);}
int64_t sys_vfs_rename(process_t *p,uint64_t oldp,uint64_t newp){if(!p)return -VE_PERM;char a[VFS_PATH_MAX],b[VFS_PATH_MAX],aa[VFS_PATH_MAX],bb[VFS_PATH_MAX];int e=vfs_copy_user_path(p,oldp,a,sizeof(a));if(e)return -e;e=vfs_copy_user_path(p,newp,b,sizeof(b));if(e)return -e;if(!vfs_absolutize(p,a,aa,sizeof(aa))||!vfs_absolutize(p,b,bb,sizeof(bb)))return -VE_NAMETOOLONG;char an[VFS_PATH_MAX],bn[VFS_PATH_MAX];if((e=vfs_normalize(aa,an,sizeof(an)))||(e=vfs_normalize(bb,bn,sizeof(bn))))return e;uint64_t al=vfs_strlen(an),bl=vfs_strlen(bn),ac=al,bc=bl;while(ac>1&&an[ac-1]!='/')ac--;while(bc>1&&bn[bc-1]!='/')bc--;char aname[VFS_NAME_MAX],bname[VFS_NAME_MAX],ap[VFS_PATH_MAX],bp[VFS_PATH_MAX];uint64_t anl=al-ac,bnl=bl-bc;if(!anl||anl>=sizeof(aname)||!bnl||bnl>=sizeof(bname))return -VE_NAMETOOLONG;for(uint64_t i=0;i<anl;i++)aname[i]=an[ac+i];aname[anl]=0;for(uint64_t i=0;i<bnl;i++)bname[i]=bn[bc+i];bname[bnl]=0;uint64_t apl=ac>1?ac-1:1,bpl=bc>1?bc-1:1;for(uint64_t i=0;i<apl;i++)ap[i]=an[i];ap[apl]=0;for(uint64_t i=0;i<bpl;i++)bp[i]=bn[i];bp[bpl]=0;vfs_mount_t *am,*bm;vfs_node_t *ad,*bd;if((e=vfs_resolve_in(p,ap,&am,&ad))||(e=vfs_resolve_in(p,bp,&bm,&bd)))return e;if(am!=bm)return -VE_XDEV;if(am->flags&VFS_MNT_RO)return -VE_ACCES;return am->ops->rename?am->ops->rename(am->fs,ad,aname,bd,bname):-VE_ACCES;}
int vfs_sync_all(void){for(uint32_t i=0;i<VFS_MAX_MOUNTS;i++)if(g_mounts[i].inuse&&g_mounts[i].ops->sync){int e=g_mounts[i].ops->sync(g_mounts[i].fs);if(e)return e;}return 0;}
int64_t sys_vfs_sync(process_t *p){(void)p;return vfs_sync_all();}
static int64_t copy_user_string(process_t *p,uint64_t addr,char *out,uint64_t cap){int e=vfs_copy_user_path(p,addr,out,cap);return e?-e:0;}
int64_t sys_vfs_mount(process_t *p,uint64_t us,uint64_t ut,uint64_t uf,uint64_t flags){
    if(!p||p->pid!=1)return -VE_PERM;
    (void)flags;
    char src[VFS_PATH_MAX],target[VFS_PATH_MAX],type[16],abs[VFS_PATH_MAX];
    int64_t e;
    if((e=copy_user_string(p,us,src,sizeof(src)))<0||(e=copy_user_string(p,ut,target,sizeof(target)))<0||(e=copy_user_string(p,uf,type,sizeof(type)))<0)return e;
    if(!vfs_absolutize(p,target,abs,sizeof(abs)))return -VE_NAMETOOLONG;
    vfs_fs_mount_fn fn=lookup_fstype(type);
    return fn?fn(src,abs):-VE_NOSYS;
}
int64_t sys_vfs_umount(process_t *p,uint64_t ut){if(!p||p->pid!=1)return -VE_PERM;char path[VFS_PATH_MAX],abs[VFS_PATH_MAX];int64_t e=copy_user_string(p,ut,path,sizeof(path));if(e<0)return e;if(!vfs_absolutize(p,path,abs,sizeof(abs)))return -VE_NAMETOOLONG;return vfs_umount(abs);}
void vfs_close_process_fds(process_t *p){if(!p)return;for(int fd=0;fd<MAX_FDS;fd++){if(p->fds[fd].type==FD_VFS){release_file((vfs_file_t *)p->fds[fd].object);p->fds[fd]=(fd_entry_t){0};}else if(p->fds[fd].type==FD_PIPE)pipe_fd_release(&p->fds[fd]);}}
