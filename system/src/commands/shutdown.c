#include <errno.h>
#include <stdint.h>
#include <stdio.h>

#include <os/gui.h>

int main(void)
{
    int64_t result = os_power_control(OS_POWER_ACTION_SHUTDOWN);
    if (result == -EPERM)
    {
        fprintf(stderr, "shutdown: permission denied; run as root\n");
        return 1;
    }
    if (result < 0)
    {
        fprintf(stderr, "shutdown: ACPI power-off failed or is unavailable\n");
        return 1;
    }
    return 0;
}
