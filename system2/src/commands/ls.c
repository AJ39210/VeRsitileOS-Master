#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <os/gui.h>
#include "common.h"

static int command_ls(const char *path)
{
    os_directory_entry_t entries[8];
    uint64_t offset = 0;
    for (;;)
    {
        os_directory_request_t request = {
            .offset = offset,
            .capacity = sizeof(entries) / sizeof(entries[0])
        };
        size_t length = strlen(path);
        if (length >= sizeof(request.path))
        {
            put_text("ls: path too long\n");
            return 1;
        }
        memcpy(request.path, path, length + 1);
        int64_t count = os_readdir(&request, entries);
        if (count < 0)
        {
            put_text("ls: cannot read directory\n");
            return 1;
        }
        for (int64_t i = 0; i < count; i++)
        {
            put_text(entries[i].name);
            if (entries[i].is_directory)
                put_text("/");
            put_text("\n");
        }
        yield();
        offset += (uint64_t)count;
        if (count < (int64_t)(sizeof(entries) / sizeof(entries[0])))
            return 0;
    }
}

int main(int argc, char **argv)
{
    return command_ls(argc > 1 ? argv[1] : "/");
}
