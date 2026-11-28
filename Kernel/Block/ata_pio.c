#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ata_pio.h"
#include "block.h"
#include "pci.h"
#include "serial.h"

#define ATA_DEVICE_LIMIT 4
#define ATA_PIO_TIMEOUT 1000000
#define ATA_LBA28_LIMIT 0x10000000ULL
#define ATA_LBA48_LIMIT 0x0001000000000000ULL

#define ATA_REG_DATA 0
#define ATA_REG_ERROR 1
#define ATA_REG_SECTOR_COUNT 2
#define ATA_REG_LBA_LOW 3
#define ATA_REG_LBA_MID 4
#define ATA_REG_LBA_HIGH 5
#define ATA_REG_DRIVE 6
#define ATA_REG_STATUS 7
#define ATA_REG_COMMAND 7

#define ATA_CMD_IDENTIFY 0xEC
#define ATA_CMD_READ_SECTORS 0x20
#define ATA_CMD_WRITE_SECTORS 0x30
#define ATA_CMD_READ_SECTORS_EXT 0x24
#define ATA_CMD_WRITE_SECTORS_EXT 0x34
#define ATA_CMD_CACHE_FLUSH 0xE7
#define ATA_MAX_SECTORS_PER_COMMAND 255

#define ATA_STATUS_ERR 0x01
#define ATA_STATUS_DRQ 0x08
#define ATA_STATUS_DF 0x20
#define ATA_STATUS_BSY 0x80

typedef struct
{
    uint16_t io_base;
    uint16_t control_base;
    uint64_t sector_count;
    uint8_t channel_index;
    bool lba48;
    bool slave;
    bool online;
    bool writable;
} ata_device_t;

typedef struct
{
    uint16_t io_base;
    uint16_t control_base;
    bool configured;
} ata_channel_config_t;

static ata_device_t devices[ATA_DEVICE_LIMIT];
static bool channel_busy[2];

