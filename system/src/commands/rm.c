#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include <os/gui.h>
#include "common.h"

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        put_text("Usage: rm path...\n");
        return 2;
    }

    int status = 0;
    for (int i = 1; i < argc; i++)
    {
        int64_t result = os_isdir(argv[i]);
        if (result == 1)
            result = os_rmdir(argv[i]);
        else if (result == 0)
            result = os_unlink(argv[i]);
        if (result < 0)
        {
            printf("rm: cannot remove '%s'\n", argv[i]);
            status = 1;
        }
    }
    return status;
}
