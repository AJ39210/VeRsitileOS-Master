#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ahci.h"
#include "block.h"
#include "paging.h"
#include "pci.h"
#include "pmm.h"
#include "serial.h"
#include "timer.h"

#define AHCI_PCI_CLASS 0x01
#define AHCI_PCI_SUBCLASS 0x06
#define AHCI_PCI_INTERFACE 0x01

#define AHCI_MAX_PORTS 32U
#define AHCI_PORT_BASE 0x100U
#define AHCI_PORT_STRIDE 0x80U
#define AHCI_MMIO_BASE_SIZE AHCI_PORT_BASE
#define AHCI_MMIO_MAX_SIZE (AHCI_PORT_BASE + AHCI_MAX_PORTS * AHCI_PORT_STRIDE)
#define AHCI_PAGE_SIZE 4096U
#define AHCI_MAX_SECTORS_PER_COMMAND 8U
#define AHCI_POLL_LIMIT 10000000U
#define AHCI_RESET_PULSE_ITERATIONS 1000000U
#define AHCI_TIMEOUT_MS 5000U
#define AHCI_LBA28_LIMIT 0x10000000ULL
#define AHCI_LBA48_LIMIT 0x1000000000000ULL

#define AHCI_CAP_S64A (1U << 31)
#define AHCI_CAP_NP_MASK 0x1FU
#define AHCI_CAP2_BOH (1U << 0)
#define AHCI_GHC_AE (1U << 31)
#define AHCI_GHC_IE (1U << 1)
#define AHCI_BOHC_BOS (1U << 0)
#define AHCI_BOHC_OOS (1U << 1)
#define AHCI_BOHC_BB (1U << 4)

#define AHCI_PORT_CMD_ST (1U << 0)
#define AHCI_PORT_CMD_FRE (1U << 4)
#define AHCI_PORT_CMD_FR (1U << 14)
#define AHCI_PORT_CMD_CR (1U << 15)
#define AHCI_PORT_IS_TFES (1U << 30)
#define AHCI_PORT_TFD_ERR (1U << 0)
#define AHCI_PORT_TFD_DRQ (1U << 3)
#define AHCI_PORT_TFD_BSY (1U << 7)

#define AHCI_SIG_ATA 0x00000101U
#define AHCI_FIS_REG_H2D 0x27
#define AHCI_FIS_COMMAND 0x80
#define AHCI_CMD_IDENTIFY 0xEC
#define AHCI_CMD_READ_DMA_EXT 0x25
#define AHCI_CMD_WRITE_DMA_EXT 0x35
#define AHCI_CMD_READ_DMA 0xC8
#define AHCI_CMD_WRITE_DMA 0xCA
#define AHCI_CMD_FLUSH_CACHE 0xE7
#define AHCI_CMD_FLUSH_CACHE_EXT 0xEA

#define AHCI_REG_CAP 0x00U
#define AHCI_REG_GHC 0x04U
#define AHCI_REG_PI 0x0CU
#define AHCI_REG_CAP2 0x24U
#define AHCI_REG_BOHC 0x28U

#define AHCI_PX_IS 0x10U
#define AHCI_PX_IE 0x14U
#define AHCI_PX_CMD 0x18U
#define AHCI_PX_TFD 0x20U
#define AHCI_PX_SIG 0x24U
#define AHCI_PX_SSTS 0x28U
#define AHCI_PX_SCTL 0x2CU
#define AHCI_PX_SERR 0x30U
#define AHCI_PX_CI 0x38U
#define AHCI_PX_CLB 0x00U
#define AHCI_PX_CLBU 0x04U
#define AHCI_PX_FB 0x08U
#define AHCI_PX_FBU 0x0CU

typedef struct __attribute__((packed))
{
    uint16_t flags;
    uint16_t prdt_length;
    uint32_t transferred;
    uint32_t table_base;
    uint32_t table_base_upper;
    uint32_t reserved[4];
} ahci_command_header_t;

typedef struct __attribute__((packed))
{
    uint64_t data_base;
    uint32_t reserved;
    uint32_t byte_count_and_interrupt;
} ahci_prdt_entry_t;

typedef struct __attribute__((packed))
{
    uint8_t fis[64];
    uint8_t atapi_command[16];
    uint8_t reserved[48];
    ahci_prdt_entry_t prdt[1];
} ahci_command_table_t;

