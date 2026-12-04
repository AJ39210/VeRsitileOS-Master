#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <os/gui.h>
#include "common.h"

static int command_lsblk(void)
{
    os_directory_entry_t entries[8];
    os_directory_request_t request = { .capacity = 8 };
    memcpy(request.path, "/dev/disk", sizeof("/dev/disk"));
    put_text("NAME       SIZE  TYPE\n");

    for (;;)
    {
        int64_t count = os_readdir(&request, entries);
        if (count < 0)
        {
            put_text("lsblk: cannot read /dev/disk\n");
            return 1;
        }
        for (int64_t i = 0; i < count; i++)
        {
            const char *name = entries[i].name;
            bool partition = false;
            for (size_t j = 0; name[j]; j++)
            {
                if (name[j] == 'p' && name[j + 1] >= '0' &&
                    name[j + 1] <= '9')
                {
                    partition = true;
                    break;
                }
            }
            put_text(partition ? "  " : "");
            put_text(name);
            size_t name_length = strlen(name);
            while (name_length++ < 11)
                put_text(" ");
            put_size(entries[i].size);
            put_text(partition ? "  part\n" : "  disk\n");
        }
        yield();
        request.offset += (uint64_t)count;
        if (count < (int64_t)(sizeof(entries) / sizeof(entries[0])))
            return 0;
    }
}

int main(void)
{
    return command_lsblk();
}
