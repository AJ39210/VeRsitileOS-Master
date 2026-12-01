#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>

#include <os/gui.h>
#include "../auth.h"

#define LOGIN_LINE_MAX 64
#define LOGIN_ACCOUNT_LIMIT 16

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

static bool load_login_accounts(
    auth_user_t accounts[LOGIN_ACCOUNT_LIMIT],
    uint32_t *account_count
)
{
    FILE *file = fopen("/etc/passwd", "rb");
    if (!file)
    {
        output_text("login: account database is unavailable\n");
        return false;
    }

    *account_count = 0;
    char line[512];
    bool valid = true;
    while (fgets(line, sizeof(line), file))
    {
        char *separator = strchr(line, ':');
        if (!separator)
        {
            valid = false;
            break;
        }
        size_t name_length = (size_t)(separator - line);
        if (!name_length || name_length > AUTH_NAME_MAX)
            continue;
        char name[AUTH_NAME_MAX + 1];
        memcpy(name, line, name_length);
        name[name_length] = '\0';
        auth_user_t user;
        if (!auth_find_user(name, &user))
        {
            valid = false;
            break;
        }
        if (*account_count == LOGIN_ACCOUNT_LIMIT)
        {
            output_text("login: too many accounts to display\n");
            valid = false;
            break;
        }
        accounts[(*account_count)++] = user;
    }
    if (ferror(file))
        valid = false;
    if (fclose(file) != 0)
        valid = false;
    if (!valid)
        output_text("login: could not read all account records\n");
    return valid && *account_count != 0;
}

static bool read_automatic_login(auth_user_t *user)
{
    FILE *file = fopen("/etc/system/autologin", "rb");
    if (!file)
    {
        if (errno == ENOENT)
            return true;
        output_text("login: could not open the automatic-login setting\n");
        return false;
    }

    char name[LOGIN_LINE_MAX];
    bool read_ok = fgets(name, sizeof(name), file) != NULL;
    bool close_ok = fclose(file) == 0;
    if (!read_ok || !close_ok)
    {
        output_text("login: could not read the automatic-login setting\n");
        return false;
    }
    size_t length = strlen(name);
    while (length && (name[length - 1] == '\n' ||
                      name[length - 1] == '\r'))
        name[--length] = '\0';
    if (!length || strcmp(name, "disabled") == 0)
        return true;
    if (!auth_find_user(name, user))
    {
        output_text("login: automatic-login account does not exist\n");
        return false;
    }
    memcpy(user->name, name, length + 1);
    return true;
}

static bool select_login_account(
    const auth_user_t accounts[LOGIN_ACCOUNT_LIMIT],
    uint32_t account_count,
    auth_user_t *selected
)
{
    if (account_count == 1)
    {
        *selected = accounts[0];
        return true;
    }

    output_text("Available accounts:\n");
    for (uint32_t i = 0; i < account_count; i++)
    {
        output_text("  ");
        output_number(i + 1);
        output_text(") ");
        output_text(accounts[i].name);
        output_text("\n");
    }

    char choice[LOGIN_LINE_MAX];
    if (!read_login_value("Select account number: ", choice,
                          sizeof(choice), true))
        return false;
    uint32_t index = 0;
    for (const char *digit = choice; *digit; digit++)
    {
        if (*digit < '0' || *digit > '9' ||
            index > (UINT32_MAX - (uint32_t)(*digit - '0')) / 10)
            return false;
        index = index * 10 + (uint32_t)(*digit - '0');
    }
    if (!index || index > account_count)
        return false;
    *selected = accounts[index - 1];
    return true;
}

static bool login_installed_user(char home[AUTH_HOME_MAX + 1])
{
    memcpy(home, "/", sizeof("/"));
    auth_user_t accounts[LOGIN_ACCOUNT_LIMIT];
    uint32_t account_count = 0;
    if (!load_login_accounts(accounts, &account_count))
        return false;

    for (;;)
    {
        auth_user_t user;
        auth_user_t automatic_user = {0};
        char password[AUTH_PASSWORD_MAX + 1] = {0};
        uint32_t groups[AUTH_GROUP_LIMIT];
        uint32_t group_count = 0;
        if (!read_automatic_login(&automatic_user))
            return false;
        bool automatic = automatic_user.name[0] != '\0';
        if (automatic)
            user = automatic_user;
        else if (!select_login_account(accounts, account_count, &user))
        {
            output_text("login: invalid account selection\n");
            continue;
        }

        if (!automatic)
        {
            char prompt[LOGIN_LINE_MAX + 16];
            int prompt_length = snprintf(
                prompt, sizeof(prompt), "Password for %s: ", user.name);
            if (prompt_length <= 0 ||
                (size_t)prompt_length >= sizeof(prompt) ||
                !read_login_value(
                    prompt, password, sizeof(password), false))
            {
                memset(password, 0, sizeof(password));
                output_text("login: password input failed\n");
                return false;
            }
        }

        bool authenticated = automatic ||
            auth_verify_password(user.name, password);
        memset(password, 0, sizeof(password));
        if (!authenticated ||
            !auth_load_groups(user.name, groups, &group_count))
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

int main(int argc, char **argv)
{
    char home[AUTH_HOME_MAX + 1];
    bool login_mode = argc == 2 && strcmp(argv[1], "--login") == 0;
    if (argc > (login_mode ? 2 : 1))
    {
        output_text("terminal: unknown argument\n");
        return 2;
    }

    if (login_mode)
    {
        if (!auth_recover_databases())
        {
            output_text("login: account database recovery failed\n");
            return 1;
        }
        if (!login_installed_user(home))
            return 1;
    }
    else
    {
        auth_user_t user;
        if (!auth_find_uid(os_getuid(), &user))
        {
            output_text("terminal: cannot resolve current account\n");
            return 1;
        }
        memcpy(home, user.home, strlen(user.home) + 1);
    }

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
        if (count > 0 && relay_output(buffer, (size_t)count))
        {
            output_text("terminal: could not relay shell output\n");
            return 1;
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
