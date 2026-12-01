#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "block.h"
#include "ext2.h"
#include "installer.h"
#include "mbr.h"
#include "serial.h"
#include "syscall.h"
#include "timer.h"
#include "vfs.h"
#include "../../limine/limine-bios-hdd.h"

#define INSTALL_BIOS_START 2048ULL
#define INSTALL_BIOS_SECTORS 32768ULL
#define INSTALL_EFI_BOOT_START 2048ULL
#define INSTALL_BOOT_PARTITION_SECTORS 262144ULL
#define INSTALL_MIN_ROOT_SECTORS 131072ULL
#define INSTALL_SECTOR_ALIGNMENT 2048ULL
#define INSTALL_GPT_RESERVED_END_SECTORS 33ULL
#define INSTALL_COPY_BUFFER_SIZE 8192
#define INSTALL_BOOT_MOUNT "/mnt/installer-boot"
#define INSTALL_ROOT_MOUNT "/mnt/installer-root"
#define INSTALL_SOURCE_BIOS "/system/install/limine-bios.sys"
#define INSTALL_SOURCE_EFI "/system/install/BOOTX64.EFI"
#define INSTALL_SOURCE_CONFIG "/system/install/limine.conf"
#define INSTALL_SOURCE_SPLASH "/usr/local/boot/bootsplash.png"

static uint8_t install_copy_buffer[INSTALL_COPY_BUFFER_SIZE];
static const char *installer_failure_message;
static bool installer_write_batch_active;
static uint32_t installer_write_batch_device;

static bool installer_finish_write_batch(void)
{
    if (!installer_write_batch_active)
        return true;
    installer_write_batch_active = false;
    return block_write_batch_end(installer_write_batch_device);
}

static uint64_t installer_estimated_seconds(
    uint64_t processed,
    uint64_t total,
    uint64_t start_ms
)
{
    uint64_t now_ms = timer_get_milliseconds();
    if (processed < 256 * 1024 || processed >= total ||
        now_ms <= start_ms)
        return SERIAL_INSTALL_ETA_UNKNOWN;
    uint64_t elapsed_ms = now_ms - start_ms;
    if (elapsed_ms < 500)
        return SERIAL_INSTALL_ETA_UNKNOWN;

    uint64_t bytes_per_ms = processed / elapsed_ms;
    if (!bytes_per_ms)
        return SERIAL_INSTALL_ETA_UNKNOWN;
    uint64_t remaining = total > processed ? total - processed : 0;
    uint64_t remaining_ms = remaining / bytes_per_ms;
    if (remaining % bytes_per_ms)
        remaining_ms++;
    return remaining_ms / 1000 + (remaining_ms % 1000 != 0);
}

static void installer_set_extract_status(const char *path)
{
    static const char prefix[] = "Extracting: ";
    char status[96];
    size_t i = 0;
    while (i + 1 < sizeof(status) && i < sizeof(prefix) - 1)
    {
        status[i] = prefix[i];
        i++;
    }
    size_t path_index = 0;
    while (i + 1 < sizeof(status) && path[path_index])
        status[i++] = path[path_index++];
    status[i] = '\0';
    serial_install_progress_status(status);
}

static size_t string_length(const char *text, size_t limit)
{
    size_t length = 0;
    while (length < limit && text[length])
        length++;
    return length;
}

static void memory_copy(void *destination, const void *source, size_t size)
{
    uint8_t *output = destination;
    const uint8_t *input = source;
    for (size_t i = 0; i < size; i++)
        output[i] = input[i];
}

static void memory_move(void *destination, const void *source, size_t size)
{
    uint8_t *output = destination;
    const uint8_t *input = source;
    if (output < input)
    {
        for (size_t i = 0; i < size; i++)
            output[i] = input[i];
    }
    else if (output > input)
    {
        while (size)
        {
            size--;
            output[size] = input[size];
        }
    }
}

static bool string_equal(const char *left, const char *right)
{
    while (*left && *right)
    {
        if (*left++ != *right++)
            return false;
    }
    return *left == '\0' && *right == '\0';
}

static void write_mbr_u32(uint8_t *destination, uint32_t value)
{
    for (uint32_t i = 0; i < 4; i++)
        destination[i] = (uint8_t)(value >> (i * 8));
}

static bool mbr_range_fits(uint64_t start, uint64_t sectors)
{
    return sectors &&
        start <= UINT32_MAX &&
        sectors <= UINT32_MAX &&
        sectors - 1 <= UINT32_MAX - start;
}

static bool create_legacy_mbr(
    uint32_t device_index,
    uint64_t boot_start,
    uint64_t boot_sectors,
    uint64_t root_start,
    uint64_t root_sectors
)
{
    if (!mbr_range_fits(boot_start, boot_sectors) ||
        !mbr_range_fits(root_start, root_sectors))
        return false;

    uint8_t sector[BLOCK_SECTOR_SIZE] = {0};
    uint8_t *boot_partition = sector + 446;
    boot_partition[0] = 0x80;
    boot_partition[1] = 0xFE;
    boot_partition[2] = 0xFF;
    boot_partition[3] = 0xFF;
    boot_partition[4] = 0x0C;
    boot_partition[5] = 0xFE;
    boot_partition[6] = 0xFF;
    boot_partition[7] = 0xFF;
    write_mbr_u32(boot_partition + 8, (uint32_t)boot_start);
    write_mbr_u32(boot_partition + 12, (uint32_t)boot_sectors);

    uint8_t *root_partition = sector + 462;
    root_partition[1] = 0xFE;
    root_partition[2] = 0xFF;
    root_partition[3] = 0xFF;
    root_partition[4] = 0x83;
    root_partition[5] = 0xFE;
    root_partition[6] = 0xFF;
    root_partition[7] = 0xFF;
    write_mbr_u32(root_partition + 8, (uint32_t)root_start);
    write_mbr_u32(root_partition + 12, (uint32_t)root_sectors);
    sector[510] = 0x55;
    sector[511] = 0xAA;
    return block_write(device_index, 0, 1, sector);
}

