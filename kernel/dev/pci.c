#include <dev/pci.h>
#include <dev/serial.h>
#include <mm/vmm.h>
#include <mm/pmm.h>
#include <void/boot.h>

#define PCI_CONFIG_ADDRESS 0xCF8
#define PCI_CONFIG_DATA    0xCFC
#define PCI_COMMAND_IO     0x0001
#define PCI_COMMAND_MEMORY 0x0002
#define PCI_COMMAND_MASTER 0x0004

uint32_t pci_config_read32(uint8_t bus,uint8_t slot,uint8_t function,uint8_t offset){
    if(slot>=32||function>=8)return 0xffffffffU;
    uint32_t address=0x80000000U|((uint32_t)bus<<16)|((uint32_t)slot<<11)|((uint32_t)function<<8)|(offset&0xfcU);
    outl(PCI_CONFIG_ADDRESS,address);return inl(PCI_CONFIG_DATA);
}
void pci_config_write32(uint8_t bus,uint8_t slot,uint8_t function,uint8_t offset,uint32_t value){
    if(slot>=32||function>=8)return;
    uint32_t address=0x80000000U|((uint32_t)bus<<16)|((uint32_t)slot<<11)|((uint32_t)function<<8)|(offset&0xfcU);
    outl(PCI_CONFIG_ADDRESS,address);outl(PCI_CONFIG_DATA,value);
}
static uint16_t read16(uint8_t b,uint8_t s,uint8_t f,uint8_t o){uint32_t x=pci_config_read32(b,s,f,o);return (uint16_t)(x>>((o&2U)*8));}
static uint8_t read8(uint8_t b,uint8_t s,uint8_t f,uint8_t o){uint32_t x=pci_config_read32(b,s,f,o);return (uint8_t)(x>>((o&3U)*8));}
uint16_t pci_config_read16(uint8_t b,uint8_t s,uint8_t f,uint8_t o){return read16(b,s,f,o);}
uint8_t pci_config_read8(uint8_t b,uint8_t s,uint8_t f,uint8_t o){return read8(b,s,f,o);}
bool pci_device_enable(const pci_device_t *d,bool io,bool memory,bool master){return pci_enable_device(d,io,memory,master);}
bool pci_find_vendor_cap(const pci_device_t *d,uint8_t cap_id,uint8_t *found){
    if(!d||!found||!(read16(d->bus,d->slot,d->function,6)&0x10))return false;
    uint8_t ptr=read8(d->bus,d->slot,d->function,0x34)&~3U;uint64_t seen=0;
    for(uint32_t hops=0;ptr&&hops<48;hops++){
        if(ptr<0x40||ptr>0xfc||(ptr&3))return false;
        uint32_t bit=ptr/4;if(seen&(1ULL<<bit))return false;seen|=1ULL<<bit;
        uint8_t id=read8(d->bus,d->slot,d->function,ptr),next=read8(d->bus,d->slot,d->function,(uint8_t)(ptr+1))&~3U;
        if(id==cap_id){*found=ptr;return true;}ptr=next;
    }
    return false;
}
bool pci_map_bar(const pci_device_t *d,uint8_t bar,uint64_t *virtual_base,uint64_t *size){
    if(!d||bar>=PCI_MAX_BARS||!virtual_base||!size)return false;
    const typeof(d->bar[0]) *b=&d->bar[bar];if(b->io||!b->size)return false;
    uint64_t phys=b->base&~(PAGE_SIZE-1),offset=b->base-phys,span=offset+b->size;if(span<offset||span>UINT64_MAX-(PAGE_SIZE-1))return false;uint64_t rounded=(span+PAGE_SIZE-1)&~(PAGE_SIZE-1);
    static uint64_t next=0xffffc00000000000ULL;uint64_t va=next;if(rounded>0x100000000ULL||va>UINT64_MAX-rounded)return false;
    for(uint64_t p=0;p<rounded;p+=PAGE_SIZE)if(vmm_map_page((uint64_t *)vmm_kernel_pml4(),va+p,phys+p,VMM_PRESENT|VMM_WRITE|VMM_PCD|VMM_PWT)!=VOID_OK){for(uint64_t q=0;q<p;q+=PAGE_SIZE)vmm_unmap_page((uint64_t *)vmm_kernel_pml4(),va+q);return false;}
    next+=rounded;*virtual_base=va+offset;*size=b->size;return true;
}
bool pci_decode_bars(pci_device_t *d){
    if(!d)return false;
    uint8_t header=d->header_type&0x7f;uint32_t count=header==0?6:header==1?2:0;uint8_t base=header==0?0x10:0x14;
    for(uint32_t i=0;i<count;i++){
        uint8_t off=(uint8_t)(base+i*4);uint32_t original=pci_config_read32(d->bus,d->slot,d->function,off);
        d->bar[i].base=0;d->bar[i].size=0;d->bar[i].io=false;d->bar[i].is64=false;d->bar[i].prefetchable=false;
        if(!original)continue;
        d->bar[i].io=(original&1)!=0;d->bar[i].prefetchable=!d->bar[i].io&&(original&8)!=0;
        if(d->bar[i].io){uint32_t baseval=original&~3U;pci_config_write32(d->bus,d->slot,d->function,off,0xffffffffU);uint32_t mask=pci_config_read32(d->bus,d->slot,d->function,off);pci_config_write32(d->bus,d->slot,d->function,off,original);mask&=~3U;if(mask){d->bar[i].size=(uint32_t)(~mask+1U);d->bar[i].base=baseval;if((d->bar[i].size&(d->bar[i].size-1))!=0){kprintf("[PCI] invalid I/O BAR %u size %x\n\r",(uint64_t)i,(uint64_t)d->bar[i].size);return false;}}continue;}
        uint32_t type=(original>>1)&3U;d->bar[i].base=original&~0xfU;
        uint32_t orig_hi=0,mask_hi=0;if(type==2){if(i+1>=count)return false;d->bar[i].is64=true;orig_hi=pci_config_read32(d->bus,d->slot,d->function,(uint8_t)(off+4));d->bar[i].base|=(uint64_t)orig_hi<<32;}
        if(type==3)return false;
        pci_config_write32(d->bus,d->slot,d->function,off,0xffffffffU);if(type==2)pci_config_write32(d->bus,d->slot,d->function,(uint8_t)(off+4),0xffffffffU);
        uint32_t mask_lo=pci_config_read32(d->bus,d->slot,d->function,off);if(type==2)mask_hi=pci_config_read32(d->bus,d->slot,d->function,(uint8_t)(off+4));
        pci_config_write32(d->bus,d->slot,d->function,off,original);if(type==2)pci_config_write32(d->bus,d->slot,d->function,(uint8_t)(off+4),orig_hi);
        /* The size is the two's complement of the mask *in the BAR's own
         * width*: a 32-bit BAR with mask 0xfffff000 is 4 KiB, but ~mask in
         * 64-bit arithmetic yields 0xffffffff00001000 and would be rejected
         * as non-power-of-two, silently aborting the whole decode. */
        if(type==2){uint64_t mask=((uint64_t)mask_hi<<32)|(mask_lo&~0xfULL);if(mask){d->bar[i].size=~mask+1ULL;if(d->bar[i].size&(d->bar[i].size-1))return false;}}
        else{uint32_t m32=mask_lo&~0xfU;if(m32){d->bar[i].size=(uint64_t)(uint32_t)(~m32+1U);if(d->bar[i].size&(d->bar[i].size-1))return false;}}
        if(type==2)i++;
    }
    return true;
}
/* Every function a scan found, in scan order.  /sys reads it; a driver that
 * looks a device up after boot does too, so one scan serves them all. */
