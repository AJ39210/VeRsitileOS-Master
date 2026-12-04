#include <stdbool.h>
#include <stdint.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <os/gui.h>
#include "commands/shell_control.h"

#define INPUT_SIZE 128
#define PATH_BUFFER_SIZE 256
#define COLOR_DEFAULT 0x00E6EDF3
#define COLOR_GREEN 0x0040FF40
#define COLOR_BLUE 0x004080FF

static char current_directory[PATH_BUFFER_SIZE] = "/";
static char current_username[32] = "root";
static char current_hostname[64] = "localhost";
static char current_home[PATH_BUFFER_SIZE] = "/root";

static bool output_bytes(const char *buffer, size_t size)
{
    size_t written = 0;
    while (written < size)
    {
        ssize_t result = write(
            STDOUT_FILENO,
            buffer + written,
            size - written);
        if (result > 0)
            written += (size_t)result;
        else if (result < 0 && errno == EAGAIN)
            yield();
        else
            return false;
    }
    return true;
}

static void output_char(char character)
{
    (void)output_bytes(&character, 1);
}

static void output_text(const char *text)
{
    if (text)
        (void)output_bytes(text, strlen(text));
}

static void copy_field(char *destination, size_t capacity, const char *source)
{
    size_t length = 0;
    while (source[length] && length + 1 < capacity)
    {
        destination[length] = source[length];
        length++;
    }
    destination[length] = '\0';
}

static void load_prompt_identity(void)
{
    uint32_t uid = os_geteuid();
    FILE *accounts = fopen("/etc/passwd", "rb");
    if (accounts)
    {
        char line[512];
        while (fgets(line, sizeof(line), accounts))
        {
            char *fields[5];
            size_t count = 0;
            fields[count++] = line;
            for (char *cursor = line; *cursor && count < 5; cursor++)
            {
                if (*cursor == ':' || *cursor == '\n' || *cursor == '\r')
                {
                    *cursor = '\0';
                    if (cursor[1] == '\0')
                        break;
                    fields[count++] = cursor + 1;
                }
            }
            if (count < 5)
                continue;
            uint32_t account_uid = 0;
            bool valid_uid = fields[1][0] != '\0';
            for (const char *digit = fields[1]; *digit; digit++)
            {
                if (*digit < '0' || *digit > '9' ||
                    account_uid > (UINT32_MAX - (uint32_t)(*digit - '0')) / 10)
                {
                    valid_uid = false;
                    break;
                }
                account_uid = account_uid * 10 + (uint32_t)(*digit - '0');
            }
            if (valid_uid && account_uid == uid)
            {
                copy_field(current_username, sizeof(current_username), fields[0]);
                copy_field(current_home, sizeof(current_home), fields[3]);
                break;
            }
        }
        (void)fclose(accounts);
    }

    FILE *hostname = fopen("/etc/system/host", "rb");
    if (hostname)
    {
        char line[sizeof(current_hostname)];
        if (fgets(line, sizeof(line), hostname))
        {
            size_t length = strlen(line);
            while (length && (line[length - 1] == '\n' ||
                              line[length - 1] == '\r'))
                line[--length] = '\0';
            if (length)
                copy_field(current_hostname, sizeof(current_hostname), line);
        }
        (void)fclose(hostname);
    }
}

static void print_prompt_path(void)
{
    size_t home_length = strlen(current_home);
    if (home_length && strcmp(current_directory, current_home) == 0)
    {
        output_text("~/");
        return;
    }
    if (home_length &&
        strncmp(current_directory, current_home, home_length) == 0 &&
        (current_directory[home_length] == '/' ||
         current_directory[home_length] == '\0'))
    {
        output_text("~");
        output_text(current_directory + home_length);
        return;
    }
    output_text(current_directory);
}

static void print_prompt(void)
{
    (void)os_console_set_color(COLOR_GREEN);
    output_text(current_username);
    output_char('@');
    output_text(current_hostname);
    (void)os_console_set_color(COLOR_DEFAULT);
    output_char(':');
    (void)os_console_set_color(COLOR_BLUE);
    print_prompt_path();
    (void)os_console_set_color(COLOR_DEFAULT);
    output_text(os_geteuid() == 0 ? "# " : "$ ");
}

