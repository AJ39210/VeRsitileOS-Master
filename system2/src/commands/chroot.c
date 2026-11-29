#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

#include <os/gui.h>
#include "common.h"

static bool relay_output(const char *buffer, size_t size)
{
    size_t written = 0;
    while (written < size)
    {
        ssize_t result = write(STDOUT_FILENO, buffer + written, size - written);
        if (result <= 0)
            return false;
        written += (size_t)result;
    }
    return true;
}

int main(int argc, char **argv)
{
    if (os_geteuid() != 0)
    {
        put_text("chroot: must be run as root\n");
        return 1;
    }
    if (argc != 2 || !argv[1] || !argv[1][0])
    {
        put_text("Usage: chroot ROOT\n");
        return 2;
    }
    int64_t result = os_chroot(argv[1]);
    if (result < 0)
    {
        printf("chroot: could not enter %s (error %lld)\n",
               argv[1], (long long)-result);
        return 1;
    }

    int64_t pid = os_spawn_elf_command("/bin/sh", "/");
    if (pid < 0)
    {
        printf("chroot: could not start /bin/sh (error %lld)\n",
               (long long)-pid);
        return 1;
    }
    char buffer[256];
    for (;;)
    {
        int64_t active = os_task_active((uint64_t)pid);
        if (active < 0)
        {
            put_text("chroot: could not check shell process state\n");
            return 1;
        }
        int64_t count = os_read_child_output(buffer, sizeof(buffer));
        if (count < 0 ||
            (count > 0 && !relay_output(buffer, (size_t)count)))
        {
            put_text("chroot: could not relay shell output\n");
            return 1;
        }
        if (!active)
            break;
        yield();
    }
    for (;;)
    {
        int64_t count = os_read_child_output(buffer, sizeof(buffer));
        if (count < 0)
        {
            put_text("chroot: could not read remaining shell output\n");
            return 1;
        }
        if (!count)
            break;
        if (!relay_output(buffer, (size_t)count))
        {
            put_text("chroot: could not relay remaining shell output\n");
            return 1;
        }
    }
    return 0;
}
