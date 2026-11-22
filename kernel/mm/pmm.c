/* VoidOS — Physical Memory Manager (bitmap-based)
 * Each bit represents one 4 KiB frame: 0 = free, 1 = used/reserved.
 * The bitmap is placed in the first usable memory region large enough
 * to hold it, accessed via HHDM.
 */
#include <mm/pmm.h>
#include <void/boot.h>
#include <dev/serial.h>

/* ── bitmap state ────────────────────────────────────────────────────── */
static uint8_t  *bitmap;         /* virtual address (HHDM-mapped) */
static uint16_t *frame_refcount; /* virtual address (HHDM-mapped) */
static uint64_t  bitmap_size;    /* bytes */
static uint64_t  refcount_size;  /* bytes */
static uint64_t  total_frames;   /* addressable frames covered by bitmap */
static uint64_t  managed_frames; /* page-aligned usable frames in boot map */
static uint64_t  free_frames;    /* currently allocatable */

/* ── helpers ─────────────────────────────────────────────────────────── */
static inline void bit_set(uint64_t frame) {
    bitmap[frame / 8] |= (uint8_t)(1 << (frame % 8));
}
static inline void bit_clear(uint64_t frame) {
    bitmap[frame / 8] &= (uint8_t)~(1 << (frame % 8));
}
static inline bool bit_test(uint64_t frame) {
    return (bitmap[frame / 8] >> (frame % 8)) & 1;
}

/* ── phys ↔ HHDM virt ───────────────────────────────────────────────── */
static inline void *phys_to_virt(uint64_t phys) {
    return (void *)(phys + g_boot.hhdm_offset);
}

/* ── pmm_init ────────────────────────────────────────────────────────── */
void pmm_init(void) {
    /* 1. Find the highest physical address of usable memory to size metadata */
    uint64_t highest_addr = 0;
    for (uint64_t i = 0; i < g_boot.mmap_count; i++) {
        if (g_boot.mmap[i].type != BOOT_MEM_USABLE)
            continue;
        uint64_t top = g_boot.mmap[i].base + g_boot.mmap[i].length;
        if (top > highest_addr)
            highest_addr = top;
    }

    total_frames = highest_addr / PAGE_SIZE;
    bitmap_size  = (total_frames + 7) / 8;
    refcount_size = total_frames * sizeof(uint16_t);
    uint64_t meta_size = bitmap_size + refcount_size;

    /* 2. Find a usable region big enough to hold the bitmap and refcount array */
    uint64_t meta_phys = 0;
    for (uint64_t i = 0; i < g_boot.mmap_count; i++) {
        if (g_boot.mmap[i].type != BOOT_MEM_USABLE)
            continue;
        if (g_boot.mmap[i].length >= meta_size) {
            meta_phys = g_boot.mmap[i].base;
            break;
        }
    }

    if (meta_phys == 0) {
        kprintf("[PMM] FATAL: no region large enough for bitmap+refcount (%u bytes)\n\r",
                meta_size);
        cpu_halt();
        __builtin_unreachable();
    }

    bitmap = (uint8_t *)phys_to_virt(meta_phys);
    frame_refcount = (uint16_t *)phys_to_virt(meta_phys + bitmap_size);

    /* 3. Mark ALL frames as used (1), then free only usable ones */
    for (uint64_t i = 0; i < bitmap_size; i++)
        bitmap[i] = 0xFF;
    for (uint64_t i = 0; i < total_frames; i++)
        frame_refcount[i] = 0;
    free_frames = 0;

    /* 4. Free frames in usable regions */
    for (uint64_t i = 0; i < g_boot.mmap_count; i++) {
        if (g_boot.mmap[i].type != BOOT_MEM_USABLE)
            continue;

        uint64_t base = g_boot.mmap[i].base;
        uint64_t len  = g_boot.mmap[i].length;

        /* Page-align: round base up, length down */
        uint64_t start_frame = (base + PAGE_SIZE - 1) / PAGE_SIZE;
        uint64_t end_frame   = (base + len) / PAGE_SIZE;

        for (uint64_t f = start_frame; f < end_frame; f++) {
            /* Boot maps may overlap; count each usable frame only once. */
            if (bit_test(f)) {
                bit_clear(f);
                frame_refcount[f] = 0;
                managed_frames++;
                free_frames++;
            }
        }
    }

    /* 5. Reserve the metadata's own frames */
    uint64_t meta_start = meta_phys / PAGE_SIZE;
    uint64_t meta_end   = (meta_phys + meta_size + PAGE_SIZE - 1) / PAGE_SIZE;
    for (uint64_t f = meta_start; f < meta_end; f++) {
        if (!bit_test(f)) {
            bit_set(f);
            frame_refcount[f] = 1;
            free_frames--;
        }
    }

    /* 6. Reserve frame 0 (null-page guard) */
    if (total_frames > 0 && !bit_test(0)) {
        bit_set(0);
        frame_refcount[0] = 1;
        free_frames--;
    }

    kprintf("[PMM] %u usable frames, %u free (%u KiB), bitmap at phys 0x%x\n\r",
            managed_frames, free_frames,
            free_frames * PAGE_SIZE / 1024, meta_phys);
}

