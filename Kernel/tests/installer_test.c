#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "block.h"
#include "ext2.h"
#include "fat32.h"
#include "installer.h"
#include "mbr.h"
#include "serial.h"
#include "timer.h"
#include "vfs.h"

extern const uint8_t binary_limine_hdd_bin_data[];

#define TEST_DISK_SECTORS 600000U
#define TEST_BOOT_PARTITION_START 34816U
#define TEST_BOOT_PARTITION_SECTORS 262144U
#define TEST_ROOT_PARTITION_START 296960U
#define TEST_EFI_PARTITION_START 2048U
#define TEST_EFI_ROOT_PARTITION_START 264192U
#define TEST_GPT_RESERVED_END_SECTORS 33U
#define TEST_NODE_LIMIT 192
#define TEST_NODE_DATA 16384
#define TEST_STORED_SECTOR_LIMIT 512

static const char test_limine_config[] =
    "timeout: 0\n"
    "default_entry: 1\n"
    "\n"
    "/VeRsitileOS\n"
    "protocol: limine\n"
    "path: boot():/boot/kernel.elf\n"
    "cmdline: root=VeRsitileOS\n";

typedef struct
{
    bool used;
    bool directory;
    char path[256];
    uint8_t data[TEST_NODE_DATA];
    uint64_t size;
} test_node_t;

typedef struct
{
    bool used;
    uint64_t lba;
    uint8_t data[BLOCK_SECTOR_SIZE];
} test_sector_t;

static test_node_t nodes[TEST_NODE_LIMIT];
static test_sector_t stored_sectors[TEST_STORED_SECTOR_LIMIT];
static uint32_t stored_sector_count;
static block_device_t test_device = {
    .name = "vd0",
    .sector_count = TEST_DISK_SECTORS,
    .sector_size = BLOCK_SECTOR_SIZE,
    .writable = true
};
static uint32_t fat_format_count;
static uint32_t fat_mount_count;
static uint64_t expected_fat_partition_start = TEST_BOOT_PARTITION_START;
static uint64_t fat_partition_start;
static uint64_t expected_fat_partition_sectors =
    TEST_BOOT_PARTITION_SECTORS;
static uint64_t fat_partition_sectors;
static uint32_t ext2_format_count;
static uint64_t ext2_partition_start;
static uint64_t ext2_partition_sectors;
static uint64_t ext2_mount_start;
static uint64_t ext2_mount_sectors;
static uint32_t progress_percent;
static uint32_t write_batch_begin_count;
static uint32_t write_batch_end_count;
static uint32_t gpt_partition_count;
static mbr_gpt_partition_t gpt_partitions[2];
static uint32_t detected_partition_count;
static mbr_partition_t detected_partitions[2];
static bool progress_started;
static bool progress_failed;
static bool progress_completed;

static int fail(const char *message)
{
    fprintf(stderr, "installer test failed: %s\n", message);
    return 1;
}

static int node_find(const char *path)
{
    for (uint32_t i = 0; i < TEST_NODE_LIMIT; i++)
    {
        if (nodes[i].used && strcmp(nodes[i].path, path) == 0)
            return (int)i;
    }
    return -1;
}

static int node_create(const char *path, bool directory)
{
    int existing = node_find(path);
    if (existing >= 0)
        return nodes[existing].directory == directory ? existing : -1;
    for (uint32_t i = 0; i < TEST_NODE_LIMIT; i++)
    {
        if (nodes[i].used)
            continue;
        size_t length = strlen(path);
        if (!length || length >= sizeof(nodes[i].path))
            return -1;
        nodes[i].used = true;
        nodes[i].directory = directory;
        memcpy(nodes[i].path, path, length + 1);
        return (int)i;
    }
    return -1;
}

static bool path_parent(const char *path, char parent[256])
{
    size_t length = strlen(path);
    if (length <= 1)
        return false;
    size_t end = length;
    while (end > 1 && path[end - 1] != '/')
        end--;
    size_t parent_length = end == 1 ? 1 : end - 1;
    memcpy(parent, path, parent_length);
    parent[parent_length] = '\0';
    return true;
}

