#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "acpi.h"

#define ACPI_RSDP_SIGNATURE 0x2052545020445352ULL
#define ACPI_MAX_TABLE_SIZE (1024 * 1024)
#define ACPI_FADT_DSDT_OFFSET 40
#define ACPI_FADT_SMI_COMMAND_OFFSET 48
#define ACPI_FADT_ACPI_ENABLE_OFFSET 52
#define ACPI_FADT_PM1A_CONTROL_OFFSET 64
#define ACPI_FADT_PM1B_CONTROL_OFFSET 68
#define ACPI_FADT_PM1_CONTROL_LENGTH_OFFSET 89
#define ACPI_FADT_RESET_REGISTER_OFFSET 116
#define ACPI_FADT_RESET_VALUE_OFFSET 128
#define ACPI_FADT_X_DSDT_OFFSET 140
#define ACPI_FADT_X_PM1A_CONTROL_OFFSET 172
#define ACPI_FADT_X_PM1B_CONTROL_OFFSET 184
#define ACPI_GAS_IO 1
#define ACPI_GAS_MEMORY 0
#define ACPI_SCI_ENABLE 0x0001
#define ACPI_SLEEP_TYPE_SHIFT 10
#define ACPI_SLEEP_TYPE_MASK (7U << ACPI_SLEEP_TYPE_SHIFT)
#define ACPI_SLEEP_ENABLE (1U << 13)

typedef struct __attribute__((packed))
{
    char signature[8];
    uint8_t checksum;
    char oem_id[6];
    uint8_t revision;
    uint32_t rsdt_address;

    uint32_t length;
    uint64_t xsdt_address;
    uint8_t extended_checksum;
    uint8_t reserved[3];
} rsdp_t;

typedef struct __attribute__((packed))
{
    char signature[4];
    uint32_t length;
    uint8_t revision;
    uint8_t checksum;
    char oem_id[6];
    char oem_table_id[8];
    uint32_t oem_revision;
    uint32_t creator_id;
    uint32_t creator_revision;
} sdt_header_t;

typedef struct __attribute__((packed))
{
    sdt_header_t header;
    uint32_t entries[];
} rsdt_t;

typedef struct __attribute__((packed))
{
    sdt_header_t header;
    uint64_t entries[];
} xsdt_t;

typedef struct __attribute__((packed))
{
    sdt_header_t header;
    uint32_t lapic_address;
    uint32_t flags;
} madt_t;

typedef struct __attribute__((packed))
{
    uint8_t address_space;
    uint8_t bit_width;
    uint8_t bit_offset;
    uint8_t access_size;
    uint64_t address;
} acpi_gas_t;

typedef struct __attribute__((packed))
{
    uint8_t type;
    uint8_t length;
} madt_entry_t;

typedef struct __attribute__((packed))
{
    madt_entry_t header;
    uint8_t processor_id;
    uint8_t apic_id;
    uint32_t flags;
} madt_lapic_entry_t;

typedef struct __attribute__((packed))
{
    madt_entry_t header;
    uint8_t id;
    uint8_t reserved;
    uint32_t address;
    uint32_t gsi_base;
} madt_ioapic_entry_t;

typedef struct __attribute__((packed))
{
    madt_entry_t header;
    uint8_t bus;
    uint8_t source;
    uint32_t gsi;
    uint16_t flags;
} madt_iso_entry_t;

typedef struct __attribute__((packed))
{
    madt_entry_t header;
    uint16_t reserved;
    uint64_t address;
} madt_lapic_override_t;

static uint64_t hhdm_offset;
static acpi_madt_info_t madt_info;
static struct
{
    uint16_t pm1a_control_port;
    uint16_t pm1b_control_port;
    uint16_t smi_command_port;
    uint8_t acpi_enable;
    uint8_t sleep_type_a;
    uint8_t sleep_type_b;
    acpi_gas_t reset_register;
    uint8_t reset_value;
    bool has_pm1a_control;
    bool has_pm1b_control;
    bool has_smi_command;
    bool has_s5;
    bool has_reset_register;
} power_info;

/*
 * Physical ACPI table addresses are converted to HHDM
 * virtual addresses.
 *
 * The RSDP itself is NOT passed through this function
 * when using Limine base revision 4 yk?
 */
