#ifndef HADEED_AHCI_H
#define HADEED_AHCI_H
#include <stdint.h>
/* Probe first AHCI controller, IDENTIFY first SATA disk, read LBA0,
 * register it as blkdev ahci0. Returns 0 ok, -1 no controller/disk, -2 error. */
int ahci_probe_debug(void);
#endif