static bool make_path(
    const char *input_path,
    char output[PATH_BUFFER_SIZE])
{
    if (!input_path || !*input_path)
        return false;

    size_t length = 0;
    output[length++] = '/';

    if (*input_path != '/')
    {
        const char *base = current_directory;
        if (*base == '/')
            base++;
        while (*base)
        {
            if (length >= PATH_BUFFER_SIZE - 1)
                return false;
            output[length++] = *base++;
        }
        if (length > 1 && output[length - 1] != '/')
        {
            if (length >= PATH_BUFFER_SIZE - 1)
                return false;
            output[length++] = '/';
        }
    }

    const char *cursor = input_path;
    while (*cursor == '/')
        cursor++;
    while (*cursor)
    {
        const char *start = cursor;
        while (*cursor && *cursor != '/')
            cursor++;
        size_t component_length = (size_t)(cursor - start);
        while (*cursor == '/')
            cursor++;

        if (component_length == 1 && start[0] == '.')
            continue;
        if (component_length == 2 && start[0] == '.' &&
            start[1] == '.')
        {
            if (length > 1)
            {
                if (output[length - 1] == '/')
                    length--;
                while (length > 1 && output[length - 1] != '/')
                    length--;
                if (length > 1 && output[length - 1] == '/')
                    length--;
            }
            continue;
        }

        if (!component_length)
            continue;
        if (length > 1 && output[length - 1] != '/')
            output[length++] = '/';
        if (component_length >= PATH_BUFFER_SIZE - length)
            return false;
        memcpy(output + length, start, component_length);
        length += component_length;
    }

    if (length > 1 && output[length - 1] == '/')
        length--;
    output[length] = '\0';
    return true;
}

static void run_external_path(
    const char *executable,
    const char *display_name,
    const char *argument,
    bool *should_exit)
{
    int64_t pid = os_spawn_elf_command(executable, argument);
    if (pid < 0)
    {
        output_text(display_name);
        output_text(": command not found or could not start (");
        output_text(executable);
        output_text(", error ");
        uint64_t error = (uint64_t)(-pid);
        char digits[21];
        uint32_t count = 0;
        do
        {
            digits[count++] = (char)('0' + error % 10);
            error /= 10;
        } while (error && count < sizeof(digits));
        while (count)
            output_char(digits[--count]);
        output_text(")\n");
        return;
    }

    const char *command_name = display_name;
    for (const char *cursor = display_name; *cursor; cursor++)
    {
        if (*cursor == '/')
            command_name = cursor + 1;
    }
    bool capture_control = strcmp(command_name, "cd") == 0 ||
        strcmp(command_name, "exit") == 0;
    char control_output[PATH_BUFFER_SIZE + 8];
    size_t control_length = 0;
    bool control_overflow = false;
    char buffer[256];
    bool relay_failed = false;
    for (;;)
    {
        int64_t active = os_task_active((uint64_t)pid);
        if (active < 0)
        {
            output_text("sh: could not check command process state\n");
            break;
        }
        if (!active)
            break;

        int64_t count = os_read_child_output(buffer, sizeof(buffer));
        if (count < 0)
        {
            output_text("sh: could not read command output\n");
            break;
        }
        if (count > 0)
        {
            if (capture_control)
            {
                size_t received = (size_t)count;
                if (received > sizeof(control_output) - control_length)
                    control_overflow = true;
                else if (!control_overflow)
                {
                    memcpy(control_output + control_length, buffer, received);
                    control_length += received;
                }
            }
            else if (!output_bytes(buffer, (size_t)count) && !relay_failed)
            {
                output_text("sh: could not relay command output\n");
                relay_failed = true;
            }
        }
        yield();
    }
    for (;;)
    {
        int64_t count = os_read_child_output(buffer, sizeof(buffer));
        if (count < 0)
        {
            output_text("sh: could not read remaining command output\n");
            break;
        }
        if (!count)
            break;
        if (capture_control)
        {
            size_t received = (size_t)count;
            if (received > sizeof(control_output) - control_length)
                control_overflow = true;
            else if (!control_overflow)
            {
                memcpy(control_output + control_length, buffer, received);
                control_length += received;
            }
        }
        else if (!output_bytes(buffer, (size_t)count) && !relay_failed)
        {
            output_text("sh: could not relay command output\n");
            relay_failed = true;
        }
    }
    if (capture_control)
    {
        const char *exit_response = SHELL_CONTROL_EXIT_LINE;
        const char *cd_prefix = SHELL_CONTROL_CWD_PREFIX;
        bool handled = false;
        if (!control_overflow &&
            control_length == strlen(exit_response) &&
            memcmp(control_output, exit_response, control_length) == 0)
        {
            *should_exit = true;
            handled = true;
        }
        else if (!control_overflow &&
                 control_length > strlen(cd_prefix) &&
                 memcmp(control_output, cd_prefix, strlen(cd_prefix)) == 0 &&
                 control_output[control_length - 1] == '\n')
        {
            size_t path_length = control_length - strlen(cd_prefix) - 1;
            if (path_length < sizeof(current_directory) && path_length > 0)
            {
                memcpy(current_directory,
                    control_output + strlen(cd_prefix),
                    path_length);
                current_directory[path_length] = '\0';
                handled = true;
            }
        }
        if (!handled)
        {
            if (control_overflow)
                output_text("shell: invalid control response from command\n");
            else
                (void)output_bytes(control_output, control_length);
        }
    }
    if (strcmp(display_name, "doom") == 0 &&
        os_console_clear() < 0)
        output_text("doom: could not clear the screen after exit\n");
}

