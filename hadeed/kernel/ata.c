#include "ata.h"

#define ATA_PRIMARY_IO       0x1F0U
#define ATA_PRIMARY_CTRL     0x3F6U

#define ATA_REG_DATA         (ATA_PRIMARY_IO + 0U)
#define ATA_REG_ERROR        (ATA_PRIMARY_IO + 1U)
#define ATA_REG_SECCOUNT     (ATA_PRIMARY_IO + 2U)
#define ATA_REG_LBA0         (ATA_PRIMARY_IO + 3U)
#define ATA_REG_LBA1         (ATA_PRIMARY_IO + 4U)
#define ATA_REG_LBA2         (ATA_PRIMARY_IO + 5U)
#define ATA_REG_HDDEVSEL     (ATA_PRIMARY_IO + 6U)
#define ATA_REG_COMMAND      (ATA_PRIMARY_IO + 7U)
#define ATA_REG_STATUS       (ATA_PRIMARY_IO + 7U)

#define ATA_SR_BSY           0x80U
#define ATA_SR_DRDY          0x40U
#define ATA_SR_DF            0x20U
#define ATA_SR_DRQ           0x08U
#define ATA_SR_ERR           0x01U

#define ATA_CMD_READ_PIO     0x20U
#define ATA_CMD_READ_PIO_EXT 0x24U
#define ATA_CMD_WRITE_PIO    0x30U
#define ATA_CMD_WRITE_EXT    0x34U
#define ATA_CMD_FLUSH        0xE7U
#define ATA_CMD_FLUSH_EXT    0xEAU
#define ATA_CMD_IDENTIFY     0xECU

#define ATA_POLL_LIMIT       1000000U
/* Writes and cache flushes wait for the medium: about 30 s at 1 us a read. */
#define ATA_WRITE_POLL_LIMIT 30000000U

static inline uint8_t pio_inb(uint16_t port)
{
    uint8_t val;
    __asm__ volatile ("inb %1, %0" : "=a" (val) : "Nd" (port));
    return val;
}

static inline uint16_t pio_inw(uint16_t port)
{
    uint16_t val;
    __asm__ volatile ("inw %1, %0" : "=a" (val) : "Nd" (port));
    return val;
}

static inline void pio_outb(uint16_t port, uint8_t val)
{
    __asm__ volatile ("outb %0, %1" : : "a" (val), "Nd" (port) : "memory");
}

static inline void pio_outw(uint16_t port, uint16_t val)
{
    __asm__ volatile ("outw %0, %1" : : "a" (val), "Nd" (port) : "memory");
}

static void ata_delay_400ns(void)
{
    for (unsigned i = 0U; i < 4U; ++i) {
        (void)pio_inb(ATA_PRIMARY_CTRL);
    }
}

static int ata_wait_idle(unsigned limit)
{
    for (unsigned i = 0U; i < limit; ++i) {
        const uint8_t st = pio_inb(ATA_REG_STATUS);
        if (st == 0xFFU) return -1;
        if (!(st & ATA_SR_BSY)) return 0;
        __asm__ volatile ("pause");
    }
    return -1;
}

static int ata_wait_not_busy(void)
{
    return ata_wait_idle(ATA_POLL_LIMIT);
}

static int ata_wait_drq(void)
{
    ata_delay_400ns();
    for (unsigned i = 0U; i < ATA_POLL_LIMIT; ++i) {
        const uint8_t st = pio_inb(ATA_REG_STATUS);
        if (st == 0xFFU) return -1;
        if (st & ATA_SR_BSY) {
            __asm__ volatile ("pause");
            continue;
        }
        if (st & (ATA_SR_ERR | ATA_SR_DF)) return -1;
        if (st & ATA_SR_DRQ) return 0;
        __asm__ volatile ("pause");
    }
    return -1;
}

static void ata_read_sector_words(uint8_t *dst)
{
    for (unsigned i = 0U; i < 256U; ++i) {
        const uint16_t w = pio_inw(ATA_REG_DATA);
        dst[i * 2U]      = (uint8_t)(w & 0xFFU);
        dst[i * 2U + 1U] = (uint8_t)(w >> 8U);
    }
}

static void ata_write_sector_words(const uint8_t *src)
{
    for (unsigned i = 0U; i < 256U; ++i) {
        const uint16_t w = (uint16_t)src[i * 2U] |
                           (uint16_t)((uint16_t)src[i * 2U + 1U] << 8U);
        pio_outw(ATA_REG_DATA, w);
    }
}