static bool string_copy(char *destination, size_t capacity, const char *source)
{
    if (!destination || !capacity || !source)
        return false;
    size_t length = string_length(source, capacity);
    if (length == capacity)
        return false;
    for (size_t i = 0; i <= length; i++)
        destination[i] = source[i];
    return true;
}

static bool create_efi_gpt(
    uint32_t device_index,
    uint64_t boot_start,
    uint64_t boot_sectors,
    uint64_t root_start,
    uint64_t root_sectors
)
{
    static const uint8_t efi_system_guid[16] = {
        0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
        0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B
    };
    static const uint8_t linux_filesystem_guid[16] = {
        0xAF, 0x3D, 0xC6, 0x0F, 0x83, 0x84, 0x72, 0x47,
        0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4
    };
    mbr_gpt_partition_t partitions[2] = {0};
    memory_copy(
        partitions[0].type_guid,
        efi_system_guid,
        sizeof(efi_system_guid));
    partitions[0].start_lba = boot_start;
    partitions[0].sector_count = boot_sectors;
    if (!string_copy(
            partitions[0].name,
            sizeof(partitions[0].name),
            "EFI System"))
        return false;

    memory_copy(
        partitions[1].type_guid,
        linux_filesystem_guid,
        sizeof(linux_filesystem_guid));
    partitions[1].start_lba = root_start;
    partitions[1].sector_count = root_sectors;
    if (!string_copy(
            partitions[1].name,
            sizeof(partitions[1].name),
            "VeRsitileOS"))
        return false;

    return mbr_create_gpt(device_index, partitions, 2);
}

static int device_by_name(const char *name)
{
    for (uint32_t i = 0; i < block_device_count(); i++)
    {
        const block_device_t *device = block_device_get(i);
        if (device && string_equal(device->name, name))
            return (int)i;
    }
    return -1;
}

static bool confirmation_matches(
    const os_install_request_t *request,
    const char *device_name
)
{
    static const char prefix[] = "WIPE ";
    size_t out = 0;
    for (size_t i = 0; i < sizeof(prefix) - 1; i++)
    {
        if (request->confirmation[out++] != prefix[i])
            return false;
    }
    for (size_t i = 0; device_name[i]; i++)
    {
        if (request->confirmation[out] != device_name[i])
            return false;
        out++;
    }
    return out < sizeof(request->confirmation) &&
        request->confirmation[out] == '\0';
}

static bool source_file_exists(const char *path)
{
    vfs_file_t file;
    if (vfs_open(path, &file) < 0)
        return false;
    vfs_close_file(&file);
    return true;
}

static bool path_join(
    char *destination,
    size_t capacity,
    const char *parent,
    const char *name
)
{
    size_t parent_length = string_length(parent, capacity);
    size_t name_length = string_length(name, capacity);
    if (!parent_length || parent_length >= capacity ||
        !name_length || name_length >= capacity)
        return false;
    size_t separator = string_equal(parent, "/") ? 0 : 1;
    if (parent_length + separator + name_length >= capacity)
        return false;
    size_t out = 0;
    for (size_t i = 0; i < parent_length; i++)
        destination[out++] = parent[i];
    if (separator)
        destination[out++] = '/';
    for (size_t i = 0; i < name_length; i++)
        destination[out++] = name[i];
    destination[out] = '\0';
    return true;
}

static void report_install_operation_failure(
    const char *action,
    const char *path,
    int64_t error,
    const char *display_message
)
{
    if (!installer_failure_message)
        installer_failure_message = display_message;
    serial_log_begin(SERIAL_LOG_ERROR);
    serial_write("Installer: ");
    serial_write(action);
    serial_write(" ");
    serial_write(path);
    serial_write(" (error ");
    serial_write_dec(error < 0 ? (uint64_t)-error : (uint64_t)error);
    serial_write(")");
    serial_log_end();
}

static bool copy_file(
    const char *source_path,
    const char *destination_path,
    const char *display_message,
    const char *progress_status,
    uint32_t progress_start,
    uint32_t progress_end
)
{
    serial_install_progress_status(progress_status);
    serial_install_progress_update(
        progress_start,
        SERIAL_INSTALL_ETA_UNKNOWN);
    vfs_file_t source;
    vfs_file_t destination;
    int64_t result = vfs_open(source_path, &source);
    if (result < 0)
    {
        report_install_operation_failure(
            "could not open source file",
            source_path,
            result,
            display_message);
        return false;
    }
    result = vfs_open_write(destination_path, true, true, &destination);
    if (result < 0)
    {
        vfs_close_file(&source);
        report_install_operation_failure(
            "could not create destination file",
            destination_path,
            result,
            display_message);
        return false;
    }
    uint64_t copy_start_ms = timer_get_milliseconds();
    uint64_t copied = 0;
    for (;;)
    {
        int64_t count = vfs_read(
            &source, install_copy_buffer, sizeof(install_copy_buffer));
        if (count < 0)
        {
            report_install_operation_failure(
                "could not read source file",
                source_path,
                count,
                display_message);
            vfs_close_file(&destination);
            vfs_close_file(&source);
            return false;
        }
        if (!count)
            break;
        uint64_t written = 0;
        while (written < (uint64_t)count)
        {
            int64_t amount = vfs_write(
                &destination,
                install_copy_buffer + written,
                (uint64_t)count - written);
            if (amount <= 0)
            {
                report_install_operation_failure(
                    "could not write destination file",
                    destination_path,
                    amount,
                    display_message);
                vfs_close_file(&destination);
                vfs_close_file(&source);
                return false;
            }
            written += (uint64_t)amount;
        }
        copied += (uint64_t)count;
        uint32_t progress = progress_end;
        if (source.size && copied < source.size &&
            progress_end > progress_start)
        {
            uint32_t span = progress_end - progress_start;
            uint64_t advance = copied <= UINT64_MAX / span
                ? copied * span / source.size
                : span;
            if (advance > span)
                advance = span;
            progress = progress_start + (uint32_t)advance;
        }
        serial_install_progress_update(
            progress,
            installer_estimated_seconds(
                copied,
                source.size,
                copy_start_ms));
    }
    vfs_close_file(&destination);
    vfs_close_file(&source);
    serial_install_progress_update(
        progress_end,
        SERIAL_INSTALL_ETA_UNKNOWN);
    return true;
}