static void *phys_to_virt(uint64_t physical)
{
    return (void *)(physical + hhdm_offset);
}

static uint8_t checksum(const void *data, uint32_t length)
{
    const uint8_t *bytes = data;
    uint8_t sum = 0;

    for (uint32_t i = 0; i < length; i++)
        sum = (uint8_t)(sum + bytes[i]);

    return sum;
}

static bool signature_is(const char *a, const char *b)
{
    for (uint32_t i = 0; i < 4; i++)
    {
        if (a[i] != b[i])
            return false;
    }

    return true;
}

static bool valid_sdt_header(const sdt_header_t *header)
{
    if (!header)
        return false;

    if (header->length < sizeof(sdt_header_t))
        return false;

    if (header->length > ACPI_MAX_TABLE_SIZE)
        return false;

    return true;
}

static uint16_t read_u16(const uint8_t *bytes)
{
    return (uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8);
}

static uint32_t read_u32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] |
        ((uint32_t)bytes[1] << 8) |
        ((uint32_t)bytes[2] << 16) |
        ((uint32_t)bytes[3] << 24);
}

static uint64_t read_u64(const uint8_t *bytes)
{
    return (uint64_t)read_u32(bytes) |
        ((uint64_t)read_u32(bytes + 4) << 32);
}

static bool aml_read_integer(
    const uint8_t *aml,
    uint32_t end,
    uint32_t *position,
    uint64_t *value
)
{
    if (*position >= end)
        return false;

    uint8_t opcode = aml[(*position)++];
    if (opcode == 0x00 || opcode == 0x01)
    {
        *value = opcode;
        return true;
    }

    uint32_t bytes;
    switch (opcode)
    {
        case 0x0A: bytes = 1; break;
        case 0x0B: bytes = 2; break;
        case 0x0C: bytes = 4; break;
        case 0x0E: bytes = 8; break;
        default: return false;
    }

    if (end - *position < bytes)
        return false;

    *value = bytes == 1 ? aml[*position] :
        bytes == 2 ? read_u16(aml + *position) :
        bytes == 4 ? read_u32(aml + *position) :
        read_u64(aml + *position);
    *position += bytes;
    return true;
}

static bool aml_package_bounds(
    const uint8_t *aml,
    uint32_t length,
    uint32_t package_length_position,
    uint32_t *body_position,
    uint32_t *end_position
)
{
    if (package_length_position >= length)
        return false;

    uint8_t lead = aml[package_length_position];
    uint32_t follow_bytes = lead >> 6;
    if (length - package_length_position < follow_bytes + 1)
        return false;

    uint32_t package_length;
    if (follow_bytes == 0)
        package_length = lead & 0x3F;
    else
    {
        package_length = lead & 0x0F;
        for (uint32_t i = 0; i < follow_bytes; i++)
            package_length |=
                (uint32_t)aml[package_length_position + i + 1]
                << (4 + 8 * i);
    }

    if (package_length < follow_bytes + 1 ||
        package_length > length - package_length_position)
        return false;

    *body_position = package_length_position + follow_bytes + 1;
    *end_position = package_length_position + package_length;
    return true;
}

static bool find_s5_sleep_types(
    const uint8_t *aml,
    uint32_t length,
    uint8_t *sleep_type_a,
    uint8_t *sleep_type_b
)
{
    for (uint32_t i = sizeof(sdt_header_t); i + 6 < length; i++)
    {
        if (aml[i] != 0x08)
            continue;

        uint32_t name_position = i + 1;
        if (aml[name_position] == 0x5C)
            name_position++;
        if (length - name_position < 6 ||
            aml[name_position] != '_' ||
            aml[name_position + 1] != 'S' ||
            aml[name_position + 2] != '5' ||
            aml[name_position + 3] != '_')
            continue;

        uint32_t package_position = name_position + 4;
        if (aml[package_position] != 0x12)
            continue;

        uint32_t body_position;
        uint32_t end_position;
        if (!aml_package_bounds(
                aml,
                length,
                package_position + 1,
                &body_position,
                &end_position) ||
            body_position >= end_position)
            continue;

        uint8_t element_count = aml[body_position++];
        uint64_t type_a;
        uint64_t type_b;
        if (element_count < 2 ||
            !aml_read_integer(aml, end_position, &body_position, &type_a) ||
            !aml_read_integer(aml, end_position, &body_position, &type_b) ||
            type_a > 7 || type_b > 7)
            continue;

        *sleep_type_a = (uint8_t)type_a;
        *sleep_type_b = (uint8_t)type_b;
        return true;
    }

    return false;
}

