#ifndef VOID_VIRTIO_BLK_H
#define VOID_VIRTIO_BLK_H
#include <void/types.h>

#define VIRTIO_BLK_SECTOR_SIZE 512u
#define VIRTIO_BLK_IOCTL_GET_INFO 0x56424c01u
typedef struct { uint64_t sectors; uint32_t sector_size, flags; } virtio_blk_info_t;

void virtio_blk_init(void);
bool virtio_blk_present(void);
uint64_t virtio_blk_sector_count(void);
int virtio_blk_read_blocks(uint64_t sector,uint32_t count,void *buffer);
int virtio_blk_write_blocks(uint64_t sector,uint32_t count,const void *buffer);
int virtio_blk_flush(void);
#endif
