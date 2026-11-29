#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <os/gui.h>
#include "common.h"

static bool maintenance_path_join(
    char *destination,
    size_t capacity,
    const char *parent,
    const char *name
)
{
    size_t parent_length = strlen(parent);
    size_t name_length = strlen(name);
    if (!parent_length || !name_length ||
        parent_length + name_length + 2 > capacity)
        return false;
    memcpy(destination, parent, parent_length);
    size_t position = parent_length;
    if (destination[position - 1] != '/')
        destination[position++] = '/';
    memcpy(destination + position, name, name_length + 1);
    return true;
}

static bool maintenance_file_exists(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return false;
    return fclose(file) == 0;
}

static bool is_installed_root(const char *mount_path)
{
    char config_path[256];
    char kernel_path[256];
    return maintenance_path_join(
            config_path,
            sizeof(config_path),
            mount_path,
            "etc/system/systemd/main.cfg") &&
        maintenance_path_join(
            kernel_path,
            sizeof(kernel_path),
            mount_path,
            "boot/kernel.elf") &&
        maintenance_file_exists(config_path) &&
        maintenance_file_exists(kernel_path);
}

static bool list_installed_roots(void)
{
    os_directory_request_t request = { .capacity = 8 };
    os_directory_entry_t entries[8];
    memcpy(request.path, "/mnt", sizeof("/mnt"));
    bool found = false;
    put_text("Detected installed VeRsitileOS roots:\n");
    for (;;)
    {
        int64_t count = os_readdir(&request, entries);
        if (count < 0)
        {
            put_text("maintenance: cannot scan /mnt\n");
            return false;
        }
        for (int64_t i = 0; i < count; i++)
        {
            if (!entries[i].is_directory)
                continue;
            char mount_path[256];
            if (!maintenance_path_join(
                    mount_path,
                    sizeof(mount_path),
                    "/mnt",
                    entries[i].name) ||
                !is_installed_root(mount_path))
                continue;
            put_text("  ");
            put_text(mount_path);
            put_text("\n");
            found = true;
        }
        request.offset += (uint64_t)count;
        if (count < (int64_t)(sizeof(entries) / sizeof(entries[0])))
            break;
        yield();
    }
    if (!found)
        put_text("  (none found)\n");
    return found;
}

int command_maintenance(uint32_t operation)
{
    if (!list_installed_roots())
        return 1;

    os_maintenance_request_t request = { .operation = operation };
    put_text("Installed root path: ");
    if (!read_input(
            "",
            request.root_mount_path,
            sizeof(request.root_mount_path),
            false))
    {
        put_text("maintenance: target was not read; disk unchanged\n");
        return 1;
    }

    if (operation == OS_MAINTENANCE_UPDATE_DISK)
    {
        put_text(
            "\nThis overlays OS files from the live ISO. Files outside the "
            "update archive are preserved.\n");
        put_text(
            "If interrupted, some OS files may be partially updated.\n");
        put_text("Type UPDATE ");
    }
    else
    {
        put_text(
            "\nThis rewrites boot files (and BIOS boot code when applicable); "
            "it preserves the partition table and user files.\n");
        put_text("Type REPAIR ");
    }
    put_text(request.root_mount_path);
    put_text(" to confirm: ");
    if (!read_input(
            "",
            request.confirmation,
            sizeof(request.confirmation),
            false))
    {
        put_text("maintenance: confirmation was not read; disk unchanged\n");
        return 1;
    }

    int64_t result = os_maintenance(&request);
    if (result < 0)
    {
        put_text(operation == OS_MAINTENANCE_UPDATE_DISK
                     ? "update-disk: failed ("
                     : "repair-bootloader: failed (");
        put_number((uint64_t)-result);
        put_text("); the target may need inspection before retrying\n");
        return 1;
    }

    put_text(operation == OS_MAINTENANCE_UPDATE_DISK
                 ? "Installed system update complete\n"
                 : "Bootloader repair complete\n");
    return 0;
}
