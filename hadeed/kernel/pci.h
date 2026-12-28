#ifndef HADEED_PCI_H
#define HADEED_PCI_H
#include <stdint.h>
typedef uint32_t (*pci_cfg_read_fn)(void *ctx,uint8_t bus,uint8_t dev,uint8_t fn,uint8_t off);
typedef void (*pci_cfg_write_fn)(void *ctx,uint8_t bus,uint8_t dev,uint8_t fn,uint8_t off,uint32_t value);
struct pci_device {
    uint8_t bus,dev,fn;
    uint16_t vendor,device,command;
    uint8_t class_code,subclass,prog_if,header_type;
    uint32_t bar[6];
};
enum pci_kind { PCI_OTHER,PCI_NVME,PCI_AHCI,PCI_ETHERNET,PCI_WIFI,PCI_XHCI,PCI_DISPLAY };
/* Returns total devices found, storing at most max. Return greater than max
 * means the list was truncated. Negative on bad arguments. */
int pci_scan(pci_cfg_read_fn read,void *ctx,struct pci_device *out,int max);
enum pci_kind pci_kind_of(const struct pci_device *d);
const char *pci_kind_name(enum pci_kind k);
/* Decodes a memory BAR, combining the next BAR for 64-bit BARs. */
int pci_bar_mmio(const struct pci_device *d,unsigned index,uint64_t *address);
/* MEM decode on, Bus Master on, INTx disabled, I/O decode off. Polling only. */
int pci_enable_device(pci_cfg_read_fn read,pci_cfg_write_fn write,void *ctx,
                      const struct pci_device *d);

#define PCI_CAP_ID_MSI       0x05U
#define PCI_CAP_ID_MSIX      0x11U
#define PCI_STATUS_CAP_LIST  0x0010U
#define PCI_CMD_INTX_DISABLE 0x0400U

struct pci_msix_info {
    uint8_t cap_off;
    uint8_t table_bir;
    uint8_t pba_bir;
    uint16_t table_size;
    uint32_t table_offset;
    uint32_t pba_offset;
};

int pci_find_capability(pci_cfg_read_fn read,void *ctx,const struct pci_device *d,
                        uint8_t cap_id,uint8_t *out_offset);
int pci_enable_msi(pci_cfg_read_fn read,pci_cfg_write_fn write,void *ctx,
                   const struct pci_device *d,uint8_t vector,uint32_t dest_apic_id);
int pci_msix_inspect(pci_cfg_read_fn read,void *ctx,const struct pci_device *d,
                     struct pci_msix_info *out);
void pci_msix_write_entry(volatile void *table_mmio,uint16_t entry,
                          uint8_t vector,uint32_t dest_apic_id,int masked);
int pci_msix_set_enable(pci_cfg_read_fn read,pci_cfg_write_fn write,void *ctx,
                        const struct pci_device *d,uint8_t cap_off,int enable);

uint32_t pci_cfg_read32(void *ctx,uint8_t bus,uint8_t dev,uint8_t fn,uint8_t off);
void pci_cfg_write32(void *ctx,uint8_t bus,uint8_t dev,uint8_t fn,uint8_t off,uint32_t value);
void pci_probe_debug(void);
#endif
