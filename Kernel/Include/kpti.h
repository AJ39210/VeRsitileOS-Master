#ifndef KPTI_H
#define KPTI_H

#include <stdbool.h>
#include <stdint.h>

#include "vmm.h"

#define KPTI_TRAMPOLINE_BASE 0xFFFFFF0000000000ULL
#define KPTI_TRAMPOLINE_SIZE (3 * VMM_PAGE_SIZE)
#define KPTI_USER_EXIT_ENTRY \
    (KPTI_TRAMPOLINE_BASE + 256 * 32)

bool kpti_init(void);
bool kpti_map_address_space(
    vmm_address_space_t address_space,
    uint64_t kernel_stack,
    uint64_t kernel_stack_size
);

#endif
