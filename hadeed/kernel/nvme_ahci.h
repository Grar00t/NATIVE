#ifndef HADEED_NVME_AHCI_H
#define HADEED_NVME_AHCI_H

#include <stdint.h>

#ifndef ERR_UNSUPPORTED
#define ERR_UNSUPPORTED (-3)
#endif

/* NVMe controller register block mapped by BAR0/BAR1. */
typedef struct __attribute__((packed)) nvme_bar_regs {
    uint64_t cap;      /* 0x00: controller capabilities */
    uint32_t vs;       /* 0x08: version */
    uint32_t intms;    /* 0x0c: interrupt mask set */
    uint32_t intmc;    /* 0x10: interrupt mask clear */
    uint32_t cc;       /* 0x14: controller configuration */
    uint32_t reserved0;
    uint32_t csts;     /* 0x1c: controller status */
    uint32_t nssr;     /* 0x20: NVM subsystem reset */
    uint32_t aqa;      /* 0x24: admin queue attributes */
    uint64_t asq;      /* 0x28: admin submission queue base */
    uint64_t acq;      /* 0x30: admin completion queue base */
    uint32_t cmbloc;   /* 0x38: controller memory buffer location */
    uint32_t cmbsz;    /* 0x3c: controller memory buffer size */
    uint32_t bpinfo;   /* 0x40: boot partition information */
    uint32_t bprsel;   /* 0x44: boot partition read select */
    uint64_t bpmbl;    /* 0x48: boot partition memory buffer location */
} nvme_bar_regs_t;

_Static_assert(sizeof(nvme_bar_regs_t) == 80, "NVMe BAR register layout");

int nvme_controller_init(uint64_t pci_bar0);
int ahci_controller_init(uint64_t pci_bar5);

#endif /* HADEED_NVME_AHCI_H */