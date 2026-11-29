#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <os/gui.h>
#include "common.h"

static int command_resolve(const char *hostname)
{
    os_network_resolve_t request = {0};
    size_t length = strlen(hostname);
    if (!length || length >= sizeof(request.hostname))
    {
        put_text("Usage: resolve hostname\n");
        return 2;
    }
    memcpy(request.hostname, hostname, length + 1);
    if (os_network_resolve(&request) < 0)
    {
        put_text("resolve: lookup failed (check network and /etc/resolv.conf)\n");
        return 1;
    }
    put_text(hostname);
    put_text(" ");
    put_ipv4(request.address);
    put_text("\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        put_text("Usage: resolve hostname\n");
        return 2;
    }
    return command_resolve(argv[1]);
}
