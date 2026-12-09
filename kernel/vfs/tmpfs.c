/* VoidOS memory-backed writable filesystem. */
#include <void/voidfs.h>
#include <syscall/syscall.h>
#include <mm/kheap.h>

#define TMPFS_MAX_BYTES (16ULL * 1024 * 1024)
typedef struct tmp_node {
    vfs_node_t vfs;
    char name[VFS_NAME_MAX];
    struct tmp_node *parent, *child, *sibling;
    uint8_t *data;
    uint64_t capacity;
} tmp_node_t;
typedef struct { tmp_node_t *root; uint64_t used; } tmpfs_t;

static uint64_t tlen(const char *s){uint64_t n=0;while(s&&s[n])n++;return n;}
static bool teq(const char *a,const char *b){if(!a||!b)return false;while(*a&&*a==*b){a++;b++;}return *a==*b;}
static bool valid_name(const char *s){if(!s||!s[0]||teq(s,".")||teq(s,"..")||tlen(s)>=VFS_NAME_MAX)return false;for(uint64_t i=0;s[i];i++)if(s[i]=='/')return false;return true;}
static tmp_node_t *tn(vfs_node_t *n){return n?(tmp_node_t *)n->private_data:NULL;}
static tmp_node_t *find(tmp_node_t *d,const char *name){for(tmp_node_t *c=d?d->child:NULL;c;c=c->sibling)if(teq(c->name,name))return c;return NULL;}
static tmp_node_t *new_node(uint32_t kind,const char *name){
    tmp_node_t *n=kmalloc(sizeof(*n));if(!n)return NULL;
    n->vfs.kind=kind;n->vfs.size=0;n->vfs.ino=(uint64_t)(uintptr_t)n;n->vfs.private_data=n;
    n->name[0]=0;n->parent=n->child=n->sibling=NULL;n->data=NULL;n->capacity=0;
    uint64_t i=0;while(name[i]&&i+1<sizeof(n->name)){n->name[i]=name[i];i++;}n->name[i]=0;
    return n;
}
static int add(tmp_node_t *dir,tmp_node_t *node){
    if(!dir||!node||dir->vfs.kind!=VFS_KIND_DIR||node->parent)return -VE_INVAL;
    if(find(dir,node->name))return -VE_EXIST;
    node->parent=dir;
    if(!dir->child)dir->child=node;else{tmp_node_t *p=dir->child;while(p->sibling)p=p->sibling;p->sibling=node;}
    return 0;
}
static tmp_node_t **slot(tmp_node_t *d,tmp_node_t *n){tmp_node_t **p=&d->child;while(*p&&*p!=n)p=&(*p)->sibling;return p;}
static vfs_node_t *lookup(void *fs,vfs_node_t *dir,const char *name){(void)fs;tmp_node_t *n=find(tn(dir),name);return n?&n->vfs:NULL;}
static int64_t read_file(void *fs,vfs_node_t *node,uint64_t pos,void *buf,uint64_t count,uint32_t flags){(void)fs;(void)flags;tmp_node_t *n=tn(node);if(!n||n->vfs.kind!=VFS_KIND_REG)return -VE_ISDIR;if(pos>=n->vfs.size)return 0;if(count>n->vfs.size-pos)count=n->vfs.size-pos;for(uint64_t i=0;i<count;i++)((uint8_t *)buf)[i]=n->data[pos+i];return (int64_t)count;}
static int reserve_data(tmpfs_t *fs,tmp_node_t *n,uint64_t need){
    if(need<=n->capacity)return 0;
    if(need>TMPFS_MAX_BYTES||need>UINT64_MAX-4095)return -VE_SPACE;
    uint64_t cap=(need+4095)&~4095ULL;
    uint64_t additional=cap-n->capacity;
    if(additional>TMPFS_MAX_BYTES||fs->used>TMPFS_MAX_BYTES-additional)return -VE_SPACE;
    uint8_t *data=kmalloc(cap);if(!data)return -VE_NOMEM;
    for(uint64_t i=0;i<n->vfs.size;i++)data[i]=n->data[i];
    for(uint64_t i=n->vfs.size;i<cap;i++)data[i]=0;
    if(n->data)kfree(n->data);
    fs->used+=cap-n->capacity;n->capacity=cap;n->data=data;return 0;
}
static int64_t write_file(void *opaque,vfs_node_t *node,uint64_t pos,const void *buf,uint64_t count){
    tmpfs_t *fs=opaque;tmp_node_t *n=tn(node);if(!fs||!n||n->vfs.kind!=VFS_KIND_REG)return -VE_ISDIR;if(pos>UINT64_MAX-count)return -VE_INVAL;
    uint64_t end=pos+count;if(end>n->vfs.size){int e=reserve_data(fs,n,end);if(e)return e;n->vfs.size=end;}else if(end>n->capacity){int e=reserve_data(fs,n,end);if(e)return e;}
    for(uint64_t i=0;i<count;i++)n->data[pos+i]=((const uint8_t *)buf)[i];
    return (int64_t)count;
}
static int create(void *opaque,vfs_node_t *dir,const char *name,vfs_node_t **out){(void)opaque;tmp_node_t *d=tn(dir);if(!d||!valid_name(name))return -VE_INVAL;tmp_node_t *n=new_node(VFS_KIND_REG,name);if(!n)return -VE_NOMEM;int e=add(d,n);if(e){kfree(n);return e;}if(out)*out=&n->vfs;return 0;}
static int mkdir(void *opaque,vfs_node_t *dir,const char *name,vfs_node_t **out){(void)opaque;tmp_node_t *d=tn(dir);if(!d||!valid_name(name))return -VE_INVAL;tmp_node_t *n=new_node(VFS_KIND_DIR,name);if(!n)return -VE_NOMEM;int e=add(d,n);if(e){kfree(n);return e;}if(out)*out=&n->vfs;return 0;}
static int unlink_node(void *opaque,vfs_node_t *dir,const char *name){tmpfs_t *fs=opaque;tmp_node_t *d=tn(dir);if(!fs||!d||!name)return -VE_INVAL;tmp_node_t *n=find(d,name);if(!n)return -VE_NOENT;if(n->vfs.kind==VFS_KIND_DIR)return -VE_ISDIR;if(n->vfs.open_count)return -VE_BUSY;tmp_node_t **p=slot(d,n);if(*p!=n)return -VE_NOENT;*p=n->sibling;if(n->data){fs->used-=n->capacity;kfree(n->data);}kfree(n);return 0;}
static int rmdir_node(void *opaque,vfs_node_t *dir,const char *name){(void)opaque;tmp_node_t *d=tn(dir);if(!d||!name)return -VE_INVAL;tmp_node_t *n=find(d,name);if(!n)return -VE_NOENT;if(n->vfs.kind!=VFS_KIND_DIR)return -VE_NOTDIR;if(n->child)return -VE_NOTEMPTY;if(n->vfs.open_count)return -VE_BUSY;tmp_node_t **p=slot(d,n);if(*p!=n)return -VE_NOENT;*p=n->sibling;kfree(n);return 0;}
static int rename_node(void *opaque,vfs_node_t *oldv,const char *oldname,vfs_node_t *newv,const char *newname){(void)opaque;tmp_node_t *od=tn(oldv),*nd=tn(newv);if(!od||!nd||!valid_name(oldname)||!valid_name(newname))return -VE_INVAL;tmp_node_t *n=find(od,oldname);if(!n)return -VE_NOENT;if(od->vfs.kind!=VFS_KIND_DIR||nd->vfs.kind!=VFS_KIND_DIR)return -VE_NOTDIR;if(find(nd,newname))return -VE_EXIST;for(tmp_node_t *p=nd;p;p=p->parent)if(p==n)return -VE_INVAL;tmp_node_t **p=slot(od,n);if(*p!=n)return -VE_NOENT;
    uint64_t i=0;while(newname[i]){n->name[i]=newname[i];i++;}n->name[i]=0;
    *p=n->sibling;n->sibling=NULL;tmp_node_t **tail=&nd->child;while(*tail)tail=&(*tail)->sibling;*tail=n;n->parent=nd;return 0;}