static bool install_directory(const char *path, const char *display_message)
{
    if (vfs_is_directory(path))
        return true;
    int64_t result = vfs_mkdir(path);
    if (result < 0)
    {
        report_install_operation_failure(
            "could not create directory",
            path,
            result,
            display_message);
        return false;
    }
    return true;
}

static void log_install_path_error(
    const char *action,
    const char *path,
    uint64_t offset
)
{
    if (!installer_failure_message)
        installer_failure_message = action;
    serial_log_begin(SERIAL_LOG_ERROR);
    serial_write("Installer: ");
    serial_write(action);
    serial_write(" ");
    serial_write(path);
    serial_write(" at offset ");
    serial_write_dec(offset);
    serial_log_end();
}

static bool make_directory(const char *path)
{
    if (vfs_is_directory(path))
        return true;
    return vfs_mkdir(path) == 0;
}

static uint64_t tar_octal_value(const uint8_t *field, size_t length)
{
    uint64_t value = 0;
    size_t i = 0;
    while (i < length && (field[i] == ' ' || field[i] == '\0'))
        i++;
    for (; i < length && field[i] >= '0' && field[i] <= '7'; i++)
    {
        uint8_t digit = (uint8_t)(field[i] - '0');
        if (value > (UINT64_MAX - digit) / 8)
            return UINT64_MAX;
        value = value * 8 + digit;
    }
    return value;
}

static bool archive_read_exact(
    vfs_file_t *archive,
    void *buffer,
    uint64_t size
)
{
    uint8_t *output = buffer;
    uint64_t read_count = 0;
    while (read_count < size)
    {
        int64_t amount = vfs_read(
            archive,
            output + read_count,
            size - read_count);
        if (amount <= 0)
            return false;
        read_count += (uint64_t)amount;
    }
    return true;
}

static bool archive_skip(vfs_file_t *archive, uint64_t size)
{
    while (size)
    {
        uint64_t chunk = size < sizeof(install_copy_buffer)
            ? size
            : sizeof(install_copy_buffer);
        if (!archive_read_exact(archive, install_copy_buffer, chunk))
            return false;
        size -= chunk;
    }
    return true;
}

static bool archive_entry_path(
    const uint8_t header[512],
    char relative_path[256]
)
{
    size_t name_length = 0;
    while (name_length < 100 && header[name_length])
        name_length++;
    size_t prefix_length = 0;
    while (prefix_length < 155 && header[345 + prefix_length])
        prefix_length++;
    if (!name_length)
        return false;

    size_t length = 0;
    if (prefix_length)
    {
        if (prefix_length + 1 + name_length >= 256)
            return false;
        memory_copy(relative_path, header + 345, prefix_length);
        length = prefix_length;
        relative_path[length++] = '/';
    }
    else if (name_length >= 256)
        return false;
    memory_copy(relative_path + length, header, name_length);
    length += name_length;
    relative_path[length] = '\0';

    if (relative_path[0] == '/')
        return false;
    while (relative_path[0] == '.' && relative_path[1] == '/')
    {
        size_t remaining = string_length(relative_path + 2, 256);
        if (remaining == 256)
            return false;
        memory_move(relative_path, relative_path + 2, remaining + 1);
    }
    length = string_length(relative_path, 256);
    if (length == 256)
        return false;
    while (length && relative_path[length - 1] == '/')
        relative_path[--length] = '\0';
    if (!length || length >= 256)
        return length == 0;

    size_t component_start = 0;
    for (size_t i = 0; i <= length; i++)
    {
        if (relative_path[i] != '/' && relative_path[i] != '\0')
            continue;
        size_t component_length = i - component_start;
        if (!component_length ||
            (component_length == 1 &&
             relative_path[component_start] == '.') ||
            (component_length == 2 &&
             relative_path[component_start] == '.' &&
             relative_path[component_start + 1] == '.'))
            return false;
        component_start = i + 1;
    }
    return true;
}

static bool ensure_parent_directories(const char *path)
{
    char parent[256];
    size_t length = string_length(path, sizeof(parent));
    if (!length || length >= sizeof(parent))
        return false;
    memory_copy(parent, path, length + 1);
    for (size_t i = 1; i < length; i++)
    {
        if (parent[i] != '/')
            continue;
        parent[i] = '\0';
        if (!make_directory(parent))
            return false;
        parent[i] = '/';
    }
    return true;
}

