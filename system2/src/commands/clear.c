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
    int64_t graphical = os_display_is_graphical();
    if (graphical < 0)
    {
        put_text("clear: could not read the active display mode\n");
        return 1;
    }
    if (graphical)
    {
        if (write(STDOUT_FILENO, "\f", 1) != 1)
        {
            put_text("clear: could not clear the terminal window\n");
            return 1;
        }
        return 0;
    }
    if (os_console_clear() < 0)
    {
        put_text("clear: could not clear the console\n");
        return 1;
    }
    return 0;
}