_Static_assert(sizeof(ahci_command_header_t) == 32,
               "AHCI command headers must be 32 bytes");
_Static_assert(sizeof(ahci_prdt_entry_t) == 16,
               "AHCI PRDT entries must be 16 bytes");
_Static_assert(sizeof(ahci_command_table_t) == 144,
               "AHCI command table layout is invalid");

typedef struct
{
    volatile uint8_t *registers;
    uint8_t *command_list;
    uint8_t *received_fis;
    uint8_t *command_table;
    uint8_t *dma_buffer;
    uint64_t command_list_physical;
    uint64_t received_fis_physical;
    uint64_t command_table_physical;
    uint64_t dma_buffer_physical;
    uint64_t sector_count;
    bool dma_64bit;
    bool lba48;
    bool flush_supported;
    bool flush_ext;
    bool write_cache_enabled;
    bool writable;
    bool online;
    bool busy;
} ahci_disk_t;

static ahci_disk_t disks[BLOCK_DEVICE_LIMIT];
static uint32_t disk_count;

static uint32_t mmio_read32(const volatile uint8_t *base, uint32_t offset)
{
    return *(const volatile uint32_t *)(base + offset);
}

static void mmio_write32(
    volatile uint8_t *base,
    uint32_t offset,
    uint32_t value
)
{
    *(volatile uint32_t *)(base + offset) = value;
}

static void memory_zero(void *memory, size_t size)
{
    uint8_t *bytes = memory;
    for (size_t i = 0; i < size; i++)
        bytes[i] = 0;
}

static void memory_copy(void *destination, const void *source, size_t size)
{
    uint8_t *out = destination;
    const uint8_t *in = source;
    for (size_t i = 0; i < size; i++)
        out[i] = in[i];
}

static bool wait_register_clear(
    volatile uint8_t *registers,
    uint32_t offset,
    uint32_t mask,
    uint32_t timeout_ms
)
{
    const uint64_t start = timer_get_milliseconds();
    for (uint32_t i = 0; i < AHCI_POLL_LIMIT; i++)
    {
        if (!(mmio_read32(registers, offset) & mask))
            return true;
        if ((i & 0xFFFU) == 0 &&
            timer_get_milliseconds() - start >= timeout_ms)
            return false;
        __asm__ volatile ("pause");
    }
    return false;
}

static bool wait_for_link(volatile uint8_t *port)
{
    const uint64_t start = timer_get_milliseconds();
    for (uint32_t i = 0; i < AHCI_POLL_LIMIT; i++)
    {
        uint32_t status = mmio_read32(port, AHCI_PX_SSTS);
        if ((status & 0x0FU) == 3U && ((status >> 8) & 0x0FU) != 0)
            return true;
        if ((i & 0xFFFU) == 0 &&
            timer_get_milliseconds() - start >= AHCI_TIMEOUT_MS)
            return false;
        __asm__ volatile ("pause");
    }
    return false;
}

static bool reset_port_link(volatile uint8_t *port)
{
    uint32_t control = mmio_read32(port, AHCI_PX_SCTL);
    mmio_write32(port, AHCI_PX_SCTL, (control & ~0x0FU) | 1U);
    __asm__ volatile ("mfence" ::: "memory");
    for (uint32_t i = 0; i < AHCI_RESET_PULSE_ITERATIONS; i++)
        __asm__ volatile ("pause");

    control = mmio_read32(port, AHCI_PX_SCTL);
    mmio_write32(port, AHCI_PX_SCTL, control & ~0x0FU);
    __asm__ volatile ("mfence" ::: "memory");
    return wait_for_link(port);
}

static void log_port_state(
    const char *message,
    uint32_t port_index,
    uint32_t sata_status,
    uint32_t signature
)
{
    serial_log_begin(SERIAL_LOG_WARN);
    serial_write(message);
    serial_write_dec(port_index);
    serial_write(" (SSTS=");
    serial_write_hex(sata_status);
    serial_write(", SIG=");
    serial_write_hex(signature);
    serial_write(")");
    serial_log_end();
}

