#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include <os/gui.h>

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

int main(void)
{
    int64_t shell_pid = os_spawn_elf_command("/bin/sh", "");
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