static bool add_directory(const char *path)
{
    if (strcmp(path, "/") == 0)
        return node_create("/", true) >= 0;
    char parent[256];
    if (!path_parent(path, parent))
        return false;
    int parent_index = node_find(parent);
    return parent_index >= 0 && nodes[parent_index].directory &&
        node_create(path, true) >= 0;
}

static bool add_file(const char *path, const char *contents)
{
    char parent[256];
    if (!path_parent(path, parent))
        return false;
    int parent_index = node_find(parent);
    int file_index = node_create(path, false);
    if (parent_index < 0 || !nodes[parent_index].directory ||
        file_index < 0)
        return false;
    size_t size = strlen(contents);
    if (size > sizeof(nodes[file_index].data))
        return false;
    memcpy(nodes[file_index].data, contents, size);
    nodes[file_index].size = size;
    return true;
}

static bool write_tar_octal(uint8_t *field, size_t length, uint64_t value)
{
    if (!field || length < 2)
        return false;
    field[length - 1] = '\0';
    for (size_t i = length - 1; i > 0; i--)
    {
        field[i - 1] = (uint8_t)('0' + value % 8);
        value /= 8;
    }
    return value == 0;
}

static bool append_tar_entry(
    uint8_t *archive,
    size_t capacity,
    size_t *offset,
    const char *path,
    const char *contents,
    bool directory
)
{
    uint8_t header[512] = {0};
    size_t path_length = strlen(path);
    size_t content_length = contents ? strlen(contents) : 0;
    if (!path_length || path_length >= 100 ||
        (!directory && content_length > capacity))
        return false;
    memcpy(header, path, path_length);
    memcpy(header + 100, directory ? "0000755" : "0000644", 7);
    memcpy(header + 108, "0000000", 7);
    memcpy(header + 116, "0000000", 7);
    if (!write_tar_octal(header + 124, 12, content_length))
        return false;
    memcpy(header + 136, "00000000000", 11);
    header[156] = directory ? '5' : '0';
    memcpy(header + 257, "ustar", 5);
    memcpy(header + 263, "00", 2);
    memset(header + 148, ' ', 8);
    unsigned checksum = 0;
    for (size_t i = 0; i < sizeof(header); i++)
        checksum += header[i];
    if (!write_tar_octal(header + 148, 7, checksum))
        return false;
    header[154] = '\0';
    header[155] = ' ';

    uint64_t padded_content =
        (content_length + 511U) & ~(uint64_t)511U;
    if (*offset > capacity ||
        sizeof(header) + padded_content > capacity - *offset)
        return false;
    memcpy(archive + *offset, header, sizeof(header));
    *offset += sizeof(header);
    if (content_length)
        memcpy(archive + *offset, contents, content_length);
    memset(archive + *offset + content_length, 0,
        (size_t)(padded_content - content_length));
    *offset += (size_t)padded_content;
    return true;
}

static bool add_rootfs_archive(void)
{
    uint8_t archive[TEST_NODE_DATA] = {0};
    size_t offset = 0;
    static const struct
    {
        const char *path;
        const char *contents;
        bool directory;
    } entries[] = {
        { "./", NULL, true },
        { "./bin/", NULL, true },
        { "./bin/terminal", "installed terminal", false },
        { "./etc/", NULL, true },
        { "./etc/system/", NULL, true },
        { "./etc/system/desktop", "Unknown / terminal\n", false },
        { "./etc/system/os_name", "VeRsitileOS\n", false },
        { "./etc/system/users/", NULL, true },
        { "./home/", NULL, true },
        { "./tmp/", NULL, true },
        { "./tmp/live-temporary-file", "from rootfs archive", false }
    };
    for (size_t i = 0; i < sizeof(entries) / sizeof(entries[0]); i++)
    {
        if (!append_tar_entry(
                archive,
                sizeof(archive),
                &offset,
                entries[i].path,
                entries[i].contents,
                entries[i].directory))
            return false;
    }
    if (offset > sizeof(archive) - 1024)
        return false;
    memset(archive + offset, 0, 1024);
    offset += 1024;
    if (!add_directory("/system") ||
        !add_directory("/system/install"))
        return false;
    int archive_node = node_create("/system/install/rootfs.tar", false);
    if (archive_node < 0 || offset > sizeof(nodes[archive_node].data))
        return false;
    memcpy(nodes[archive_node].data, archive, offset);
    nodes[archive_node].size = offset;
    return true;
}

