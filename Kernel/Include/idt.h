
#ifndef IDT_H
#define IDT_H

#include <stdint.h>

#define IDT_ENTRIES 256

#include "vmm.h"

void idt_init(void);

void idt_set_gate(uint8_t vector, void (*handler)(void));
void idt_set_user_gate(uint8_t vector, void (*handler)(void));
void (*idt_get_handler(uint8_t vector))(void);
void idt_set_kpti_gate(uint8_t vector, uint64_t address);
bool idt_map_kpti_regions(
    vmm_address_space_t address_space,
    uint64_t flags
);

void idt_set_gate_ist(
    uint8_t vector,
    void (*handler)(void),
    uint8_t ist
);

#endif