static int ata_check_error(void)
{
    const uint8_t st = pio_inb(ATA_REG_STATUS);
    if (st == 0xFFU) return -1;
    if (st & (ATA_SR_ERR | ATA_SR_DF)) return -1;
    return 0;
}

int ata_identify(uint8_t drive, struct ata_device *dev)
{
    uint16_t id[256];
    if (!dev || drive > ATA_DRIVE_SLAVE) return -1;
    dev->drive = drive;
    dev->present = 0U;
    dev->lba48 = 0U;
    dev->sectors = 0ULL;

    if (pio_inb(ATA_REG_STATUS) == 0xFFU) return -1;

    pio_outb(ATA_REG_HDDEVSEL, (uint8_t)(0xA0U | ((drive & 1U) << 4U)));
    ata_delay_400ns();
    pio_outb(ATA_REG_SECCOUNT, 0U);
    pio_outb(ATA_REG_LBA0, 0U);
    pio_outb(ATA_REG_LBA1, 0U);
    pio_outb(ATA_REG_LBA2, 0U);
    pio_outb(ATA_REG_COMMAND, ATA_CMD_IDENTIFY);
    ata_delay_400ns();

    if (pio_inb(ATA_REG_STATUS) == 0U) return -1;
    if (ata_wait_not_busy() != 0) return -1;
    if (pio_inb(ATA_REG_LBA1) != 0U || pio_inb(ATA_REG_LBA2) != 0U) return -1;
    if (ata_wait_drq() != 0) return -1;

    for (unsigned i = 0U; i < 256U; ++i) {
        id[i] = pio_inw(ATA_REG_DATA);
    }

    const int has_lba48 = (id[83] & (1U << 10U)) != 0U;
    uint64_t lba48_sectors = 0ULL;
    if (has_lba48) {
        lba48_sectors = ((uint64_t)id[100])        |
                        ((uint64_t)id[101] << 16U) |
                        ((uint64_t)id[102] << 32U) |
                        ((uint64_t)id[103] << 48U);
    }
    const uint64_t lba28_sectors = ((uint64_t)id[60]) | ((uint64_t)id[61] << 16U);

    dev->sectors = (has_lba48 && lba48_sectors > 0ULL) ? lba48_sectors : lba28_sectors;
    if (dev->sectors == 0ULL) return -1;
    dev->lba48 = has_lba48 ? 1U : 0U;
    dev->present = 1U;
    return 0;
}

int ata_read_sectors_lba28(const struct ata_device *dev, uint32_t lba, uint8_t count, uint8_t *buf)
{
    if (!dev || !dev->present || !buf || count == 0U) return -1;
    if (lba > 0x0FFFFFFFU || (uint64_t)lba + count > dev->sectors) return -1;
    if (ata_wait_not_busy() != 0) return -1;

    pio_outb(ATA_REG_HDDEVSEL, (uint8_t)(0xE0U | ((dev->drive & 1U) << 4U) | ((lba >> 24U) & 0x0FU)));
    ata_delay_400ns();
    pio_outb(ATA_REG_SECCOUNT, count);
    pio_outb(ATA_REG_LBA0, (uint8_t)(lba & 0xFFU));
    pio_outb(ATA_REG_LBA1, (uint8_t)((lba >> 8U) & 0xFFU));
    pio_outb(ATA_REG_LBA2, (uint8_t)((lba >> 16U) & 0xFFU));
    pio_outb(ATA_REG_COMMAND, ATA_CMD_READ_PIO);

    for (unsigned s = 0U; s < count; ++s) {
        if (ata_wait_drq() != 0) return -1;
        ata_read_sector_words(buf + ((size_t)s * ATA_SECTOR_SIZE));
    }
    return 0;
}

