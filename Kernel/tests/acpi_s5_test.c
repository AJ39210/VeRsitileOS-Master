#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../Kernel/acpi/acpi.c"

int main(void)
{
    uint8_t dsdt[sizeof(sdt_header_t) + 13] = {0};
    sdt_header_t *header = (sdt_header_t *)dsdt;
    header->length = sizeof(dsdt);
    const uint8_t s5_definition[] = {
        0x08, 0x5C, '_', 'S', '5', '_',
        0x12, 0x06, 0x02, 0x0A, 0x05, 0x0A, 0x00
    };
    memcpy(dsdt + sizeof(*header), s5_definition, sizeof(s5_definition));

    uint8_t sleep_type_a = 0;
    uint8_t sleep_type_b = 0;
    assert(find_s5_sleep_types(
        dsdt, sizeof(dsdt), &sleep_type_a, &sleep_type_b));
    assert(sleep_type_a == 5);
    assert(sleep_type_b == 0);

    dsdt[sizeof(*header) + 7] = 0x3F;
    assert(!find_s5_sleep_types(
        dsdt, sizeof(dsdt), &sleep_type_a, &sleep_type_b));

    return 0;
}