static void run_external_command(
    const char *name,
    const char *argument,
    bool *should_exit)
{
    char executable[PATH_BUFFER_SIZE];
    size_t name_length = strlen(name);
    if (name_length >= sizeof(executable) - sizeof("/sbin/"))
    {
        output_text("command name too long\n");
        return;
    }
    int length = snprintf(executable, sizeof(executable), "/bin/%s", name);
    if (length <= 0 || (size_t)length >= sizeof(executable))
    {
        output_text("command name too long\n");
        return;
    }
    FILE *candidate = fopen(executable, "rb");
    if (candidate)
        (void)fclose(candidate);
    else
    {
        length = snprintf(executable, sizeof(executable), "/sbin/%s", name);
        if (length <= 0 || (size_t)length >= sizeof(executable))
        {
            output_text("command name too long\n");
            return;
        }
    }
    run_external_path(executable, name, argument, should_exit);
}

static bool path_is_current_or_parent(const char *path)
{
    size_t length = strlen(path);
    return strncmp(current_directory, path, length) == 0 &&
        (current_directory[length] == '\0' || path[length - 1] == '/' ||
         current_directory[length] == '/');
}

static void execute_command(char *line, bool *should_exit)
{
    char *command = line;
    while (*command == ' ' || *command == '\t')
        command++;
    if (!*command)
        return;

    char *argument = command;
    while (*argument && *argument != ' ' && *argument != '\t')
        argument++;
    if (*argument)
    {
        *argument++ = '\0';
        while (*argument == ' ' || *argument == '\t')
            argument++;
    }

    if (strchr(command, '/') != NULL)
    {
        char executable[PATH_BUFFER_SIZE];
        if (!make_path(command, executable))
        {
            output_text("sh: invalid executable path\n");
            return;
        }
        run_external_path(executable, command, argument, should_exit);
    }
    else if (strcmp(command, "cd") == 0)
    {
        char path[PATH_BUFFER_SIZE];
        if (!*argument)
            memcpy(path, "/", 2);
        else if (!make_path(argument, path))
        {
            output_text("cd: invalid path\n");
            return;
        }
        run_external_command("cd", path, should_exit);
    }
    else if (strcmp(command, "chroot") == 0)
    {
        char path[PATH_BUFFER_SIZE];
        if (!*argument)
        {
            run_external_command(command, argument, should_exit);
            return;
        }
        if (!make_path(argument, path))
        {
            output_text("chroot: invalid root path\n");
            return;
        }
        run_external_command(command, path, should_exit);
    }
    else if (strcmp(command, "ls") == 0 ||
             strcmp(command, "cat") == 0 ||
             strcmp(command, "mkdir") == 0 ||
             strcmp(command, "rmdir") == 0)
    {
        char path[PATH_BUFFER_SIZE];
        if (strcmp(command, "ls") == 0 && !*argument)
        {
            memcpy(path, current_directory,
                strlen(current_directory) + 1);
        }
        else if (!*argument || !make_path(argument, path))
        {
            output_text(command);
            output_text(": usage requires a valid path\n");
            return;
        }
        if (strcmp(command, "rmdir") == 0 &&
            path_is_current_or_parent(path))
        {
            output_text("rmdir: cannot remove the current directory\n");
            return;
        }
        run_external_command(command, path, should_exit);
    }
    else if (strcmp(command, "kilo") == 0)
    {
        if (*argument && argument[0] != '-' && argument[0] != '/')
        {
            char path[PATH_BUFFER_SIZE];
            if (!make_path(argument, path))
            {
                output_text("kilo: invalid file path\n");
                return;
            }
            run_external_command(command, path, should_exit);
        }
        else
        {
            run_external_command(command, argument, should_exit);
        }
    }
    else if (strcmp(command, "vcc") == 0)
    {
        char expanded_argument[256];
        size_t used = 0;
        char *cursor = argument;
        bool output_path_next = false;
        while (*cursor)
        {
            while (*cursor == ' ' || *cursor == '\t')
                cursor++;
            if (!*cursor)
                break;
            char *token = cursor;
            while (*cursor && *cursor != ' ' && *cursor != '\t')
                cursor++;
            if (*cursor)
                *cursor++ = '\0';

            const char *value = token;
            char path[PATH_BUFFER_SIZE];
            if (output_path_next ||
                (token[0] != '-' && strcmp(token, "--help") != 0 &&
                 strcmp(token, "-h") != 0))
            {
                if (!make_path(token, path))
                {
                    output_text("vcc: invalid source or output path\n");
                    return;
                }
                value = path;
                output_path_next = false;
            }
            else if (strcmp(token, "-o") == 0)
            {
                output_path_next = true;
            }

            size_t value_length = strlen(value);
            if (used + value_length + (used ? 1 : 0) >=
                sizeof(expanded_argument))
            {
                output_text("vcc: arguments are too long\n");
                return;
            }
            if (used)
                expanded_argument[used++] = ' ';
            memcpy(expanded_argument + used, value, value_length);
            used += value_length;
        }
        if (output_path_next)
        {
            output_text("vcc: -o requires an output path\n");
            return;
        }
        expanded_argument[used] = '\0';
        run_external_command(command, expanded_argument, should_exit);
    }
    else
    {
        run_external_command(command, argument, should_exit);
    }
}

