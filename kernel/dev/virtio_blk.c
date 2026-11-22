#include <dev/virtio_blk.h>
#include <dev/pci.h>
#include <void/device.h>
#include <mm/pmm.h>
#include <void/boot.h>
#include <syscall/syscall.h>
#include <dev/serial.h>

#define VIRTIO_VENDOR 0x1af4
#define VIRTIO_BLK_LEGACY 0x1001
#define VIRTIO_BLK_MODERN 0x1042
#define VIRTIO_F_VERSION_1 32
#define VIRTIO_BLK_F_RO 5
#define VIRTIO_BLK_F_BLK_SIZE 6
#define VIRTIO_BLK_F_FLUSH 9
#define VIRTIO_STATUS_ACK 1
#define VIRTIO_STATUS_DRIVER 2
#define VIRTIO_STATUS_DRIVER_OK 4
#define VIRTIO_STATUS_FEATURES_OK 8
#define VIRTIO_STATUS_FAILED 128
#define VIRTIO_PCI_HOST_FEATURES 0
#define VIRTIO_PCI_GUEST_FEATURES 4
#define VIRTIO_PCI_QUEUE_PFN 8
#define VIRTIO_PCI_QUEUE_NUM 12
#define VIRTIO_PCI_QUEUE_SEL 14
#define VIRTIO_PCI_QUEUE_NOTIFY 16
#define VIRTIO_PCI_STATUS 18
#define VIRTIO_PCI_ISR 19
#define VIRTIO_PCI_CONFIG 20
#define PCI_CAP_VENDOR 0x09
#define VIRTIO_CAP_COMMON 1
#define VIRTIO_CAP_NOTIFY 2
#define VIRTIO_CAP_ISR 3
#define VIRTIO_CAP_DEVICE 4
#define VQ_DESC_F_NEXT 1
#define VQ_DESC_F_WRITE 2
#define VQ_QUEUE_MAX 256
#define BLK_T_IN 0
#define BLK_T_OUT 1
#define BLK_T_FLUSH 4
#define BLK_S_OK 0
#define BLK_S_IOERR 1

typedef struct PACKED { uint64_t addr;uint32_t len;uint16_t flags,next; } vring_desc_t;
typedef struct PACKED { uint16_t flags,idx;uint16_t ring[]; } vring_avail_t;
typedef struct PACKED { uint32_t id,len; } vring_used_elem_t;
typedef struct PACKED { uint16_t flags,idx;vring_used_elem_t ring[]; } vring_used_t;
typedef struct PACKED { uint32_t type,reserved;uint64_t sector; } blk_header_t;
typedef struct { blk_header_t hdr;uint8_t status; } blk_request_t;
typedef struct {
    bool ready,read_only,modern;
    uint16_t io_base,queue_size,avail_idx,last_used;
    uint32_t bar_index,notify_mult;
    uint64_t negotiated_features;
    uint8_t pci_bus,pci_slot,pci_function;
    volatile uint8_t *common,*notify,*device_cfg,*isr;
    uint64_t sectors,dma_phys;
    uint32_t dma_pages,bounce_pages;
    uint8_t *dma;
    vring_desc_t *desc;
    vring_avail_t *avail;
    vring_used_t *used;
    blk_request_t *requests;
    uint64_t requests_phys;
    uint32_t requests_pages;
    uint8_t *bounce;
    uint64_t bounce_phys;
    uint16_t free_desc[VQ_QUEUE_MAX];
    uint16_t free_count;
    volatile uint8_t busy;
    void_device_t device;
} virtio_blk_state_t;
static virtio_blk_state_t g_blk;

static inline void io_wait(void){__asm__ volatile("pause");}
static void io_write16(uint16_t port,uint16_t v){outw(port,v);}
static void io_write32(uint16_t port,uint32_t v){outl(port,v);}
static uint64_t le64(uint64_t v){return v;}
static void unlock_request(void){uint64_t f;__asm__ volatile("pushfq; pop %0; cli":"=r"(f)::"memory");g_blk.busy=0;if(f&0x200)__asm__ volatile("sti":::"memory");}
static bool request_acquire(void){for(uint32_t spin=0;spin<1000000;spin++){uint64_t f;__asm__ volatile("pushfq; pop %0; cli":"=r"(f)::"memory");if(!g_blk.busy){g_blk.busy=1;if(f&0x200)__asm__ volatile("sti":::"memory");return true;}if(f&0x200)__asm__ volatile("sti":::"memory");io_wait();}return false;}