static bool extract_rootfs_archive(const char *root_mount_path)
{
    static const char archive_path[] = "/system/install/rootfs.tar";
    static uint8_t file_buffer[64 * 1024];
    vfs_file_t archive;
    int64_t open_result = vfs_open(archive_path, &archive);
    if (open_result < 0)
    {
        report_install_operation_failure(
            "could not open rootfs archive",
            archive_path,
            open_result,
            "Could not open rootfs archive");
        return false;
    }

    uint8_t header[512];
    bool success = false;
    uint64_t extraction_start_ms = timer_get_milliseconds();
    while (archive.offset <= archive.size &&
           archive.size - archive.offset >= sizeof(header))
    {
        if (!archive_read_exact(&archive, header, sizeof(header)))
        {
            log_install_path_error(
                "could not read rootfs archive",
                archive_path,
                archive.offset);
            break;
        }
        bool empty = true;
        for (size_t i = 0; i < sizeof(header); i++)
            empty = empty && header[i] == 0;
        if (empty)
        {
            success = true;
            break;
        }

        uint64_t file_mode = tar_octal_value(header + 100, 8);
        uint64_t file_size = tar_octal_value(header + 124, 12);
        uint8_t type = header[156];
        char relative_path[256];
        if (file_mode == UINT64_MAX || file_size == UINT64_MAX ||
            (type != '\0' && type != '0' && type != '5') ||
            (type == '5' && file_size != 0) ||
            !archive_entry_path(header, relative_path))
        {
            log_install_path_error(
                "found invalid rootfs archive entry in",
                archive_path,
                archive.offset - sizeof(header));
            break;
        }

        uint64_t padding = (512 - (file_size & 511)) & 511;
        if (file_size > archive.size - archive.offset ||
            padding > archive.size - archive.offset - file_size)
        {
            log_install_path_error(
                "found truncated rootfs archive entry in",
                archive_path,
                archive.offset - sizeof(header));
            break;
        }

        if (relative_path[0])
        {
            installer_set_extract_status(relative_path);
            char destination_path[256];
            if (!path_join(
                    destination_path,
                    sizeof(destination_path),
                    root_mount_path,
                    relative_path) ||
                !ensure_parent_directories(destination_path))
            {
                log_install_path_error(
                    "could not prepare rootfs entry",
                    relative_path,
                    archive.offset);
                break;
            }

            if (type == '5')
            {
                if (!make_directory(destination_path))
                {
                    log_install_path_error(
                        "could not create rootfs directory",
                        destination_path,
                        archive.offset);
                    break;
                }
                if (vfs_chmod(destination_path, (uint32_t)(file_mode & 0777U)) < 0)
                {
                    log_install_path_error(
                        "could not set rootfs directory permissions",
                        destination_path,
                        archive.offset);
                    break;
                }
            }
            else
            {
                vfs_file_t destination;
                int64_t open_result = vfs_open_write(
                    destination_path, true, true, &destination);
                if (open_result < 0)
                {
                    if (!installer_failure_message)
                        installer_failure_message =
                            "Could not create root filesystem file";
                    serial_log_begin(SERIAL_LOG_ERROR);
                    serial_write("Installer: could not open rootfs file ");
                    serial_write(destination_path);
                    serial_write(" at offset ");
                    serial_write_dec(archive.offset);
                    serial_write(" (error ");
                    serial_write_dec((uint64_t)-open_result);
                    serial_write(")");
                    serial_log_end();
                    break;
                }
                uint64_t remaining = file_size;
                bool file_success = true;
                while (remaining)
                {
                    uint64_t chunk = remaining < sizeof(file_buffer)
                        ? remaining
                        : sizeof(file_buffer);
                    if (!archive_read_exact(&archive, file_buffer, chunk))
                    {
                        log_install_path_error(
                            "could not read payload for",
                            relative_path,
                            archive.offset);
                        file_success = false;
                        break;
                    }
                    uint64_t written = 0;
                    while (written < chunk)
                    {
                        int64_t amount = vfs_write(
                            &destination,
                            file_buffer + written,
                            chunk - written);
                        if (amount <= 0)
                        {
                            log_install_path_error(
                                "could not write rootfs file",
                                destination_path,
                                file_size - remaining + written);
                            file_success = false;
                            break;
                        }
                        written += (uint64_t)amount;
                    }
                    if (!file_success)
                        break;
                    remaining -= chunk;
                    if (archive.size)
                    {
                        uint64_t interval = archive.size / 40;
                        if (archive.size % 40)
                            interval++;
                        if (!interval)
                            interval = 1;
                        uint64_t step = archive.offset / interval;
                        if (step > 40)
                            step = 40;
                        serial_install_progress_update(
                            10 + (uint32_t)step * 2,
                            installer_estimated_seconds(
                                archive.offset,
                                archive.size,
                                extraction_start_ms));
                    }
                }
                vfs_close_file(&destination);
                if (!file_success)
                    break;
                if (vfs_chmod(destination_path, (uint32_t)(file_mode & 0777U)) < 0)
                {
                    log_install_path_error(
                        "could not set rootfs file permissions",
                        destination_path,
                        archive.offset);
                    break;
                }
                if (!archive_skip(&archive, padding))
                {
                    log_install_path_error(
                        "could not skip rootfs archive padding for",
                        relative_path,
                        archive.offset);
                    break;
                }
                continue;
            }
        }

        if (!archive_skip(&archive, file_size + padding))
        {
            log_install_path_error(
                "could not skip rootfs archive entry in",
                archive_path,
                archive.offset);
            break;
        }
    }
    vfs_close_file(&archive);
    if (!success)
        log_install_path_error(
            "rootfs archive extraction did not complete in",
            archive_path,
            archive.offset);
    else
        serial_install_progress_update(90, SERIAL_INSTALL_ETA_UNKNOWN);
    return success;
}

static bool copy_bios_stage(
    uint32_t device_index,
    uint64_t bios_lba,
    uint64_t bios_sectors
)
{
    const size_t image_size = sizeof(binary_limine_hdd_bin_data);
    if (image_size <= BLOCK_SECTOR_SIZE)
        return false;
    uint64_t stage_size = image_size - BLOCK_SECTOR_SIZE;
    uint64_t stage_sectors =
        (stage_size + BLOCK_SECTOR_SIZE - 1) / BLOCK_SECTOR_SIZE;
    if (stage_sectors > bios_sectors)
        return false;

    uint8_t sector[BLOCK_SECTOR_SIZE];
    uint8_t original_mbr[BLOCK_SECTOR_SIZE];
    if (!block_read(device_index, 0, 1, original_mbr))
        return false;
    for (size_t i = 0; i < sizeof(sector); i++)
        sector[i] = binary_limine_hdd_bin_data[i];
    for (uint32_t i = 440; i < 510; i++)
        sector[i] = original_mbr[i];
    for (uint32_t i = 218; i < 224; i++)
        sector[i] = original_mbr[i];
    uint64_t stage2_byte_offset = bios_lba * BLOCK_SECTOR_SIZE;
    for (uint32_t i = 0; i < sizeof(stage2_byte_offset); i++)
        sector[0x1A4 + i] =
            (uint8_t)(stage2_byte_offset >> (i * 8));
    if (!block_write(device_index, 0, 1, sector))
        return false;

    for (uint64_t i = 0; i < stage_sectors; i++)
    {
        for (size_t j = 0; j < sizeof(sector); j++)
        {
            uint64_t image_offset =
                BLOCK_SECTOR_SIZE + i * BLOCK_SECTOR_SIZE + j;
            sector[j] = image_offset < image_size
                ? binary_limine_hdd_bin_data[image_offset]
                : 0;
        }
        if (!block_write(
                device_index,
                bios_lba + i,
                1,
                sector))
            return false;
    }
    return true;
}