static bool direct_child(
    const char *parent,
    const char *path,
    char name[256]
)
{
    size_t parent_length = strlen(parent);
    const char *remainder;
    if (strcmp(parent, "/") == 0)
    {
        if (path[0] != '/')
            return false;
        remainder = path + 1;
    }
    else
    {
        if (strncmp(parent, path, parent_length) != 0 ||
            path[parent_length] != '/')
            return false;
        remainder = path + parent_length + 1;
    }
    if (!*remainder || strchr(remainder, '/'))
        return false;
    strcpy(name, remainder);
    return true;
}

const block_device_t *block_device_get(uint32_t index)
{
    return index == 0 ? &test_device : NULL;
}

uint32_t block_device_count(void)
{
    return 1;
}

uint32_t mbr_partition_count(void)
{
    return detected_partition_count;
}

const mbr_partition_t *mbr_partition_get(uint32_t index)
{
    return index < detected_partition_count
        ? &detected_partitions[index]
        : NULL;
}

bool block_write_batch_begin(uint32_t index)
{
    if (index)
        return false;
    write_batch_begin_count++;
    return true;
}

bool block_write_batch_end(uint32_t index)
{
    if (index)
        return false;
    write_batch_end_count++;
    return true;
}

uint64_t timer_get_milliseconds(void)
{
    static uint64_t milliseconds;
    milliseconds += 10;
    return milliseconds;
}

bool block_read(uint32_t index, uint64_t lba, uint32_t count, void *buffer)
{
    if (index || !count || !buffer ||
        lba >= test_device.sector_count ||
        count > test_device.sector_count - lba)
        return false;
    uint8_t *output = buffer;
    for (uint32_t sector = 0; sector < count; sector++)
    {
        bool found = false;
        for (uint32_t i = 0; i < stored_sector_count; i++)
        {
            if (stored_sectors[i].used &&
                stored_sectors[i].lba == lba + sector)
            {
                memcpy(
                    output + (size_t)sector * BLOCK_SECTOR_SIZE,
                    stored_sectors[i].data,
                    BLOCK_SECTOR_SIZE);
                found = true;
                break;
            }
        }
        if (!found)
            memset(
                output + (size_t)sector * BLOCK_SECTOR_SIZE,
                0,
                BLOCK_SECTOR_SIZE);
    }
    return true;
}

bool block_write(
    uint32_t index,
    uint64_t lba,
    uint32_t count,
    const void *buffer
)
{
    if (index || !count || !buffer ||
        lba >= test_device.sector_count ||
        count > test_device.sector_count - lba)
        return false;
    const uint8_t *input = buffer;
    for (uint32_t sector = 0; sector < count; sector++)
    {
        uint64_t target = lba + sector;
        uint32_t slot = TEST_STORED_SECTOR_LIMIT;
        for (uint32_t i = 0; i < stored_sector_count; i++)
        {
            if (stored_sectors[i].used &&
                stored_sectors[i].lba == target)
            {
                slot = i;
                break;
            }
        }
        if (slot == TEST_STORED_SECTOR_LIMIT)
        {
            if (stored_sector_count == TEST_STORED_SECTOR_LIMIT)
                return false;
            slot = stored_sector_count++;
            stored_sectors[slot].used = true;
            stored_sectors[slot].lba = target;
        }
        memcpy(
            stored_sectors[slot].data,
            input + (size_t)sector * BLOCK_SECTOR_SIZE,
            BLOCK_SECTOR_SIZE);
    }
    return true;
}

bool mbr_create_gpt(
    uint32_t device_index,
    const mbr_gpt_partition_t *partitions,
    uint32_t partition_count
)
{
    if (device_index || !partitions || partition_count != 2)
        return false;
    memcpy(gpt_partitions, partitions, sizeof(gpt_partitions));
    gpt_partition_count = partition_count;
    return true;
}

bool fat32_format(
    uint32_t device_index,
    uint64_t partition_lba,
    uint64_t partition_sectors,
    const char *label
)
{
    if (device_index ||
        partition_lba != expected_fat_partition_start ||
        partition_sectors != expected_fat_partition_sectors ||
        strcmp(label, "VERSITILEOS") != 0)
        return false;
    fat_format_count++;
    return true;
}

