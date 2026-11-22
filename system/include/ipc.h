/* libvoid — IPC syscall wrappers (userland)
 *
 * Thin wrappers around Void IPC syscalls matching x86_64 ABI.
 */
#ifndef LIBVOID_IPC_H
#define LIBVOID_IPC_H 1

#include <stdint.h>
#include <stddef.h>

/* Syscall numbers */
#define IPC_SYS_ENDPOINT_CREATE  62
#define IPC_SYS_SEND             63
#define IPC_SYS_RECV             64
#define IPC_SYS_CLOSE            65
#define IPC_SYS_CONNECT          66        /* data-plane half of discovery */
#define IPC_NOWAIT               0x01

/* Syscall wrappers */

/* Create an endpoint and discover its kernel endpoint id for ipc_connect. */
static inline long ipc_endpoint_create(void) {
    long ret;
    __asm__ volatile ("syscall" : "=a"(ret)
                     : "a"(IPC_SYS_ENDPOINT_CREATE)
                     : "rcx", "r11", "memory");
    return ret;
}

static inline long ipc_send(int handle, uint32_t tag, const void *data, uint32_t len) {
    long ret;
    register uint64_t r10 __asm__("r10") = (uint64_t)len;
    __asm__ volatile ("syscall"
                     : "=a"(ret)
                     : "a"(IPC_SYS_SEND), "D"((long)handle), "S"((long)tag),
                       "d"((long)data), "r"(r10)
                     : "rcx", "r11", "memory");
    return ret;
}

static inline long ipc_recv_flags(int handle, uint32_t *tag, void *data, uint32_t len, uint32_t flags) {
    long ret;
    register uint64_t r10 __asm__("r10") = (uint64_t)len;
    register uint64_t r8  __asm__("r8")  = (uint64_t)flags;
    __asm__ volatile ("syscall"
                     : "=a"(ret)
                     : "a"(IPC_SYS_RECV), "D"((long)handle), "S"((long)tag),
                       "d"((long)data), "r"(r10), "r"(r8)
                     : "rcx", "r11", "memory");
    return ret;
}

static inline long ipc_recv(int handle, uint32_t *tag, void *data, uint32_t len) {
    return ipc_recv_flags(handle, tag, data, len, 0);
}

static inline long ipc_close(int handle) {
    long ret;
    __asm__ volatile ("syscall"
                     : "=a"(ret)
                     : "a"(IPC_SYS_CLOSE), "D"((long)handle)
                     : "rcx", "r11", "memory");
    return ret;
}

/* Connect a local handle to a remote process's endpoint (server-side reply /
 * push handle, or the complement of sr_lookup).  target_pid is passed in
 * arg1 (RSI); the endpoint is the service registry's endpoint id. */
static inline long ipc_connect(uint32_t target_pid, uint32_t endpoint_id) {
    long ret;
    __asm__ volatile ("syscall"
                     : "=a"(ret)
                     : "a"(IPC_SYS_CONNECT), "D"((long)target_pid),
                       "S"((long)endpoint_id)
                     : "rcx", "r11", "memory");
    return ret;
}

#endif /* LIBVOID_IPC_H */