static void log_storage_controller(const pci_device_t *device)
{
    char bdf[PCI_BDF_NAME_LENGTH];
    serial_log_begin(SERIAL_LOG_INFO);
    serial_write("PCI storage controller ");
    if (pci_format_bdf(device, bdf, sizeof(bdf)))
        serial_write(bdf);
    serial_write(" id=");
    serial_write_hex(device->vendor_id);
    serial_write(":");
    serial_write_hex(device->device_id);
    serial_write(" name=");
    serial_write(pci_device_name(device));
    serial_write(" class=");
    uint32_t class_code =
        ((uint32_t)device->class_code << 16) |
        ((uint32_t)device->subclass << 8) |
        device->programming_interface;
    serial_write_hex(class_code);
    serial_log_end();
}

static bool allocate_dma_page(
    ahci_disk_t *disk,
    uint64_t *physical,
    uint8_t **virtual_address
)
{
    uint64_t address = pmm_alloc_contiguous_pages(1);
    if (!address)
        return false;
    if (!disk->dma_64bit &&
        address > UINT32_MAX - (AHCI_PAGE_SIZE - 1U))
    {
        (void)pmm_free_page(address);
        return false;
    }

    uint8_t *memory = paging_phys_to_virt(address);
    if (!memory)
    {
        (void)pmm_free_page(address);
        return false;
    }
    memory_zero(memory, AHCI_PAGE_SIZE);
    *physical = address;
    *virtual_address = memory;
    return true;
}

static void free_dma_page(uint64_t *physical, uint8_t **virtual_address)
{
    if (*physical)
        (void)pmm_free_page(*physical);
    *physical = 0;
    *virtual_address = NULL;
}

static bool stop_port(volatile uint8_t *port)
{
    uint32_t command = mmio_read32(port, AHCI_PX_CMD);
    command &= ~AHCI_PORT_CMD_ST;
    mmio_write32(port, AHCI_PX_CMD, command);
    if (!wait_register_clear(
            port,
            AHCI_PX_CMD,
            AHCI_PORT_CMD_CR,
            AHCI_TIMEOUT_MS))
        return false;

    command = mmio_read32(port, AHCI_PX_CMD);
    command &= ~AHCI_PORT_CMD_FRE;
    mmio_write32(port, AHCI_PX_CMD, command);
    return wait_register_clear(
        port,
        AHCI_PX_CMD,
        AHCI_PORT_CMD_FR,
        AHCI_TIMEOUT_MS);
}

static bool port_command(
    ahci_disk_t *disk,
    const uint8_t *fis,
    uint32_t transfer_bytes,
    bool write
)
{
    volatile uint8_t *port = disk->registers;
    const uint64_t ready_start = timer_get_milliseconds();
    bool ready = false;
    for (uint32_t i = 0; i < AHCI_POLL_LIMIT; i++)
    {
        if (!(mmio_read32(port, AHCI_PX_CI) & 1U) &&
            !(mmio_read32(port, AHCI_PX_TFD) &
              (AHCI_PORT_TFD_BSY | AHCI_PORT_TFD_DRQ)))
        {
            ready = true;
            break;
        }
        if ((i & 0xFFFU) == 0 &&
            timer_get_milliseconds() - ready_start >= AHCI_TIMEOUT_MS)
            return false;
        __asm__ volatile ("pause");
    }
    if (!ready)
        return false;

    mmio_write32(port, AHCI_PX_IS, UINT32_MAX);
    mmio_write32(port, AHCI_PX_SERR, UINT32_MAX);
    ahci_command_table_t *table =
        (ahci_command_table_t *)disk->command_table;
    memory_zero(table, AHCI_PAGE_SIZE);
    memory_copy(table->fis, fis, 20);

    ahci_command_header_t *headers =
        (ahci_command_header_t *)disk->command_list;
    ahci_command_header_t *header = &headers[0];
    header->flags = (uint16_t)(5U | (write ? 1U << 6 : 0));
    header->prdt_length = transfer_bytes ? 1U : 0U;
    header->transferred = 0;
    header->table_base = (uint32_t)disk->command_table_physical;
    header->table_base_upper =
        (uint32_t)(disk->command_table_physical >> 32);
    if (transfer_bytes)
    {
        table->prdt[0].data_base = disk->dma_buffer_physical;
        table->prdt[0].byte_count_and_interrupt =
            (transfer_bytes - 1U) | (1U << 31);
    }

    __asm__ volatile ("mfence" ::: "memory");
    mmio_write32(port, AHCI_PX_CI, 1U);

    const uint64_t start = timer_get_milliseconds();
    for (uint32_t i = 0; i < AHCI_POLL_LIMIT; i++)
    {
        uint32_t interrupt_status = mmio_read32(port, AHCI_PX_IS);
        if (interrupt_status & AHCI_PORT_IS_TFES)
            return false;
        if (!(mmio_read32(port, AHCI_PX_CI) & 1U))
        {
            __asm__ volatile ("mfence" ::: "memory");
            uint32_t task_status = mmio_read32(port, AHCI_PX_TFD);
            return !(task_status & AHCI_PORT_TFD_ERR);
        }
        if ((i & 0xFFFU) == 0 &&
            timer_get_milliseconds() - start >= AHCI_TIMEOUT_MS)
            return false;
        __asm__ volatile ("pause");
    }
    return false;
}

