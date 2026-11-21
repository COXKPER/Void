/* cpurend.dv — first VoidOS graphics driver service ELF
 *
 * CPU-only renderer discovery/initialization service. The kernel owns the
 * GOP pixel memory; Ring 3 gets only validated metadata through SYS_fb_info,
 * never an unchecked MMIO pointer. The service is discoverable as
 * `gpu.cpurend` through the kernel service registry.
 *
 * The service receives versioned IPC requests. INFO returns framebuffer
 * geometry. FILL uses a kernel-mediated command that safely paints a clipped
 * rectangle; no framebuffer pointer or arbitrary memory access is exposed.
 */
#include <void.h>
#include <ipc.h>
#include <svc.h>
#include <render.h>

#ifdef RHGDRV
#define DRIVER_SERVICE_NAME "gpu.rhgdrv"
#define DRIVER_LABEL "rhgdrv.dv (Red Hat Graphics Driver)"
#else
#define DRIVER_SERVICE_NAME CPUREND_SERVICE_NAME
#define DRIVER_LABEL "cpurend.dv"
#endif

#define CPUREND_INFO_BYTES 40u

static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void put64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (i * 8));
}

static void serve(int endpoint) {
    uint8_t request[32] = {0};
    uint8_t response[CPUREND_INFO_BYTES] = {0};
    uint32_t tag = 0;
    long n = ipc_recv(endpoint, &tag, request, sizeof(request));
    if (n <= 0) return;

    long status = -22;
    uint32_t response_tag = CPUREND_REPLY_TAG;
    if (tag == CPUREND_TAG_INFO && n == 8) {
        void_fb_info_t fb = {0};
        status = sys_fb_info(&fb);
        put32(response + 0, CPUREND_VERSION);
        put32(response + 4, (uint32_t)status);
        if (status == 0) {
            put64(response + 8, fb.width);
            put64(response + 16, fb.height);
            put64(response + 24, fb.pitch);
            put32(response + 32, fb.bpp);
            response[36] = fb.available;
            response[37] = fb.red_mask_size;
            response[38] = fb.green_mask_size;
            response[39] = fb.blue_mask_size;
        }
    } else if (tag == CPUREND_TAG_FILL && n == 28) {
        uint32_t x = get32(request + 8), y = get32(request + 12);
        uint32_t w = get32(request + 16), h = get32(request + 20);
        uint32_t rgb = get32(request + 24);
        status = sys_fb_fill_rect(x, y, w, h, rgb);
        put32(response, CPUREND_VERSION);
        put32(response + 4, (uint32_t)status);
    } else {
        put32(response, CPUREND_VERSION);
        put32(response + 4, (uint32_t)status);
    }

    /* Replies use the sender_pid/endpoint_id convention: requests begin
     * with [client_endpoint_id:u32], then operation-specific payload. */
    if (n >= 8) {
        uint32_t client_id = get32(request);
        long reply = ipc_connect(get32(request + 4), client_id);
        if (reply >= 0) {
            (void)ipc_send((int)reply, response_tag, response,
                           tag == CPUREND_TAG_INFO ? CPUREND_INFO_BYTES : 8);
            ipc_close((int)reply);
        }
    }
}

int main(void) {
    long endpoint = ipc_endpoint_create();
    if (endpoint < 0) return 1;
    long r = sr_register(DRIVER_SERVICE_NAME, (int)endpoint);
    if (r < 0) { ipc_close((int)endpoint); return 2; }

    void_fb_info_t fb = {0};
    if (sys_fb_info(&fb) < 0) {
        sr_unregister(DRIVER_SERVICE_NAME, (int)endpoint);
        ipc_close((int)endpoint);
        return 3;
    }

    vline_t line;
    vl_init(&line);
    vl_str(&line, "[");
    vl_str(&line, DRIVER_LABEL);
    vl_str(&line, "] registered; framebuffer ");
    vl_dec(&line, fb.width); vl_str(&line, "x"); vl_dec(&line, fb.height);
    vl_str(&line, fb.available ? " available\n" : " unavailable\n");
    vl_emit(&line);

    for (;;) { serve((int)endpoint); sys_sched_yield(); }
}
