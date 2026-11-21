/* VoidOS userland renderer ABI. */
#ifndef LIBVOID_RENDER_H
#define LIBVOID_RENDER_H 1
#include <stdint.h>
#include <stddef.h>
#include "fb.h"
#include <ipc.h>
#include <svc.h>

#define CPUREND_SERVICE_NAME "gpu.cpurend"
#define RHGDRV_SERVICE_NAME  "gpu.rhgdrv"
#define CPUREND_TAG_INFO     0x43500001u
#define CPUREND_TAG_FILL     0x43500002u
#define CPUREND_REPLY_TAG    0x43508000u
#define CPUREND_VERSION      1u
#define CPUREND_REQ_HEADER 8u  /* client endpoint id, client PID */
#define CPUREND_INFO_REQ_BYTES 8u
#define CPUREND_FILL_REQ_BYTES 28u
#define CPUREND_ERR          -22

/* Wire format v1: request header [client_endpoint_id:u32, client_pid:u32].
 * INFO adds no payload; reply is [version:u32, status:i32, width:u64,
 * height:u64, pitch:u64, bpp:u32, available:u8, RGB mask sizes:u8].
 * FILL adds x:u32,y:u32,width:u32,height:u32,rgb:u32; reply [version,status]. */
static inline long cpurend_lookup(void) {
    return sr_lookup(CPUREND_SERVICE_NAME);
}
static inline long rhgdrv_lookup(void) {
    return sr_lookup(RHGDRV_SERVICE_NAME);
}

#endif
