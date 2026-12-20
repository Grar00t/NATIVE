/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#include "fw_cfg.h"

#include "hw_io.h"

#define FW_CFG_PORT_SELECT 0x510U
#define FW_CFG_PORT_DATA 0x511U
#define FW_CFG_SIGNATURE 0x0000U
#define FW_CFG_FILE_DIR 0x0019U
#define FW_CFG_NAME_LEN 56U
#define FW_CFG_MAX_FILES 512U

static bool under_hypervisor(void)
{
    uint32_t a = 1U, b, c = 0U, d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    (void)b;
    (void)d;
    return (c >> 31) & 1U;
}

static uint32_t read_be32(void)
{
    uint32_t v = 0;
    for (unsigned i = 0; i < 4U; ++i)
        v = (v << 8) | hw_inb(FW_CFG_PORT_DATA);
    return v;
}

bool fw_cfg_has_file(const char *name)
{
    if (!name || !under_hypervisor())
        return false;
    hw_outw(FW_CFG_PORT_SELECT, FW_CFG_SIGNATURE);
    static const char sig[4] = {'Q', 'E', 'M', 'U'};
    for (unsigned i = 0; i < 4U; ++i)
        if (hw_inb(FW_CFG_PORT_DATA) != (uint8_t)sig[i])
            return false;
    hw_outw(FW_CFG_PORT_SELECT, FW_CFG_FILE_DIR);
    uint32_t count = read_be32();
    if (count > FW_CFG_MAX_FILES)
        count = FW_CFG_MAX_FILES;
    for (uint32_t f = 0; f < count; ++f) {
        (void)read_be32(); /* size */
        (void)read_be32(); /* select key and reserved */
        bool same = true;
        bool ended = false;
        for (unsigned i = 0; i < FW_CFG_NAME_LEN; ++i) {
            const char c = (char)hw_inb(FW_CFG_PORT_DATA);
            if (ended)
                continue;
            if (c != name[i])
                same = false;
            if (c == '\0' || name[i] == '\0')
                ended = true;
        }
        if (same && ended)
            return true;
    }
    return false;
}
