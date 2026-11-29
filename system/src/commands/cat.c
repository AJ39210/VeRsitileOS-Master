#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <os/gui.h>
#include "common.h"

static int command_cat(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file)
    {
        put_text("cat: cannot open file\n");
        return 1;
    }
    char buffer[256];
    size_t count;
    int status = 0;
    while ((count = fread(buffer, 1, sizeof(buffer), file)) != 0)
    {
        size_t written = 0;
        while (written < count)
        {
            ssize_t result = write(
                STDOUT_FILENO,
                buffer + written,
                count - written);
            if (result <= 0)
            {
                if (result < 0 && errno == EAGAIN)
                {
                    yield();
                    continue;
                }
                status = 1;
                break;
            }
            written += (size_t)result;
        }
        if (status)
            break;
        yield();
    }
    if (ferror(file))
        status = 1;
    if (fclose(file) != 0)
        status = 1;
    if (status)
        put_text("cat: read failed\n");
    return status;
}

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        put_text("Usage: cat path\n");
        return 2;
    }
    return command_cat(argv[1]);
}
