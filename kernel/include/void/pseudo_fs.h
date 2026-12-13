/* VoidOS — kernel-generated pseudo filesystems (procfs, devfs, sysfs)
 *
 * All three are genfs trees: directories of directories and files whose bytes
 * are produced on read from live kernel state.  They differ only in the node
 * set, so each has one mount function that builds its tree and publishes it.
 *
 * ponytail: these trees are immutable at runtime (no create/unlink/mkdir)
 * because they describe the kernel, not a place to store files.  devfs is the
 * one that could grow device nodes at runtime when a driver hot-plugs; add a
 * `resolve` hook to genfs at that point (devfs_mount would re-run).
 */
#ifndef VOID_PSEUDO_FS_H
#define VOID_PSEUDO_FS_H 1

/* Mount the generated proc tree at `target` (normally "/proc"). Returns 0 or
 * -VE_*; the tree is freed if the mount fails. */
int procfs_mount(const char *target);

/* Build /dev from the kernel device registry plus the special nodes the
 * console and framebuffer paths need.  Call after dev_init(). */
int devfs_mount(const char *target);

/* Build /sys/bus/pci/devices/<bus:slot.fn>/{vendor,device,class} from a PCI
 * scan.  Call after pci_init() so the configuration space is readable. */
int sysfs_mount(const char *target);

#endif /* VOID_PSEUDO_FS_H */