static bool valid_io_gas(
    const acpi_gas_t *gas,
    uint8_t minimum_width,
    uint16_t *port
)
{
    if (gas->address_space != ACPI_GAS_IO ||
        gas->bit_offset != 0 ||
        gas->bit_width < minimum_width ||
        gas->address > UINT16_MAX - 1)
        return false;

    *port = (uint16_t)gas->address;
    return true;
}

static bool read_gas(
    const uint8_t *fadt,
    uint32_t fadt_length,
    uint32_t offset,
    acpi_gas_t *gas
)
{
    if (offset > fadt_length ||
        fadt_length - offset < sizeof(*gas))
        return false;

    const uint8_t *bytes = fadt + offset;
    gas->address_space = bytes[0];
    gas->bit_width = bytes[1];
    gas->bit_offset = bytes[2];
    gas->access_size = bytes[3];
    gas->address = read_u64(bytes + 4);
    return gas->address != 0;
}

static void parse_fadt(sdt_header_t *fadt)
{
    if (!valid_sdt_header(fadt) || fadt->length < 90)
        return;

    const uint8_t *bytes = (const uint8_t *)fadt;
    uint32_t smi_command = read_u32(bytes + ACPI_FADT_SMI_COMMAND_OFFSET);
    if (smi_command && smi_command <= UINT16_MAX)
    {
        power_info.smi_command_port = (uint16_t)smi_command;
        power_info.acpi_enable = bytes[ACPI_FADT_ACPI_ENABLE_OFFSET];
        power_info.has_smi_command = power_info.acpi_enable != 0;
    }

    uint8_t control_length = bytes[ACPI_FADT_PM1_CONTROL_LENGTH_OFFSET];
    uint32_t pm1a = read_u32(bytes + ACPI_FADT_PM1A_CONTROL_OFFSET);
    uint32_t pm1b = read_u32(bytes + ACPI_FADT_PM1B_CONTROL_OFFSET);
    acpi_gas_t gas;
    uint16_t port;

    if (read_gas(bytes, fadt->length,
                 ACPI_FADT_X_PM1A_CONTROL_OFFSET, &gas) &&
        valid_io_gas(&gas, 16, &port))
    {
        power_info.pm1a_control_port = port;
        power_info.has_pm1a_control = true;
    }
    else if (control_length >= 2 && pm1a && pm1a < UINT16_MAX)
    {
        power_info.pm1a_control_port = (uint16_t)pm1a;
        power_info.has_pm1a_control = true;
    }

    if (read_gas(bytes, fadt->length,
                 ACPI_FADT_X_PM1B_CONTROL_OFFSET, &gas) &&
        valid_io_gas(&gas, 16, &port))
    {
        power_info.pm1b_control_port = port;
        power_info.has_pm1b_control = true;
    }
    else if (control_length >= 2 && pm1b && pm1b < UINT16_MAX)
    {
        power_info.pm1b_control_port = (uint16_t)pm1b;
        power_info.has_pm1b_control = true;
    }

    if (fadt->length >= ACPI_FADT_RESET_VALUE_OFFSET + 1 &&
        read_gas(bytes, fadt->length,
                 ACPI_FADT_RESET_REGISTER_OFFSET,
                 &power_info.reset_register) &&
        valid_io_gas(&power_info.reset_register, 8, &port))
    {
        power_info.reset_register.address = port;
        power_info.reset_value = bytes[ACPI_FADT_RESET_VALUE_OFFSET];
        power_info.has_reset_register = true;
    }

    uint64_t dsdt_address = 0;
    if (fadt->length >= ACPI_FADT_X_DSDT_OFFSET + 8)
        dsdt_address = read_u64(bytes + ACPI_FADT_X_DSDT_OFFSET);
    if (!dsdt_address &&
        fadt->length >= ACPI_FADT_DSDT_OFFSET + 4)
        dsdt_address = read_u32(bytes + ACPI_FADT_DSDT_OFFSET);
    if (!dsdt_address)
        return;

    sdt_header_t *dsdt = phys_to_virt(dsdt_address);
    if (!valid_sdt_header(dsdt) ||
        !signature_is(dsdt->signature, "DSDT") ||
        checksum(dsdt, dsdt->length) != 0)
        return;

    power_info.has_s5 = find_s5_sleep_types(
        (const uint8_t *)dsdt,
        dsdt->length,
        &power_info.sleep_type_a,
        &power_info.sleep_type_b);
}

