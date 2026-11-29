#include <stdbool.h>
#include <stdint.h>

#include "gdt.h"
#include "idt.h"
#include "kpti.h"
#include "linux_syscall.h"
#include "paging.h"
#include "pmm.h"
#include "vmm.h"

#define KPTI_STUB_SIZE 32
#define KPTI_VECTOR_COUNT 256
#define KPTI_EXIT_OFFSET (KPTI_STUB_SIZE * KPTI_VECTOR_COUNT)
static uint64_t trampoline_pages[KPTI_TRAMPOLINE_SIZE / VMM_PAGE_SIZE];
static uint8_t trampoline_image[KPTI_TRAMPOLINE_SIZE]
    __attribute__((aligned(16)));
static bool initialized;

static uint64_t kpti_data_flags(void)
{
    uint64_t flags = VMM_PRESENT;
    if (paging_nx_supported())
        flags |= VMM_NO_EXECUTE;
    return flags;
}

static uint64_t kpti_stack_flags(void)
{
    return VMM_PRESENT | VMM_WRITABLE |
        (paging_nx_supported() ? VMM_NO_EXECUTE : 0);
}

static bool emit_exit_trampoline(uint8_t *code)
{
    static const uint8_t prefix[] = {
        0x0F, 0x22, 0xDE,             /* mov cr3, rsi */
        0x48, 0x89, 0xFC,             /* mov rsp, rdi */
        0x66, 0xB8, 0x1B, 0x00,       /* mov ax, 0x1b */
        0x8E, 0xD8,                   /* mov ds, ax */
        0x8E, 0xC0                    /* mov es, ax */
    };
    static const uint8_t suffix[] = {
        0x41, 0x5F, 0x41, 0x5E,       /* pop r15, r14 */
        0x41, 0x5D, 0x41, 0x5C,       /* pop r13, r12 */
        0x41, 0x5B, 0x41, 0x5A,       /* pop r11, r10 */
        0x41, 0x59, 0x41, 0x58,       /* pop r9, r8 */
        0x5F, 0x5E, 0x5D, 0x5A,       /* pop rdi, rsi, rbp, rdx */
        0x59, 0x5B, 0x58,             /* pop rcx, rbx, rax */
        0x48, 0x83, 0xC4, 0x10,       /* add rsp, 16 */
        0x48, 0xCF                    /* iretq */
    };

    uint64_t cursor = KPTI_EXIT_OFFSET;
    for (uint64_t i = 0; i < sizeof(prefix); i++)
        code[cursor++] = prefix[i];
    for (uint64_t i = 0; i < sizeof(suffix); i++)
        code[cursor++] = suffix[i];
    return cursor <= KPTI_TRAMPOLINE_SIZE;
}

static void emit_vector_stub(
    uint8_t *code,
    uint32_t vector,
    uint64_t kernel_root
)
{
    uint8_t *stub = code + vector * KPTI_STUB_SIZE;
    void (*handler)(void) = idt_get_handler((uint8_t)vector);
    uint64_t handler_address = (uint64_t)(uintptr_t)handler;
    uint64_t cursor = 0;

    stub[cursor++] = 0x50;
    stub[cursor++] = 0x48;
    stub[cursor++] = 0xB8;
    for (uint32_t i = 0; i < 8; i++)
        stub[cursor++] = (uint8_t)(kernel_root >> (i * 8));
    stub[cursor++] = 0x0F;
    stub[cursor++] = 0x22;
    stub[cursor++] = 0xD8;
    stub[cursor++] = 0x58;
    stub[cursor++] = 0xFF;
    stub[cursor++] = 0x25;
    stub[cursor++] = 0;
    stub[cursor++] = 0;
    stub[cursor++] = 0;
    stub[cursor++] = 0;
    for (uint32_t i = 0; i < 8; i++)
        stub[cursor++] = (uint8_t)(handler_address >> (i * 8));
}