static inline uint8_t inb(uint16_t port)
{
    uint8_t value;
    __asm__ volatile ("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline uint16_t inw(uint16_t port)
{
    uint16_t value;
    __asm__ volatile ("inw %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void outb(uint16_t port, uint8_t value)
{
    __asm__ volatile ("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline void outw(uint16_t port, uint16_t value)
{
    __asm__ volatile ("outw %0, %1" : : "a"(value), "Nd"(port));
}

static void ata_delay(ata_device_t *device)
{
    (void)inb(device->control_base);
    (void)inb(device->control_base);
    (void)inb(device->control_base);
    (void)inb(device->control_base);
}

static bool ata_wait_not_busy(ata_device_t *device)
{
    for (uint32_t i = 0; i < ATA_PIO_TIMEOUT; i++)
    {
        uint8_t status = inb(device->io_base + ATA_REG_STATUS);
        if (status == 0 || status == 0xFF)
            return false;
        if (!(status & ATA_STATUS_BSY))
            return !(status & (ATA_STATUS_ERR | ATA_STATUS_DF));
        __asm__ volatile ("pause");
    }
    return false;
}

static bool ata_wait_data(ata_device_t *device)
{
    for (uint32_t i = 0; i < ATA_PIO_TIMEOUT; i++)
    {
        uint8_t status = inb(device->io_base + ATA_REG_STATUS);
        if (status == 0 || status == 0xFF ||
            (status & (ATA_STATUS_ERR | ATA_STATUS_DF)))
            return false;
        if (!(status & ATA_STATUS_BSY) && (status & ATA_STATUS_DRQ))
            return true;
        __asm__ volatile ("pause");
    }
    return false;
}

static bool ata_probe(ata_device_t *device)
{
    outb(device->io_base + ATA_REG_DRIVE,
        (uint8_t)(0xA0 | (device->slave ? 0x10 : 0)));
    ata_delay(device);
    outb(device->io_base + ATA_REG_SECTOR_COUNT, 0);
    outb(device->io_base + ATA_REG_LBA_LOW, 0);
    outb(device->io_base + ATA_REG_LBA_MID, 0);
    outb(device->io_base + ATA_REG_LBA_HIGH, 0);
    outb(device->io_base + ATA_REG_COMMAND, ATA_CMD_IDENTIFY);

    uint8_t status = inb(device->io_base + ATA_REG_STATUS);
    if (status == 0 || status == 0xFF || !ata_wait_not_busy(device))
        return false;
    if (inb(device->io_base + ATA_REG_LBA_MID) ||
        inb(device->io_base + ATA_REG_LBA_HIGH) ||
        !ata_wait_data(device))
        return false;

    uint16_t identify[256];
    for (uint32_t i = 0; i < 256; i++)
        identify[i] = inw(device->io_base + ATA_REG_DATA);
    if (!(identify[49] & (1U << 9)))
        return false;

    uint64_t sectors;
    device->lba48 = (identify[83] & (1U << 10)) != 0;
    if (device->lba48)
    {
        sectors = (uint64_t)identify[100] |
            ((uint64_t)identify[101] << 16) |
            ((uint64_t)identify[102] << 32) |
            ((uint64_t)identify[103] << 48);
        if (!sectors)
            device->lba48 = false;
        else if (sectors > ATA_LBA48_LIMIT)
            sectors = ATA_LBA48_LIMIT;
    }
    if (!device->lba48)
    {
        sectors = (uint32_t)identify[60] |
            ((uint32_t)identify[61] << 16);
        if (sectors > ATA_LBA28_LIMIT)
            sectors = ATA_LBA28_LIMIT;
    }
    if (!sectors)
        return false;
    device->sector_count = sectors;
    device->online = true;
    device->writable = true;
    return true;
}

static bool ata_transfer(
    ata_device_t *device,
    uint64_t lba,
    uint32_t count,
    void *buffer,
    bool write
)
{
    if (!device || !device->online || !buffer || !count ||
        lba >= device->sector_count ||
        count > device->sector_count - lba ||
        (!device->lba48 &&
            (lba >= ATA_LBA28_LIMIT ||
             count > ATA_LBA28_LIMIT - lba)) ||
        (device->lba48 &&
            (lba >= ATA_LBA48_LIMIT ||
             count > ATA_LBA48_LIMIT - lba)) ||
        (write && !device->writable))
        return false;

    uint32_t channel = device->channel_index;
    uint64_t interrupt_flags;
    __asm__ volatile (
        "pushfq\n\t"
        "popq %0\n\t"
        "cli"
        : "=r"(interrupt_flags)
        :
        : "memory"
    );
    if (channel_busy[channel])
    {
        if (interrupt_flags & (1ULL << 9))
            __asm__ volatile ("sti" ::: "memory");
        return false;
    }
    channel_busy[channel] = true;

    bool success = true;
    uint8_t *bytes = buffer;
    uint32_t transferred = 0;
    while (transferred < count && success)
    {
        uint32_t batch = count - transferred;
        if (batch > ATA_MAX_SECTORS_PER_COMMAND)
            batch = ATA_MAX_SECTORS_PER_COMMAND;
        uint64_t current_lba = lba + transferred;
        outb(
            device->io_base + ATA_REG_DRIVE,
            (uint8_t)(0xE0 | (device->slave ? 0x10 : 0)));
        ata_delay(device);
        if (!ata_wait_not_busy(device))
        {
            serial_log_begin(SERIAL_LOG_WARN);
            serial_write("ATA disk remained busy, status ");
            serial_write_hex(inb(device->io_base + ATA_REG_STATUS));
            serial_log_end();
            success = false;
            break;
        }

        if (device->lba48)
        {
            outb(device->io_base + ATA_REG_ERROR, 0);
            outb(device->io_base + ATA_REG_ERROR, 0);
            outb(device->io_base + ATA_REG_SECTOR_COUNT, 0);
            outb(
                device->io_base + ATA_REG_LBA_LOW,
                (uint8_t)(current_lba >> 24));
            outb(
                device->io_base + ATA_REG_LBA_MID,
                (uint8_t)(current_lba >> 32));
            outb(
                device->io_base + ATA_REG_LBA_HIGH,
                (uint8_t)(current_lba >> 40));
            outb(
                device->io_base + ATA_REG_SECTOR_COUNT,
                (uint8_t)batch);
            outb(
                device->io_base + ATA_REG_LBA_LOW,
                (uint8_t)current_lba);
            outb(
                device->io_base + ATA_REG_LBA_MID,
                (uint8_t)(current_lba >> 8));
            outb(
                device->io_base + ATA_REG_LBA_HIGH,
                (uint8_t)(current_lba >> 16));
            outb(
                device->io_base + ATA_REG_COMMAND,
                write ? ATA_CMD_WRITE_SECTORS_EXT :
                    ATA_CMD_READ_SECTORS_EXT);
        }
        else
        {
            outb(device->io_base + ATA_REG_ERROR, 0);
            outb(
                device->io_base + ATA_REG_SECTOR_COUNT,
                (uint8_t)batch);
            outb(
                device->io_base + ATA_REG_LBA_LOW,
                (uint8_t)current_lba);
            outb(
                device->io_base + ATA_REG_LBA_MID,
                (uint8_t)(current_lba >> 8));
            outb(
                device->io_base + ATA_REG_LBA_HIGH,
                (uint8_t)(current_lba >> 16));
            outb(
                device->io_base + ATA_REG_COMMAND,
                write ? ATA_CMD_WRITE_SECTORS : ATA_CMD_READ_SECTORS);
        }

        for (uint32_t sector = 0; sector < batch; sector++)
        {
            if (!ata_wait_data(device))
            {
                serial_log_begin(SERIAL_LOG_WARN);
                serial_write("ATA disk did not provide sector data, status ");
                serial_write_hex(inb(device->io_base + ATA_REG_STATUS));
                serial_write(" error ");
                serial_write_hex(inb(device->io_base + ATA_REG_ERROR));
                serial_log_end();
                success = false;
                break;
            }

            uint8_t *sector_buffer = bytes +
                (size_t)(transferred + sector) * BLOCK_SECTOR_SIZE;
            if (write)
            {
                for (uint32_t word = 0;
                     word < BLOCK_SECTOR_SIZE / 2;
                     word++)
                    outw(
                        device->io_base + ATA_REG_DATA,
                        (uint16_t)sector_buffer[word * 2] |
                            ((uint16_t)sector_buffer[word * 2 + 1] << 8));
            }
            else
            {
                for (uint32_t word = 0;
                     word < BLOCK_SECTOR_SIZE / 2;
                     word++)
                {
                    uint16_t value = inw(device->io_base + ATA_REG_DATA);
                    sector_buffer[word * 2] = (uint8_t)value;
                    sector_buffer[word * 2 + 1] =
                        (uint8_t)(value >> 8);
                }
            }
        }

        if (success && !ata_wait_not_busy(device))
            success = false;
        transferred += batch;
    }

    channel_busy[channel] = false;
    if (interrupt_flags & (1ULL << 9))
        __asm__ volatile ("sti" ::: "memory");
    return success;
}

static bool ata_flush(void *context)
{
    ata_device_t *device = context;
    if (!device || !device->online)
        return false;
    uint32_t channel = device->channel_index;
    uint64_t interrupt_flags;
    __asm__ volatile (
        "pushfq\n\t"
        "popq %0\n\t"
        "cli"
        : "=r"(interrupt_flags)
        :
        : "memory"
    );
    if (channel_busy[channel])
    {
        if (interrupt_flags & (1ULL << 9))
            __asm__ volatile ("sti" ::: "memory");
        return false;
    }
    channel_busy[channel] = true;
    outb(device->io_base + ATA_REG_DRIVE,
        (uint8_t)(0xE0 | (device->slave ? 0x10 : 0)));
    ata_delay(device);
    if (!ata_wait_not_busy(device))
    {
        channel_busy[channel] = false;
        if (interrupt_flags & (1ULL << 9))
            __asm__ volatile ("sti" ::: "memory");
        return false;
    }
    outb(device->io_base + ATA_REG_COMMAND, ATA_CMD_CACHE_FLUSH);
    bool success = ata_wait_not_busy(device);
    channel_busy[channel] = false;
    if (interrupt_flags & (1ULL << 9))
        __asm__ volatile ("sti" ::: "memory");
    return success;
}

static bool ata_read(void *context, uint64_t lba, uint32_t count, void *buffer)
{
    return ata_transfer(context, lba, count, buffer, false);
}

static bool ata_write(
    void *context,
    uint64_t lba,
    uint32_t count,
    const void *buffer
)
{
    return ata_transfer(context, lba, count, (void *)buffer, true);
}

uint32_t ata_pio_init(void)
{
    ata_channel_config_t channels[2] = {
        { .io_base = 0x1F0, .control_base = 0x3F6, .configured = true },
        { .io_base = 0x170, .control_base = 0x376, .configured = true }
    };
    bool native_channels[2] = { false, false };
    uint32_t ide_controller_count = pci_is_initialized()
        ? pci_class_device_count(0x01, 0x01)
        : 0;

    for (uint32_t i = 0; i < ide_controller_count; i++)
    {
        const pci_device_t *controller =
            pci_class_device_get(0x01, 0x01, i);
        if (!controller)
            continue;

        const bool primary_native =
            (controller->programming_interface & 0x01U) != 0;
        const bool secondary_native =
            (controller->programming_interface & 0x04U) != 0;
        if (primary_native && !native_channels[0])
        {
            native_channels[0] = true;
            channels[0].configured = false;
        }
        if (secondary_native && !native_channels[1])
        {
            native_channels[1] = true;
            channels[1].configured = false;
        }

        if (!pci_enable_io(controller))
        {
            serial_log(
                SERIAL_LOG_WARN,
                "Could not enable I/O decoding for PCI IDE controller");
            continue;
        }

        for (uint32_t channel = 0; channel < 2; channel++)
        {
            const bool channel_native = channel == 0
                ? primary_native
                : secondary_native;
            if (!channel_native || channels[channel].configured)
                continue;

            const uint8_t command_bar = channel == 0 ? 0 : 2;
            const uint8_t control_bar = channel == 0 ? 1 : 3;
            pci_bar_info_t command;
            pci_bar_info_t control;
            if (!pci_get_bar_info(controller, command_bar, &command) ||
                !pci_get_bar_info(controller, control_bar, &control) ||
                !command.is_io || !control.is_io ||
                command.size < 8 || control.size < 3 ||
                command.base > UINT16_MAX - 7U ||
                control.base > UINT16_MAX - 2U)
            {
                serial_log(
                    SERIAL_LOG_WARN,
                    "PCI IDE native channel has invalid I/O BARs");
                continue;
            }

            channels[channel].io_base = (uint16_t)command.base;
            channels[channel].control_base =
                (uint16_t)(control.base + 2U);
            channels[channel].configured = true;

            serial_log_begin(SERIAL_LOG_INFO);
            serial_write("PCI IDE native channel ");
            serial_write_dec(channel);
            serial_write(" configured at I/O ");
            serial_write_hex(channels[channel].io_base);
            serial_write(" control ");
            serial_write_hex(channels[channel].control_base);
            serial_log_end();
        }
    }

    for (uint32_t channel = 0; channel < 2; channel++)
    {
        if (native_channels[channel] && !channels[channel].configured)
        {
            serial_log_begin(SERIAL_LOG_WARN);
            serial_write("PCI IDE native channel ");
            serial_write_dec(channel);
            serial_write(" could not be configured");
            serial_log_end();
        }
    }

    uint32_t registered = 0;

    for (uint32_t channel = 0; channel < 2; channel++)
    {
        if (!channels[channel].configured)
            continue;
        for (uint32_t unit = 0; unit < 2; unit++)
        {
            uint32_t index = channel * 2 + unit;
            ata_device_t *device = &devices[index];
            device->io_base = channels[channel].io_base;
            device->control_base = channels[channel].control_base;
            device->channel_index = (uint8_t)channel;
            device->slave = unit != 0;
            if (!ata_probe(device))
                continue;

            block_device_t block = {
                .name = { 'h', 'd', (char)('0' + index), '\0' },
                .sector_count = device->sector_count,
                .sector_size = BLOCK_SECTOR_SIZE,
                .writable = true,
                .context = device,
                .read = ata_read,
                .write = ata_write,
                .flush = ata_flush
            };
            if (block_register(&block))
            {
                registered++;
                serial_log_begin(SERIAL_LOG_INFO);
                serial_write("ATA PIO disk ");
                serial_write(block.name);
                serial_write(" ready (");
                serial_write_dec(device->sector_count);
                serial_write(" sectors)");
                serial_log_end();
            }
        }
    }

    if (registered)
        serial_log(SERIAL_LOG_INFO, "Initialized IDE ATA PIO block devices");
    else
        serial_log(SERIAL_LOG_INFO, "No IDE ATA PIO disks detected");
    return registered;
}