const char *fat32_format_error(void)
{
    return NULL;
}

bool ext2_format(
    uint32_t device_index,
    uint64_t partition_lba,
    uint64_t partition_sectors,
    const char *label
)
{
    if (device_index || !partition_lba || !partition_sectors ||
        strcmp(label, "VeRsitileOS") != 0)
        return false;
    ext2_format_count++;
    ext2_partition_start = partition_lba;
    ext2_partition_sectors = partition_sectors;
    return true;
}

void fat32_unmount(fat32_volume_t *volume)
{
    (void)volume;
}

void ext2_unmount(ext2_volume_t *volume)
{
    (void)volume;
}

bool vfs_root_uses_device(uint32_t device_index)
{
    (void)device_index;
    return false;
}

bool vfs_unmount_device_partitions(uint32_t device_index)
{
    return device_index == 0;
}

bool vfs_mount_ext2_partition(
    uint32_t device_index,
    uint64_t partition_lba,
    uint64_t partition_sectors,
    const char *mount_path
)
{
    (void)device_index;
    ext2_mount_start = partition_lba;
    ext2_mount_sectors = partition_sectors;
    return add_directory(mount_path);
}

bool vfs_mount_fat32_partition(
    uint32_t device_index,
    uint64_t partition_lba,
    uint64_t partition_sectors,
    const char *mount_path
)
{
    (void)device_index;
    fat_partition_start = partition_lba;
    fat_partition_sectors = partition_sectors;
    fat_mount_count++;
    return add_directory(mount_path);
}

bool vfs_unmount_ext2(const char *mount_path)
{
    (void)mount_path;
    return true;
}

bool vfs_unmount_fat32(const char *mount_path)
{
    (void)mount_path;
    return true;
}

bool vfs_is_directory(const char *path)
{
    int index = node_find(path);
    return index >= 0 && nodes[index].directory;
}

int64_t vfs_mkdir(const char *path)
{
    return add_directory(path) ? 0 : -1;
}

int64_t vfs_open(const char *path, vfs_file_t *file)
{
    int index = node_find(path);
    if (index < 0)
        return -1;
    if (nodes[index].directory)
        return -1;
    memset(file, 0, sizeof(*file));
    strcpy(file->path, path);
    file->size = nodes[index].size;
    return 0;
}

int64_t vfs_open_write(
    const char *path,
    bool create,
    bool truncate,
    vfs_file_t *file
)
{
    int index = node_find(path);
    if (index < 0)
    {
        char parent[256];
        if (!create || !path_parent(path, parent) ||
            !vfs_is_directory(parent))
            return -1;
        index = node_create(path, false);
        if (index < 0)
            return -1;
    }
    if (nodes[index].directory)
        return -1;
    if (truncate)
        nodes[index].size = 0;
    memset(file, 0, sizeof(*file));
    strcpy(file->path, path);
    file->size = nodes[index].size;
    return 0;
}

int64_t vfs_read(vfs_file_t *file, void *buffer, uint64_t size)
{
    int index = node_find(file->path);
    if (index < 0 || nodes[index].directory)
        return -1;
    if (file->offset >= nodes[index].size)
        return 0;
    if (size > nodes[index].size - file->offset)
        size = nodes[index].size - file->offset;
    memcpy(buffer, nodes[index].data + file->offset, (size_t)size);
    file->offset += size;
    return (int64_t)size;
}

int64_t vfs_write(vfs_file_t *file, const void *buffer, uint64_t size)
{
    int index = node_find(file->path);
    if (index < 0 || nodes[index].directory ||
        size > sizeof(nodes[index].data) - file->offset)
        return -1;
    memcpy(nodes[index].data + file->offset, buffer, (size_t)size);
    file->offset += size;
    if (file->offset > nodes[index].size)
        nodes[index].size = file->offset;
    file->size = nodes[index].size;
    return (int64_t)size;
}

void vfs_close_file(vfs_file_t *file)
{
    (void)file;
}

