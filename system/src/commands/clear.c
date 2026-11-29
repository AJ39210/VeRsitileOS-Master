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
    if (os_console_clear() < 0)
    {
        put_text("clear: could not clear the console\n");
        return 1;
    }
    return 0;
}
