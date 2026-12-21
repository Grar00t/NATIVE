/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
 *
 * The parts of the UEFI 2.x interface the Hadeed loader uses, from the UEFI
 * specification. Every table lists its members in specification order up to
 * the last one used; the offset assertions pin the layout. Built for the
 * x86_64-windows target, so function pointers use the Microsoft x64
 * convention UEFI requires. */
#ifndef HADEED_UEFI_H
#define HADEED_UEFI_H

#include <stddef.h>
#include <stdint.h>

typedef uint64_t efi_status;
typedef void *efi_handle;
typedef uint16_t char16;

#define EFI_SUCCESS 0ULL
#define EFI_ERROR_BIT (1ULL << 63)
#define EFI_LOAD_ERROR (EFI_ERROR_BIT | 1ULL)
#define EFI_INVALID_PARAMETER (EFI_ERROR_BIT | 2ULL)
#define EFI_UNSUPPORTED (EFI_ERROR_BIT | 3ULL)
#define EFI_BUFFER_TOO_SMALL (EFI_ERROR_BIT | 5ULL)
#define EFI_OUT_OF_RESOURCES (EFI_ERROR_BIT | 9ULL)

typedef struct {
    uint32_t data1;
    uint16_t data2, data3;
    uint8_t data4[8];
} efi_guid;

typedef struct {
    uint64_t signature;
    uint32_t revision, header_size, crc32, reserved;
} efi_table_header;

/* ---- Simple Text Output Protocol */
typedef struct efi_text_output efi_text_output;
struct efi_text_output {
    efi_status (*reset)(efi_text_output *self, uint8_t extended);
    efi_status (*output_string)(efi_text_output *self, const char16 *text);
};

/* ---- Simple Text Input Protocol */
typedef struct {
    uint16_t scan_code;
    char16 unicode_char;
} efi_input_key;

typedef struct efi_text_input efi_text_input;
struct efi_text_input {
    efi_status (*reset)(efi_text_input *self, uint8_t extended);
    efi_status (*read_key_stroke)(efi_text_input *self, efi_input_key *key);
};

#define EFI_SCAN_ESC 0x17U

/* ---- Boot Services */
enum efi_allocate_type { EFI_ALLOCATE_ANY_PAGES = 0, EFI_ALLOCATE_MAX_ADDRESS = 1, EFI_ALLOCATE_ADDRESS = 2 };

enum efi_memory_type {
    EFI_RESERVED_MEMORY = 0,
    EFI_LOADER_CODE = 1,
    EFI_LOADER_DATA = 2,
    EFI_BOOT_SERVICES_CODE = 3,
    EFI_BOOT_SERVICES_DATA = 4,
    EFI_RUNTIME_SERVICES_CODE = 5,
    EFI_RUNTIME_SERVICES_DATA = 6,
    EFI_CONVENTIONAL_MEMORY = 7,
    EFI_UNUSABLE_MEMORY = 8,
    EFI_ACPI_RECLAIM_MEMORY = 9,
    EFI_ACPI_MEMORY_NVS = 10,
    EFI_MEMORY_MAPPED_IO = 11,
    EFI_MEMORY_MAPPED_IO_PORT_SPACE = 12,
    EFI_PAL_CODE = 13,
    EFI_PERSISTENT_MEMORY = 14,
};

/* Memory descriptor fields, read with byte helpers at the firmware's
 * descriptor stride (which may exceed the structure the spec shows). */
#define EFI_MD_TYPE 0U
#define EFI_MD_PHYSICAL_START 8U
#define EFI_MD_NUMBER_OF_PAGES 24U
#define EFI_MD_MIN_SIZE 40U
#define EFI_PAGE_BYTES 4096ULL

typedef void (*efi_unused_fn)(void);

typedef struct {
    efi_table_header hdr;
    efi_unused_fn raise_tpl, restore_tpl;
    efi_status (*allocate_pages)(uint32_t type, uint32_t memory_type, uint64_t pages, uint64_t *memory);
    efi_unused_fn free_pages;
    efi_status (*get_memory_map)(uint64_t *map_size, void *map, uint64_t *map_key,
                                 uint64_t *descriptor_size, uint32_t *descriptor_version);
    efi_status (*allocate_pool)(uint32_t pool_type, uint64_t size, void **buffer);
    efi_status (*free_pool)(void *buffer);
    efi_unused_fn create_event, set_timer, wait_for_event, signal_event, close_event, check_event;
    efi_unused_fn install_protocol_interface, reinstall_protocol_interface, uninstall_protocol_interface;
    efi_status (*handle_protocol)(efi_handle handle, const efi_guid *protocol, void **interface);
    void *reserved;
    efi_unused_fn register_protocol_notify, locate_handle, locate_device_path, install_configuration_table;
    efi_unused_fn load_image, start_image, exit, unload_image;
    efi_status (*exit_boot_services)(efi_handle image, uint64_t map_key);
    efi_unused_fn get_next_monotonic_count;
    efi_status (*stall)(uint64_t microseconds);
    efi_status (*set_watchdog_timer)(uint64_t timeout, uint64_t code, uint64_t data_size, const char16 *data);
    efi_unused_fn connect_controller, disconnect_controller, open_protocol, close_protocol;
    efi_unused_fn open_protocol_information, protocols_per_handle, locate_handle_buffer;
    efi_status (*locate_protocol)(const efi_guid *protocol, void *registration, void **interface);
} efi_boot_services;

