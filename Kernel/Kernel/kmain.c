
#include <stdint.h>
#include <stdbool.h>

#include "limine.h"

#include "serial.h"
#include "mm.h"
#include "kpti.h"
#include "pmm.h"
#include "test.h"

#include "gdt.h"
#include "idt.h"
#include "isr.h"
#include "security.h"
#include "apic.h"
#include "pic.h"
#include "irq.h"
#include "timer.h"
#include "syscall.h"
#include "task.h"

#include "keyboard.h"
#include "ps2.h"
#include "mouse.h"
#include "vesa.h"
#include "gop.h"
#include "drm.h"
#include "pci.h"
#include "xhci.h"
#include "hid.h"
#include "intel8265.h"
#include "ar5007eg.h"
#include "vfs.h"
#include "network.h"
#include "ahci.h"
#include "ata_pio.h"
#include "mbr.h"
#include "virtio_pci.h"
#include "virtio_blk.h"
#include "virtio_input.h"
#include "hda.h"

const char kernel_version[] = KERNEL_VERSION "\n";

extern const uint8_t boot_splash_rgb_start[];
extern const uint8_t boot_splash_rgb_end[];

#define BOOT_SPLASH_ICON_SIZE 160
#define BOOT_SPLASH_ICON_X 160
#define BOOT_SPLASH_ICON_Y 150
#define BOOT_SPLASH_ICON_WIDTH 396
#define BOOT_SPLASH_ICON_HEIGHT 285
#define BOOT_SPLASH_PROGRESS_WIDTH 240
#define BOOT_SPLASH_PROGRESS_HEIGHT 14
#define BOOT_SPLASH_PROGRESS_GAP 8
#define BOOT_SPLASH_PROGRESS_RADIUS 7
#define BOOT_SPLASH_PROGRESS_TRACK_COLOR 0x00303030
#define BOOT_SPLASH_PROGRESS_FILL_COLOR 0x00F2F2F7

static uint32_t boot_splash_icon[
    BOOT_SPLASH_ICON_SIZE * BOOT_SPLASH_ICON_SIZE
];
static bool boot_splash_visible;
static uint32_t boot_splash_progress;

/* ---------------------------------------------------------
   LIMINE BASE REVISION
--------------------------------------------------------- */

__attribute__((used, section(".limine_requests")))
static volatile uint64_t limine_base_revision[3] =
    LIMINE_BASE_REVISION(4);

/* ---------------------------------------------------------
   LIMINE REQUESTS
--------------------------------------------------------- */

