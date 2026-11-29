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
    if (argc > 1)
        put_text(argv[1]);
    put_text("\n");
    return 0;
}
