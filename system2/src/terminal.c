#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>

#include <os/gui.h>
#include "auth.h"

#define LOGIN_LINE_MAX 64

static void output_text(const char *text)
{
    if (text)
        (void)write(STDOUT_FILENO, text, strlen(text));
}

static void output_number(uint64_t value)
{
    char digits[21];
    size_t count = 0;
    do
    {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value && count < sizeof(digits));
    while (count)
        (void)write(STDOUT_FILENO, &digits[--count], 1);
}

static int relay_output(const char *buffer, size_t size)
{
    size_t written = 0;
    while (written < size)
    {
        ssize_t result = write(
            STDOUT_FILENO,
            buffer + written,
            size - written);
        if (result <= 0)
            return 1;
        written += (size_t)result;
    }
    return 0;
}

static int relay_child_output(void)
{
    char buffer[256];
    for (;;)
    {
        int64_t count = os_read_child_output(buffer, sizeof(buffer));
        if (count < 0)
            return 1;
        if (!count)
            return 0;
        if (relay_output(buffer, (size_t)count))
            return 1;
    }
}

static bool read_login_value(
    const char *prompt,
    char *value,
    size_t capacity,
    bool echo
)
{
    output_text(prompt);
    size_t length = 0;
    size_t overflow_count = 0;
    for (;;)
    {
        char character;
        ssize_t result = read(STDIN_FILENO, &character, 1);
        if (result < 0 && errno == EAGAIN)
        {
            yield();
            continue;
        }
        if (result <= 0)
            return false;
        if (character == '\r' || character == '\n')
        {
            output_text("\n");
            break;
        }
        if (character == '\b' || character == 127)
        {
            if (overflow_count)
                overflow_count--;
            else if (length)
            {
                value[--length] = '\0';
                if (echo)
                    output_text("\b \b");
            }
            continue;
        }
        if (character < 32 || character > 126)
            continue;
        if (length + 1 >= capacity)
        {
            if (overflow_count != SIZE_MAX)
                overflow_count++;
            continue;
        }
        value[length++] = character;
        value[length] = '\0';
        if (echo)
            (void)write(STDOUT_FILENO, &character, 1);
    }
    value[length] = '\0';
    if (overflow_count)
    {
        memset(value, 0, capacity);
        return false;
    }
    return length > 0;
}

static bool login_installed_user(char home[AUTH_HOME_MAX + 1])
{
    memcpy(home, "/", sizeof("/"));
    FILE *accounts = fopen("/etc/passwd", "rb");
    if (!accounts)
    {
        output_text("login: account database is unavailable\n");
        return false;
    }
    if (fclose(accounts) != 0)
    {
        output_text("login: could not close the account database\n");
        return false;
    }

    for (;;)
    {
        char username[LOGIN_LINE_MAX] = {0};
        char password[AUTH_PASSWORD_MAX + 1] = {0};
        auth_user_t user;
        uint32_t groups[AUTH_GROUP_LIMIT];
        uint32_t group_count = 0;
        if (!read_login_value("login: ", username, sizeof(username), true) ||
            !read_login_value(
                "Password: ", password, sizeof(password), false))
        {
            memset(password, 0, sizeof(password));
            output_text("login: input failed\n");
            return false;
        }

        bool authenticated = auth_find_user(username, &user) &&
            auth_verify_password(username, password);
        memset(password, 0, sizeof(password));
        if (!authenticated ||
            !auth_load_groups(username, groups, &group_count))
        {
            output_text("Login incorrect\n");
            continue;
        }
        if (os_setgroups(groups, group_count) < 0 ||
            os_setgid(user.gid) < 0 ||
            os_setuid(user.uid) < 0)
        {
            output_text("login: could not apply account credentials\n");
            return false;
        }
        memcpy(home, user.home, strlen(user.home) + 1);
        return true;
    }
}

int main(void)
{
    char home[AUTH_HOME_MAX + 1];
    if (!auth_recover_databases())
    {
        output_text("login: account database recovery failed\n");
        return 1;
    }
    if (!login_installed_user(home))
        return 1;

    int64_t shell_pid = os_spawn_elf_command("/bin/sh", home);
    if (shell_pid < 0)
    {
        output_text("terminal: unable to start /bin/sh (error ");
        output_number((uint64_t)-shell_pid);
        output_text(")\n");
        return 1;
    }

    for (;;)
    {
        int64_t active = os_task_active((uint64_t)shell_pid);
        if (active < 0)
        {
            output_text("terminal: could not check shell process state\n");
            return 1;
        }
        if (!active)
            break;

        char buffer[256];
        int64_t count = os_read_child_output(buffer, sizeof(buffer));
        if (count < 0)
        {
            output_text("terminal: could not read shell output\n");
            return 1;
        }
        if (count > 0)
        {
            if (relay_output(buffer, (size_t)count))
            {
                output_text("terminal: could not relay shell output\n");
                return 1;
            }
        }
        yield();
    }

    if (relay_child_output())
    {
        output_text("terminal: could not relay remaining shell output\n");
        return 1;
    }
    return 0;
}
