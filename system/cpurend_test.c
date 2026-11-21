/* cpurend.dv service protocol regression: discovery, INFO and clipped FILL. */
#include <void.h>
#include <ipc.h>
#include <render.h>

static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t get64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v |= (uint64_t)p[i] << (i * 8);
    return v;
}
static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void check(const char *name, int pass) {
    vline_t l; vl_init(&l);
    vl_str(&l, "[CPUREND] "); vl_str(&l, name);
    vl_str(&l, pass ? ": PASS\n" : ": FAIL\n"); vl_emit(&l);
}

static long request(long server, long client, uint32_t tag,
                    uint8_t *payload, uint32_t len,
                    uint8_t *reply, uint32_t cap, uint32_t *reply_tag) {
    uint8_t message[64] = {0};
    put32(message, (uint32_t)client);
    put32(message + 4, (uint32_t)sys_getpid());
    for (uint32_t i = 0; i < len; i++) message[8 + i] = payload[i];
    if (ipc_send((int)server, tag, message, 8 + len) < 0) return -1;
    for (int tries = 0; tries < 1000; tries++) {
        long n = ipc_recv((int)client, reply_tag, reply, cap);
        if (n > 0) return n;
        sys_sched_yield();
    }
    return -1;
}

int main(void) {
    long client = ipc_endpoint_create();
    long server = rhgdrv_lookup();
    for (unsigned attempt = 0; server < 0 && attempt < 1000; ++attempt) {
        sys_sched_yield();
        server = rhgdrv_lookup();
    }
    check("RHG driver discoverable", client >= 0 && server >= 0);
    if (client < 0 || server < 0) sys_exit(1);

    uint8_t reply[64] = {0};
    uint32_t tag = 0;
    long n = request(server, client, CPUREND_TAG_INFO, NULL, 0,
                     reply, sizeof(reply), &tag);
    check("info reply", n == 40 && tag == CPUREND_REPLY_TAG &&
          get32(reply) == CPUREND_VERSION && get32(reply + 4) == 0);
    uint64_t width = get64(reply + 8), height = get64(reply + 16);
    check("framebuffer geometry", n == 40 && width >= 640 && height >= 480 && reply[36] == 1);

    /* Draw a zero-area rectangle, a harmless no-op that still exercises
     * request routing, kernel validation, and the client reply path. */
    uint8_t fill[20] = {0};
    put32(fill + 0, (uint32_t)width);
    put32(fill + 4, 0);
    put32(fill + 8, 8);
    put32(fill + 12, 8);
    put32(fill + 16, 0x00FF0000);
    n = request(server, client, CPUREND_TAG_FILL, fill, sizeof(fill),
                reply, sizeof(reply), &tag);
    check("clipped fill reply", n == 8 && tag == CPUREND_REPLY_TAG &&
          get32(reply) == CPUREND_VERSION && (int32_t)get32(reply + 4) == 0);

    ipc_close((int)server);
    ipc_close((int)client);
    sys_exit(0);
}