static bool match_device(const pci_device_t *d,void *ctx){
    (void)ctx;
    if(d->vendor_id!=VIRTIO_VENDOR||(d->device_id!=VIRTIO_BLK_LEGACY&&d->device_id!=VIRTIO_BLK_MODERN))return true;
    if(d->header_type&0x80)return true;
    kprintf("[VBLK] probe %02x:%02x.%u id %04x:%04x rev %u bar0=%08x\n\r",(uint64_t)d->bus,(uint64_t)d->slot,(uint64_t)d->function,(uint64_t)d->vendor_id,(uint64_t)d->device_id,(uint64_t)d->revision,(uint64_t)pci_config_read32(d->bus,d->slot,d->function,0x10));
    if(d->device_id==VIRTIO_BLK_MODERN){g_blk.modern=true;g_blk.pci_bus=d->bus;g_blk.pci_slot=d->slot;g_blk.pci_function=d->function;return true;}
    uint32_t bar0=pci_config_read32(d->bus,d->slot,d->function,0x10);
    if((bar0&1U)!=1U){kprintf("[VBLK] transitional BAR0 is not I/O: %08x\n\r",(uint64_t)bar0);return true;}
    uint32_t base=bar0&~3U;
    if(base>0xff00U){kprintf("[VBLK] BAR0 I/O base out of range: %x\n\r",(uint64_t)base);return true;}
    if(!pci_enable_device(d,true,false,true)){kprintf("[VBLK] PCI I/O/bus-master enable failed\n\r");return true;}
    g_blk.io_base=(uint16_t)base;g_blk.bar_index=0;return true;
}
static bool alloc_dma(uint64_t bytes,uint64_t *phys,uint8_t **virt,uint32_t *pages){
    uint64_t count=(bytes+PAGE_SIZE-1)/PAGE_SIZE;if(!count||count>UINT32_MAX)return false;
    uint64_t p=pmm_alloc_contiguous(count,0x100000000ULL);if(!p)return false;
    uint8_t *v=(uint8_t *)(p+g_boot.hhdm_offset);for(uint64_t i=0;i<count*PAGE_SIZE;i++)v[i]=0;
    *phys=p;*virt=v;*pages=(uint32_t)count;return true;
}
static void free_dma(uint64_t phys,uint32_t pages){if(!phys)return;for(uint32_t i=0;i<pages;i++)pmm_free_frame(phys+(uint64_t)i*PAGE_SIZE);}
static uint16_t get_desc(void){if(!g_blk.free_count)return 0xffff;return g_blk.free_desc[--g_blk.free_count];}
static void put_desc(uint16_t d){if(d<g_blk.queue_size&&g_blk.free_count<g_blk.queue_size)g_blk.free_desc[g_blk.free_count++]=d;}
static uint8_t virtio_status(void){return inb(g_blk.io_base+VIRTIO_PCI_STATUS);}
static void set_status(uint8_t s){outb(g_blk.io_base+VIRTIO_PCI_STATUS,s);}
static void reset_device(void){set_status(0);for(uint32_t i=0;i<100000&&virtio_status()!=0;i++)io_wait();}
static uint8_t mmio8(volatile uint8_t *p,uint32_t off){return p[off];}
static uint16_t mmio16(volatile uint8_t *p,uint32_t off){return *(volatile uint16_t *)(p+off);}
static uint32_t mmio32(volatile uint8_t *p,uint32_t off){return *(volatile uint32_t *)(p+off);}
static void mmio16w(volatile uint8_t *p,uint32_t off,uint16_t v){*(volatile uint16_t *)(p+off)=v;}
static void mmio32w(volatile uint8_t *p,uint32_t off,uint32_t v){*(volatile uint32_t *)(p+off)=v;}
static uint64_t mmio64(volatile uint8_t *p,uint32_t off){return (uint64_t)mmio32(p,off)|((uint64_t)mmio32(p,off+4)<<32);}
static uint64_t virtio_features(void){mmio32w(g_blk.common,0,0);uint32_t low=mmio32(g_blk.common,4);mmio32w(g_blk.common,0,1);return (uint64_t)low|((uint64_t)mmio32(g_blk.common,4)<<32);}
static void modern_features_set(uint64_t f){mmio32w(g_blk.common,8,0);mmio32w(g_blk.common,12,(uint32_t)f);mmio32w(g_blk.common,8,1);mmio32w(g_blk.common,12,(uint32_t)(f>>32));}
static int modern_request(uint32_t type,uint64_t sector,void *buffer,uint32_t bytes,bool write_data){
    if(!g_blk.ready)return -VE_IO;
    if(!request_acquire())return -VE_BUSY;
    if(type==BLK_T_OUT&&g_blk.read_only){unlock_request();return -VE_ACCES;}
    if(bytes>VIRTIO_BLK_SECTOR_SIZE){unlock_request();return -VE_INVAL;}
    uint16_t a=get_desc(),b=0xffff,c=0xffff;if(a==0xffff){unlock_request();return -VE_NOMEM;}if(bytes){b=get_desc();if(b==0xffff){put_desc(a);unlock_request();return -VE_NOMEM;}}c=get_desc();if(c==0xffff){put_desc(a);if(b!=0xffff)put_desc(b);unlock_request();return -VE_NOMEM;}
    blk_request_t *r=&g_blk.requests[a];r->hdr.type=type;r->hdr.reserved=0;r->hdr.sector=sector;r->status=0xff;if(write_data)for(uint32_t i=0;i<bytes;i++)g_blk.bounce[i]=((uint8_t *)buffer)[i];
    g_blk.desc[a]=(vring_desc_t){g_blk.requests_phys+(uint64_t)((uint8_t *)&r->hdr-(uint8_t *)g_blk.requests),sizeof(blk_header_t),VQ_DESC_F_NEXT,bytes?b:c};
    if(bytes)g_blk.desc[b]=(vring_desc_t){g_blk.bounce_phys,bytes,(uint16_t)(VQ_DESC_F_NEXT|(write_data?0:VQ_DESC_F_WRITE)),c};
    g_blk.desc[c]=(vring_desc_t){g_blk.requests_phys+(uint64_t)((uint8_t *)&r->status-(uint8_t *)g_blk.requests),1,VQ_DESC_F_WRITE,0};
    uint16_t old=g_blk.avail_idx;g_blk.avail->ring[old%g_blk.queue_size]=a;__asm__ volatile("mfence":::"memory");g_blk.avail->idx=++g_blk.avail_idx;__asm__ volatile("mfence":::"memory");
    if(g_blk.modern){uint16_t noff=mmio16(g_blk.common,30);volatile uint16_t *qnotify=(volatile uint16_t *)(g_blk.notify+(uint32_t)noff*g_blk.notify_mult);*qnotify=0;}else io_write16(g_blk.io_base+VIRTIO_PCI_QUEUE_NOTIFY,0);
    uint32_t spins=0;while(g_blk.used->idx==g_blk.last_used&&spins++<50000000U)io_wait();
    int ret=0;
    if(g_blk.used->idx==g_blk.last_used){kprintf("[VBLK] timeout type=%u used=%u last=%u\n\r",(uint64_t)type,(uint64_t)g_blk.used->idx,(uint64_t)g_blk.last_used);ret=-VE_IO;}else{__asm__ volatile("mfence":::"memory");uint32_t id=g_blk.used->ring[g_blk.last_used%g_blk.queue_size].id;g_blk.last_used++;if(id!=a||r->status!=BLK_S_OK){kprintf("[VBLK] completion id=%u expected=%u status=%u\n\r",(uint64_t)id,(uint64_t)a,(uint64_t)r->status);ret=-VE_IO;}else if(!write_data&&bytes)for(uint32_t i=0;i<bytes;i++)((uint8_t *)buffer)[i]=g_blk.bounce[i];}
    uint64_t irqf;__asm__ volatile("pushfq; pop %0; cli":"=r"(irqf)::"memory");put_desc(a);if(b!=0xffff)put_desc(b);put_desc(c);g_blk.busy=0;if(irqf&0x200)__asm__ volatile("sti":::"memory");return ret;
}
static bool modern_capabilities(void){
    pci_device_t d={0};d.bus=g_blk.pci_bus;d.slot=g_blk.pci_slot;d.function=g_blk.pci_function;d.header_type=pci_config_read8(d.bus,d.slot,d.function,0x0e);uint8_t cap=pci_config_read8(d.bus,d.slot,d.function,0x34)&~3U;uint64_t seen=0;bool common=false,notify=false,dev=false,isr=false;
    for(uint32_t h=0;cap&&h<48;h++){if(cap<0x40||cap>0xfc||(cap&3))return false;uint32_t bit=cap/4;if(seen&(1ULL<<bit))return false;seen|=1ULL<<bit;
        if(pci_config_read8(d.bus,d.slot,d.function,cap)==PCI_CAP_VENDOR){uint8_t len=pci_config_read8(d.bus,d.slot,d.function,cap+2),kind=pci_config_read8(d.bus,d.slot,d.function,cap+3),bar=pci_config_read8(d.bus,d.slot,d.function,cap+4);uint32_t off=(uint32_t)pci_config_read32(d.bus,d.slot,d.function,cap+8),size=(uint32_t)pci_config_read32(d.bus,d.slot,d.function,cap+12);uint8_t need=kind==VIRTIO_CAP_COMMON?56:kind==VIRTIO_CAP_NOTIFY?2:kind==VIRTIO_CAP_DEVICE?8:kind==VIRTIO_CAP_ISR?1:0;if(need&&len>=16&&bar<6&&size>=need&&off<=d.bar[bar].size&&size<=d.bar[bar].size-off){uint64_t va,bs;if(pci_map_bar(&d,bar,&va,&bs)&&off<=bs&&size<=bs-off){if(kind==VIRTIO_CAP_COMMON){g_blk.common=(volatile uint8_t *)(uintptr_t)(va+off);common=true;}else if(kind==VIRTIO_CAP_NOTIFY&&len>=20){g_blk.notify=(volatile uint8_t *)(uintptr_t)(va+off);g_blk.notify_mult=pci_config_read32(d.bus,d.slot,d.function,cap+16);notify=true;}else if(kind==VIRTIO_CAP_DEVICE){g_blk.device_cfg=(volatile uint8_t *)(uintptr_t)(va+off);dev=true;}else if(kind==VIRTIO_CAP_ISR){g_blk.isr=(volatile uint8_t *)(uintptr_t)(va+off);isr=true;}}}}
        cap=pci_config_read8(d.bus,d.slot,d.function,cap+1)&~3U;
    }
    return common&&notify&&dev&&isr;
}
static int legacy_request(uint32_t type,uint64_t sector,void *buffer,uint32_t bytes,bool write_data){
    if(!g_blk.ready)return -VE_IO;
    if((type==BLK_T_IN||type==BLK_T_OUT)&&(!bytes||bytes%VIRTIO_BLK_SECTOR_SIZE||sector>UINT64_MAX-bytes/512))return -VE_INVAL;
    uint64_t flags;__asm__ volatile("pushfq; pop %0; cli":"=r"(flags)::"memory");if(g_blk.busy){if(flags&0x200)__asm__ volatile("sti":::"memory");return -VE_BUSY;}g_blk.busy=1;if(flags&0x200)__asm__ volatile("sti":::"memory");
    if(type==BLK_T_OUT&&g_blk.read_only){unlock_request();return -VE_ACCES;}
    uint16_t a=get_desc(),b=0xffff,c=0xffff;if(a==0xffff){unlock_request();return -VE_NOMEM;}
    c=get_desc();if(c==0xffff){put_desc(a);unlock_request();return -VE_NOMEM;}
    if(bytes){b=get_desc();if(b==0xffff){put_desc(a);put_desc(c);unlock_request();return -VE_NOMEM;}}
    blk_request_t *r=&g_blk.requests[a];r->hdr.type=type;r->hdr.reserved=0;r->hdr.sector=le64(sector);r->status=0xff;
    uint8_t *data=g_blk.bounce;
    if(bytes>VIRTIO_BLK_SECTOR_SIZE){put_desc(a);put_desc(c);put_desc(b);unlock_request();return -VE_INVAL;}
    if(write_data)for(uint32_t i=0;i<bytes;i++)data[i]=((const uint8_t *)buffer)[i];
    g_blk.desc[a]=(vring_desc_t){.addr=(uint64_t)(g_blk.requests_phys+(uint64_t)((uint8_t *)&r->hdr-(uint8_t *)g_blk.requests)),.len=sizeof(blk_header_t),.flags=VQ_DESC_F_NEXT,.next=bytes?b:c};
    if(bytes){
        g_blk.desc[b]=(vring_desc_t){.addr=(uint64_t)g_blk.bounce_phys,.len=bytes,.flags=VQ_DESC_F_NEXT|(write_data?0:VQ_DESC_F_WRITE),.next=c};
    }
    g_blk.desc[c]=(vring_desc_t){.addr=(uint64_t)(g_blk.requests_phys+(uint64_t)((uint8_t *)&r->status-(uint8_t *)g_blk.requests)),.len=1,.flags=VQ_DESC_F_WRITE,.next=0};
    uint16_t old=g_blk.avail_idx;g_blk.avail->ring[old%g_blk.queue_size]=a;__asm__ volatile("mfence":::"memory");g_blk.avail_idx=(uint16_t)(old+1);g_blk.avail->idx=g_blk.avail_idx;__asm__ volatile("mfence":::"memory");
    io_write16(g_blk.io_base+VIRTIO_PCI_QUEUE_NOTIFY,0);
    uint32_t spins=0;while(g_blk.used->idx==g_blk.last_used&&spins++<50000000U)io_wait();
    int result=0;if(g_blk.used->idx==g_blk.last_used){kprintf("[VBLK] timeout type=%u used=%u last=%u\n\r",(uint64_t)type,(uint64_t)g_blk.used->idx,(uint64_t)g_blk.last_used);result=-VE_IO;}
    else {__asm__ volatile("mfence":::"memory");uint32_t id=g_blk.used->ring[g_blk.last_used%g_blk.queue_size].id;g_blk.last_used++;if(id!=a||r->status!=BLK_S_OK){kprintf("[VBLK] completion id=%u expected=%u status=%u\n\r",(uint64_t)id,(uint64_t)a,(uint64_t)r->status);result=-VE_IO;}else if(!write_data&&bytes)for(uint32_t i=0;i<bytes;i++)((uint8_t *)buffer)[i]=data[i];}
    uint64_t irqf;__asm__ volatile("pushfq; pop %0; cli":"=r"(irqf)::"memory");put_desc(a);if(b!=0xffff)put_desc(b);put_desc(c);g_blk.busy=0;if(irqf&0x200)__asm__ volatile("sti":::"memory");return result;
}
bool virtio_blk_present(void){return g_blk.ready;}
uint64_t virtio_blk_sector_count(void){return g_blk.sectors;}
int virtio_blk_read_blocks(uint64_t sector,uint32_t count,void *buffer){if(!buffer||!count)return -VE_INVAL;if(sector>=g_blk.sectors||count>g_blk.sectors-sector)return -VE_INVAL;while(count){int e=g_blk.modern?modern_request(BLK_T_IN,sector,buffer,512,false):legacy_request(BLK_T_IN,sector,buffer,512,false);if(e)return e;sector++;count--;buffer=(uint8_t *)buffer+512;}return 0;}
int virtio_blk_write_blocks(uint64_t sector,uint32_t count,const void *buffer){if(!buffer||!count)return -VE_INVAL;if(sector>=g_blk.sectors||count>g_blk.sectors-sector)return -VE_INVAL;while(count){int e=g_blk.modern?modern_request(BLK_T_OUT,sector,(void *)buffer,512,true):legacy_request(BLK_T_OUT,sector,(void *)buffer,512,true);if(e)return e;sector++;count--;buffer=(const uint8_t *)buffer+512;}return 0;}
int virtio_blk_flush(void){if(!g_blk.ready)return -VE_IO;if(!(g_blk.negotiated_features&(1ULL<<VIRTIO_BLK_F_FLUSH)))return -VE_NOSYS;return g_blk.modern?modern_request(BLK_T_FLUSH,0,NULL,0,false):legacy_request(BLK_T_FLUSH,0,NULL,0,false);}
static void *vblk_open(const void *dev){(void)dev;return &g_blk;}
static int vblk_close(void *priv){return priv==&g_blk?0:-VE_BADF;}
static int vblk_ioctl(void *priv,uint64_t req,void *arg){if(priv!=&g_blk)return -VE_BADF;if(req!=VIRTIO_BLK_IOCTL_GET_INFO||!arg)return -VE_INVAL;virtio_blk_info_t *i=arg;i->sectors=g_blk.sectors;i->sector_size=512;i->flags=g_blk.read_only?1:0;return 0;}
static int vblk_read(void *priv,uint64_t buf,uint64_t n){if(priv!=&g_blk||!n||n%512||n/512>UINT32_MAX)return -VE_INVAL;uint64_t sector=0;uint32_t count=(uint32_t)(n/512);return virtio_blk_read_blocks(sector,count,(void *)(uintptr_t)buf);}
static int vblk_write(void *priv,const void *buf,uint64_t n){if(priv!=&g_blk||!n||n%512||n/512>UINT32_MAX)return -VE_INVAL;uint64_t sector=0;uint32_t count=(uint32_t)(n/512);return virtio_blk_write_blocks(sector,count,buf);}
static void register_device(void){g_blk.device.name="vda";g_blk.device.data=&g_blk;g_blk.device.type=DEV_BLOCK;g_blk.device.ops=(void_device_ops_t){.open=vblk_open,.close=vblk_close,.read=vblk_read,.write=vblk_write,.ioctl=vblk_ioctl};int e=dev_register(&g_blk.device);if(e)kprintf("[VBLK] device registration failed %d\n\r",(int64_t)e);else kprintf("[VBLK] registered /dev/vda: %u sectors, 512-byte sectors\n\r",g_blk.sectors);}
static void vblk_selftest(void){uint8_t before[512],writebuf[512],readbuf[512];uint64_t sector=g_blk.sectors-1;int e=virtio_blk_read_blocks(sector,1,before);if(e){kprintf("[VBLK-TEST] initial read failed %d\n\r",(int64_t)e);return;}for(uint32_t i=0;i<512;i++)writebuf[i]=(uint8_t)(i*37U+0x5aU);e=virtio_blk_write_blocks(sector,1,writebuf);if(!e)e=virtio_blk_flush();if(!e)e=virtio_blk_read_blocks(sector,1,readbuf);bool same=!e;for(uint32_t i=0;i<512&&same;i++)if(readbuf[i]!=writebuf[i])same=false;int restore=virtio_blk_write_blocks(sector,1,before);if(!restore)restore=virtio_blk_flush();if(e||!same||restore)kprintf("[VBLK-TEST] round-trip FAIL io=%d restore=%d\n\r",(int64_t)e,(int64_t)restore);else kprintf("[VBLK-TEST] sector round-trip PASS (sector %u restored)\n\r",sector);}
void virtio_blk_init(void){
    uint64_t accepted=0;
    pci_scan(match_device,NULL);
    if(!g_blk.io_base&&!g_blk.modern){
        for(uint16_t bus=0;bus<256;bus++)for(uint8_t slot=0;slot<32;slot++)for(uint8_t fn=0;fn<8;fn++){
            uint32_t id=pci_config_read32((uint8_t)bus,slot,fn,0);
            if((uint16_t)id!=VIRTIO_VENDOR||(uint16_t)(id>>16)!=VIRTIO_BLK_LEGACY)continue;
            uint32_t bar0=pci_config_read32((uint8_t)bus,slot,fn,0x10);
            if(!(bar0&1U))continue;
            pci_device_t d={.bus=(uint8_t)bus,.slot=slot,.function=fn};
            uint32_t c=pci_config_read32((uint8_t)bus,slot,fn,8);d.revision=(uint8_t)c;
            if(!pci_enable_device(&d,true,false,true))continue;
            g_blk.io_base=(uint16_t)(bar0&~3U);g_blk.bar_index=0;
            kprintf("[VBLK] fallback found %02x:%02x.%u BAR0=%x\n\r",(uint64_t)bus,(uint64_t)slot,(uint64_t)fn,(uint64_t)bar0);break;
        }
    }
    if(g_blk.modern){
        pci_device_t d={0};d.bus=g_blk.pci_bus;d.slot=g_blk.pci_slot;d.function=g_blk.pci_function;d.header_type=pci_config_read8(d.bus,d.slot,d.function,0x0e);
        if(!pci_device_enable(&d,false,true,true)||!modern_capabilities()){kprintf("[VBLK] modern PCI capability setup failed\n\r");return;}
        g_blk.common[20]=0;for(uint32_t i=0;i<100000&&g_blk.common[20];i++)io_wait();g_blk.common[20]=VIRTIO_STATUS_ACK;g_blk.common[20]=VIRTIO_STATUS_ACK|VIRTIO_STATUS_DRIVER;
        uint64_t features=virtio_features();if(!(features&(1ULL<<VIRTIO_F_VERSION_1))){g_blk.common[20]|=VIRTIO_STATUS_FAILED;kprintf("[VBLK] modern device lacks VERSION_1\n\r");return;}
        accepted=features&((1ULL<<VIRTIO_BLK_F_RO)|(1ULL<<VIRTIO_BLK_F_BLK_SIZE)|(1ULL<<VIRTIO_BLK_F_FLUSH)|(1ULL<<VIRTIO_F_VERSION_1));g_blk.negotiated_features=accepted;modern_features_set(accepted);g_blk.common[20]=VIRTIO_STATUS_ACK|VIRTIO_STATUS_DRIVER|VIRTIO_STATUS_FEATURES_OK;if(!(g_blk.common[20]&VIRTIO_STATUS_FEATURES_OK)){g_blk.common[20]|=VIRTIO_STATUS_FAILED;return;}
        mmio16w(g_blk.common,22,0);g_blk.queue_size=mmio16(g_blk.common,24);if(!g_blk.queue_size||g_blk.queue_size>VQ_QUEUE_MAX){g_blk.common[20]|=VIRTIO_STATUS_FAILED;return;}
    }else{
        if(!g_blk.io_base){kprintf("[VBLK] no supported block device\n\r");return;}
        reset_device();set_status(VIRTIO_STATUS_ACK);set_status(VIRTIO_STATUS_ACK|VIRTIO_STATUS_DRIVER);
        uint32_t features=inl(g_blk.io_base+VIRTIO_PCI_HOST_FEATURES);accepted=features&((1U<<VIRTIO_BLK_F_RO)|(1U<<VIRTIO_BLK_F_BLK_SIZE)|(1U<<VIRTIO_BLK_F_FLUSH));g_blk.negotiated_features=accepted;io_write32(g_blk.io_base+VIRTIO_PCI_GUEST_FEATURES,(uint32_t)accepted);
        set_status(VIRTIO_STATUS_ACK|VIRTIO_STATUS_DRIVER);
        io_write16(g_blk.io_base+VIRTIO_PCI_QUEUE_SEL,0);g_blk.queue_size=inw(g_blk.io_base+VIRTIO_PCI_QUEUE_NUM);
        if(!g_blk.queue_size){kprintf("[VBLK] legacy queue unavailable\n\r");set_status(VIRTIO_STATUS_FAILED);return;}
        if(g_blk.queue_size>VQ_QUEUE_MAX){kprintf("[VBLK] legacy queue unsupported size %u\n\r",(uint64_t)g_blk.queue_size);set_status(VIRTIO_STATUS_FAILED);return;}
    }
    uint64_t desc_bytes=sizeof(vring_desc_t)*g_blk.queue_size;uint64_t avail_off=desc_bytes;uint64_t avail_end=avail_off+4+sizeof(uint16_t)*g_blk.queue_size+sizeof(uint16_t);
    /* Legacy (0.9.5) splits one region at a 4 KiB boundary for the used ring; modern split rings only need 4-byte alignment. */
    uint64_t used_align=g_blk.modern?4ULL:4096ULL;uint64_t used_off=(avail_end+used_align-1)&~(used_align-1);
    uint64_t bytes=used_off+4+sizeof(vring_used_elem_t)*g_blk.queue_size+sizeof(uint16_t);if(!g_blk.modern)bytes=(bytes+4095)&~4095ULL;
    if(!alloc_dma(bytes,&g_blk.dma_phys,&g_blk.dma,&g_blk.dma_pages)||(!g_blk.modern&&g_blk.dma_phys>=0x100000000ULL)){free_dma(g_blk.dma_phys,g_blk.dma_pages);if(!g_blk.modern)set_status(VIRTIO_STATUS_FAILED);return;}
    g_blk.desc=(vring_desc_t *)g_blk.dma;g_blk.avail=(vring_avail_t *)(g_blk.dma+avail_off);g_blk.used=(vring_used_t *)(g_blk.dma+used_off);
    if(!alloc_dma(4096,&g_blk.bounce_phys,&g_blk.bounce,&g_blk.bounce_pages)||(!g_blk.modern&&g_blk.bounce_phys>=0x100000000ULL)){free_dma(g_blk.dma_phys,g_blk.dma_pages);free_dma(g_blk.bounce_phys,g_blk.bounce_pages);if(!g_blk.modern)set_status(VIRTIO_STATUS_FAILED);return;}
    /* Request headers/status bytes must be device-visible: they live in their own DMA region. */
    if(!alloc_dma((uint64_t)sizeof(blk_request_t)*g_blk.queue_size,&g_blk.requests_phys,(uint8_t **)&g_blk.requests,&g_blk.requests_pages)||(!g_blk.modern&&g_blk.requests_phys>=0x100000000ULL)){free_dma(g_blk.dma_phys,g_blk.dma_pages);free_dma(g_blk.bounce_phys,g_blk.bounce_pages);free_dma(g_blk.requests_phys,g_blk.requests_pages);if(!g_blk.modern)set_status(VIRTIO_STATUS_FAILED);return;}
    for(uint16_t i=0;i<g_blk.queue_size;i++)g_blk.free_desc[g_blk.free_count++]=i;
    g_blk.avail_idx=g_blk.last_used=0;g_blk.avail->idx=0;g_blk.used->idx=0;
    if(g_blk.modern){mmio32w(g_blk.common,32,(uint32_t)g_blk.dma_phys);mmio32w(g_blk.common,36,(uint32_t)(g_blk.dma_phys>>32));mmio32w(g_blk.common,40,(uint32_t)(g_blk.dma_phys+avail_off));mmio32w(g_blk.common,44,(uint32_t)((g_blk.dma_phys+avail_off)>>32));mmio32w(g_blk.common,48,(uint32_t)(g_blk.dma_phys+used_off));mmio32w(g_blk.common,52,(uint32_t)((g_blk.dma_phys+used_off)>>32));mmio16w(g_blk.common,28,1);uint8_t gen;uint64_t cap;do{gen=mmio8(g_blk.common,21);cap=mmio64(g_blk.device_cfg,0);}while(gen!=mmio8(g_blk.common,21));g_blk.sectors=cap;}
    else {io_write32(g_blk.io_base+VIRTIO_PCI_QUEUE_PFN,(uint32_t)(g_blk.dma_phys>>12));uint32_t low=inl(g_blk.io_base+VIRTIO_PCI_CONFIG),high=inl(g_blk.io_base+VIRTIO_PCI_CONFIG+4);g_blk.sectors=((uint64_t)high<<32)|low;}
    g_blk.read_only=(accepted&(1U<<VIRTIO_BLK_F_RO))!=0;
    if(!g_blk.sectors){if(g_blk.modern)g_blk.common[20]|=VIRTIO_STATUS_FAILED;else set_status(VIRTIO_STATUS_FAILED);return;}
    if(g_blk.modern)g_blk.common[20]=VIRTIO_STATUS_ACK|VIRTIO_STATUS_DRIVER|VIRTIO_STATUS_FEATURES_OK|VIRTIO_STATUS_DRIVER_OK;else set_status(VIRTIO_STATUS_ACK|VIRTIO_STATUS_DRIVER|VIRTIO_STATUS_DRIVER_OK);g_blk.ready=true;register_device();if(!g_blk.read_only)vblk_selftest();
}
