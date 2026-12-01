#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <os/gui.h>
#include "common.h"

static int list_commands(
    const char *path,
    const char *heading,
    bool *found
)
{
    os_directory_request_t request = { .capacity = 8 };
    os_directory_entry_t entries[8];
    size_t path_length = strlen(path);
    if (path_length >= sizeof(request.path))
        return 1;
    memcpy(request.path, path, path_length + 1);
    put_text(heading);
    for (;;)
    {
        int64_t count = os_readdir(&request, entries);
        if (count < 0)
        {
            put_text("help: could not read command directory\n");
            return 1;
        }
        for (int64_t i = 0; i < count; i++)
        {
            if (entries[i].is_directory)
                continue;
            put_text("  ");
            put_text(entries[i].name);
            put_text("\n");
            *found = true;
        }
        request.offset += (uint64_t)count;
        if (count < (int64_t)(sizeof(entries) / sizeof(entries[0])))
            break;
        yield();
    }
    return 0;
}

int main(void)
{
    bool found = false;
    if (list_commands("/bin", "Commands in /bin:\n", &found) ||
        list_commands("/sbin", "Commands in /sbin:\n", &found))
        return 1;
    if (!found)
        put_text("  (no commands found)\n");
    return 0;
}