static bool install_boot_files(
    bool efi_mode,
    const char *boot_mount_path
)
{
    static const char source_kernel[] =
        "/boot/kernel.elf";
    static const char source_bios_file[] = INSTALL_SOURCE_BIOS;
    static const char source_efi_file[] = INSTALL_SOURCE_EFI;
    static const char source_config[] = INSTALL_SOURCE_CONFIG;
    static const char source_splash[] = INSTALL_SOURCE_SPLASH;
    char boot_directory[256];
    char limine_directory[256];
    char efi_directory[256];
    char efi_boot_directory[256];
    char kernel_destination[256];
    char bios_destination[256];
    char efi_destination[256];
    char config_destination[256];
    char splash_destination[256];

    if (!path_join(
            boot_directory,
            sizeof(boot_directory),
            boot_mount_path,
            "boot") ||
        !path_join(
            limine_directory,
            sizeof(limine_directory),
            boot_directory,
            "limine") ||
        !path_join(
            kernel_destination,
            sizeof(kernel_destination),
            boot_directory,
            "kernel.elf") ||
        !path_join(
            bios_destination,
            sizeof(bios_destination),
            limine_directory,
            "limine-bios.sys") ||
        !path_join(
            splash_destination,
            sizeof(splash_destination),
            limine_directory,
            "bootsplash.png") ||
        !path_join(
            config_destination,
            sizeof(config_destination),
            limine_directory,
            "limine.conf"))
        return false;
    if (efi_mode &&
        (!path_join(
             efi_directory,
             sizeof(efi_directory),
             boot_mount_path,
             "EFI") ||
         !path_join(
             efi_boot_directory,
             sizeof(efi_boot_directory),
             efi_directory,
             "BOOT") ||
         !path_join(
             efi_destination,
             sizeof(efi_destination),
             efi_boot_directory,
             "BOOTX64.EFI")))
        return false;

    serial_install_progress_status(
        efi_mode
            ? "Installing EFI boot files..."
            : "Installing FAT32 boot files...");
    serial_install_progress_update(92, SERIAL_INSTALL_ETA_UNKNOWN);
    if (!install_directory(
            boot_directory,
            "Could not create installed boot directory") ||
        !install_directory(
            limine_directory,
            "Could not create installed Limine directory"))
        return false;
    if (efi_mode &&
        (!install_directory(
             efi_directory,
             "Could not create EFI directory") ||
         !install_directory(
             efi_boot_directory,
             "Could not create EFI fallback boot directory")))
        return false;
    if (!copy_file(
            source_kernel,
            kernel_destination,
            "Could not copy kernel to boot partition",
            efi_mode
                ? "Copying kernel to EFI System Partition..."
                : "Copying kernel to FAT32 boot partition...",
            92,
            94))
        return false;
    if (efi_mode)
    {
        if (!copy_file(
                source_efi_file,
                efi_destination,
                "Could not copy Limine UEFI boot file",
                "Copying Limine UEFI bootloader...",
                94,
                95))
            return false;
    }
    else if (!copy_file(
                 source_bios_file,
                 bios_destination,
                 "Could not copy BIOS boot file to FAT32 partition",
                 "Copying Limine BIOS support to FAT32 boot partition...",
                 94,
                 95))
        return false;
    if (!copy_file(
            source_splash,
            splash_destination,
            "Could not copy boot splash to boot partition",
            "Copying boot splash...",
            95,
            95))
        return false;
    return copy_file(
        source_config,
        config_destination,
        "Could not write boot partition Limine configuration",
        efi_mode
            ? "Writing EFI Limine configuration..."
            : "Writing FAT32 boot partition Limine configuration...",
        95,
        95);
}

static size_t append_decimal(
    char *destination,
    size_t position,
    uint32_t value
)
{
    char digits[10];
    size_t count = 0;
    do
    {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value && count < sizeof(digits));
    while (count)
        destination[position++] = digits[--count];
    return position;
}

static bool partition_mount_path(
    const mbr_partition_t *partition,
    char *path,
    size_t capacity
)
{
    const block_device_t *device = partition
        ? block_device_get(partition->device_index)
        : NULL;
    if (!device || !path || capacity < sizeof("/mnt/"))
        return false;

    size_t position = 0;
    static const char prefix[] = "/mnt/";
    for (size_t i = 0; i < sizeof(prefix) - 1; i++)
        path[position++] = prefix[i];
    size_t name_length =
        string_length(device->name, sizeof(device->name));
    if (!name_length || position + name_length >= capacity)
        return false;
    memory_copy(path + position, device->name, name_length);
    position += name_length;
    if (partition->number)
    {
        if (position + 2 >= capacity)
            return false;
        path[position++] = 'p';
        position = append_decimal(path, position, partition->number);
        if (position >= capacity)
            return false;
    }
    path[position] = '\0';
    return true;
}

static bool partition_is_ext2(const mbr_partition_t *partition)
{
    static const uint8_t linux_filesystem_guid[16] = {
        0xAF, 0x3D, 0xC6, 0x0F, 0x83, 0x84, 0x72, 0x47,
        0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4
    };
    if (!partition)
        return false;
    if (!partition->gpt)
        return partition->type == 0x83;
    for (size_t i = 0; i < sizeof(linux_filesystem_guid); i++)
    {
        if (partition->type_guid[i] != linux_filesystem_guid[i])
            return false;
    }
    return true;
}

static bool partition_is_efi_system(const mbr_partition_t *partition)
{
    static const uint8_t efi_system_guid[16] = {
        0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
        0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B
    };
    if (!partition || !partition->gpt)
        return false;
    for (size_t i = 0; i < sizeof(efi_system_guid); i++)
    {
        if (partition->type_guid[i] != efi_system_guid[i])
            return false;
    }
    return true;
}

static bool path_exists_below(const char *mount_path, const char *relative)
{
    char path[256];
    return path_join(path, sizeof(path), mount_path, relative) &&
        source_file_exists(path);
}

