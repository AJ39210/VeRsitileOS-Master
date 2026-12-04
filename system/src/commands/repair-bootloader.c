#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <os/gui.h>
#include "common.h"

#include "maintenance.h"

int main(void)
{
    return command_maintenance(OS_MAINTENANCE_REPAIR_BOOTLOADER);
}
