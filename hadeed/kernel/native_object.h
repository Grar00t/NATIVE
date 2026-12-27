/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_NATIVE_OBJECT_H
#define HADEED_KERNEL_NATIVE_OBJECT_H

/*
 * Structured kernel object model. Every object lives in one fixed static
 * pool; nothing here touches a heap. Object ids carry the pool slot in the
 * low 8 bits and a per-slot generation in the high 24 bits, so a stale id
 * held after native_object_free() never resolves to the slot's next owner.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NATIVE_OBJ_POOL_SIZE 192U
#define NATIVE_OBJ_NAME_MAX 64U
#define NATIVE_OBJ_SUBSYSTEM_MAX 16U
#define NATIVE_OBJ_MAC_LEN 6U
#define NATIVE_OBJ_ID_SLOT_BITS 8U
#define NATIVE_OBJ_ID_SLOT_MASK 0xffU
#define NATIVE_OBJ_GEN_MASK 0x00ffffffU

_Static_assert(NATIVE_OBJ_POOL_SIZE <= NATIVE_OBJ_ID_SLOT_MASK,
               "slot index plus one must fit in the id slot field");

typedef enum {
    NATIVE_OBJ_KIND_FREE = 0,
    NATIVE_OBJ_KIND_FILE,
    NATIVE_OBJ_KIND_DEVICE,
    NATIVE_OBJ_KIND_WINDOW,
    NATIVE_OBJ_KIND_NET_ADAPTER,
    NATIVE_OBJ_KIND_ERROR,
    NATIVE_OBJ_KIND_CONSOLE,
    NATIVE_OBJ_KIND_SOCKET,
    NATIVE_OBJ_KIND_THREAD,
    NATIVE_OBJ_KIND_COUNT
} native_obj_kind_t;

typedef struct {
    uint64_t size_bytes;
    uint64_t offset;
    uint32_t first_cluster;
    uint32_t access;
    uint32_t share_mode;
    uint8_t drive_letter;
    bool is_directory;
    bool read_only;
} native_obj_file_t;

typedef struct {
    uint64_t mmio_base;
    uint16_t vendor_id;
    uint16_t pci_device;
    uint8_t class_code;
    uint8_t subclass_code;
    uint8_t prog_if;
    uint8_t bus;
    uint8_t slot;
    uint8_t function;
} native_obj_device_t;

typedef struct {
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
    uint32_t z_order;
    bool visible;
    bool focused;
} native_obj_window_t;

typedef struct {
    uint64_t rx_packets;
    uint64_t tx_packets;
    uint32_t ipv4_address;
    uint32_t ipv4_netmask;
    uint16_t mtu;
    uint8_t mac[NATIVE_OBJ_MAC_LEN];
    bool link_up;
} native_obj_net_t;

typedef struct {
    int32_t code;
    uint32_t source_object_id;
    char subsystem[NATIVE_OBJ_SUBSYSTEM_MAX];
} native_obj_error_t;

typedef struct {
    uint32_t stream_id; /* 0=stdin, 1=stdout, 2=stderr */
    uint32_t mode;
} native_obj_console_t;

typedef struct {
    int32_t tcp_id;
    uint32_t remote_ipv4;
    uint16_t remote_port;
    bool connected;
} native_obj_socket_t;

typedef struct {
    uint32_t tid;
    uint32_t exit_code;
    bool finished;
} native_obj_thread_t;

typedef union {
    native_obj_file_t file;
    native_obj_device_t device;
    native_obj_window_t window;
    native_obj_net_t net;
    native_obj_error_t error;
    native_obj_console_t console;
    native_obj_socket_t socket;
    native_obj_thread_t thread;
} native_obj_attr_t;

typedef struct {
    uint32_t id;
    native_obj_kind_t kind;
    char name[NATIVE_OBJ_NAME_MAX];
    native_obj_attr_t attr;
} native_object_t;

void native_object_system_init(void);
native_object_t *native_object_alloc(native_obj_kind_t kind, const char *name);
bool native_object_free(native_object_t *obj);
native_object_t *native_object_get_by_id(uint32_t id);
native_object_t *native_object_at(uint32_t index);
uint32_t native_object_live_count(void);

#endif /* HADEED_KERNEL_NATIVE_OBJECT_H */