static bool identify_disk(ahci_disk_t *disk)
{
    uint8_t fis[20] = {0};
    fis[0] = AHCI_FIS_REG_H2D;
    fis[1] = AHCI_FIS_COMMAND;
    fis[2] = AHCI_CMD_IDENTIFY;
    if (!port_command(disk, fis, BLOCK_SECTOR_SIZE, false))
        return false;

    const uint16_t *identify = (const uint16_t *)disk->dma_buffer;
    if (!(identify[49] & (1U << 9)))
        return false;

    uint16_t sector_info = identify[106];
    if ((sector_info & 0xC000U) == 0x4000U &&
        (sector_info & (1U << 12)))
    {
        uint32_t logical_sector_words =
            (uint32_t)identify[117] |
            ((uint32_t)identify[118] << 16);
        if (logical_sector_words != BLOCK_SECTOR_SIZE / 2U)
            return false;
    }

    disk->lba48 = (identify[83] & 0xC000U) == 0x4000U &&
        (identify[83] & (1U << 10));
    if (disk->lba48)
    {
        disk->sector_count =
            (uint64_t)identify[100] |
            ((uint64_t)identify[101] << 16) |
            ((uint64_t)identify[102] << 32) |
            ((uint64_t)identify[103] << 48);
        if (disk->sector_count > AHCI_LBA48_LIMIT)
            disk->sector_count = AHCI_LBA48_LIMIT;
    }
    else
    {
        disk->sector_count =
            (uint32_t)identify[60] |
            ((uint32_t)identify[61] << 16);
        if (disk->sector_count > AHCI_LBA28_LIMIT)
            disk->sector_count = AHCI_LBA28_LIMIT;
    }

    if (!disk->sector_count)
        return false;

    disk->flush_ext = (identify[83] & (1U << 12)) != 0;
    disk->flush_supported =
        (identify[82] & (1U << 12)) != 0 ||
        (disk->lba48 && disk->flush_ext);
    disk->write_cache_enabled =
        (identify[82] & (1U << 5)) != 0 &&
        (identify[85] & (1U << 5)) != 0;
    disk->writable =
        !disk->write_cache_enabled || disk->flush_supported;
    disk->online = true;
    return true;
}

