#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <os/gui.h>
#include "../auth.h"
#include "common.h"

#define COMMAND_BUFFER 256

static bool find_command(
    const char *name,
    char path[COMMAND_BUFFER]
)
{
    if (name[0] == '/')
    {
        int length = snprintf(path, COMMAND_BUFFER, "%s", name);
        return length > 0 && length < COMMAND_BUFFER;
    }
    const char *directories[] = {"/bin", "/sbin"};
    for (size_t i = 0; i < sizeof(directories) / sizeof(directories[0]); i++)
    {
        int length = snprintf(
            path, COMMAND_BUFFER, "%s/%s", directories[i], name);
        if (length <= 0 || length >= COMMAND_BUFFER)
            return false;
        FILE *file = fopen(path, "rb");
        if (file)
            return fclose(file) == 0;
    }
    return false;
}

static int execute_command(const char *path, const char *argument)
{
    int64_t pid = os_spawn_elf_command(path, argument);
    if (pid < 0)
    {
        printf("sudo: cannot execute %s (error %lld)\n",
               path, (long long)pid);
        return 1;
    }
    char buffer[256];
    for (;;)
    {
        int64_t active = os_task_active((uint64_t)pid);
        if (active < 0)
        {
            put_text("sudo: could not check command process state\n");
            return 1;
        }
        int64_t count = os_read_child_output(buffer, sizeof(buffer));
        if (count < 0)
        {
            put_text("sudo: could not read command output\n");
            return 1;
        }
        if (count > 0 &&
            write(STDOUT_FILENO, buffer, (size_t)count) != count)
        {
            put_text("sudo: could not relay command output\n");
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
            put_text("sudo: could not relay remaining command output\n");
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 2 || !argv[1] || !argv[1][0])
    {
        put_text("Usage: sudo command [arguments]\n");
        return 2;
    }
    auth_user_t caller;
    if (!auth_find_uid(os_getuid(), &caller))
    {
        put_text("sudo: caller account is missing\n");
        return 1;
    }
    if (caller.uid != 0 &&
        !auth_is_group_member("sudo", caller.name) &&
        !auth_is_group_member("wheel", caller.name))
    {
        put_text("sudo: user is not in the sudo or wheel group\n");
        return 1;
    }

    char command[COMMAND_BUFFER];
    char *cursor = argv[1];
    while (*cursor == ' ' || *cursor == '\t')
        cursor++;
    size_t command_length = 0;
    while (cursor[command_length] &&
           cursor[command_length] != ' ' &&
           cursor[command_length] != '\t')
    {
        if (command_length + 1 >= sizeof(command))
        {
            put_text("sudo: command name is too long\n");
            return 2;
        }
        command[command_length] = cursor[command_length];
        command_length++;
    }
    if (!command_length)
    {
        put_text("Usage: sudo command [arguments]\n");
        return 2;
    }
    command[command_length] = '\0';
    cursor += command_length;
    while (*cursor == ' ' || *cursor == '\t')
        cursor++;

    char path[COMMAND_BUFFER];
    if (!find_command(command, path))
    {
        printf("sudo: command not found: %s\n", command);
        return 127;
    }
    if (caller.uid != 0)
    {
        char password[AUTH_PASSWORD_MAX + 1] = {0};
        char prompt[AUTH_NAME_MAX + 32];
        snprintf(prompt, sizeof(prompt), "[sudo] password for %s: ",
                 caller.name);
        bool accepted = auth_read_secret(
            prompt, password, sizeof(password)) &&
            auth_verify_password(caller.name, password);
        memset(password, 0, sizeof(password));
        if (!accepted)
        {
            put_text("sudo: authentication failed\n");
            return 1;
        }
    }
    return execute_command(path, cursor);
}