static bool find_installed_target(
    const char *root_mount_path,
    const mbr_partition_t **root_partition,
    const mbr_partition_t **boot_partition,
    char boot_mount_path[256],
    bool *efi_mode
)
{
    const mbr_partition_t *root = NULL;
    uint32_t partition_count = mbr_partition_count();
    for (uint32_t i = 0; i < partition_count; i++)
    {
        const mbr_partition_t *partition = mbr_partition_get(i);
        char candidate_path[256];
        if (!partition_is_ext2(partition) ||
            !partition_mount_path(
                partition,
                candidate_path,
                sizeof(candidate_path)) ||
            !string_equal(candidate_path, root_mount_path))
            continue;
        root = partition;
        break;
    }
    if (!root || vfs_root_uses_device(root->device_index) ||
        !path_exists_below(root_mount_path, "etc/system/systemd/main.cfg") ||
        !path_exists_below(root_mount_path, "boot/kernel.elf"))
        return false;

    bool is_efi = root->gpt;
    uint64_t expected_boot_start;
    uint64_t expected_root_start;
    if (is_efi)
    {
        expected_boot_start = INSTALL_EFI_BOOT_START;
        expected_root_start = INSTALL_EFI_BOOT_START +
            INSTALL_BOOT_PARTITION_SECTORS;
    }
    else
    {
        expected_boot_start = INSTALL_BIOS_START + INSTALL_BIOS_SECTORS;
        expected_root_start = expected_boot_start +
            INSTALL_BOOT_PARTITION_SECTORS;
    }
    if (root->start_lba != expected_root_start)
        return false;

    const mbr_partition_t *boot = NULL;
    for (uint32_t i = 0; i < partition_count; i++)
    {
        const mbr_partition_t *candidate = mbr_partition_get(i);
        if (!candidate ||
            candidate->device_index != root->device_index ||
            candidate->start_lba != expected_boot_start ||
            candidate->sector_count != INSTALL_BOOT_PARTITION_SECTORS)
            continue;
        bool matches_mode = is_efi
            ? partition_is_efi_system(candidate)
            : !candidate->gpt &&
                (candidate->type == 0x0B || candidate->type == 0x0C);
        if (!matches_mode)
            continue;
        if (boot)
            return false;
        boot = candidate;
    }
    if (!boot ||
        !partition_mount_path(boot, boot_mount_path, 256) ||
        !vfs_is_directory(boot_mount_path))
        return false;

    *root_partition = root;
    *boot_partition = boot;
    *efi_mode = is_efi;
    return true;
}

static bool maintenance_confirmation_matches(
    const os_maintenance_request_t *request,
    const char *prefix
)
{
    size_t position = 0;
    while (*prefix)
    {
        if (request->confirmation[position++] != *prefix++)
            return false;
    }
    const char *root_path = request->root_mount_path;
    while (*root_path)
    {
        if (request->confirmation[position++] != *root_path++)
            return false;
    }
    return position < sizeof(request->confirmation) &&
        request->confirmation[position] == '\0';
}

static int64_t installer_abort(int64_t error, const char *message)
{
    if (!installer_finish_write_batch())
    {
        serial_log(
            SERIAL_LOG_ERROR,
            "Installer: could not flush target disk after failure");
        if (!installer_failure_message)
            installer_failure_message = "Could not flush target disk";
    }
    if (!installer_failure_message)
        installer_failure_message = message;
    serial_log(SERIAL_LOG_ERROR, installer_failure_message);
    serial_install_progress_error(installer_failure_message);
    return error;
}

