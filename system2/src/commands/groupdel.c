#include <stdio.h>

#include <os/gui.h>
#include "../auth.h"
#include "common.h"

int main(int argc, char **argv)
{
    if (os_geteuid() != 0)
    {
        put_text("groupdel: must be run as root\n");
        return 1;
    }
    if (argc != 2 || !auth_valid_name(argv[1]))
    {
        put_text("Usage: groupdel group\n");
        return 2;
    }
    if (!auth_delete_group(argv[1]))
    {
        put_text("groupdel: group is unavailable or still in use\n");
        return 1;
    }
    printf("Removed group %s\n", argv[1]);
    return 0;
}