static pci_device_t g_devices[PCI_MAX_DEVICES];
static uint32_t g_device_count;
uint32_t pci_device_count(void){return g_device_count;}
const pci_device_t *pci_device_at(uint32_t index){return index<g_device_count?&g_devices[index]:NULL;}

static bool scan_function(uint8_t bus,uint8_t slot,uint8_t fn,pci_device_fn cb,void *ctx){
    uint32_t id=pci_config_read32(bus,slot,fn,0);uint16_t vendor=(uint16_t)id;
    if(vendor==0xffff)return true;
    pci_device_t d={0};d.bus=bus;d.slot=slot;d.function=fn;d.vendor_id=vendor;d.device_id=(uint16_t)(id>>16);
    uint32_t c=pci_config_read32(bus,slot,fn,8);d.revision=(uint8_t)c;d.prog_if=(uint8_t)(c>>8);d.subclass=(uint8_t)(c>>16);d.class_code=(uint8_t)(c>>24);
    d.command=read16(bus,slot,fn,4);d.status=read16(bus,slot,fn,6);d.header_type=read8(bus,slot,fn,0x0e)&0x7f;
    kprintf("[PCI] %02x:%02x.%u %04x:%04x class %02x:%02x\n\r",(uint64_t)d.bus,(uint64_t)d.slot,(uint64_t)d.function,(uint64_t)d.vendor_id,(uint64_t)d.device_id,(uint64_t)d.class_code,(uint64_t)d.subclass);
    pci_decode_bars(&d);
    if(g_device_count<PCI_MAX_DEVICES)g_devices[g_device_count++]=d;
    if(cb)cb(&d,ctx);
    return true;
}
bool pci_scan(pci_device_fn callback,void *context){
    bool any=false;
    for (uint16_t bus=0;bus<256;bus++) {
        for(uint8_t slot=0;slot<32;slot++){
            uint32_t function0=pci_config_read32(bus,slot,0,0);
            if((uint16_t)function0==0xffff)continue;
            any=true;
            uint8_t header=(uint8_t)(pci_config_read32(bus,slot,0,0x0c)>>16);
            uint8_t fn_count=(header&0x80)?8:1;
            for(uint8_t fn=0;fn<fn_count;fn++)
                if(!scan_function(bus,slot,fn,callback,context))return false;
        }
    }
    kprintf("[PCI] scan complete (%s)\n\r",any?"devices found":"no devices found");
    return true;
}
static bool pci_log_device(const pci_device_t *d,void *ctx){(void)d;(void)ctx;return true;}
void pci_init(void){pci_scan(pci_log_device,NULL);}
bool pci_enable_bus_master(const pci_device_t *d){
    if(!d)return false;
    uint32_t old=pci_config_read32(d->bus,d->slot,d->function,4);
    uint16_t cmd=(uint16_t)old;cmd|=PCI_COMMAND_MASTER;
    for(uint32_t i=0;i<PCI_MAX_BARS;i++)if(d->bar[i].size){
        if(d->bar[i].io)cmd|=PCI_COMMAND_IO;else cmd|=PCI_COMMAND_MEMORY;
    }
    pci_config_write32(d->bus,d->slot,d->function,4,(old&0xffff0000U)|cmd);
    return (read16(d->bus,d->slot,d->function,4)&PCI_COMMAND_MASTER)!=0;
}
bool pci_enable_device(const pci_device_t *d,bool io,bool memory,bool bus_master){
    if(!d)return false;
    uint32_t old=pci_config_read32(d->bus,d->slot,d->function,4);uint16_t cmd=(uint16_t)old;
    if(io)cmd|=PCI_COMMAND_IO;
    if(memory)cmd|=PCI_COMMAND_MEMORY;
    if(bus_master)cmd|=PCI_COMMAND_MASTER;
    pci_config_write32(d->bus,d->slot,d->function,4,(old&0xffff0000U)|cmd);
    uint16_t got=read16(d->bus,d->slot,d->function,4);return (!io||(got&PCI_COMMAND_IO))&&(!memory||(got&PCI_COMMAND_MEMORY))&&(!bus_master||(got&PCI_COMMAND_MASTER));
}

