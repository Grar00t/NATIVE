#include "uefi.h"

static void debug_port_out(char c) {
#if defined(__x86_64__) || defined(_M_X64)
    __asm__ volatile ("outb %0, %1" : : "a"((uint8_t)c), "Nd"((uint16_t)0xe9));
#endif
}

static void debug_puts(const char *s) {
    while (*s) {
        debug_port_out(*s++);
    }
}

static int guid_cmp(const EFI_GUID *a, const EFI_GUID *b) {
    if (a->Data1 != b->Data1 || a->Data2 != b->Data2 || a->Data3 != b->Data3)
        return 0;
    for (int i = 0; i < 8; i++) {
        if (a->Data4[i] != b->Data4[i]) return 0;
    }
    return 1;
}

static const EFI_GUID gop_guid = {
    0x9042a9de, 0x23dc, 0x4a38, { 0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a }
};

static const EFI_GUID acpi20_guid = {
    0x8868e871, 0xe4f1, 0x11d3, { 0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81 }
};

static uefi_handoff_t g_handoff;
static uint8_t g_mmap_buffer[32768];

extern void hadeed_kernel_entry(uefi_handoff_t *handoff);

EFI_STATUS EFIAPI efi_main(EFI_HANDLE image_handle, EFI_SYSTEM_TABLE *system_table) {
    debug_puts("[HADEED_UEFI] Bootloader initialized.\n");

    if (!system_table || !system_table->BootServices) {
        debug_puts("[HADEED_UEFI] ERR: Invalid System Table.\n");
        return EFI_ERR(1);
    }

    EFI_BOOT_SERVICES *bs = system_table->BootServices;
    EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = NULL;
    EFI_STATUS status = bs->LocateProtocol((EFI_GUID*)&gop_guid, NULL, (VOID**)&gop);

    if (status == EFI_SUCCESS && gop && gop->Mode && gop->Mode->Info) {
        g_handoff.framebuffer_base = gop->Mode->FrameBufferBase;
        g_handoff.framebuffer_size = (uint64_t)gop->Mode->FrameBufferSize;
        g_handoff.width = gop->Mode->Info->HorizontalResolution;
        g_handoff.height = gop->Mode->Info->VerticalResolution;
        g_handoff.pixels_per_scanline = gop->Mode->Info->PixelsPerScanLine;
        g_handoff.pixel_format = (uint32_t)gop->Mode->Info->PixelFormat;
        debug_puts("[HADEED_UEFI] GOP Framebuffer discovered.\n");
    } else {
        debug_puts("[HADEED_UEFI] WARN: GOP Protocol not found.\n");
    }

    g_handoff.rsdp_address = 0;
    for (UINTN i = 0; i < system_table->NumberOfTableEntries; i++) {
        if (guid_cmp(&system_table->ConfigurationTable[i].VendorGuid, &acpi20_guid)) {
            g_handoff.rsdp_address = (uint64_t)(uintptr_t)system_table->ConfigurationTable[i].VendorTable;
            debug_puts("[HADEED_UEFI] ACPI 2.0 RSDP Table located.\n");
            break;
        }
    }

    UINTN mmap_size = 0;
    UINTN map_key = 0;
    UINTN descriptor_size = 0;
    UINT32 descriptor_version = 0;

    for (int attempt = 0; attempt < 3; attempt++) {
        mmap_size = sizeof(g_mmap_buffer);
        status = bs->GetMemoryMap(
            &mmap_size,
            (EFI_MEMORY_DESCRIPTOR*)g_mmap_buffer,
            &map_key,
            &descriptor_size,
            &descriptor_version
        );
        if (status != EFI_SUCCESS) {
            debug_puts("[HADEED_UEFI] ERR: GetMemoryMap failed.\n");
            return status;
        }

        g_handoff.mmap_base = (uint64_t)(uintptr_t)g_mmap_buffer;
        g_handoff.mmap_size = mmap_size;
        g_handoff.descriptor_size = descriptor_size;
        g_handoff.descriptor_version = descriptor_version;

        status = bs->ExitBootServices(image_handle, map_key);
        if (status == EFI_SUCCESS) {
            break;
        }
        debug_puts("[HADEED_UEFI] WARN: MapKey changed, retrying ExitBootServices...\n");
    }

    if (status == EFI_SUCCESS) {
        debug_puts("[HADEED_UEFI] Boot Services exited. Handing off to Hadeed Kernel.\n");
        hadeed_kernel_entry(&g_handoff);
    } else {
        debug_puts("[HADEED_UEFI] ERR: ExitBootServices failed.\n");
    }

    for (;;) {
#if defined(__x86_64__) || defined(_M_X64)
        __asm__ volatile ("hlt");
#endif
    }
    return status;
}
