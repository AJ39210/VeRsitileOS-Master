#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <os/gui.h>
#include "common.h"

int main(void)
{
    os_directory_request_t request = { .capacity = 8 };
    os_directory_entry_t entries[8];
    memcpy(request.path, "/bin", sizeof("/bin"));
    put_text("Commands in /bin:\n");
    bool found = false;
    for (;;)
    {
        int64_t count = os_readdir(&request, entries);
        if (count < 0)
        {
            put_text("help: could not read /bin\n");
            return 1;
        }
        for (int64_t i = 0; i < count; i++)
        {
            if (entries[i].is_directory)
                continue;
            put_text("  ");
            put_text(entries[i].name);
            put_text("\n");
            found = true;
        }
        request.offset += (uint64_t)count;
        if (count < (int64_t)(sizeof(entries) / sizeof(entries[0])))
            break;
        yield();
    }
    if (!found)
        put_text("  (no commands found)\n");
    return 0;
}
