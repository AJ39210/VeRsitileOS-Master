#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <os/gui.h>
#include "common.h"

static void put_mac(const uint8_t address[6])
{
    static const char digits[] = "0123456789abcdef";
    for (uint32_t i = 0; i < 6; i++)
    {
        char octet[2] = {
            digits[address[i] >> 4],
            digits[address[i] & 0x0F]
        };
        (void)write(STDOUT_FILENO, octet, sizeof(octet));
        if (i < 5)
            put_text(":");
    }
}

static int command_ifconfig(void)
{
    os_network_info_t info;
    if (os_network_info(&info) < 0)
    {
        put_text("ifconfig: unable to read network status\n");
        return 1;
    }
    put_text("eth0: ");
    put_text(info.link_up ? "link up" : "link down");
    put_text(info.configured ? ", configured\n" : ", awaiting DHCP\n");
    put_text("  ether ");
    put_mac(info.mac);
    put_text("  inet ");
    put_ipv4(info.address);
    put_text("\n  netmask ");
    put_ipv4(info.netmask);
    put_text("\n  gateway ");
    put_ipv4(info.gateway);
    put_text("\n  dns ");
    put_ipv4(info.dns[0]);
    if (info.dns[1][0] || info.dns[1][1] ||
        info.dns[1][2] || info.dns[1][3])
    {
        put_text(", ");
        put_ipv4(info.dns[1]);
    }
    put_text("\n");
    return 0;
}

int main(void)
{
    return command_ifconfig();
}
