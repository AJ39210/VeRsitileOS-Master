#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <os/gui.h>
#include "../auth.h"
#include "common.h"

int main(int argc, char **argv)
{
    if (os_geteuid() != 0)
    {
        put_text("adduser: must be run as root\n");
        return 1;
    }
    if (argc != 2 || !auth_valid_name(argv[1]) ||
        auth_find_user(argv[1], &(auth_user_t){0}))
    {
        put_text("Usage: adduser username\n");
        return 2;
    }

    uint32_t uid;
    uint32_t gid;
    char home[AUTH_HOME_MAX + 1];
    char password[AUTH_PASSWORD_MAX + 1] = {0};
    char confirmation[AUTH_PASSWORD_MAX + 1] = {0};
    if (!auth_next_ids(&uid, &gid) ||
        !auth_read_secret(
            "Password (at least 8 characters): ",
            password,
            sizeof(password)) ||
        !auth_read_secret("Confirm password: ",
                          confirmation,
                          sizeof(confirmation)) ||
        strcmp(password, confirmation) != 0)
    {
        memset(password, 0, sizeof(password));
        memset(confirmation, 0, sizeof(confirmation));
        put_text("adduser: invalid password or could not allocate IDs\n");
        return 1;
    }
    memset(confirmation, 0, sizeof(confirmation));
    int length = snprintf(home, sizeof(home), "/home/%s", argv[1]);
    if (length <= 0 || (size_t)length >= sizeof(home) ||
        (os_isdir(home) != 1 && os_mkdir(home) < 0) ||
        os_chown(home, uid, gid) < 0 ||
        os_chmod(home, 0700) < 0 ||
        !auth_add_user(
            argv[1], uid, gid, home, "/bin/sh", password))
    {
        memset(password, 0, sizeof(password));
        put_text("adduser: failed to create account or private home directory\n");
        return 1;
    }
    memset(password, 0, sizeof(password));
    printf("Added user %s (uid %u, gid %u)\n", argv[1], uid, gid);
    return 0;
}
