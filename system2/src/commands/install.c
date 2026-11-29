#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <os/gui.h>
#include "common.h"

static bool entry_is_partition(const char *name)
{
    for (size_t i = 0; name[i]; i++)
    {
        if (name[i] == 'p' && name[i + 1] >= '0' &&
            name[i + 1] <= '9')
            return true;
    }
    return false;
}

static bool installer_list_devices(char first_device[16])
{
    os_directory_entry_t entries[8];
    os_directory_request_t request = {
        .capacity = sizeof(entries) / sizeof(entries[0])
    };
    memcpy(request.path, "/dev/disk", sizeof("/dev/disk"));
    bool found = false;
    put_text("Detected disks:\n");
    for (;;)
    {
        int64_t count = os_readdir(&request, entries);
        if (count < 0)
            return false;
        for (int64_t i = 0; i < count; i++)
        {
            if (entry_is_partition(entries[i].name))
                continue;
            if (!found)
            {
                size_t length = strlen(entries[i].name);
                if (!length || length >= 16)
                    return false;
                memcpy(first_device, entries[i].name, length + 1);
                found = true;
            }
            put_text("  ");
            put_text(entries[i].name);
            put_text("  ");
            put_size(entries[i].size);
            put_text("\n");
        }
        request.offset += (uint64_t)count;
        if (count < (int64_t)(sizeof(entries) / sizeof(entries[0])))
            break;
        yield();
    }
    return found;
}

static int command_install(void)
{
    os_install_request_t request = {0};
    char first_device[16] = {0};
    if (!installer_list_devices(first_device))
    {
        put_text("install: no writable disk information is available\n");
        return 1;
    }
    put_text("Target disk (default ");
    put_text(first_device);
    put_text("): ");
    char selected_device[16];
    if (!read_input(
            "",
            selected_device,
            sizeof(selected_device),
            true))
    {
        put_text("install: could not read target disk\n");
        return 1;
    }
    size_t selected_length = strlen(selected_device);
    if (!selected_length)
    {
        size_t length = strlen(first_device);
        memcpy(selected_device, first_device, length + 1);
    }
    if (strlen(selected_device) >= sizeof(request.device))
    {
        put_text("install: disk name is too long\n");
        return 2;
    }
    memcpy(
        request.device,
        selected_device,
        strlen(selected_device) + 1);

    put_text("\nInstallation format:\n");
    put_text("  1) Legacy BIOS (MBR)\n");
    put_text("  2) UEFI (GPT with an EFI System Partition)\n");
    char mode_selection[8];
    if (!read_input("Select format [1]: ", mode_selection,
                    sizeof(mode_selection), true))
    {
        put_text("install: installation format was not read; disk unchanged\n");
        return 1;
    }
    if (!mode_selection[0] || strcmp(mode_selection, "1") == 0)
        request.mode = OS_INSTALL_MODE_LEGACY_BIOS;
    else if (strcmp(mode_selection, "2") == 0)
        request.mode = OS_INSTALL_MODE_EFI;
    else
    {
        put_text("install: choose 1 for BIOS or 2 for UEFI; disk unchanged\n");
        return 1;
    }

    put_text("\nWARNING: Installing will erase every partition and file on ");
    put_text(request.device);
    if (request.mode == OS_INSTALL_MODE_EFI)
        put_text(
            ". It creates a GPT disk with an EFI System Partition and an "
            "ext2 system partition. UEFI firmware is required.\n");
    else
        put_text(
            ". It creates an MBR disk with a FAT32 BIOS boot partition and "
            "an ext2 system partition.\n");
    put_text("Type WIPE ");
    put_text(request.device);
    put_text(" to confirm: ");
    if (!read_input(
            "",
            request.confirmation,
            sizeof(request.confirmation),
            false))
    {
        put_text("install: confirmation was not read; disk unchanged\n");
        return 1;
    }

    put_text("Installing VeRsitileOS on ");
    put_text(request.device);
    put_text(request.mode == OS_INSTALL_MODE_EFI
                 ? " in UEFI mode...\n"
                 : " in legacy BIOS mode...\n");
    int64_t result = os_install(&request);
    if (result < 0)
    {
        put_text("install: failed (error ");
        put_number((uint64_t)-result);
        put_text("). The disk may have been partially repartitioned.\n");
        return 1;
    }
    put_text("Installation complete. Reboot and remove the installation media.\n");
    return 0;
}

int main(void)
{
    return command_install();
}
