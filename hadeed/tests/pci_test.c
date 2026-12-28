/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "pci.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

struct fake_cfg {
    uint32_t reg[64]; /* 256 bytes of PCI config space */
};

static uint32_t fake_read(void *ctx, uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    const struct fake_cfg *c = (const struct fake_cfg *)ctx;
    (void)bus; (void)dev; (void)fn;
    return c->reg[(off >> 2) & 63U];
}

static void fake_write(void *ctx, uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint32_t value)
{
    struct fake_cfg *c = (struct fake_cfg *)ctx;
    (void)bus; (void)dev; (void)fn;
    c->reg[(off >> 2) & 63U] = value;
}

static void test_capability_walk_and_cycle_guard(void)
{
    struct fake_cfg cfg;
    struct pci_device dev;
    uint8_t off = 0U;
    memset(&cfg, 0, sizeof cfg);
    memset(&dev, 0, sizeof dev);

    /* Without Status.CAP_LIST, capability search must fail. */
    cfg.reg[0x34 >> 2] = 0x50U;
    cfg.reg[0x50 >> 2] = PCI_CAP_ID_MSI;
    CHECK(pci_find_capability(fake_read, &cfg, &dev, PCI_CAP_ID_MSI, &off) == -1);

    /* With CAP_LIST set, follow chain 0x50 -> 0x60 -> 0x70. */
    cfg.reg[0x04 >> 2] = ((uint32_t)PCI_STATUS_CAP_LIST << 16);
    cfg.reg[0x50 >> 2] = 0x01U | (0x60U << 8);
    cfg.reg[0x60 >> 2] = PCI_CAP_ID_MSIX | (0x70U << 8);
    cfg.reg[0x70 >> 2] = PCI_CAP_ID_MSI;
    CHECK(pci_find_capability(fake_read, &cfg, &dev, PCI_CAP_ID_MSIX, &off) == 0 && off == 0x60U);
    CHECK(pci_find_capability(fake_read, &cfg, &dev, PCI_CAP_ID_MSI, &off) == 0 && off == 0x70U);

    /* Cyclic chain 0x50 -> 0x60 -> 0x50 must terminate cleanly and return -1. */
    cfg.reg[0x50 >> 2] = 0x01U | (0x60U << 8);
    cfg.reg[0x60 >> 2] = 0x02U | (0x50U << 8);
    CHECK(pci_find_capability(fake_read, &cfg, &dev, PCI_CAP_ID_MSI, &off) == -1);
}

static void test_msi_32_and_64(void)
{
    struct fake_cfg cfg;
    struct pci_device dev;
    memset(&cfg, 0, sizeof cfg);
    memset(&dev, 0, sizeof dev);

    /* 32-bit MSI capability at 0x50 */
    cfg.reg[0x04 >> 2] = ((uint32_t)PCI_STATUS_CAP_LIST << 16) | 0x0006U;
    cfg.reg[0x34 >> 2] = 0x50U;
    cfg.reg[0x50 >> 2] = PCI_CAP_ID_MSI | (0x0000U << 16); /* 32-bit */
    CHECK(pci_enable_msi(fake_read, fake_write, &cfg, &dev, 31U, 0U) == -1); /* bad vector */
    CHECK(pci_enable_msi(fake_read, fake_write, &cfg, &dev, 0x42U, 256U) == -1); /* bad APIC ID */
    CHECK(pci_enable_msi(fake_read, fake_write, &cfg, &dev, 0x42U, 3U) == 0);
    CHECK(cfg.reg[0x54 >> 2] == 0xFEE03000U);
    CHECK(cfg.reg[0x58 >> 2] == 0x42U);
    CHECK(((cfg.reg[0x50 >> 2] >> 16) & 0x0071U) == 0x0001U);
    CHECK((cfg.reg[0x04 >> 2] & PCI_CMD_INTX_DISABLE) != 0U);

    /* 64-bit MSI capability at 0x60 */
    memset(&cfg, 0, sizeof cfg);
    cfg.reg[0x04 >> 2] = ((uint32_t)PCI_STATUS_CAP_LIST << 16) | 0x0006U;
    cfg.reg[0x34 >> 2] = 0x60U;
    cfg.reg[0x60 >> 2] = PCI_CAP_ID_MSI | (0x0080U << 16); /* bit 7 = 64-bit capable */
    cfg.reg[0x68 >> 2] = 0xDEADBEEFU;
    CHECK(pci_enable_msi(fake_read, fake_write, &cfg, &dev, 0x55U, 1U) == 0);
    CHECK(cfg.reg[0x64 >> 2] == 0xFEE01000U);
    CHECK(cfg.reg[0x68 >> 2] == 0U);
    CHECK(cfg.reg[0x6C >> 2] == 0x55U);
    CHECK(((cfg.reg[0x60 >> 2] >> 16) & 0x0081U) == 0x0081U);
}

static void test_msix_inspect_and_program(void)
{
    struct fake_cfg cfg;
    struct pci_device dev;
    struct pci_msix_info info;
    uint32_t table[8];
    memset(&cfg, 0, sizeof cfg);
    memset(&dev, 0, sizeof dev);
    memset(&info, 0, sizeof info);
    memset(table, 0, sizeof table);

    cfg.reg[0x04 >> 2] = ((uint32_t)PCI_STATUS_CAP_LIST << 16) | 0x0006U;
    cfg.reg[0x34 >> 2] = 0x80U;
    cfg.reg[0x80 >> 2] = PCI_CAP_ID_MSIX | (((7U) | (1U << 14)) << 16); /* 8 entries, func masked */
    cfg.reg[0x84 >> 2] = 0x2000U | 2U; /* BAR2 + 0x2000 */
    cfg.reg[0x88 >> 2] = 0x3000U | 4U; /* BAR4 + 0x3000 */

    CHECK(pci_msix_inspect(fake_read, &cfg, &dev, &info) == 0);
    CHECK(info.cap_off == 0x80U);
    CHECK(info.table_size == 8U);
    CHECK(info.table_bir == 2U && info.table_offset == 0x2000U);
    CHECK(info.pba_bir == 4U && info.pba_offset == 0x3000U);

    pci_msix_write_entry(table, 1U, 0x61U, 2U, 0);
    CHECK(table[4] == 0xFEE02000U);
    CHECK(table[5] == 0U);
    CHECK(table[6] == 0x61U);
    CHECK(table[7] == 0U);

    CHECK(pci_msix_set_enable(fake_read, fake_write, &cfg, &dev, info.cap_off, 1) == 0);
    CHECK(((cfg.reg[0x80 >> 2] >> 16) & (1U << 15)) != 0U);
    CHECK(((cfg.reg[0x80 >> 2] >> 16) & (1U << 14)) == 0U);
    CHECK((cfg.reg[0x04 >> 2] & PCI_CMD_INTX_DISABLE) != 0U);

    CHECK(pci_msix_set_enable(fake_read, fake_write, &cfg, &dev, info.cap_off, 0) == 0);
    CHECK(((cfg.reg[0x80 >> 2] >> 16) & (1U << 15)) == 0U);
}

int main(void)
{
    test_capability_walk_and_cycle_guard();
    test_msi_32_and_64();
    test_msix_inspect_and_program();
    puts("pci_test: capability walk, cycle guard, 32/64-bit MSI, and MSI-X inspection/entry programming passed");
    return 0;
}
