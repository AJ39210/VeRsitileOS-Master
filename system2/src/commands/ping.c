#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <os/gui.h>
#include "common.h"

static int command_ping(const char *address_text)
{
    os_network_ping_t request = {0};
    const char *cursor = address_text;
    for (uint32_t octet = 0; octet < 4; octet++)
    {
        if (*cursor < '0' || *cursor > '9')
            goto invalid_address;
        uint32_t value = 0;
        uint32_t digits = 0;
        while (*cursor >= '0' && *cursor <= '9')
        {
            value = value * 10 + (uint32_t)(*cursor - '0');
            if (value > 255 || ++digits > 3)
                goto invalid_address;
            cursor++;
        }
        request.address[octet] = (uint8_t)value;
        if (octet < 3)
        {
            if (*cursor++ != '.')
                goto invalid_address;
        }
        else if (*cursor)
        {
            goto invalid_address;
        }
    }
    if (os_network_ping(&request) < 0)
    {
        put_text("ping: no reply (network unavailable or timed out)\n");
        return 1;
    }
    put_text("Reply from ");
    put_ipv4(request.address);
    put_text(": time=");
    put_number(request.round_trip_ms);
    put_text(" ms\n");
    return 0;

invalid_address:
    put_text("Usage: ping IPv4_ADDRESS\n");
    return 2;
}

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        put_text("Usage: ping IPv4_ADDRESS\n");
        return 2;
    }
    return command_ping(argv[1]);
}