static sdt_header_t *find_table(
    uint64_t root_physical,
    bool xsdt_mode,
    const char signature[4]
)
{
    if (!root_physical)
        return NULL;

    sdt_header_t *root = phys_to_virt(root_physical);

    if (!valid_sdt_header(root))
        return NULL;

    if (xsdt_mode)
    {
        if (!signature_is(root->signature, "XSDT"))
            return NULL;
    }
    else
    {
        if (!signature_is(root->signature, "RSDT"))
            return NULL;
    }

    if (checksum(root, root->length) != 0)
        return NULL;

    uint32_t entry_size = xsdt_mode ? 8 : 4;
    uint32_t entries_length =
        root->length - sizeof(sdt_header_t);

    if (entries_length % entry_size != 0)
        return NULL;

    uint32_t count = entries_length / entry_size;

    for (uint32_t i = 0; i < count; i++)
    {
        uint64_t address;

        if (xsdt_mode)
            address = ((xsdt_t *)root)->entries[i];
        else
            address = ((rsdt_t *)root)->entries[i];

        if (!address)
            continue;

        sdt_header_t *table = phys_to_virt(address);

        if (!valid_sdt_header(table))
            continue;

        if (!signature_is(table->signature, signature))
            continue;

        if (checksum(table, table->length) != 0)
            return NULL;

        return table;
    }

    return NULL;
}

static bool parse_madt(madt_t *madt)
{
    if (!madt)
        return false;

    if (madt->header.length < sizeof(madt_t))
        return false;

    madt_info.lapic_address = madt->lapic_address;

    uint32_t remaining =
        madt->header.length - sizeof(madt_t);

    uint8_t *position =
        (uint8_t *)madt + sizeof(madt_t);

    while (remaining >= sizeof(madt_entry_t))
    {
        madt_entry_t *entry = (madt_entry_t *)position;

        if (entry->length < sizeof(madt_entry_t))
            return false;

        if (entry->length > remaining)
            return false;

        switch (entry->type)
        {
            /* I/O APIC entry */
            case 1:
            {
                if (entry->length < sizeof(madt_ioapic_entry_t))
                    return false;

                if (madt_info.ioapic_count >= ACPI_MAX_IOAPICS)
                    return false;

                madt_ioapic_entry_t *io =
                    (madt_ioapic_entry_t *)entry;

                if (!io->address)
                    return false;

                acpi_ioapic_t *out =
                    &madt_info.ioapics[madt_info.ioapic_count++];

                out->id = io->id;
                out->address = io->address;
                out->gsi_base = io->gsi_base;

                break;
            }

            /* Interrupt source override */
            case 2:
            {
                if (entry->length < sizeof(madt_iso_entry_t))
                    return false;

                madt_iso_entry_t *iso =
                    (madt_iso_entry_t *)entry;

                /* Only ISA bus overrides are handled. */
                if (iso->bus != 0)
                    break;

                if (madt_info.iso_count >= ACPI_MAX_ISO)
                    return false;

                acpi_iso_t *out =
                    &madt_info.isos[madt_info.iso_count++];

                out->source = iso->source;
                out->gsi = iso->gsi;
                out->flags = iso->flags;

                break;
            }

            /* Local APIC address override */
            case 5:
            {
                if (entry->length < sizeof(madt_lapic_override_t))
                    return false;

                madt_lapic_override_t *override =
                    (madt_lapic_override_t *)entry;

                madt_info.lapic_address = override->address;

                break;
            }

            default:
                break;
        }

        position += entry->length;
        remaining -= entry->length;
    }

    if (remaining != 0)
        return false;

    return madt_info.lapic_address != 0 &&
           madt_info.ioapic_count != 0;
}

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