int64_t installer_run(const os_install_request_t *request)
{
    if (!request)
        return -SYSCALL_EINVAL;
    size_t device_name_length =
        string_length(request->device, sizeof(request->device));
    if (!device_name_length ||
        device_name_length == sizeof(request->device))
        return -SYSCALL_EINVAL;
    int device_index = device_by_name(request->device);
    if (device_index < 0)
        return -SYSCALL_ENODEV;
    const block_device_t *device =
        block_device_get((uint32_t)device_index);
    if (!device || !device->writable ||
        device->sector_size != BLOCK_SECTOR_SIZE)
        return -SYSCALL_EROFS;
    if (request->mode != OS_INSTALL_MODE_LEGACY_BIOS &&
        request->mode != OS_INSTALL_MODE_EFI)
        return -SYSCALL_EINVAL;
    if (!confirmation_matches(request, device->name))
        return -SYSCALL_EPERM;
    if (vfs_root_uses_device((uint32_t)device_index))
        return -SYSCALL_EBUSY;

    bool efi_mode = request->mode == OS_INSTALL_MODE_EFI;
    uint64_t boot_start = efi_mode
        ? INSTALL_EFI_BOOT_START
        : INSTALL_BIOS_START + INSTALL_BIOS_SECTORS;
    if (!efi_mode)
        boot_start = (boot_start + INSTALL_SECTOR_ALIGNMENT - 1) &
            ~(INSTALL_SECTOR_ALIGNMENT - 1);
    uint64_t root_start = boot_start + INSTALL_BOOT_PARTITION_SECTORS;
    root_start = (root_start + INSTALL_SECTOR_ALIGNMENT - 1) &
        ~(INSTALL_SECTOR_ALIGNMENT - 1);
    uint64_t root_sectors;
    if (efi_mode)
    {
        if (device->sector_count <
            root_start + INSTALL_MIN_ROOT_SECTORS +
                INSTALL_GPT_RESERVED_END_SECTORS)
            return -SYSCALL_ENOSPC;
        root_sectors =
            device->sector_count - root_start -
            INSTALL_GPT_RESERVED_END_SECTORS;
    }
    else
    {
        if (device->sector_count <= root_start)
            return -SYSCALL_ENOSPC;
        root_sectors = device->sector_count - root_start;
        uint64_t max_mbr_sectors =
            (uint64_t)UINT32_MAX - root_start + 1;
        if (root_sectors > max_mbr_sectors)
            root_sectors = max_mbr_sectors;
    }
    if (root_sectors < INSTALL_MIN_ROOT_SECTORS)
        return -SYSCALL_ENOSPC;

    installer_failure_message = NULL;
    serial_install_progress_begin();
    if (!source_file_exists("/boot/kernel.elf"))
        return installer_abort(
            -SYSCALL_ENOENT,
            "Missing installer source /boot/kernel.elf");
    if (!efi_mode && !source_file_exists(INSTALL_SOURCE_BIOS))
        return installer_abort(
            -SYSCALL_ENOENT,
            "Missing installer source /system/install/limine-bios.sys");
    if (efi_mode && !source_file_exists(INSTALL_SOURCE_EFI))
        return installer_abort(
            -SYSCALL_ENOENT,
            "Missing installer source /system/install/BOOTX64.EFI");
    if (!source_file_exists(INSTALL_SOURCE_CONFIG))
        return installer_abort(
            -SYSCALL_ENOENT,
            "Missing installer source /system/install/limine.conf");
    if (!source_file_exists("/system/install/rootfs.tar"))
        return installer_abort(
            -SYSCALL_ENOENT,
            "Missing installer source /system/install/rootfs.tar");

    serial_log(SERIAL_LOG_WARN, "Installer: wiping selected disk after confirmation");
    serial_install_progress_status("Preparing target disk...");
    installer_write_batch_active = false;
    installer_write_batch_device = (uint32_t)device_index;
    if (!block_write_batch_begin(installer_write_batch_device))
        return installer_abort(
            -SYSCALL_EIO,
            "Could not start target disk write batch");
    installer_write_batch_active = true;
    if (!vfs_unmount_device_partitions((uint32_t)device_index))
        return installer_abort(
            -SYSCALL_EBUSY,
            "Could not unmount selected disk");
    serial_install_progress_update(2, SERIAL_INSTALL_ETA_UNKNOWN);

    bool partition_table_created = efi_mode
        ? create_efi_gpt(
              (uint32_t)device_index,
              boot_start,
              INSTALL_BOOT_PARTITION_SECTORS,
              root_start,
              root_sectors)
        : create_legacy_mbr(
              (uint32_t)device_index,
              boot_start,
              INSTALL_BOOT_PARTITION_SECTORS,
              root_start,
              root_sectors);
    if (!partition_table_created)
        return installer_abort(
            -SYSCALL_EIO,
            "Could not create disk partition table");
    serial_install_progress_update(4, SERIAL_INSTALL_ETA_UNKNOWN);
    serial_log(SERIAL_LOG_INFO, "Installer: partition table created");
    serial_log(
        SERIAL_LOG_INFO,
        efi_mode
            ? "Installer: formatting EFI System Partition"
            : "Installer: formatting FAT32 boot partition");
    serial_install_progress_status(
        efi_mode
            ? "Formatting EFI System Partition..."
            : "Formatting FAT32 boot partition...");
    if (!fat32_format(
            (uint32_t)device_index,
            boot_start,
            INSTALL_BOOT_PARTITION_SECTORS,
            "VERSITILEOS"))
        return installer_abort(
            -SYSCALL_EIO,
            efi_mode
                ? "Could not format EFI System Partition"
                : "Could not format FAT32 boot partition");
    serial_install_progress_update(6, SERIAL_INSTALL_ETA_UNKNOWN);
    serial_log(SERIAL_LOG_INFO, "Installer: formatting ext2 system partition");
    serial_install_progress_status("Formatting root filesystem...");
    if (!ext2_format(
            (uint32_t)device_index,
            root_start,
            root_sectors,
            "VeRsitileOS"))
        return installer_abort(
            -SYSCALL_EIO,
            "Could not format root partition");
    serial_install_progress_update(8, SERIAL_INSTALL_ETA_UNKNOWN);
    if (!efi_mode)
    {
        serial_log(SERIAL_LOG_INFO, "Installer: installing BIOS boot code");
        serial_install_progress_status("Installing BIOS boot code...");
        if (!copy_bios_stage(
                (uint32_t)device_index,
                INSTALL_BIOS_START,
                INSTALL_BIOS_SECTORS))
            return installer_abort(
                -SYSCALL_EIO,
                "Could not install BIOS boot code");
    }
    serial_install_progress_update(10, SERIAL_INSTALL_ETA_UNKNOWN);

    char root_mount_path[64];
    if (!string_copy(
            root_mount_path,
            sizeof(root_mount_path),
            INSTALL_ROOT_MOUNT))
        return installer_abort(
            -SYSCALL_EINVAL,
            "Could not prepare installer mount paths");
    if (!vfs_mount_ext2_partition(
            (uint32_t)device_index,
            root_start,
            root_sectors,
            root_mount_path))
        return installer_abort(
            -SYSCALL_EIO,
            "Could not mount root partition");
    if (!vfs_mount_fat32_partition(
            (uint32_t)device_index,
            boot_start,
            INSTALL_BOOT_PARTITION_SECTORS,
            INSTALL_BOOT_MOUNT))
    {
        if (!vfs_unmount_ext2(root_mount_path))
            serial_log(
                SERIAL_LOG_ERROR,
                "Installer: failed to unmount root after boot mount failure");
        return installer_abort(
            -SYSCALL_EIO,
            efi_mode
                ? "Could not mount EFI System Partition"
                : "Could not mount FAT32 boot partition");
    }

    serial_log(SERIAL_LOG_INFO, "Installer: extracting installed root filesystem");
    static const char *const installed_directories[] = {
        INSTALL_ROOT_MOUNT "/dev",
        INSTALL_ROOT_MOUNT "/proc",
        INSTALL_ROOT_MOUNT "/sys",
        INSTALL_ROOT_MOUNT "/tmp",
        INSTALL_ROOT_MOUNT "/mnt",
        INSTALL_ROOT_MOUNT "/var"
    };
    bool success = extract_rootfs_archive(INSTALL_ROOT_MOUNT);
    for (size_t i = 0;
         success &&
         i < sizeof(installed_directories) / sizeof(installed_directories[0]);
         i++)
    {
        if (!make_directory(installed_directories[i]))
        {
            log_install_path_error(
                "could not create installed system directory",
                installed_directories[i],
                0);
            success = false;
        }
    }
    if (success)
        success = install_boot_files(efi_mode, INSTALL_BOOT_MOUNT);
    if (!success)
        serial_log(
            SERIAL_LOG_ERROR,
            "Installer: root filesystem preparation failed");
    if (success)
        serial_log(
            SERIAL_LOG_INFO,
            efi_mode
                ? "Installer: installed UEFI boot files"
                : "Installer: installed legacy BIOS boot files");
    bool root_unmounted = vfs_unmount_ext2(root_mount_path);
    bool boot_unmounted = vfs_unmount_fat32(INSTALL_BOOT_MOUNT);
    bool disk_flushed = installer_finish_write_batch();
    if (!root_unmounted)
        serial_log(SERIAL_LOG_ERROR, "Installer: failed to sync root partition");
    if (!boot_unmounted)
        serial_log(
            SERIAL_LOG_ERROR,
            efi_mode
                ? "Installer: failed to sync EFI System Partition"
                : "Installer: failed to sync FAT32 boot partition");
    if (!disk_flushed)
        serial_log(SERIAL_LOG_ERROR, "Installer: failed to flush target disk");
    if (!success || !root_unmounted || !boot_unmounted || !disk_flushed)
    {
        const char *message = installer_failure_message;
        if (!message)
        {
            if (!root_unmounted)
                message = "Could not sync root partition";
            else if (!boot_unmounted)
                message = "Could not sync FAT32 boot partition";
            else if (!disk_flushed)
                message = "Could not flush target disk";
            else
                message = "Root filesystem preparation failed";
        }
        return installer_abort(-SYSCALL_EIO, message);
    }

    serial_log(SERIAL_LOG_INFO, "Installer: installation completed");
    serial_install_progress_status("Installation complete.");
    serial_install_progress_complete();
    return 0;
}