int main(int argc, char **argv)
{
    load_prompt_identity();
    if (argc > 1 && os_isdir(argv[1]) == 1)
    {
        size_t length = strlen(argv[1]);
        if (length < sizeof(current_directory))
            memcpy(current_directory, argv[1], length + 1);
    }

    output_text("VeRsitileOS Shell - type 'help' for commands\n");

    bool should_exit = false;
    while (!should_exit)
    {
        print_prompt();

        uint32_t length = 0;
        char line[INPUT_SIZE];
        output_char('_');
        for (;;)
        {
            char character;
            int64_t result = os_read(STDIN_FILENO, &character, 1);
            if (result == 1)
            {
                output_char('\b');
                if (character == '\r' || character == '\n')
                {
                    output_char('\n');
                    break;
                }
                if (character == '\b' || character == 127)
                {
                    if (length)
                    {
                        length--;
                        output_text("\b \b");
                    }
                    output_char('_');
                    continue;
                }
                if (character >= 32 && character <= 126 &&
                    length + 1 < sizeof(line))
                {
                    line[length++] = character;
                    output_char(character);
                    output_char('_');
                    continue;
                }
                output_char('_');
            }
            else if (result < 0 && result != -EAGAIN)
            {
                output_char('\b');
                output_text("\nterminal: keyboard input failed\n");
                return 1;
            }
            yield();
        }

        line[length] = '\0';
        execute_command(line, &should_exit);
    }
    return 0;
}