/* ── virtio 1.0 capability windows ────────────────────────────────────────
 * A modern virtio device puts its register files wherever it likes and
 * describes them with PCI vendor capabilities 0x09.  Each one names a BAR, a
 * byte offset inside it, and a length.  virtio_blk and virtio-gpu both need
 * exactly this walk, so it lives here once instead of twice (the previous
 * per-driver copies compared offsets against a locally zeroed BAR table and
 * could therefore never succeed). */
#define VIRTIO_PCI_CAP_VENDOR 0x09
#define VIRTIO_CAP_COMMON 1
#define VIRTIO_CAP_NOTIFY 2
#define VIRTIO_CAP_ISR    3
#define VIRTIO_CAP_DEVICE 4

bool pci_virtio_locate(const pci_device_t *device, pci_virtio_caps_t *out) {
    if (!device || !out) return false;
    *out = (pci_virtio_caps_t){0};
    if (!(pci_config_read16(device->bus, device->slot, device->function, 6) & 0x10))
        return false;   /* no capability list */
    uint8_t cap = pci_config_read8(device->bus, device->slot, device->function, 0x34) & ~3U;
    uint64_t seen = 0;
    for (uint32_t hops = 0; cap && hops < 48; hops++) {
        if (cap < 0x40 || cap > 0xfc || (cap & 3)) return false;
        uint64_t bit = cap / 4;
        if (seen & (1ULL << bit)) return false;   /* cyclic list */
        seen |= 1ULL << bit;
        if (pci_config_read8(device->bus, device->slot, device->function, cap) == VIRTIO_PCI_CAP_VENDOR) {
            uint8_t len = pci_config_read8(device->bus, device->slot, device->function, cap + 2);
            uint8_t kind = pci_config_read8(device->bus, device->slot, device->function, cap + 3);
            uint8_t bar = pci_config_read8(device->bus, device->slot, device->function, cap + 4);
            uint32_t off = pci_config_read32(device->bus, device->slot, device->function, cap + 8);
            uint32_t size = pci_config_read32(device->bus, device->slot, device->function, cap + 12);
            uint32_t need = kind == VIRTIO_CAP_COMMON ? 56 : kind == VIRTIO_CAP_NOTIFY ? 2
                          : kind == VIRTIO_CAP_DEVICE ? 8 : kind == VIRTIO_CAP_ISR ? 1 : 0;
            if (need && len >= 16 && bar < PCI_MAX_BARS && size >= need &&
                device->bar[bar].size && off <= device->bar[bar].size &&
                size <= device->bar[bar].size - off) {
                uint64_t va = 0, mapped = 0;
                if (pci_map_bar(device, bar, &va, &mapped) &&
                    off <= mapped && size <= mapped - off) {
                    volatile uint8_t *win = (volatile uint8_t *)(uintptr_t)(va + off);
                    if (kind == VIRTIO_CAP_COMMON) out->common = win;
                    else if (kind == VIRTIO_CAP_NOTIFY && len >= 20) {
                        out->notify = win;
                        out->notify_mult = pci_config_read32(device->bus, device->slot,
                                                            device->function, cap + 16);
                    } else if (kind == VIRTIO_CAP_DEVICE) out->device_cfg = win;
                    else if (kind == VIRTIO_CAP_ISR) out->isr = win;
                }
            }
        }
        cap = pci_config_read8(device->bus, device->slot, device->function, cap + 1) & ~3U;
    }
    return out->common && out->notify;
}
