#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <os/gui.h>
#include "common.h"
#include "shell_control.h"



int main(int argc, char **argv)
{
    if (argc < 2 || os_isdir(argv[1]) <= 0)
    {
        put_text("cd: no such directory\n");
        return 1;
    }
    put_text(SHELL_CONTROL_CWD_PREFIX);
    put_text(argv[1]);
    put_text("\n");
    return 0;
}