int64_t installer_maintenance_run(
    const os_maintenance_request_t *request
)
{
    if (!request)
        return -SYSCALL_EINVAL;
    size_t root_path_length =
        string_length(request->root_mount_path,
                      sizeof(request->root_mount_path));
    if (!root_path_length ||
        root_path_length == sizeof(request->root_mount_path))
        return -SYSCALL_EINVAL;

    const char *confirmation_prefix;
    bool update = request->operation == OS_MAINTENANCE_UPDATE_DISK;
    if (update)
        confirmation_prefix = "UPDATE ";
    else if (request->operation == OS_MAINTENANCE_REPAIR_BOOTLOADER)
        confirmation_prefix = "REPAIR ";
    else
        return -SYSCALL_EINVAL;
    if (!maintenance_confirmation_matches(request, confirmation_prefix))
        return -SYSCALL_EPERM;

    const mbr_partition_t *root_partition = NULL;
    const mbr_partition_t *boot_partition = NULL;
    char boot_mount_path[256];
    bool efi_mode = false;
    if (!find_installed_target(
            request->root_mount_path,
            &root_partition,
            &boot_partition,
            boot_mount_path,
            &efi_mode))
        return -SYSCALL_ENOENT;

    const block_device_t *device =
        block_device_get(root_partition->device_index);
    if (!device || !device->writable ||
        device->sector_size != BLOCK_SECTOR_SIZE)
        return -SYSCALL_EROFS;
    if (!source_file_exists("/boot/kernel.elf") ||
        !source_file_exists(INSTALL_SOURCE_CONFIG) ||
        (efi_mode && !source_file_exists(INSTALL_SOURCE_EFI)) ||
        (!efi_mode && !source_file_exists(INSTALL_SOURCE_BIOS)))
        return -SYSCALL_ENOENT;
    if (!source_file_exists("/system/install/rootfs.tar"))
        return -SYSCALL_ENOENT;

    installer_failure_message = NULL;
    installer_write_batch_active = false;
    installer_write_batch_device = root_partition->device_index;
    serial_install_progress_begin();
    serial_log_begin(SERIAL_LOG_WARN);
    serial_write(update
        ? "Live update requested for "
        : "Live bootloader repair requested for ");
    serial_write(request->root_mount_path);
    serial_log_end();
    if (!block_write_batch_begin(installer_write_batch_device))
        return installer_abort(
            -SYSCALL_EIO,
            "Could not start maintenance write batch");
    installer_write_batch_active = true;

    bool success = true;
    if (update)
    {
        serial_install_progress_status("Updating installed system...");
        serial_install_progress_update(5, SERIAL_INSTALL_ETA_UNKNOWN);
        success = extract_rootfs_archive(request->root_mount_path);
        if (success)
        {
            static const char *const runtime_directories[] = {
                "dev", "proc", "sys", "tmp", "mnt", "var"
            };
            for (size_t i = 0;
                 success &&
                 i < sizeof(runtime_directories) /
                     sizeof(runtime_directories[0]);
                 i++)
            {
                char path[256];
                if (!path_join(
                        path,
                        sizeof(path),
                        request->root_mount_path,
                        runtime_directories[i]) ||
                    !make_directory(path))
                    success = false;
            }
        }
    }

    if (success && !efi_mode)
    {
        serial_install_progress_status("Repairing BIOS boot code...");
        if (boot_partition->start_lba !=
                INSTALL_BIOS_START + INSTALL_BIOS_SECTORS ||
            !copy_bios_stage(
                root_partition->device_index,
                INSTALL_BIOS_START,
                INSTALL_BIOS_SECTORS))
        {
            installer_failure_message =
                "Could not repair BIOS boot code";
            success = false;
        }
    }
    if (success)
    {
        serial_install_progress_update(90, SERIAL_INSTALL_ETA_UNKNOWN);
        success = install_boot_files(efi_mode, boot_mount_path);
    }

    if (!success && !installer_failure_message)
        installer_failure_message =
            update ? "Installed system update failed"
                   : "Bootloader repair failed";
    bool disk_flushed = installer_finish_write_batch();
    if (!disk_flushed)
    {
        serial_log(
            SERIAL_LOG_ERROR,
            "Maintenance operation could not flush target disk");
        if (!installer_failure_message)
            installer_failure_message =
                "Could not flush target disk after maintenance";
        success = false;
    }
    if (!success)
        return installer_abort(
            -SYSCALL_EIO,
            installer_failure_message);

    serial_log(
        SERIAL_LOG_INFO,
        update ? "Live system update completed"
               : "Live bootloader repair completed");
    serial_install_progress_status(
        update ? "System update complete."
               : "Bootloader repair complete.");
    serial_install_progress_complete();
    return 0;
}