static bool initialize_port(
    uint32_t port_index,
    volatile uint8_t *port_registers,
    bool dma_64bit,
    ahci_disk_t *disk
)
{
    *disk = (ahci_disk_t){0};
    disk->registers = port_registers;
    disk->dma_64bit = dma_64bit;
    if (!stop_port(port_registers))
    {
        serial_log(
            SERIAL_LOG_WARN,
            "Could not stop an AHCI port command engine");
        return false;
    }

    mmio_write32(port_registers, AHCI_PX_IE, 0);
    mmio_write32(port_registers, AHCI_PX_IS, UINT32_MAX);
    mmio_write32(port_registers, AHCI_PX_SERR, UINT32_MAX);

    uint32_t sata_status = mmio_read32(port_registers, AHCI_PX_SSTS);
    uint32_t signature = mmio_read32(port_registers, AHCI_PX_SIG);
    uint32_t detection = sata_status & 0x0FU;
    if (!detection)
        return false;

    if (detection != 3U ||
        ((sata_status >> 8) & 0x0FU) == 0 ||
        signature == 0 || signature == UINT32_MAX)
    {
        if (!reset_port_link(port_registers))
        {
            sata_status = mmio_read32(port_registers, AHCI_PX_SSTS);
            signature = mmio_read32(port_registers, AHCI_PX_SIG);
            log_port_state(
                "AHCI port link failed to become active: ",
                port_index,
                sata_status,
                signature);
            return false;
        }
        sata_status = mmio_read32(port_registers, AHCI_PX_SSTS);
        signature = mmio_read32(port_registers, AHCI_PX_SIG);
    }

    if ((sata_status & 0x0FU) != 3U ||
        ((sata_status >> 8) & 0x0FU) == 0)
    {
        log_port_state(
            "AHCI port has no active SATA link: ",
            port_index,
            sata_status,
            signature);
        return false;
    }
    if (signature != AHCI_SIG_ATA)
    {
        log_port_state(
            "AHCI port has an unsupported device signature: ",
            port_index,
            sata_status,
            signature);
        return false;
    }

    if (!allocate_dma_page(
            disk,
            &disk->command_list_physical,
            &disk->command_list) ||
        !allocate_dma_page(
            disk,
            &disk->received_fis_physical,
            &disk->received_fis) ||
        !allocate_dma_page(
            disk,
            &disk->command_table_physical,
            &disk->command_table) ||
        !allocate_dma_page(
            disk,
            &disk->dma_buffer_physical,
            &disk->dma_buffer))
    {
        serial_log(
            SERIAL_LOG_WARN,
            "Could not allocate AHCI port DMA memory");
        free_dma_page(
            &disk->command_list_physical,
            &disk->command_list);
        free_dma_page(
            &disk->received_fis_physical,
            &disk->received_fis);
        free_dma_page(
            &disk->command_table_physical,
            &disk->command_table);
        free_dma_page(
            &disk->dma_buffer_physical,
            &disk->dma_buffer);
        return false;
    }

    mmio_write32(
        port_registers,
        AHCI_PX_CLB,
        (uint32_t)disk->command_list_physical);
    mmio_write32(
        port_registers,
        AHCI_PX_CLBU,
        (uint32_t)(disk->command_list_physical >> 32));
    mmio_write32(
        port_registers,
        AHCI_PX_FB,
        (uint32_t)disk->received_fis_physical);
    mmio_write32(
        port_registers,
        AHCI_PX_FBU,
        (uint32_t)(disk->received_fis_physical >> 32));
    __asm__ volatile ("mfence" ::: "memory");

    uint32_t command = mmio_read32(port_registers, AHCI_PX_CMD);
    command |= AHCI_PORT_CMD_FRE;
    mmio_write32(port_registers, AHCI_PX_CMD, command);
    command |= AHCI_PORT_CMD_ST;
    mmio_write32(port_registers, AHCI_PX_CMD, command);

    if (!identify_disk(disk))
    {
        serial_log(
            SERIAL_LOG_WARN,
            "AHCI SATA disk IDENTIFY or geometry validation failed");
        disk->online = false;
        (void)stop_port(port_registers);
        free_dma_page(
            &disk->command_list_physical,
            &disk->command_list);
        free_dma_page(
            &disk->received_fis_physical,
            &disk->received_fis);
        free_dma_page(
            &disk->command_table_physical,
            &disk->command_table);
        free_dma_page(
            &disk->dma_buffer_physical,
            &disk->dma_buffer);
        return false;
    }
    return true;
}

static bool disk_lock(ahci_disk_t *disk, uint64_t *interrupt_flags)
{
    __asm__ volatile (
        "pushfq\n\t"
        "popq %0\n\t"
        "cli"
        : "=r"(*interrupt_flags)
        :
        : "memory"
    );
    if (!disk->online || disk->busy)
    {
        if (*interrupt_flags & (1ULL << 9))
            __asm__ volatile ("sti" ::: "memory");
        return false;
    }
    disk->busy = true;
    if (*interrupt_flags & (1ULL << 9))
        __asm__ volatile ("sti" ::: "memory");
    return true;
}

static void disk_unlock(ahci_disk_t *disk, uint64_t interrupt_flags)
{
    __asm__ volatile ("cli" ::: "memory");
    disk->busy = false;
    if (interrupt_flags & (1ULL << 9))
        __asm__ volatile ("sti" ::: "memory");
}