int64_t vfs_list(
    const char *path,
    uint64_t offset,
    vfs_dirent_t *entries,
    uint64_t capacity
)
{
    if (!vfs_is_directory(path))
        return -1;
    uint64_t child_index = 0;
    uint64_t returned = 0;
    for (uint32_t i = 0; i < TEST_NODE_LIMIT; i++)
    {
        if (!nodes[i].used)
            continue;
        char name[256];
        if (!direct_child(path, nodes[i].path, name))
            continue;
        if (child_index++ < offset)
            continue;
        if (returned == capacity)
            break;
        memset(&entries[returned], 0, sizeof(entries[returned]));
        strcpy(entries[returned].name, name);
        entries[returned].size = nodes[i].size;
        entries[returned].is_directory = nodes[i].directory;
        returned++;
    }
    return (int64_t)returned;
}

void serial_log(serial_log_level_t level, const char *message)
{
    (void)level;
    (void)message;
}

void serial_log_begin(serial_log_level_t level)
{
    (void)level;
}

void serial_write(const char *text)
{
    (void)text;
}

void serial_write_dec(uint64_t value)
{
    (void)value;
}

void serial_log_end(void)
{
}

void serial_install_progress_begin(void)
{
    progress_started = true;
    progress_percent = 0;
}

void serial_install_progress_update(
    uint32_t percent,
    uint64_t estimated_seconds
)
{
    (void)estimated_seconds;
    progress_percent = percent;
}

void serial_install_progress_status(const char *status)
{
    (void)status;
}

void serial_install_progress_error(const char *message)
{
    progress_failed = message != NULL;
}

void serial_install_progress_complete(void)
{
    progress_percent = 100;
    progress_completed = true;
}

static bool initialize_source_tree(void)
{
    static const char *const directories[] = {
        "/", "/boot", "/boot/limine",
        "/etc", "/etc/system", "/bin", "/usr", "/usr/include",
        "/tmp", "/dev", "/proc", "/sys", "/mnt"
    };
    for (size_t i = 0; i < sizeof(directories) / sizeof(directories[0]); i++)
    {
        if (!add_directory(directories[i]))
            return false;
    }
    return add_file("/boot/kernel.elf", "test kernel image") &&
        add_file("/boot/limine/limine-bios.sys", "bios stage file") &&
        add_file(
            "/etc/system/desktop",
            "Terminal based ( WM = n DE = n )\n") &&
        add_file("/etc/system/os_name", "VeRsitileOS\n") &&
        add_file("/bin/install", "installer executable") &&
        add_file("/bin/terminal", "terminal executable") &&
        add_file("/usr/include/sample.h", "sample header") &&
        add_file("/tmp/live-temporary-file", "copy requested temp data") &&
        add_rootfs_archive() &&
        add_file("/system/install/limine-bios.sys", "bios stage file") &&
        add_file("/system/install/BOOTX64.EFI", "UEFI boot file") &&
        add_file("/system/install/limine.conf", test_limine_config);
}

static uint32_t read_mbr_u32(const uint8_t *source)
{
    return (uint32_t)source[0] |
        (uint32_t)source[1] << 8 |
        (uint32_t)source[2] << 16 |
        (uint32_t)source[3] << 24;
}

static bool file_equals(const char *path, const char *contents)
{
    int index = node_find(path);
    size_t length = strlen(contents);
    return index >= 0 && !nodes[index].directory &&
        nodes[index].size == length &&
        memcmp(nodes[index].data, contents, length) == 0;
}

