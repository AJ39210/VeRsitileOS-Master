#include <errno.h>
#include <stdint.h>
#include <stdio.h>

#include <os/gui.h>

int main(void)
{
    int64_t result = os_power_control(OS_POWER_ACTION_REBOOT);
    if (result == -EPERM)
    {
        fprintf(stderr, "reboot: permission denied; run as root\n");
        return 1;
    }
    if (result < 0)
    {
        fprintf(stderr, "reboot: kernel reboot request failed\n");
        return 1;
    }
    return 0;
}
