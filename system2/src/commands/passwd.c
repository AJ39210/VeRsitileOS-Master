#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <os/gui.h>
#include "../auth.h"
#include "common.h"

int main(int argc, char **argv)
{
    auth_user_t caller;
    auth_user_t target;
    if (argc > 2 ||
        !auth_find_uid(os_getuid(), &caller))
    {
        put_text("passwd: invalid account or arguments\n");
        return 2;
    }
    target = caller;
    if (argc == 2 &&
        (!auth_find_user(argv[1], &target) ||
         (os_geteuid() != 0 && target.uid != caller.uid)))
    {
        put_text("passwd: permission denied or unknown user\n");
        return 1;
    }

    char current[AUTH_PASSWORD_MAX + 1] = {0};
    char password[AUTH_PASSWORD_MAX + 1] = {0};
    char confirmation[AUTH_PASSWORD_MAX + 1] = {0};
    if (os_geteuid() != 0)
    {
        if (!auth_read_secret("Current password: ",
                              current, sizeof(current)) ||
            !auth_verify_password(caller.name, current))
        {
            memset(current, 0, sizeof(current));
            put_text("passwd: authentication failed\n");
            return 1;
        }
    }
    memset(current, 0, sizeof(current));
    if (!auth_read_secret("New password (at least 8 characters): ",
                          password, sizeof(password)) ||
        !auth_read_secret("Confirm new password: ",
                          confirmation, sizeof(confirmation)) ||
        strcmp(password, confirmation) != 0)
    {
        memset(password, 0, sizeof(password));
        memset(confirmation, 0, sizeof(confirmation));
        put_text("passwd: passwords did not match or were too short\n");
        return 1;
    }
    memset(confirmation, 0, sizeof(confirmation));
    bool updated = auth_set_password(target.name, password);
    memset(password, 0, sizeof(password));
    if (!updated)
    {
        put_text("passwd: could not safely update the password database\n");
        return 1;
    }
    printf("Password updated for %s\n", target.name);
    return 0;
}