static bool prepare_maintenance_target(bool efi_mode)
{
    static const uint8_t efi_system_guid[16] = {
        0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
        0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B
    };
    static const uint8_t linux_filesystem_guid[16] = {
        0xAF, 0x3D, 0xC6, 0x0F, 0x83, 0x84, 0x72, 0x47,
        0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4
    };
    if (!add_directory("/mnt/vd0p1") ||
        !add_directory("/mnt/vd0p2") ||
        !add_directory("/mnt/vd0p2/etc") ||
        !add_directory("/mnt/vd0p2/etc/system") ||
        !add_directory("/mnt/vd0p2/etc/system/systemd") ||
        !add_directory("/mnt/vd0p2/boot") ||
        !add_directory("/mnt/vd0p2/home"))
        return false;
    if (!add_file(
            "/mnt/vd0p2/etc/system/systemd/main.cfg",
            "modules=/lib/modules/\n") ||
        !add_file("/mnt/vd0p2/boot/kernel.elf", "old kernel") ||
        !add_file("/mnt/vd0p2/home/keep.txt", "keep user data"))
        return false;

    detected_partition_count = 2;
    detected_partitions[0] = (mbr_partition_t) {
        .device_index = 0,
        .number = 1,
        .type = efi_mode ? 0 : 0x0C,
        .gpt = efi_mode,
        .start_lba = efi_mode
            ? TEST_EFI_PARTITION_START
            : TEST_BOOT_PARTITION_START,
        .sector_count = TEST_BOOT_PARTITION_SECTORS
    };
    detected_partitions[1] = (mbr_partition_t) {
        .device_index = 0,
        .number = 2,
        .type = efi_mode ? 0 : 0x83,
        .gpt = efi_mode,
        .start_lba = efi_mode
            ? TEST_EFI_ROOT_PARTITION_START
            : TEST_ROOT_PARTITION_START,
        .sector_count = TEST_DISK_SECTORS -
            (efi_mode
                 ? TEST_EFI_ROOT_PARTITION_START
                 : TEST_ROOT_PARTITION_START) -
            (efi_mode ? TEST_GPT_RESERVED_END_SECTORS : 0)
    };
    if (efi_mode)
    {
        memcpy(
            detected_partitions[0].type_guid,
            efi_system_guid,
            sizeof(efi_system_guid));
        memcpy(
            detected_partitions[1].type_guid,
            linux_filesystem_guid,
            sizeof(linux_filesystem_guid));
    }
    return true;
}

