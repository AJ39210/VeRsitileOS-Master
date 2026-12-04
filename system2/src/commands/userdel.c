#include <stdio.h>

#include <os/gui.h>
#include "../auth.h"
#include "common.h"

int main(int argc, char **argv)
{
    if (os_geteuid() != 0)
    {
        put_text("userdel: must be run as root\n");
        return 1;
    }
    if (argc != 2 || !auth_valid_name(argv[1]))
    {
        put_text("Usage: userdel username\n");
        return 2;
    }
    if (!auth_delete_user(argv[1]))
    {
        put_text("userdel: could not safely remove account\n");
        return 1;
    }
    printf("Removed account %s; its home directory was retained\n", argv[1]);
    return 0;
}
