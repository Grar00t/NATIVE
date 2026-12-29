#ifndef HADEED_ATA_H
#define HADEED_ATA_H

#include <stdint.h>
#include <stddef.h>

#define ATA_DRIVE_MASTER 0U /* C:\ on primary IDE */
#define ATA_DRIVE_SLAVE  1U /* D:\ on primary IDE */

#define ATA_SECTOR_SIZE  512U

struct ata_device {
    uint8_t  drive;
    uint8_t  present;
    uint8_t  lba48;
    uint64_t sectors;
};

int ata_identify(uint8_t drive, struct ata_device *dev);
int ata_read_sectors(const struct ata_device *dev, uint64_t lba, uint16_t count, uint8_t *buf);
int ata_read_sectors_lba28(const struct ata_device *dev, uint32_t lba, uint8_t count, uint8_t *buf);
int ata_read_sectors_lba48(const struct ata_device *dev, uint64_t lba, uint16_t count, uint8_t *buf);
int ata_write_sectors(const struct ata_device *dev, uint64_t lba, uint16_t count, const uint8_t *buf);
int ata_flush(const struct ata_device *dev);

#endif /* HADEED_ATA_H */