int main(int argc, char **argv)
{
    bool efi_mode = argc == 2 && strcmp(argv[1], "efi") == 0;
    if (argc > 2 || (argc == 2 && !efi_mode))
        return fail("unknown installer test mode");
    if (efi_mode)
    {
        expected_fat_partition_start = TEST_EFI_PARTITION_START;
        expected_fat_partition_sectors = TEST_BOOT_PARTITION_SECTORS;
    }

    if (!initialize_source_tree())
        return fail("initialize installer source tree");

    os_maintenance_request_t unverified_request = {
        .root_mount_path = "/mnt/vd0p2",
        .confirmation = "UPDATE /mnt/vd0p2",
        .operation = OS_MAINTENANCE_UPDATE_DISK
    };
    if (installer_maintenance_run(&unverified_request) >= 0 ||
        write_batch_begin_count || write_batch_end_count ||
        stored_sector_count)
        return fail("reject maintenance without a verified installed root");

    os_install_request_t request = {
        .device = "vd0",
        .confirmation = "WRONG",
        .mode = efi_mode
            ? OS_INSTALL_MODE_EFI
            : OS_INSTALL_MODE_LEGACY_BIOS
    };
    if (installer_run(&request) >= 0 ||
        fat_format_count || fat_mount_count || ext2_format_count ||
        stored_sector_count || write_batch_begin_count ||
        write_batch_end_count)
        return fail("reject unconfirmed disk destruction");

    strcpy(request.confirmation, "WIPE vd0");
    request.mode = 0;
    if (installer_run(&request) >= 0 ||
        fat_format_count || fat_mount_count || ext2_format_count ||
        stored_sector_count || write_batch_begin_count ||
        write_batch_end_count)
        return fail("reject invalid installation mode");

    request.mode = efi_mode
        ? OS_INSTALL_MODE_EFI
        : OS_INSTALL_MODE_LEGACY_BIOS;
    strcpy(request.confirmation, "WIPE vd0");
    if (installer_run(&request) != 0)
        return fail("complete installation");
    if (!progress_started || progress_failed || !progress_completed ||
        progress_percent != 100 || write_batch_begin_count != 1 ||
        write_batch_end_count != 1)
        return fail("report successful install progress");
    if (fat_format_count != 1 || fat_mount_count != 1 ||
        fat_partition_start != expected_fat_partition_start ||
        fat_partition_sectors != TEST_BOOT_PARTITION_SECTORS ||
        ext2_format_count != 1 ||
        ext2_partition_start !=
            (efi_mode
                 ? TEST_EFI_ROOT_PARTITION_START
                 : TEST_ROOT_PARTITION_START) ||
        ext2_partition_sectors != TEST_DISK_SECTORS -
            (efi_mode
                 ? TEST_EFI_ROOT_PARTITION_START
                 : TEST_ROOT_PARTITION_START) -
            (efi_mode ? TEST_GPT_RESERVED_END_SECTORS : 0) ||
        ext2_mount_start != ext2_partition_start ||
        ext2_mount_sectors != ext2_partition_sectors)
        return fail("create selected boot and ext2 root partitions");

    if (!vfs_is_directory("/mnt/installer-root/home"))
        return fail("extract rootfs home directory");
    if (!file_equals(
            "/mnt/installer-root/etc/system/desktop",
            "Unknown / terminal\n"))
        return fail("extract rootfs desktop config");
    if (!file_equals(
            "/mnt/installer-root/etc/system/os_name",
            "VeRsitileOS\n"))
        return fail("extract rootfs OS name");
    if (!vfs_is_directory("/mnt/installer-root/etc/system/users"))
        return fail("extract rootfs users directory");
    if (!file_equals(
            "/mnt/installer-root/tmp/live-temporary-file",
            "from rootfs archive"))
        return fail("extract rootfs file");
    if (!file_equals(
            "/mnt/installer-root/bin/terminal",
            "installed terminal"))
        return fail("extract installed terminal");
    if (node_find("/mnt/installer-root/bin/install") >= 0)
        return fail("do not install live installer");
    if (!file_equals(
            "/mnt/installer-boot/boot/kernel.elf",
            "test kernel image"))
        return fail("install kernel on Limine-readable boot partition");
    if (efi_mode)
    {
        if (!file_equals(
                "/mnt/installer-boot/EFI/BOOT/BOOTX64.EFI",
                "UEFI boot file"))
            return fail("install Limine UEFI fallback boot file");
        if (node_find(
                "/mnt/installer-boot/boot/limine/limine-bios.sys") >= 0)
            return fail("do not install BIOS boot files in EFI mode");
    }
    else if (!file_equals(
                 "/mnt/installer-boot/boot/limine/limine-bios.sys",
                 "bios stage file"))
        return fail("install BIOS Stage 3 on FAT32 boot partition");
    if (!file_equals(
            "/mnt/installer-boot/boot/limine/limine.conf",
            test_limine_config))
        return fail("install Limine config on FAT32 boot partition");

    if (efi_mode)
    {
        static const uint8_t efi_system_guid[16] = {
            0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
            0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B
        };
        static const uint8_t linux_filesystem_guid[16] = {
            0xAF, 0x3D, 0xC6, 0x0F, 0x83, 0x84, 0x72, 0x47,
            0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4
        };
        if (gpt_partition_count != 2 ||
            memcmp(gpt_partitions[0].type_guid, efi_system_guid, 16) != 0 ||
            gpt_partitions[0].start_lba != TEST_EFI_PARTITION_START ||
            gpt_partitions[0].sector_count != TEST_BOOT_PARTITION_SECTORS ||
            strcmp(gpt_partitions[0].name, "EFI System") != 0 ||
            memcmp(
                gpt_partitions[1].type_guid,
                linux_filesystem_guid,
                16) != 0 ||
            gpt_partitions[1].start_lba != TEST_EFI_ROOT_PARTITION_START ||
            gpt_partitions[1].sector_count != ext2_partition_sectors ||
            strcmp(gpt_partitions[1].name, "VeRsitileOS") != 0 ||
            stored_sector_count)
            return fail("create GPT EFI and Linux root partitions");
    }
    else
    {
        uint8_t sector[BLOCK_SECTOR_SIZE];
        if (gpt_partition_count ||
            !block_read(0, 0, 1, sector) ||
            sector[510] != 0x55 || sector[511] != 0xAA ||
            sector[446] != 0x80 || sector[450] != 0x0C ||
            read_mbr_u32(sector + 454) != TEST_BOOT_PARTITION_START ||
            read_mbr_u32(sector + 458) != TEST_BOOT_PARTITION_SECTORS ||
            sector[462] != 0 || sector[466] != 0x83 ||
            read_mbr_u32(sector + 470) != TEST_ROOT_PARTITION_START ||
            read_mbr_u32(sector + 474) !=
                TEST_DISK_SECTORS - TEST_ROOT_PARTITION_START ||
            sector[478 + 4] != 0)
            return fail("write active FAT32 boot and Linux root partitions");
        uint64_t stage_byte_offset = 0;
        for (uint32_t i = 0; i < sizeof(stage_byte_offset); i++)
            stage_byte_offset |= (uint64_t)sector[0x1A4 + i] << (8 * i);
        if (stage_byte_offset != 2048ULL * BLOCK_SECTOR_SIZE ||
            !block_read(0, 2048, 1, sector) ||
            memcmp(sector, binary_limine_hdd_bin_data + BLOCK_SECTOR_SIZE,
                   BLOCK_SECTOR_SIZE) != 0)
            return fail("install Limine BIOS boot stages");
    }

    if (!prepare_maintenance_target(efi_mode))
        return fail("prepare installed system maintenance target");

    os_maintenance_request_t maintenance_request = {
        .root_mount_path = "/mnt/vd0p2",
        .confirmation = "UPDATE /mnt/vd0p2",
        .operation = OS_MAINTENANCE_UPDATE_DISK
    };
    uint32_t previous_batch_begins = write_batch_begin_count;
    uint32_t previous_batch_ends = write_batch_end_count;
    strcpy(maintenance_request.confirmation, "UPDATE /mnt/vd0p2!");
    if (installer_maintenance_run(&maintenance_request) >= 0 ||
        write_batch_begin_count != previous_batch_begins ||
        write_batch_end_count != previous_batch_ends)
        return fail("reject maintenance with incorrect confirmation");

    strcpy(maintenance_request.confirmation, "UPDATE /mnt/vd0p2");
    if (installer_maintenance_run(&maintenance_request) != 0 ||
        !file_equals(
            "/mnt/vd0p2/tmp/live-temporary-file",
            "from rootfs archive") ||
        !file_equals(
            "/mnt/vd0p2/home/keep.txt",
            "keep user data") ||
        !file_equals(
            "/mnt/vd0p1/boot/kernel.elf",
            "test kernel image") ||
        !file_equals(
            "/mnt/vd0p1/boot/limine/limine.conf",
            test_limine_config))
        return fail("overlay update while preserving unrelated user data");
    if (efi_mode)
    {
        if (!file_equals(
                "/mnt/vd0p1/EFI/BOOT/BOOTX64.EFI",
                "UEFI boot file"))
            return fail("update UEFI boot files");
        if (!add_file(
                "/mnt/vd0p1/EFI/BOOT/BOOTX64.EFI",
                "damaged"))
            return fail("damage UEFI boot file test fixture");
    }
    else
    {
        if (!file_equals(
                "/mnt/vd0p1/boot/limine/limine-bios.sys",
                "bios stage file"))
            return fail("update BIOS boot files");
        if (!add_file(
                "/mnt/vd0p1/boot/limine/limine-bios.sys",
                "damaged"))
            return fail("damage BIOS boot file test fixture");
    }

    maintenance_request.operation =
        OS_MAINTENANCE_REPAIR_BOOTLOADER;
    strcpy(maintenance_request.confirmation, "REPAIR /mnt/vd0p2");
    if (installer_maintenance_run(&maintenance_request) != 0 ||
        !file_equals(
            "/mnt/vd0p1/boot/kernel.elf",
            "test kernel image") ||
        !file_equals(
            "/mnt/vd0p1/boot/limine/limine.conf",
            test_limine_config))
        return fail("repair installed boot files");
    if (efi_mode)
    {
        if (!file_equals(
                "/mnt/vd0p1/EFI/BOOT/BOOTX64.EFI",
                "UEFI boot file"))
            return fail("repair UEFI bootloader");
    }
    else
    {
        uint8_t sector[BLOCK_SECTOR_SIZE];
        if (!file_equals(
                "/mnt/vd0p1/boot/limine/limine-bios.sys",
                "bios stage file") ||
            !block_read(0, 0, 1, sector) ||
            sector[450] != 0x0C || sector[466] != 0x83 ||
            sector[510] != 0x55 || sector[511] != 0xAA)
            return fail("repair BIOS boot code preserving partition table");
    }
    if (write_batch_begin_count != previous_batch_begins + 2 ||
        write_batch_end_count != previous_batch_ends + 2)
        return fail("flush maintenance writes");

    puts(efi_mode
             ? "Installer, in-place update, and UEFI boot repair passed"
             : "Installer, in-place update, and BIOS boot repair passed");
    return 0;
}