/* ── pmm_alloc_frame ─────────────────────────────────────────────────── */
uint64_t pmm_alloc_frame(void) {
    /* ponytail: linear scan; upgrade to next-fit index or buddy when needed */
    for (uint64_t i = 0; i < bitmap_size; i++) {
        if (bitmap[i] == 0xFF)
            continue; /* all 8 frames used */
        for (int bit = 0; bit < 8; bit++) {
            uint64_t frame = i * 8 + bit;
            if (frame >= total_frames)
                return 0;
            if (!bit_test(frame)) {
                bit_set(frame);
                frame_refcount[frame] = 1;
                free_frames--;
                return frame * PAGE_SIZE;
            }
        }
    }
    return 0; /* OOM */
}

uint64_t pmm_alloc_contiguous(uint64_t count,uint64_t max_phys){
    if(!count||count>total_frames)return 0;
    uint64_t max_frame=max_phys?max_phys/PAGE_SIZE:total_frames;if(max_frame>total_frames)max_frame=total_frames;
    if(max_frame<=1||count>max_frame-1)return 0;
    uint64_t run=0,start=1;
    for(uint64_t f=1;f<max_frame;f++){
        if(bit_test(f)){run=0;start=f+1;continue;}
        if(++run<count)continue;
        start=f+1-count;
        for(uint64_t i=0;i<count;i++){bit_set(start+i);frame_refcount[start+i]=1;free_frames--;}
        return start*PAGE_SIZE;
    }
    return 0;
}

/* ── pmm_free_frame ──────────────────────────────────────────────────── */
void pmm_free_frame(uint64_t phys_addr) {
    uint64_t frame = phys_addr / PAGE_SIZE;
    if (frame >= total_frames)
        return;
    if (frame_refcount[frame] > 1) {
        frame_refcount[frame]--;
        return;
    }
    if (bit_test(frame)) {
        frame_refcount[frame] = 0;
        bit_clear(frame);
        free_frames++;
    }
}

/* ── pmm_retain_frame ────────────────────────────────────────────────── */
void pmm_retain_frame(uint64_t phys_addr) {
    uint64_t frame = phys_addr / PAGE_SIZE;
    if (frame < total_frames) {
        frame_refcount[frame]++;
    }
}

/* ── pmm_get_ref ─────────────────────────────────────────────────────── */
uint16_t pmm_get_ref(uint64_t phys_addr) {
    uint64_t frame = phys_addr / PAGE_SIZE;
    if (frame < total_frames) {
        return frame_refcount[frame];
    }
    return 0;
}

/* ── stats ───────────────────────────────────────────────────────────── */
uint64_t pmm_free_count(void)  { return free_frames; }
uint64_t pmm_total_count(void) { return managed_frames; }