int ata_read_sectors_lba48(const struct ata_device *dev, uint64_t lba, uint16_t count, uint8_t *buf)
{
    if (!dev || !dev->present || !dev->lba48 || !buf || count == 0U) return -1;
    if (lba >= dev->sectors || (uint64_t)count > dev->sectors - lba) return -1;
    if (lba > 0x0000FFFFFFFFFFFFULL) return -1;
    if (ata_wait_not_busy() != 0) return -1;

    pio_outb(ATA_REG_HDDEVSEL, (uint8_t)(0x40U | ((dev->drive & 1U) << 4U)));
    ata_delay_400ns();
    pio_outb(ATA_REG_SECCOUNT, (uint8_t)((count >> 8U) & 0xFFU));
    pio_outb(ATA_REG_LBA0, (uint8_t)((lba >> 24U) & 0xFFU));
    pio_outb(ATA_REG_LBA1, (uint8_t)((lba >> 32U) & 0xFFU));
    pio_outb(ATA_REG_LBA2, (uint8_t)((lba >> 40U) & 0xFFU));
    pio_outb(ATA_REG_SECCOUNT, (uint8_t)(count & 0xFFU));
    pio_outb(ATA_REG_LBA0, (uint8_t)(lba & 0xFFU));
    pio_outb(ATA_REG_LBA1, (uint8_t)((lba >> 8U) & 0xFFU));
    pio_outb(ATA_REG_LBA2, (uint8_t)((lba >> 16U) & 0xFFU));
    pio_outb(ATA_REG_COMMAND, ATA_CMD_READ_PIO_EXT);

    for (unsigned s = 0U; s < count; ++s) {
        if (ata_wait_drq() != 0) return -1;
        ata_read_sector_words(buf + ((size_t)s * ATA_SECTOR_SIZE));
    }
    return 0;
}

int ata_read_sectors(const struct ata_device *dev, uint64_t lba, uint16_t count, uint8_t *buf)
{
    if (!dev || !dev->present || !buf || count == 0U) return -1;
    if (lba >= dev->sectors || (uint64_t)count > dev->sectors - lba) return -1;

    size_t done = 0U;
    while (done < count) {
        const uint16_t rem = (uint16_t)(count - done);
        const uint64_t cur_lba = lba + done;
        uint8_t *dst = buf + (done * ATA_SECTOR_SIZE);
        if (!dev->lba48 && cur_lba <= 0x0FFFFFFFULL) {
            const uint8_t chunk = (rem > 255U) ? 255U : (uint8_t)rem;
            if (cur_lba + chunk > 0x10000000ULL) return -1;
            if (ata_read_sectors_lba28(dev, (uint32_t)cur_lba, chunk, dst) != 0) return -1;
            done += chunk;
        } else if (cur_lba + rem <= 0x10000000ULL) {
            const uint8_t chunk = (rem > 255U) ? 255U : (uint8_t)rem;
            if (ata_read_sectors_lba28(dev, (uint32_t)cur_lba, chunk, dst) != 0) return -1;
            done += chunk;
        } else {
            if (!dev->lba48) return -1;
            if (ata_read_sectors_lba48(dev, cur_lba, rem, dst) != 0) return -1;
            done += rem;
        }
    }
    return 0;
}

static int ata_write_sectors_lba28(const struct ata_device *dev, uint32_t lba, uint8_t count, const uint8_t *buf)
{
    if (!dev || !dev->present || dev->drive > ATA_DRIVE_SLAVE || !buf || count == 0U) return -1;
    if (lba > 0x0FFFFFFFU || (uint64_t)lba + count > dev->sectors) return -1;
    if (ata_wait_not_busy() != 0) return -1;

    pio_outb(ATA_REG_HDDEVSEL, (uint8_t)(0xE0U | ((dev->drive & 1U) << 4U) | ((lba >> 24U) & 0x0FU)));
    ata_delay_400ns();
    pio_outb(ATA_REG_SECCOUNT, count);
    pio_outb(ATA_REG_LBA0, (uint8_t)(lba & 0xFFU));
    pio_outb(ATA_REG_LBA1, (uint8_t)((lba >> 8U) & 0xFFU));
    pio_outb(ATA_REG_LBA2, (uint8_t)((lba >> 16U) & 0xFFU));
    pio_outb(ATA_REG_COMMAND, ATA_CMD_WRITE_PIO);

    for (unsigned s = 0U; s < count; ++s) {
        if (ata_wait_drq() != 0) return -1;
        ata_write_sector_words(buf + ((size_t)s * ATA_SECTOR_SIZE));
        ata_delay_400ns();
        if (ata_wait_idle(ATA_WRITE_POLL_LIMIT) != 0) return -1;
        if (ata_check_error() != 0) return -1;
    }
    return 0;
}