__attribute__((used, section(".limine_requests")))
static volatile struct limine_memmap_request memmap_request = {
    .id = LIMINE_MEMMAP_REQUEST_ID,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_hhdm_request hhdm_request = {
    .id = LIMINE_HHDM_REQUEST_ID,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_rsdp_request rsdp_request = {
    .id = LIMINE_RSDP_REQUEST_ID,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_framebuffer_request framebuffer_request = {
    .id = LIMINE_FRAMEBUFFER_REQUEST_ID,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_firmware_type_request firmware_type_request = {
    .id = LIMINE_FIRMWARE_TYPE_REQUEST_ID,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_entropy_request entropy_request = {
    .id = LIMINE_ENTROPY_REQUEST_ID,
    .revision = 0,
    .value_count = 7
};

static struct limine_internal_module initramfs_module = {
    .path = "system-root.tar",
    .string = "rootfs",
    .flags = 0
};

static struct limine_internal_module *initramfs_modules[] = {
    &initramfs_module
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_module_request module_request = {
    .id = LIMINE_MODULE_REQUEST_ID,
    .revision = 1,
    .internal_module_count = 1,
    .internal_modules = initramfs_modules
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_executable_cmdline_request
    executable_cmdline_request = {
        .id = LIMINE_EXECUTABLE_CMDLINE_REQUEST_ID,
        .revision = 0
    };

__attribute__((used, section(".limine_requests_start")))
static volatile uint64_t limine_requests_start_marker[4] =
    LIMINE_REQUESTS_START_MARKER;

__attribute__((used, section(".limine_requests_end")))
static volatile uint64_t limine_requests_end_marker[2] =
    LIMINE_REQUESTS_END_MARKER;

/* ---------------------------------------------------------
   BASIC HELPERS
--------------------------------------------------------- */

static void halt_forever(void)
{
    for (;;) {
        __asm__ volatile ("cli; hlt");
    }
}

/* ---------------------------------------------------------
   MEMORY MAP
--------------------------------------------------------- */

static void print_memory_map(void)
{
    struct limine_memmap_response *memmap =
        memmap_request.response;

    if (!memmap)
        return;

    serial_log(SERIAL_LOG_INFO, "Memory map:");

    for (uint64_t i = 0; i < memmap->entry_count; i++) {
        struct limine_memmap_entry *entry =
            memmap->entries[i];

        serial_write("  Base: ");
        serial_write_hex(entry->base);

        serial_write(" Length: ");
        serial_write_hex(entry->length);

        serial_write(" Type: ");
        serial_write_dec(entry->type);

        serial_putc('\n');
    }
}

/* ---------------------------------------------------------
   PHYSICAL MEMORY STATISTICS
--------------------------------------------------------- */

static void print_pmm_statistics(void)
{
    serial_log(SERIAL_LOG_INFO, "Physical memory statistics:");

    serial_write("  Total memory: ");
    serial_write_dec(pmm_get_total_memory() / 1024 / 1024);
    serial_write(" MiB\n");

    serial_write("  Used memory:  ");
    serial_write_dec(pmm_get_used_memory() / 1024 / 1024);
    serial_write(" MiB\n");

    serial_write("  Free memory:  ");
    serial_write_dec(pmm_get_free_memory() / 1024 / 1024);
    serial_write(" MiB\n");

    serial_write("  Total pages:  ");
    serial_write_dec(pmm_get_total_pages());
    serial_putc('\n');

    serial_write("  Free pages:   ");
    serial_write_dec(pmm_get_free_pages());
    serial_putc('\n');
}

static bool load_system_font(void)
{
    static uint8_t font_data[65536];
    vfs_file_t font_file;
    if (vfs_open("/fonts/terminus.psf", &font_file) < 0 ||
        font_file.size > sizeof(font_data))
        return false;

    int64_t result = vfs_read(
        &font_file,
        font_data,
        font_file.size
    );
    return result == (int64_t)font_file.size &&
        vesa_load_psf2(font_data, font_file.size);
}

static bool cmdline_has_token(const char *token)
{
    if (!token || !token[0] ||
        !executable_cmdline_request.response ||
        !executable_cmdline_request.response->cmdline)
        return false;

    const char *line = executable_cmdline_request.response->cmdline;
    uint64_t token_length = 0;
    while (token[token_length])
        token_length++;

    for (uint64_t position = 0; position < 1024 && line[position];)
    {
        while (line[position] == ' ' || line[position] == '\t')
            position++;
        uint64_t start = position;
        while (position < 1024 && line[position] &&
               line[position] != ' ' && line[position] != '\t')
            position++;
        uint64_t length = position - start;
        if (length == token_length)
        {
            uint64_t i = 0;
            while (i < length && line[start + i] == token[i])
                i++;
            if (i == length)
                return true;
        }
        if (position < 1024 && !line[position])
            break;
    }
    return false;
}

static bool cmdline_requests_installed_root(void)
{
    return cmdline_has_token("root=VeRsitileOS");
}

static uint32_t read_little_endian_u32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] |
        ((uint32_t)bytes[1] << 8) |
        ((uint32_t)bytes[2] << 16) |
        ((uint32_t)bytes[3] << 24);
}

static uint64_t boot_splash_corner_inset(
    uint64_t row,
    uint64_t height,
    uint64_t radius
)
{
    uint64_t edge_distance;
    if (row < radius)
        edge_distance = row;
    else if (row >= height - radius)
        edge_distance = height - row - 1;
    else
        return 0;

    uint64_t dy = radius - edge_distance;
    uint64_t radius_squared = radius * radius;
    for (uint64_t inset = 0; inset <= radius; inset++)
    {
        uint64_t dx = radius - inset;
        if (dx * dx + dy * dy <= radius_squared)
            return inset;
    }
    return radius;
}

static void boot_splash_fill_rounded_rect(
    uint64_t x,
    uint64_t y,
    uint64_t width,
    uint64_t height,
    uint64_t radius,
    uint32_t color
)
{
    if (!width || !height)
        return;
    if (radius > width / 2)
        radius = width / 2;
    if (radius > height / 2)
        radius = height / 2;

    for (uint64_t row = 0; row < height; row++)
    {
        uint64_t inset = radius
            ? boot_splash_corner_inset(row, height, radius)
            : 0;
        if (width > inset * 2)
            vesa_fill_rect(
                x + inset, y + row, width - inset * 2, 1, color);
    }
}

static void boot_splash_draw_progress(uint32_t progress)
{
    uint64_t screen_width = vesa_get_width();
    uint64_t screen_height = vesa_get_height();
    uint64_t bar_x = (screen_width - BOOT_SPLASH_PROGRESS_WIDTH) / 2;
    uint64_t group_height = BOOT_SPLASH_ICON_SIZE +
        BOOT_SPLASH_PROGRESS_GAP + BOOT_SPLASH_PROGRESS_HEIGHT;
    uint64_t group_y = (screen_height - group_height) / 2;
    uint64_t bar_y = group_y + BOOT_SPLASH_ICON_SIZE +
        BOOT_SPLASH_PROGRESS_GAP;

    vesa_draw_batch_begin();
    boot_splash_fill_rounded_rect(
        bar_x,
        bar_y,
        BOOT_SPLASH_PROGRESS_WIDTH,
        BOOT_SPLASH_PROGRESS_HEIGHT,
        BOOT_SPLASH_PROGRESS_RADIUS,
        BOOT_SPLASH_PROGRESS_TRACK_COLOR);
    uint64_t fill_width =
        BOOT_SPLASH_PROGRESS_WIDTH * progress / 100;
    if (fill_width)
        boot_splash_fill_rounded_rect(
            bar_x,
            bar_y,
            fill_width,
            BOOT_SPLASH_PROGRESS_HEIGHT,
            BOOT_SPLASH_PROGRESS_RADIUS,
            BOOT_SPLASH_PROGRESS_FILL_COLOR);
    vesa_draw_batch_end();
}

static void boot_splash_update_progress(uint32_t progress)
{
    if (!boot_splash_visible)
        return;
    if (progress > 100)
        progress = 100;
    if (progress <= boot_splash_progress)
        return;

    boot_splash_progress = progress;
    boot_splash_draw_progress(progress);
}

static void boot_splash_test_progress(uint32_t completed, uint32_t total)
{
    if (!total)
        return;
    boot_splash_update_progress(5 + completed * 75 / total);
}

static bool display_boot_splash(void)
{
    uintptr_t start = (uintptr_t)boot_splash_rgb_start;
    uintptr_t end = (uintptr_t)boot_splash_rgb_end;
    if (end < start || end - start < 8)
        return false;

    const uint8_t *data = boot_splash_rgb_start;
    uint64_t data_size = end - start;
    uint32_t image_width = read_little_endian_u32(data);
    uint32_t image_height = read_little_endian_u32(data + 4);
    if (!image_width || !image_height ||
        image_width > (data_size - 8) / 3 / image_height)
        return false;

    if (image_width < BOOT_SPLASH_ICON_X + BOOT_SPLASH_ICON_WIDTH ||
        image_height < BOOT_SPLASH_ICON_Y + BOOT_SPLASH_ICON_HEIGHT)
        return false;

    uint32_t icon_height =
        BOOT_SPLASH_ICON_HEIGHT * BOOT_SPLASH_ICON_SIZE /
        BOOT_SPLASH_ICON_WIDTH;
    uint32_t icon_y_offset =
        (BOOT_SPLASH_ICON_SIZE - icon_height) / 2;
    for (uint32_t y = 0; y < icon_height; y++)
    {
        uint32_t source_y = BOOT_SPLASH_ICON_Y +
            y * BOOT_SPLASH_ICON_HEIGHT / icon_height;
        for (uint32_t x = 0; x < BOOT_SPLASH_ICON_SIZE; x++)
        {
            uint32_t source_x = BOOT_SPLASH_ICON_X +
                x * BOOT_SPLASH_ICON_WIDTH / BOOT_SPLASH_ICON_SIZE;
            const uint8_t *source = data + 8 +
                ((uint64_t)source_y * image_width + source_x) * 3;
            boot_splash_icon[
                (icon_y_offset + y) * BOOT_SPLASH_ICON_SIZE + x] =
                ((uint32_t)source[0] << 16) |
                ((uint32_t)source[1] << 8) |
                source[2];
        }
    }

    uint64_t screen_width = vesa_get_width();
    uint64_t screen_height = vesa_get_height();
    uint64_t group_height = BOOT_SPLASH_ICON_SIZE +
        BOOT_SPLASH_PROGRESS_GAP + BOOT_SPLASH_PROGRESS_HEIGHT;
    if (screen_width < BOOT_SPLASH_PROGRESS_WIDTH ||
        screen_height < group_height)
        return false;

    uint64_t group_y = (screen_height - group_height) / 2;
    vesa_draw_batch_begin();
    vesa_fill_rect(0, 0, screen_width, screen_height, 0);
    bool displayed = vesa_blit_rgb(
        (screen_width - BOOT_SPLASH_ICON_SIZE) / 2,
        group_y,
        BOOT_SPLASH_ICON_SIZE,
        BOOT_SPLASH_ICON_SIZE,
        boot_splash_icon,
        BOOT_SPLASH_ICON_SIZE);
    vesa_draw_batch_end();
    if (displayed)
    {
        boot_splash_visible = true;
        boot_splash_progress = 0;
        boot_splash_draw_progress(0);
    }
    return displayed;
}

/* ---------------------------------------------------------
   KERNEL MAIN
--------------------------------------------------------- */

void kmain(void)
{
    /* -----------------------------------------------------
       SERIAL INITIALIZATION
    ----------------------------------------------------- */

    if (!serial_init())
        halt_forever();

    bool quiet_splash_requested = cmdline_has_token("quiet-splash");
    if (quiet_splash_requested)
        serial_console_set_graphical(true);

    serial_log(SERIAL_LOG_INFO, "================================");
    serial_log(SERIAL_LOG_INFO, "VeRsitileOS " KERNEL_VERSION " BOOT");
    serial_log(SERIAL_LOG_INFO, "================================");

    /* -----------------------------------------------------
       LIMINE VALIDATION
    ----------------------------------------------------- */

    if (limine_base_revision[2] != 0) {
        serial_log(
            SERIAL_LOG_ERROR,
            "Unsupported Limine base revision"
        );

        halt_forever();
    }

    if (!memmap_request.response ||
        !hhdm_request.response ||
        !rsdp_request.response ||
        !framebuffer_request.response) {

        serial_log(
            SERIAL_LOG_ERROR,
            "Missing Limine response"
        );

        halt_forever();
    }

    uint64_t hhdm_offset =
        hhdm_request.response->offset;

    uint64_t rsdp_physical =
        (uint64_t)(uintptr_t)rsdp_request.response->address;

    serial_write("HHDM offset: ");
    serial_write_hex(hhdm_offset);
    serial_putc('\n');

    serial_write("RSDP address: ");
    serial_write_hex(rsdp_physical);
    serial_putc('\n');

    print_memory_map();

    /* -----------------------------------------------------
       CPU TABLES
    ----------------------------------------------------- */

    serial_log(SERIAL_LOG_INFO, "Initializing GDT");
    gdt_init();

    serial_log(SERIAL_LOG_INFO, "Initializing IDT");
    idt_init();

    serial_log(SERIAL_LOG_INFO, "Initializing ISR");
    isr_init();

    serial_log(SERIAL_LOG_INFO, "Enabling kernel write protection");
    if (!security_init()) {
        serial_log(
            SERIAL_LOG_ERROR,
            "Kernel write protection could not be enabled"
        );
        halt_forever();
    }

    /* -----------------------------------------------------
       MEMORY MANAGER
    ----------------------------------------------------- */

    serial_log(
        SERIAL_LOG_INFO,
        "Initializing memory manager"
    );

    if (!mm_init(memmap_request.response, hhdm_offset)) {
        serial_log(
            SERIAL_LOG_ERROR,
            "Memory manager initialization FAILED"
        );

        halt_forever();
    }

    serial_log(
        SERIAL_LOG_INFO,
        "Paging, PMM, VMM, Region and Heap initialized"
    );

    print_pmm_statistics();

    /* -----------------------------------------------------
       APIC
    ----------------------------------------------------- */

    serial_log(SERIAL_LOG_INFO, "Initializing APIC");

    if (!apic_init(rsdp_physical, hhdm_offset)) {
        serial_log(
            SERIAL_LOG_ERROR,
            "APIC initialization FAILED"
        );

        halt_forever();
    }

    pic_disable();

    /* -----------------------------------------------------
       IRQ
    ----------------------------------------------------- */

    serial_log(SERIAL_LOG_INFO, "Initializing IRQ");
    irq_init();

    /* -----------------------------------------------------
       PIT TIMER
    ----------------------------------------------------- */

    serial_log(SERIAL_LOG_INFO, "Initializing PIT");

    if (!timer_init()) {
        serial_log(
            SERIAL_LOG_ERROR,
            "PIT initialization FAILED"
        );

        halt_forever();
    }

    /* -----------------------------------------------------
       KEYBOARD
    ----------------------------------------------------- */

    serial_log(SERIAL_LOG_INFO, "Initializing keyboard");
    keyboard_init();

    /* -----------------------------------------------------
       PS/2
    ----------------------------------------------------- */

    serial_log(SERIAL_LOG_INFO, "Initializing PS/2");

    if (!ps2_init()) {
        serial_log(
            SERIAL_LOG_WARN,
            "PS/2 initialization failed"
        );
    }

    serial_log(SERIAL_LOG_INFO, "Initializing PS/2 mouse");
    if (!mouse_init()) {
        serial_log(
            SERIAL_LOG_WARN,
            "PS/2 mouse initialization failed"
        );
    }

    bool random_seeded = false;
    if (entropy_request.response &&
        entropy_request.response->values &&
        entropy_request.response->value_count >= 7)
    {
        random_seeded = syscall_random_seed(
            entropy_request.response->values,
            entropy_request.response->value_count);
    }
    serial_log(
        random_seeded ? SERIAL_LOG_INFO : SERIAL_LOG_WARN,
        random_seeded
            ? "Seeded kernel random generator from Limine entropy"
            : "Limine entropy unavailable; random bytes require RDRAND");

    /* Install the ring-3 syscall gate and mount the filesystem tree. */
    syscall_init();
    if (!kpti_init()) {
        serial_log(
            SERIAL_LOG_ERROR,
            "Kernel/user page-table isolation initialization FAILED"
        );
        halt_forever();
    }

    struct limine_module_response *module_response =
        module_request.response;
    bool initramfs_loaded = false;
    if (module_response && module_response->modules)
    {
        for (uint64_t i = 0; i < module_response->module_count; i++)
        {
            struct limine_file *module = module_response->modules[i];
            if (!module || !module->address || !module->size ||
                !module->string)
                continue;

            const char expected_name[] = "rootfs";
            uint64_t j = 0;
            while (expected_name[j] &&
                   module->string[j] == expected_name[j])
                j++;
            if (expected_name[j] || module->string[j])
                continue;

            initramfs_loaded =
                vfs_set_initramfs(module->address, module->size);
            break;
        }
    }

    if (initramfs_loaded)
    {
        serial_log(
            SERIAL_LOG_INFO,
            "Loaded root filesystem from Limine initramfs"
        );
    }
    else
    {
        serial_log(
            SERIAL_LOG_WARN,
            "Limine initramfs unavailable; trying IDE/ATAPI"
        );
    }

    if (!vfs_init()) {
        serial_log(
            SERIAL_LOG_ERROR,
            "Virtual filesystem initialization FAILED"
        );
        halt_forever();
    }

    if (!pci_init())
        serial_log(SERIAL_LOG_WARN, "PCI enumeration failed");
    if (pci_is_initialized())
    {
        if (!hda_audio_probe())
            serial_log(SERIAL_LOG_WARN, "Intel HD Audio probe failed");
        if (!intel8265_probe())
            serial_log(SERIAL_LOG_WARN, "Intel 8265 Wi-Fi probe failed");
        else if (intel8265_device_count())
        {
            if (intel8265_prepare_device())
                (void)intel8265_load_firmware_image();
            else
                serial_log(SERIAL_LOG_WARN,
                           "Intel 8265 PCI/MMIO/DMA setup did not complete");
        }
        if (!ar5007eg_probe())
            serial_log(SERIAL_LOG_WARN, "AR5007EG Wi-Fi probe failed");
        else if (ar5007eg_device_count() &&
                 !ar5007eg_prepare_device())
            serial_log(SERIAL_LOG_WARN,
                       "AR5007EG PCI/MMIO setup did not complete");
    }
    hid_init();
    if (pci_is_initialized() && !xhci_probe())
        serial_log(SERIAL_LOG_WARN, "xHCI probe failed");
    if (pci_is_initialized())
    {
        (void)virtio_pci_device_count();
        (void)virtio_blk_init();
        (void)virtio_input_init();
    }

    uint32_t ata_devices = ata_pio_init();
    uint32_t sata_devices = ahci_init();
    uint32_t partitions = mbr_scan();
    if (ata_devices || sata_devices)
    {
        serial_log_begin(SERIAL_LOG_INFO);
        serial_write_dec(partitions);
        serial_write(" disk partitions discovered");
        serial_log_end();
    }
    if (vfs_mount_fat32_partitions())
        serial_log(SERIAL_LOG_INFO, "Mounted discovered FAT32 volumes");
    if (cmdline_requests_installed_root() &&
        !vfs_mount_installed_root())
        serial_log(
            SERIAL_LOG_ERROR,
            "Installed root requested but no matching ext2 volume found");
    if (vfs_mount_ext2_partitions())
        serial_log(SERIAL_LOG_INFO, "Mounted discovered ext2 volumes");

    /* -----------------------------------------------------
       FRAMEBUFFER
    ----------------------------------------------------- */

    bool uefi_boot = firmware_type_request.response &&
        firmware_type_request.response->firmware_type ==
            LIMINE_FIRMWARE_TYPE_EFI64;
    struct limine_framebuffer *framebuffer = NULL;
    if (framebuffer_request.response &&
        framebuffer_request.response->framebuffer_count &&
        framebuffer_request.response->framebuffers)
        framebuffer = framebuffer_request.response->framebuffers[0];

    serial_log(
        SERIAL_LOG_INFO,
        uefi_boot ? "Initializing UEFI GOP framebuffer"
                  : "Initializing boot framebuffer");

    if (framebuffer)
    {
        serial_log_begin(SERIAL_LOG_INFO);
        serial_write("Active framebuffer mode ");
        serial_write_dec(framebuffer->width);
        serial_write("x");
        serial_write_dec(framebuffer->height);
        serial_write("x");
        serial_write_dec(framebuffer->bpp);
        serial_write(" pitch=");
        serial_write_dec(framebuffer->pitch);
        serial_log_end();
    }

    bool framebuffer_ready = uefi_boot
        ? gop_init(framebuffer)
        : framebuffer && vesa_init(framebuffer);
    if (framebuffer_ready) {
        if (drm_init())
            serial_log(
                SERIAL_LOG_INFO,
                "Initialized framebuffer DRM core (vesa-drm0)");
        else
            serial_log(
                SERIAL_LOG_WARN,
                "Could not initialize framebuffer DRM core");
        if (load_system_font())
            serial_log(SERIAL_LOG_INFO, "Loaded Terminus PSF2 system font");
        else
            serial_log(SERIAL_LOG_WARN, "Using built-in fallback font");
        serial_console_reset_cursor();
        serial_console_replay();
        if (quiet_splash_requested)
        {
            if (display_boot_splash())
                serial_log(SERIAL_LOG_INFO, "Quiet boot splash displayed");
            else
                serial_log(
                    SERIAL_LOG_WARN,
                    "Could not display requested quiet boot splash");
        }
    } else {
        serial_log(
            SERIAL_LOG_WARN,
            "Framebuffer unavailable or unsupported"
        );
    }

    /* -----------------------------------------------------
       SYSTEM TESTS
    ----------------------------------------------------- */

    serial_log(SERIAL_LOG_INFO, "Starting system tests");

    if (!tests_run(boot_splash_test_progress)) {
        serial_log(
            SERIAL_LOG_ERROR,
            "VeRsitileOS system tests FAILED"
        );

        halt_forever();
    }
    boot_splash_update_progress(88);

    serial_log(SERIAL_LOG_INFO, "Initializing isolated task manager");

    if (!tasking_init()) {
        serial_log(
            SERIAL_LOG_ERROR,
            "Task manager initialization FAILED"
        );

        halt_forever();
    }
    boot_splash_update_progress(96);

    serial_log(
        SERIAL_LOG_INFO,
        "All system tests completed successfully"
    );

    /* -----------------------------------------------------
       FINISH INITIALIZATION
    ----------------------------------------------------- */

    serial_log(
        SERIAL_LOG_INFO,
        "VeRsitileOS initialization complete"
    );

    boot_splash_update_progress(100);
    tasking_start();
}
