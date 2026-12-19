#include <stdint.h>
#include <stddef.h>

typedef uint64_t EFI_STATUS;
typedef void *EFI_HANDLE;
typedef uint16_t CHAR16;
typedef uint64_t UINTN;

#define EFIAPI __attribute__((ms_abi))
#define EFI_SUCCESS 0
#define EFI_ERROR(s) (((s) >> 63) != 0)
#define EFI_BUFFER_SIZE 4096U

typedef struct {
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    uint8_t Data4[8];
} EFI_GUID;

typedef struct EFI_FILE EFI_FILE;

typedef EFI_STATUS (EFIAPI *EFI_FILE_OPEN)(
    EFI_FILE *, EFI_FILE **, CHAR16 *, uint64_t, uint64_t
);

typedef EFI_STATUS (EFIAPI *EFI_FILE_CLOSE)(EFI_FILE *);
typedef EFI_STATUS (EFIAPI *EFI_FILE_READ)(
    EFI_FILE *, UINTN *, void *
);

struct EFI_FILE {
    uint64_t Revision;
    EFI_FILE_OPEN Open;
    EFI_FILE_CLOSE Close;
    void *Delete;
    EFI_FILE_READ Read;
};

typedef struct {
    uint64_t Revision;
    EFI_STATUS (EFIAPI *OpenVolume)(void *, EFI_FILE **);
} EFI_SIMPLE_FILE_SYSTEM;

typedef struct {
    uint32_t Type;
    uint32_t Pad;
    void *ParentHandle;
    void *SystemTable;
    EFI_HANDLE DeviceHandle;
} EFI_LOADED_IMAGE;

typedef EFI_STATUS (EFIAPI *EFI_HANDLE_PROTOCOL)(
    EFI_HANDLE, EFI_GUID *, void **
);

typedef struct {
    uint8_t Reserved[152];
    EFI_HANDLE_PROTOCOL HandleProtocol;
} EFI_BOOT_SERVICES;

typedef struct {
    uint8_t Header[88];
    void *RuntimeServices;
    EFI_BOOT_SERVICES *BootServices;
} EFI_SYSTEM_TABLE;

_Static_assert(
    offsetof(EFI_SYSTEM_TABLE, BootServices) == 96,
    "Invalid UEFI SystemTable ABI"
);

_Static_assert(
    offsetof(EFI_BOOT_SERVICES, HandleProtocol) == 152,
    "Invalid UEFI BootServices ABI"
);

_Static_assert(
    offsetof(EFI_LOADED_IMAGE, DeviceHandle) == 24,
    "Invalid UEFI LoadedImage ABI"
);

static EFI_GUID loaded_image_guid = {
    0x5B1B31A1, 0x9562, 0x11D2,
    {0x8E,0x3F,0x00,0xA0,0xC9,0x69,0x72,0x3B}
};

static EFI_GUID filesystem_guid = {
    0x964E5B22, 0x6459, 0x11D2,
    {0x8E,0x39,0x00,0xA0,0xC9,0x69,0x72,0x3B}
};

static CHAR16 kernel_path[] = {
    'K','E','R','N','E','L','.','B','I','N',0
};

static uint8_t buffer[EFI_BUFFER_SIZE];


static inline void debugcon_putc(char c)
{
    __asm__ volatile (
        "outb %0, %1"
        :
        : "a"((uint8_t)c), "Nd"((uint16_t)0xE9)
    );
}

static void debugcon_puts(const char *s)
{
    while (*s)
        debugcon_putc(*s++);
}

static inline void debug_exit(uint8_t code)
{
    __asm__ volatile (
        "outb %0, %1"
        :
        : "a"(code), "Nd"((uint16_t)0xF4)
    );
}

EFI_STATUS EFIAPI efi_main(
    EFI_HANDLE image,
    EFI_SYSTEM_TABLE *system
)
{
    EFI_STATUS status;
    EFI_LOADED_IMAGE *loaded = NULL;
    EFI_SIMPLE_FILE_SYSTEM *filesystem = NULL;
    EFI_FILE *root = NULL;
    EFI_FILE *kernel = NULL;
    UINTN total = 0;

    if (system == NULL || system->BootServices == NULL)
        goto failure;

    EFI_HANDLE_PROTOCOL handle_protocol =
        system->BootServices->HandleProtocol;

    status = handle_protocol(
        image,
        &loaded_image_guid,
        (void **)&loaded
    );

    if (EFI_ERROR(status) || loaded == NULL)
        goto failure;

    status = handle_protocol(
        loaded->DeviceHandle,
        &filesystem_guid,
        (void **)&filesystem
    );

    if (EFI_ERROR(status) || filesystem == NULL)
        goto failure;

    status = filesystem->OpenVolume(filesystem, &root);

    if (EFI_ERROR(status) || root == NULL)
        goto failure;

    status = root->Open(
        root,
        &kernel,
        kernel_path,
        1,
        0
    );

    if (EFI_ERROR(status) || kernel == NULL)
        goto failure;

    for (;;) {
        UINTN size = sizeof(buffer);

        status = kernel->Read(kernel, &size, buffer);

        if (EFI_ERROR(status))
            goto failure;

        if (size == 0)
            break;

        if (size > sizeof(buffer))
            goto failure;

        if (total > UINT64_MAX - size)
            goto failure;

        total += size;
    }

    kernel->Close(kernel);
    root->Close(root);

    if (total == 0)
        goto failure;

    debugcon_puts("HADEED_UEFI_KERNEL_READ_PASS\n");
    debug_exit(0);

    return EFI_SUCCESS;

failure:
    if (kernel != NULL)
        kernel->Close(kernel);

    if (root != NULL)
        root->Close(root);

    debug_exit(1);

    return UINT64_C(0x8000000000000001);
}
