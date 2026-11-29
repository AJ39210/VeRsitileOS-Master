#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <os/gui.h>
#include "../auth.h"
#include "common.h"

static int launch_login_shell(const auth_user_t *target)
{
    uint32_t groups[AUTH_GROUP_LIMIT];
    uint32_t count = 0;
    if (!auth_load_groups(target->name, groups, &count) ||
        os_setgroups(groups, count) < 0)
    {
        put_text("su: could not set supplementary groups\n");
        return 1;
    }
    if (os_setgid(target->gid) < 0 || os_setuid(target->uid) < 0)
    {
        put_text("su: could not apply target credentials\n");
        return 1;
    }

    int64_t pid = os_spawn_elf_command(target->shell, target->home);
    if (pid < 0)
    {
        printf("su: could not start %s (error %lld)\n",
               target->shell, (long long)pid);
        return 1;
    }
    char buffer[256];
    for (;;)
    {
        int64_t active = os_task_active((uint64_t)pid);
        if (active < 0)
        {
            put_text("su: could not check shell process state\n");
            return 1;
        }
        int64_t count = os_read_child_output(buffer, sizeof(buffer));
        if (count < 0)
        {
            put_text("su: could not read shell output\n");
            return 1;
        }
        if (count > 0 &&
            write(STDOUT_FILENO, buffer, (size_t)count) != count)
        {
            put_text("su: could not relay shell output\n");
            return 1;
        }
        if (!active)
            break;
        yield();
    }
    for (;;)
    {
        int64_t count = os_read_child_output(buffer, sizeof(buffer));
        if (count <= 0)
            break;
        if (write(STDOUT_FILENO, buffer, (size_t)count) != count)
        {
            put_text("su: could not relay remaining shell output\n");
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 2)
    {
        put_text("Usage: su [username]\n");
        return 2;
    }
    const char *name = argc == 2 ? argv[1] : "root";
    auth_user_t target;
    if (!auth_find_user(name, &target))
    {
        put_text("su: unknown user\n");
        return 1;
    }
    if (os_getuid() != 0)
    {
        char password[AUTH_PASSWORD_MAX + 1] = {0};
        bool accepted = auth_read_secret(
            "Password: ", password, sizeof(password)) &&
            auth_verify_password(name, password);
        memset(password, 0, sizeof(password));
        if (!accepted)
        {
            put_text("su: authentication failed\n");
            return 1;
        }
    }
    return launch_login_shell(&target);
}