_Static_assert(offsetof(efi_boot_services, allocate_pages) == 0x28, "AllocatePages");
_Static_assert(offsetof(efi_boot_services, get_memory_map) == 0x38, "GetMemoryMap");
_Static_assert(offsetof(efi_boot_services, allocate_pool) == 0x40, "AllocatePool");
_Static_assert(offsetof(efi_boot_services, free_pool) == 0x48, "FreePool");
_Static_assert(offsetof(efi_boot_services, handle_protocol) == 0x98, "HandleProtocol");
_Static_assert(offsetof(efi_boot_services, exit_boot_services) == 0xE8, "ExitBootServices");
_Static_assert(offsetof(efi_boot_services, stall) == 0xF8, "Stall");
_Static_assert(offsetof(efi_boot_services, set_watchdog_timer) == 0x100, "SetWatchdogTimer");
_Static_assert(offsetof(efi_boot_services, locate_protocol) == 0x140, "LocateProtocol");

/* ---- Configuration table entry (ACPI RSDP is found here) */
typedef struct {
    efi_guid vendor_guid;
    void *vendor_table;
} efi_config_table;

#define EFI_ACPI_20_TABLE_GUID \
    {0x8868e871, 0xe4f1, 0x11d3, {0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x59, 0x81}}
#define EFI_ACPI_TABLE_GUID \
    {0xeb9d2d30, 0x2d88, 0x11d3, {0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d}}

/* ---- System Table */
typedef struct {
    efi_table_header hdr;
    const char16 *firmware_vendor;
    uint32_t firmware_revision;
    efi_handle console_in_handle;
    efi_text_input *con_in;
    efi_handle console_out_handle;
    efi_text_output *con_out;
    efi_handle standard_error_handle;
    efi_text_output *std_err;
    void *runtime_services;
    efi_boot_services *boot_services;
    uint64_t number_of_table_entries;
    const efi_config_table *configuration_table;
} efi_system_table;

_Static_assert(offsetof(efi_system_table, con_in) == 0x30, "ConIn");
_Static_assert(offsetof(efi_system_table, con_out) == 0x40, "ConOut");
_Static_assert(offsetof(efi_system_table, boot_services) == 0x60, "BootServices");
_Static_assert(offsetof(efi_system_table, configuration_table) == 0x70, "ConfigurationTable");

/* ---- Loaded Image Protocol */
typedef struct {
    uint32_t revision;
    efi_handle parent_handle;
    efi_system_table *system_table;
    efi_handle device_handle;
    void *file_path;
    void *reserved;
    uint32_t load_options_size;
    void *load_options;
    void *image_base;
    uint64_t image_size;
} efi_loaded_image;

_Static_assert(offsetof(efi_loaded_image, image_base) == 0x40, "ImageBase");
_Static_assert(offsetof(efi_loaded_image, image_size) == 0x48, "ImageSize");

/* ---- Graphics Output Protocol */
enum efi_pixel_format {
    EFI_PIXEL_RGBX_8BPC = 0,
    EFI_PIXEL_BGRX_8BPC = 1,
    EFI_PIXEL_BIT_MASK = 2,
    EFI_PIXEL_BLT_ONLY = 3,
};

typedef struct {
    uint32_t red_mask, green_mask, blue_mask, reserved_mask;
} efi_pixel_bitmask;

typedef struct {
    uint32_t version;
    uint32_t horizontal_resolution;
    uint32_t vertical_resolution;
    uint32_t pixel_format;
    efi_pixel_bitmask pixel_information;
    uint32_t pixels_per_scan_line;
} efi_gop_mode_info;

_Static_assert(offsetof(efi_gop_mode_info, pixels_per_scan_line) == 32, "PixelsPerScanLine");

typedef struct {
    uint32_t max_mode;
    uint32_t mode;
    efi_gop_mode_info *info;
    uint64_t size_of_info;
    uint64_t frame_buffer_base;
    uint64_t frame_buffer_size;
} efi_gop_mode;

_Static_assert(offsetof(efi_gop_mode, frame_buffer_base) == 24, "FrameBufferBase");

typedef struct efi_gop efi_gop;
struct efi_gop {
    efi_status (*query_mode)(efi_gop *self, uint32_t mode, uint64_t *size_of_info, efi_gop_mode_info **info);
    efi_status (*set_mode)(efi_gop *self, uint32_t mode);
    efi_unused_fn blt;
    efi_gop_mode *mode;
};

#define EFI_LOADED_IMAGE_PROTOCOL_GUID \
    {0x5b1b31a1, 0x9562, 0x11d2, {0x8e, 0x3f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}}
#define EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID \
    {0x9042a9de, 0x23dc, 0x4a38, {0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a}}

#endif
