/* VoidOS — sysfs: the hardware tree the kernel discovered.
 *
 * A genfs tree mounted at /sys, one directory per PCI function that
 * pci_init() recorded:
 *
 *   /sys/bus/pci/devices/<bus:slot.fn>/vendor   hex vendor id
 *   /sys/bus/pci/devices/<bus:slot.fn>/device   hex device id
 *   /sys/bus/pci/devices/<bus:slot.fn>/class    hex class:subclass
 *
 * The directory name is the address, so a reader can walk from a path back
 * to config space.  Every file reads live registry state through its node's
 * ctx (the device index), so nothing is copied at mount time.
 *
 * ponytail: PCI only, and only three attributes.  BARs, resources and the
 * driver binding a real sysfs exposes need a resolve hook and writable
 * attribute nodes; add them when a userspace tool needs to configure a
 * device rather than just identify it.
 */
#include <void/genfs.h>
#include <void/pseudo_fs.h>
#include <void/vfs_internal.h>
#include <dev/pci.h>
#include <syscall/syscall.h>
#include <mm/kheap.h>

static void put(char *b, uint64_t cap, uint64_t *n, const char *s) {
    while (*s && *n + 1 < cap) b[(*n)++] = *s++;
}
static void puthex(char *b, uint64_t cap, uint64_t *n, uint32_t v, uint32_t digits) {
    static const char h[] = "0123456789abcdef";
    for (uint32_t i = digits; i; i--) {
        if (*n + 1 >= cap) return;
        b[(*n)++] = h[(v >> ((i - 1) * 4)) & 0xf];
    }
}
static void putaddr(char *b, uint64_t cap, uint64_t *n, const pci_device_t *d) {
    puthex(b, cap, n, d->bus, 2);
    put(b, cap, n, ":");
    puthex(b, cap, n, d->slot, 2);
    put(b, cap, n, ".");
    puthex(b, cap, n, d->function, 1);
}

/* ctx is the device index; one generator serves vendor/device/class by
 * looking at which field the node name asks for. */
static uint64_t gen_pci_id(void *ctx, char *b, uint64_t cap) {
    uint64_t n = 0;
    const pci_device_t *d = pci_device_at((uint32_t)(uintptr_t)ctx);
    if (!d) { if (cap) b[0] = 0; return 0; }
    puthex(b, cap, &n, d->vendor_id, 4);
    put(b, cap, &n, "\n");
    if (n < cap) b[n] = 0;
    return n;
}
static uint64_t gen_pci_device(void *ctx, char *b, uint64_t cap) {
    uint64_t n = 0;
    const pci_device_t *d = pci_device_at((uint32_t)(uintptr_t)ctx);
    if (!d) { if (cap) b[0] = 0; return 0; }
    puthex(b, cap, &n, d->device_id, 4);
    put(b, cap, &n, "\n");
    if (n < cap) b[n] = 0;
    return n;
}
static uint64_t gen_pci_class(void *ctx, char *b, uint64_t cap) {
    uint64_t n = 0;
    const pci_device_t *d = pci_device_at((uint32_t)(uintptr_t)ctx);
    if (!d) { if (cap) b[0] = 0; return 0; }
    puthex(b, cap, &n, d->class_code, 2);
    put(b, cap, &n, ":");
    puthex(b, cap, &n, d->subclass, 2);
    put(b, cap, &n, "\n");
    if (n < cap) b[n] = 0;
    return n;
}

int sysfs_mount(const char *target) {
    genfs_node_t *root = genfs_new_dir("");
    genfs_node_t *bus = genfs_new_dir("bus");
    genfs_node_t *pci = genfs_new_dir("pci");
    genfs_node_t *devs = genfs_new_dir("devices");
    if (!root || !bus || !pci || !devs) return -VE_NOMEM;
    if (genfs_add(root, bus) || genfs_add(bus, pci) || genfs_add(pci, devs)) return -VE_NOMEM;

    for (uint32_t i = 0; i < pci_device_count(); i++) {
        const pci_device_t *d = pci_device_at(i);
        if (!d) break;
        char name[16];
        uint64_t n = 0;
        putaddr(name, sizeof(name), &n, d);
        name[n] = 0;
        genfs_node_t *dir = genfs_new_dir(name);
        if (!dir) return -VE_NOMEM;
        void *ctx = (void *)(uintptr_t)i;
        genfs_node_t *v = genfs_new_file("vendor", VFS_KIND_REG, gen_pci_id, NULL, ctx);
        genfs_node_t *dv = genfs_new_file("device", VFS_KIND_REG, gen_pci_device, NULL, ctx);
        genfs_node_t *c = genfs_new_file("class", VFS_KIND_REG, gen_pci_class, NULL, ctx);
        if (!v || !dv || !c) return -VE_NOMEM;
        if (genfs_add(dir, v) || genfs_add(dir, dv) || genfs_add(dir, c) || genfs_add(devs, dir))
            return -VE_NOMEM;
    }

    return genfs_mount(target, "sysfs", root);
}