bool kpti_init(void)
{
    if (initialized)
        return true;

    uint64_t kernel_root = vmm_kernel_address_space();
    if (!kernel_root)
        return false;
    gdt_set_syscall_kernel_cr3(kernel_root);

    uint32_t allocated = 0;
    for (; allocated < KPTI_TRAMPOLINE_SIZE / VMM_PAGE_SIZE; allocated++)
    {
        trampoline_pages[allocated] = pmm_alloc_page();
        if (!trampoline_pages[allocated])
            break;
    }

    if (allocated != KPTI_TRAMPOLINE_SIZE / VMM_PAGE_SIZE)
        goto fail;

    for (uint64_t byte = 0; byte < KPTI_TRAMPOLINE_SIZE; byte++)
        trampoline_image[byte] = 0xCC;

    for (uint32_t vector = 0; vector < KPTI_VECTOR_COUNT; vector++)
    {
        if (!idt_get_handler((uint8_t)vector))
            goto fail;
        emit_vector_stub(trampoline_image, vector, kernel_root);
    }
    if (!emit_exit_trampoline(trampoline_image))
        goto fail;

    for (uint32_t page = 0;
         page < KPTI_TRAMPOLINE_SIZE / VMM_PAGE_SIZE;
         page++)
    {
        uint8_t *destination =
            paging_phys_to_virt(trampoline_pages[page]);
        if (!destination)
            goto fail;
        for (uint64_t byte = 0; byte < VMM_PAGE_SIZE; byte++)
            destination[byte] =
                trampoline_image[VMM_PAGE_SIZE * page + byte];
    }

    uint32_t mapped = 0;
    for (; mapped < KPTI_TRAMPOLINE_SIZE / VMM_PAGE_SIZE; mapped++)
    {
        if (!vmm_map_page_in(
                kernel_root,
                KPTI_TRAMPOLINE_BASE +
                    (uint64_t)mapped * VMM_PAGE_SIZE,
                trampoline_pages[mapped],
                VMM_PRESENT))
            break;
    }
    if (mapped != KPTI_TRAMPOLINE_SIZE / VMM_PAGE_SIZE)
    {
        while (mapped)
        {
            mapped--;
            vmm_unmap_page_in(
                kernel_root,
                KPTI_TRAMPOLINE_BASE +
                    (uint64_t)mapped * VMM_PAGE_SIZE);
        }
        goto fail;
    }

    for (uint32_t vector = 0; vector < KPTI_VECTOR_COUNT; vector++)
        idt_set_kpti_gate(
            (uint8_t)vector,
            KPTI_TRAMPOLINE_BASE +
                (uint64_t)vector * KPTI_STUB_SIZE);

    initialized = true;
    return true;

fail:
    for (uint32_t page = 0;
         page < KPTI_TRAMPOLINE_SIZE / VMM_PAGE_SIZE;
         page++)
    {
        if (trampoline_pages[page])
        {
            pmm_free_page(trampoline_pages[page]);
            trampoline_pages[page] = 0;
        }
    }
    return false;
}

bool kpti_map_address_space(
    vmm_address_space_t address_space,
    uint64_t kernel_stack,
    uint64_t kernel_stack_size
)
{
    if (!initialized || !address_space ||
        !kernel_stack || !kernel_stack_size)
        return false;

    uint64_t data_flags = kpti_data_flags();
    uint64_t stack_flags = kpti_stack_flags();

    if (!vmm_map_kernel_range_in(
            address_space,
            KPTI_TRAMPOLINE_BASE,
            KPTI_TRAMPOLINE_SIZE,
            VMM_PRESENT) ||
        !vmm_map_kernel_range_in(
            address_space,
            (uint64_t)(uintptr_t)linux_syscall_stub &
                ~(VMM_PAGE_SIZE - 1),
            VMM_PAGE_SIZE,
            VMM_PRESENT) ||
        !gdt_map_kpti_regions(
            address_space,
            data_flags,
            stack_flags) ||
        !idt_map_kpti_regions(address_space, data_flags) ||
        !vmm_map_kernel_range_in(
            address_space,
            kernel_stack,
            kernel_stack_size,
            stack_flags))
        return false;

    return vmm_translate_in(
               address_space,
               KPTI_TRAMPOLINE_BASE) != 0 &&
        vmm_translate_in(
            address_space,
            (uint64_t)(uintptr_t)linux_syscall_stub) != 0 &&
        vmm_translate_in(
            address_space,
            (uint64_t)(uintptr_t)&kpti_init) == 0 &&
        !vmm_user_range_valid(
            address_space,
            KPTI_TRAMPOLINE_BASE,
            1,
            false) &&
        !vmm_user_address_executable(
            address_space,
            KPTI_TRAMPOLINE_BASE) &&
        !vmm_user_range_valid(
            address_space,
            kernel_stack,
            1,
            true);
}
