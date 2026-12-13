#ifndef VOID_PCI_H
#define VOID_PCI_H
#include <void/types.h>

#define PCI_MAX_BARS 6
/* Every function one scan found, kept so /sys (and any driver that looks up
 * a device after boot) can enumerate them without rescanning config space. */
#define PCI_MAX_DEVICES 32
typedef struct pci_device {
    uint8_t bus, slot, function, header_type;
    uint16_t vendor_id, device_id, command, status;
    uint8_t class_code, subclass, prog_if, revision;
    struct { uint64_t base, size; bool io, is64, prefetchable; } bar[PCI_MAX_BARS];
} pci_device_t;
typedef bool (*pci_device_fn)(const pci_device_t *device, void *context);

uint32_t pci_config_read32(uint8_t bus, uint8_t slot, uint8_t function, uint8_t offset);
void pci_config_write32(uint8_t bus, uint8_t slot, uint8_t function, uint8_t offset, uint32_t value);
bool pci_scan(pci_device_fn callback, void *context);
bool pci_enable_bus_master(const pci_device_t *device);
bool pci_decode_bars(pci_device_t *device);
bool pci_enable_device(const pci_device_t *device, bool io, bool memory, bool bus_master);
uint8_t pci_config_read8(uint8_t bus,uint8_t slot,uint8_t function,uint8_t offset);
uint16_t pci_config_read16(uint8_t bus,uint8_t slot,uint8_t function,uint8_t offset);
bool pci_map_bar(const pci_device_t *device,uint8_t bar,uint64_t *virtual_base,uint64_t *size);
bool pci_device_enable(const pci_device_t *device,bool io,bool memory,bool bus_master);
bool pci_find_vendor_cap(const pci_device_t *device,uint8_t cap_id,uint8_t *offset);
/* virtio 1.0 capability windows, mapped and ready to use.  A field stays NULL
 * when the device does not expose that structure. */
typedef struct {
    volatile uint8_t *common, *notify, *device_cfg, *isr;
    uint32_t notify_mult;
} pci_virtio_caps_t;
/* Walk the vendor-capability list of a virtio device and map every structure
 * it advertises.  Returns true when the common and notify windows were found
 * (the two that a split virtqueue cannot work without). */
bool pci_virtio_locate(const pci_device_t *device, pci_virtio_caps_t *out);
void pci_init(void);

/* Devices recorded by the last pci_scan().  The array is owned by pci.c and
 * stays valid for the life of the boot; entries are zero until a scan runs. */
uint32_t pci_device_count(void);
const pci_device_t *pci_device_at(uint32_t index);
#endif
