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

int main(void)
{
    put_text(SHELL_CONTROL_EXIT_LINE);
    return 0;
}