static int64_t readdir(void *opaque,vfs_node_t *dir,uint64_t index,char *name,uint64_t cap,vfs_node_t **out){(void)opaque;tmp_node_t *d=tn(dir);if(!d||d->vfs.kind!=VFS_KIND_DIR)return -VE_NOTDIR;tmp_node_t *n=d->child;while(n&&index--)n=n->sibling;if(!n)return 0;uint64_t len=tlen(n->name);if(len+1>cap)return -VE_NAMETOOLONG;for(uint64_t i=0;i<=len;i++)name[i]=n->name[i];if(out)*out=&n->vfs;return (int64_t)len;}
static int truncate_file(void *opaque,vfs_node_t *node,uint64_t size){tmpfs_t *fs=opaque;tmp_node_t *n=tn(node);if(!fs||!n||n->vfs.kind!=VFS_KIND_REG)return -VE_INVAL;if(size==0){if(n->data){fs->used-=n->capacity;kfree(n->data);n->data=NULL;}n->capacity=n->vfs.size=0;return 0;}if(size<n->vfs.size){for(uint64_t i=size;i<n->vfs.size;i++)n->data[i]=0;n->vfs.size=size;return 0;}int e=reserve_data(fs,n,size);if(e)return e;for(uint64_t i=n->vfs.size;i<size;i++)n->data[i]=0;n->vfs.size=size;return 0;}
static const void *map_data(void *fs,vfs_node_t *node,uint64_t *size){(void)fs;tmp_node_t *n=tn(node);if(!n||n->vfs.kind!=VFS_KIND_REG)return NULL;if(size)*size=n->vfs.size;if(!n->vfs.size)return NULL;uint8_t *copy=kmalloc(n->vfs.size);if(!copy)return NULL;for(uint64_t i=0;i<n->vfs.size;i++)copy[i]=n->data[i];return copy;}
static int sync_fs(void *fs){return fs?0:-VE_INVAL;}
static uint64_t used_bytes(void *opaque){tmpfs_t *fs=opaque;return fs?fs->used:0;}
static uint64_t capacity_bytes(void *opaque){return opaque?TMPFS_MAX_BYTES:0;}
static void destroy_node(tmpfs_t *fs,tmp_node_t *n){if(!n)return;while(n->child){tmp_node_t *c=n->child;n->child=c->sibling;destroy_node(fs,c);}if(n->data){fs->used-=n->capacity;kfree(n->data);}kfree(n);}
static void destroy_fs(void *opaque,vfs_node_t *root){tmpfs_t *fs=opaque;if(fs){destroy_node(fs,tn(root));kfree(fs);}}
static const vfs_ops_t ops={.lookup=lookup,.read=read_file,.write=write_file,.create=create,.mkdir=mkdir,.unlink=unlink_node,.rmdir=rmdir_node,.rename=rename_node,.readdir=readdir,.truncate=truncate_file,.map_data=map_data,.sync=sync_fs,.destroy=destroy_fs,.used_bytes=used_bytes,.capacity_bytes=capacity_bytes};

int tmpfs_mount(const char *source,const char *target){(void)source;if(!target)return -VE_INVAL;tmpfs_t *fs=kmalloc(sizeof(*fs));if(!fs)return -VE_NOMEM;fs->root=new_node(VFS_KIND_DIR,"");fs->used=0;if(!fs->root){kfree(fs);return -VE_NOMEM;}int id=vfs_mount(target,"tmpfs",&ops,fs,&fs->root->vfs,0);if(id<0){kfree(fs->root);kfree(fs);return id;}return 0;}
