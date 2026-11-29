#include <stdint.h>
#include <stdio.h>

#include <os/gui.h>
#include "../auth.h"
#include "common.h"

int main(int argc, char **argv)
{
    uint32_t uid;
    uint32_t gid;
    if (os_geteuid() != 0)
    {
        put_text("groupadd: must be run as root\n");
        return 1;
    }
    if (argc != 2 || !auth_valid_name(argv[1]))
    {
        put_text("Usage: groupadd group\n");
        return 2;
    }
    if (!auth_next_ids(&uid, &gid) || !auth_add_group(argv[1], gid))
    {
        put_text("groupadd: could not create group\n");
        return 1;
    }
    printf("Added group %s (gid %u)\n", argv[1], gid);
    return 0;
}