static bool transfer(
    ahci_disk_t *disk,
    uint64_t lba,
    uint32_t count,
    void *read_buffer,
    const void *write_buffer,
    bool write
)
{
    if (!disk || (write ? !write_buffer : !read_buffer) ||
        !count || !disk->online ||
        (write && !disk->writable) ||
        lba >= disk->sector_count ||
        count > disk->sector_count - lba ||
        (!disk->lba48 &&
         (lba >= AHCI_LBA28_LIMIT ||
          count > AHCI_LBA28_LIMIT - lba)))
        return false;

    uint64_t interrupt_flags;
    if (!disk_lock(disk, &interrupt_flags))
        return false;

    uint8_t *destination = read_buffer;
    const uint8_t *source = write_buffer;
    uint32_t completed = 0;
    bool success = true;
    while (completed < count)
    {
        uint32_t batch = count - completed;
        if (batch > AHCI_MAX_SECTORS_PER_COMMAND)
            batch = AHCI_MAX_SECTORS_PER_COMMAND;
        uint64_t current_lba = lba + completed;
        uint32_t transfer_bytes = batch * BLOCK_SECTOR_SIZE;
        if (write)
            memory_copy(
                disk->dma_buffer,
                source + (size_t)completed * BLOCK_SECTOR_SIZE,
                transfer_bytes);

        uint8_t fis[20] = {0};
        fis[0] = AHCI_FIS_REG_H2D;
        fis[1] = AHCI_FIS_COMMAND;
        if (disk->lba48)
        {
            fis[2] = write ? AHCI_CMD_WRITE_DMA_EXT : AHCI_CMD_READ_DMA_EXT;
            fis[4] = (uint8_t)current_lba;
            fis[5] = (uint8_t)(current_lba >> 8);
            fis[6] = (uint8_t)(current_lba >> 16);
            fis[7] = 1U << 6;
            fis[8] = (uint8_t)(current_lba >> 24);
            fis[9] = (uint8_t)(current_lba >> 32);
            fis[10] = (uint8_t)(current_lba >> 40);
            fis[12] = (uint8_t)batch;
            fis[13] = (uint8_t)(batch >> 8);
        }
        else
        {
            fis[2] = write ? AHCI_CMD_WRITE_DMA : AHCI_CMD_READ_DMA;
            fis[4] = (uint8_t)current_lba;
            fis[5] = (uint8_t)(current_lba >> 8);
            fis[6] = (uint8_t)(current_lba >> 16);
            fis[7] = (uint8_t)(
                (1U << 6) | ((current_lba >> 24) & 0x0FU));
            fis[12] = (uint8_t)batch;
        }

        if (!port_command(disk, fis, transfer_bytes, write))
        {
            serial_log_begin(SERIAL_LOG_WARN);
            serial_write("AHCI SATA ");
            serial_write(write ? "write" : "read");
            serial_write(" command failed");
            serial_log_end();
            success = false;
            break;
        }
        if (!write)
            memory_copy(
                destination + (size_t)completed * BLOCK_SECTOR_SIZE,
                disk->dma_buffer,
                transfer_bytes);
        completed += batch;
    }

    disk_unlock(disk, interrupt_flags);
    return success;
}

static bool disk_read(
    void *context,
    uint64_t lba,
    uint32_t count,
    void *buffer
)
{
    return transfer(context, lba, count, buffer, NULL, false);
}

static bool disk_write(
    void *context,
    uint64_t lba,
    uint32_t count,
    const void *buffer
)
{
    return transfer(context, lba, count, NULL, buffer, true);
}

static bool disk_flush(void *context)
{
    ahci_disk_t *disk = context;
    if (!disk || !disk->online)
        return false;
    if (!disk->write_cache_enabled)
        return true;

    uint64_t interrupt_flags;
    if (!disk_lock(disk, &interrupt_flags))
        return false;

    uint8_t fis[20] = {0};
    fis[0] = AHCI_FIS_REG_H2D;
    fis[1] = AHCI_FIS_COMMAND;
    fis[2] = disk->lba48 && disk->flush_ext
        ? AHCI_CMD_FLUSH_CACHE_EXT
        : AHCI_CMD_FLUSH_CACHE;
    bool success = port_command(disk, fis, 0, false);
    disk_unlock(disk, interrupt_flags);
    if (!success)
        serial_log(SERIAL_LOG_WARN, "AHCI SATA cache flush failed");
    return success;
}

