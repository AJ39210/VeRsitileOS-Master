#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <os/gui.h>
#include "common.h"



int main(int argc, char **argv)
{
    if (argc < 2)
    {
        put_text("Usage: rmdir path\n");
        return 2;
    }
    if (os_rmdir(argv[1]) < 0)
    {
        put_text("rmdir: cannot remove directory\n");
        return 1;
    }
    return 0;
}