static int ata_write_sectors_lba48(const struct ata_device *dev, uint64_t lba, uint16_t count, const uint8_t *buf)
{
    if (!dev || !dev->present || dev->drive > ATA_DRIVE_SLAVE || !dev->lba48 || !buf || count == 0U) return -1;
    if (lba >= dev->sectors || (uint64_t)count > dev->sectors - lba) return -1;
    if (lba > 0x0000FFFFFFFFFFFFULL) return -1;
    if (ata_wait_not_busy() != 0) return -1;

    pio_outb(ATA_REG_HDDEVSEL, (uint8_t)(0x40U | ((dev->drive & 1U) << 4U)));
    ata_delay_400ns();
    pio_outb(ATA_REG_SECCOUNT, (uint8_t)((count >> 8U) & 0xFFU));
    pio_outb(ATA_REG_LBA0, (uint8_t)((lba >> 24U) & 0xFFU));
    pio_outb(ATA_REG_LBA1, (uint8_t)((lba >> 32U) & 0xFFU));
    pio_outb(ATA_REG_LBA2, (uint8_t)((lba >> 40U) & 0xFFU));
    pio_outb(ATA_REG_SECCOUNT, (uint8_t)(count & 0xFFU));
    pio_outb(ATA_REG_LBA0, (uint8_t)(lba & 0xFFU));
    pio_outb(ATA_REG_LBA1, (uint8_t)((lba >> 8U) & 0xFFU));
    pio_outb(ATA_REG_LBA2, (uint8_t)((lba >> 16U) & 0xFFU));
    pio_outb(ATA_REG_COMMAND, ATA_CMD_WRITE_EXT);

    for (unsigned s = 0U; s < count; ++s) {
        if (ata_wait_drq() != 0) return -1;
        ata_write_sector_words(buf + ((size_t)s * ATA_SECTOR_SIZE));
        ata_delay_400ns();
        if (ata_wait_idle(ATA_WRITE_POLL_LIMIT) != 0) return -1;
        if (ata_check_error() != 0) return -1;
    }
    return 0;
}

int ata_write_sectors(const struct ata_device *dev, uint64_t lba, uint16_t count, const uint8_t *buf)
{
    if (!dev || !dev->present || dev->drive > ATA_DRIVE_SLAVE || !buf || count == 0U) return -1;
    if (lba >= dev->sectors || (uint64_t)count > dev->sectors - lba) return -1;
    if (!dev->lba48 && lba + count > 0x10000000ULL) return -1;
    if (dev->lba48 && (lba > 0x0000FFFFFFFFFFFFULL ||
        (uint64_t)count - 1U > 0x0000FFFFFFFFFFFFULL - lba)) return -1;

    size_t done = 0U;
    while (done < count) {
        const uint16_t rem = (uint16_t)(count - done);
        const uint64_t cur_lba = lba + done;
        const uint8_t *src = buf + (done * ATA_SECTOR_SIZE);
        if (!dev->lba48 && cur_lba <= 0x0FFFFFFFULL) {
            const uint8_t chunk = (rem > 255U) ? 255U : (uint8_t)rem;
            if (cur_lba + chunk > 0x10000000ULL) return -1;
            if (ata_write_sectors_lba28(dev, (uint32_t)cur_lba, chunk, src) != 0) return -1;
            done += chunk;
        } else if (cur_lba + rem <= 0x10000000ULL) {
            const uint8_t chunk = (rem > 255U) ? 255U : (uint8_t)rem;
            if (ata_write_sectors_lba28(dev, (uint32_t)cur_lba, chunk, src) != 0) return -1;
            done += chunk;
        } else {
            if (!dev->lba48) return -1;
            if (ata_write_sectors_lba48(dev, cur_lba, rem, src) != 0) return -1;
            done += rem;
        }
    }
    return 0;
}

int ata_flush(const struct ata_device *dev)
{
    if (!dev || !dev->present || dev->drive > ATA_DRIVE_SLAVE) return -1;
    if (ata_wait_not_busy() != 0) return -1;

    pio_outb(ATA_REG_HDDEVSEL,
             (uint8_t)((dev->lba48 ? 0x40U : 0xE0U) | ((dev->drive & 1U) << 4U)));
    ata_delay_400ns();
    pio_outb(ATA_REG_COMMAND, dev->lba48 ? ATA_CMD_FLUSH_EXT : ATA_CMD_FLUSH);
    ata_delay_400ns();
    if (ata_wait_idle(ATA_WRITE_POLL_LIMIT) != 0) return -1;
    if (ata_check_error() != 0) return -1;
    return 0;
}