static bool enable_acpi_mode(void)
{
    if (inw(power_info.pm1a_control_port) & ACPI_SCI_ENABLE)
        return true;
    if (!power_info.has_smi_command)
        return false;

    outb(power_info.smi_command_port, power_info.acpi_enable);
    for (uint32_t i = 0; i < 1000000; i++)
    {
        if (inw(power_info.pm1a_control_port) & ACPI_SCI_ENABLE)
            return true;
        __asm__ volatile ("pause");
    }

    return false;
}

bool acpi_power_off(void)
{
    if (!power_info.has_s5 || !power_info.has_pm1a_control ||
        !enable_acpi_mode())
        return false;

    uint16_t pm1a = inw(power_info.pm1a_control_port);
    pm1a &= (uint16_t)~(ACPI_SLEEP_TYPE_MASK | ACPI_SLEEP_ENABLE);
    pm1a |= (uint16_t)(power_info.sleep_type_a << ACPI_SLEEP_TYPE_SHIFT);

    uint16_t pm1b = 0;
    if (power_info.has_pm1b_control)
    {
        pm1b = inw(power_info.pm1b_control_port);
        pm1b &= (uint16_t)~(ACPI_SLEEP_TYPE_MASK | ACPI_SLEEP_ENABLE);
        pm1b |= (uint16_t)(power_info.sleep_type_b <<
                           ACPI_SLEEP_TYPE_SHIFT);
        outw(power_info.pm1b_control_port,
             pm1b | ACPI_SLEEP_ENABLE);
    }
    outw(power_info.pm1a_control_port, pm1a | ACPI_SLEEP_ENABLE);
    return true;
}

static bool wait_for_keyboard_controller(void)
{
    for (uint32_t i = 0; i < 100000; i++)
    {
        if (!(inb(0x64) & 0x02))
            return true;
    }
    return false;
}

__attribute__((noreturn)) void acpi_reboot(void)
{
    if (power_info.has_reset_register)
    {
        uint16_t port = (uint16_t)power_info.reset_register.address;
        outb(port, power_info.reset_value);
        for (volatile uint32_t i = 0; i < 1000000; i++)
            __asm__ volatile ("pause");
    }

    if (wait_for_keyboard_controller())
        outb(0x64, 0xFE);

    __asm__ volatile ("cli" ::: "memory");
    struct __attribute__((packed))
    {
        uint16_t limit;
        uint64_t base;
    } empty_idt = {0, 0};
    __asm__ volatile ("lidt %0" : : "m"(empty_idt) : "memory");
    __asm__ volatile ("int3");

    for (;;)
        __asm__ volatile ("hlt");
}

/*
 * Limine base revision 4:
 * rsdp_address is already a virtual HHDM address.
 *
 * RSDT/XSDT and MADT addresses inside ACPI tables
 * remain physical and are translated using phys_to_virt().
 */
bool acpi_init(uint64_t rsdp_address, uint64_t hhdm)
{
    if (!rsdp_address || !hhdm)
        return false;

    hhdm_offset = hhdm;

    madt_info = (acpi_madt_info_t){0};
    power_info = (__typeof__(power_info)){0};

    /* Do NOT add HHDM to the RSDP address here. */
    rsdp_t *rsdp = (rsdp_t *)rsdp_address;

    if (*(const uint64_t *)rsdp != ACPI_RSDP_SIGNATURE)
        return false;

    if (checksum(rsdp, 20) != 0)
        return false;

    uint64_t root_address = 0;
    bool xsdt_mode = false;

    if (rsdp->revision >= 2)
    {
        if (rsdp->length < sizeof(rsdp_t))
            return false;

        if (rsdp->length > ACPI_MAX_TABLE_SIZE)
            return false;

        if (checksum(rsdp, rsdp->length) != 0)
            return false;

        if (rsdp->xsdt_address)
        {
            root_address = rsdp->xsdt_address;
            xsdt_mode = true;
        }
    }

    if (!root_address && rsdp->rsdt_address)
    {
        root_address = rsdp->rsdt_address;
        xsdt_mode = false;
    }

    if (!root_address)
        return false;

    sdt_header_t *fadt = find_table(root_address, xsdt_mode, "FACP");
    if (fadt)
        parse_fadt(fadt);

    madt_t *madt = (madt_t *)find_table(
        root_address, xsdt_mode, "APIC");

    if (!madt)
        return false;

    return parse_madt(madt);
}

const acpi_madt_info_t *acpi_get_madt(void)
{
    return &madt_info;
}