static void release_disk(ahci_disk_t *disk)
{
    if (disk->registers)
        (void)stop_port(disk->registers);
    free_dma_page(&disk->command_list_physical, &disk->command_list);
    free_dma_page(&disk->received_fis_physical, &disk->received_fis);
    free_dma_page(
        &disk->command_table_physical,
        &disk->command_table);
    free_dma_page(&disk->dma_buffer_physical, &disk->dma_buffer);
}

static bool handoff_from_bios(volatile uint8_t *registers)
{
    uint32_t capabilities2 = mmio_read32(registers, AHCI_REG_CAP2);
    if (!(capabilities2 & AHCI_CAP2_BOH))
        return true;

    uint32_t ownership = mmio_read32(registers, AHCI_REG_BOHC);
    mmio_write32(
        registers,
        AHCI_REG_BOHC,
        ownership | AHCI_BOHC_OOS);

    const uint64_t start = timer_get_milliseconds();
    for (uint32_t i = 0; i < AHCI_POLL_LIMIT; i++)
    {
        ownership = mmio_read32(registers, AHCI_REG_BOHC);
        if (!(ownership & (AHCI_BOHC_BOS | AHCI_BOHC_BB)))
            return true;
        if ((i & 0xFFFU) == 0 &&
            timer_get_milliseconds() - start >= AHCI_TIMEOUT_MS)
            return false;
        __asm__ volatile ("pause");
    }
    return false;
}

static bool register_disk(ahci_disk_t *disk)
{
    block_device_t block = {0};
    block.name[0] = 's';
    block.name[1] = 'd';
    block.name[2] = (char)('0' + disk_count);
    block.sector_count = disk->sector_count;
    block.sector_size = BLOCK_SECTOR_SIZE;
    block.writable = disk->writable;
    block.context = disk;
    block.read = disk_read;
    block.write = disk_write;
    block.flush = disk_flush;
    if (!block_register(&block))
        return false;

    if (!disk->writable)
        serial_log(
            SERIAL_LOG_WARN,
            "AHCI disk has a write cache without a flush command; registered read-only");
    serial_log_begin(SERIAL_LOG_INFO);
    serial_write("AHCI SATA disk ");
    serial_write(block.name);
    serial_write(" ready (");
    serial_write_dec(disk->sector_count);
    serial_write(" sectors)");
    serial_log_end();
    return true;
}

uint32_t ahci_init(void)
{
    if (!pci_is_initialized())
        return 0;
    if (block_device_count() >= BLOCK_DEVICE_LIMIT)
    {
        serial_log(
            SERIAL_LOG_WARN,
            "Block device registry is full; SATA disks cannot be registered");
        return 0;
    }

    uint32_t storage_device_count =
        pci_class_device_count(AHCI_PCI_CLASS, 0xFF);
    for (uint32_t i = 0; i < storage_device_count; i++)
    {
        const pci_device_t *storage_device = pci_class_device_get(
            AHCI_PCI_CLASS,
            0xFF,
            i);
        if (storage_device)
            log_storage_controller(storage_device);
    }

    uint32_t added = 0;
    bool found_ahci_controller = false;
    uint32_t controller_count =
        pci_class_device_count(AHCI_PCI_CLASS, AHCI_PCI_SUBCLASS);
    if (!controller_count)
    {
        if (pci_class_device_count(AHCI_PCI_CLASS, 0x04))
            serial_log(
                SERIAL_LOG_WARN,
                "SATA controller is in RAID mode; configure firmware for AHCI mode");
        else
            serial_log(
                SERIAL_LOG_WARN,
                "No AHCI SATA controller found; check the firmware storage mode");
        return 0;
    }

    for (uint32_t controller_index = 0;
         controller_index < controller_count &&
             block_device_count() < BLOCK_DEVICE_LIMIT;
         controller_index++)
    {
        const pci_device_t *device = pci_class_device_get(
            AHCI_PCI_CLASS,
            AHCI_PCI_SUBCLASS,
            controller_index);
        if (!device)
            continue;
        if (device->programming_interface != AHCI_PCI_INTERFACE)
        {
            serial_log_begin(SERIAL_LOG_WARN);
            serial_write("SATA controller uses unsupported PCI interface 0x");
            serial_write_hex(device->programming_interface);
            serial_log_end();
            continue;
        }
        found_ahci_controller = true;

        pci_bar_info_t bar;
        if (!pci_get_bar_info(device, 5, &bar) || bar.is_io ||
            bar.size < AHCI_MMIO_BASE_SIZE)
        {
            serial_log(
                SERIAL_LOG_WARN,
                "AHCI controller has no valid ABAR memory region");
            continue;
        }
        if (!pci_enable_device(device, true, true))
        {
            serial_log(
                SERIAL_LOG_WARN,
                "Could not enable AHCI PCI memory and bus mastering");
            continue;
        }

        uint64_t mmio_size = bar.size;
        if (mmio_size > AHCI_MMIO_MAX_SIZE)
            mmio_size = AHCI_MMIO_MAX_SIZE;
        volatile uint8_t *registers = ioremap(bar.base, mmio_size);
        if (!registers)
        {
            serial_log(SERIAL_LOG_WARN, "Could not map AHCI ABAR");
            continue;
        }
        if (!handoff_from_bios(registers))
        {
            serial_log(
                SERIAL_LOG_WARN,
                "AHCI BIOS ownership handoff timed out");
            continue;
        }

        uint32_t capabilities = mmio_read32(registers, AHCI_REG_CAP);
        bool dma_64bit = (capabilities & AHCI_CAP_S64A) != 0;
        uint32_t port_count =
            (capabilities & AHCI_CAP_NP_MASK) + 1U;
        if (port_count > AHCI_MAX_PORTS)
            port_count = AHCI_MAX_PORTS;
        uint64_t required_size =
            AHCI_PORT_BASE + (uint64_t)port_count * AHCI_PORT_STRIDE;
        if (bar.size < required_size)
        {
            serial_log(
                SERIAL_LOG_WARN,
                "AHCI BAR is smaller than the controller's advertised port range");
            continue;
        }

        uint32_t global_control = mmio_read32(registers, AHCI_REG_GHC);
        global_control = (global_control | AHCI_GHC_AE) & ~AHCI_GHC_IE;
        mmio_write32(registers, AHCI_REG_GHC, global_control);
        if (!(mmio_read32(registers, AHCI_REG_GHC) & AHCI_GHC_AE))
        {
            serial_log(
                SERIAL_LOG_WARN,
                "AHCI controller did not enter AHCI mode");
            continue;
        }

        uint32_t implemented_ports = mmio_read32(registers, AHCI_REG_PI);
        if (!implemented_ports)
        {
            serial_log(
                SERIAL_LOG_WARN,
                "AHCI controller reports no implemented ports; probing its advertised port range");
            implemented_ports = port_count == AHCI_MAX_PORTS
                ? UINT32_MAX
                : (1U << port_count) - 1U;
        }
        for (uint32_t port_index = 0;
             port_index < port_count &&
                 block_device_count() < BLOCK_DEVICE_LIMIT;
             port_index++)
        {
            if (!(implemented_ports & (1U << port_index)))
                continue;

            volatile uint8_t *port_registers =
                registers + AHCI_PORT_BASE +
                port_index * AHCI_PORT_STRIDE;
            if (disk_count >= BLOCK_DEVICE_LIMIT)
                break;

            ahci_disk_t *disk = &disks[disk_count];
            if (!initialize_port(
                    port_index,
                    port_registers,
                    dma_64bit,
                    disk))
                continue;
            if (!register_disk(disk))
            {
                serial_log(
                    SERIAL_LOG_WARN,
                    "AHCI SATA disk could not be registered with the block layer");
                release_disk(disk);
                memory_zero(disk, sizeof(*disk));
                break;
            }
            disk_count++;
            added++;
        }
    }
    if (!found_ahci_controller)
        serial_log(
            SERIAL_LOG_WARN,
            "No AHCI-mode SATA controller found; check the firmware storage mode");
    else if (!added && block_device_count() < BLOCK_DEVICE_LIMIT)
        serial_log(
            SERIAL_LOG_WARN,
            "No usable SATA ATA disk found on AHCI controller ports");
    return added;
}
