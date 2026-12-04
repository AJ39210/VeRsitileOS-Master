#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <os/gui.h>
#include "common.h"

static void put_logo(const char *text)
{
    const uint8_t *cursor = (const uint8_t *)text;
    while (*cursor)
    {
        uint8_t first = *cursor++;
        if (first < 0x80)
        {
            (void)write(STDOUT_FILENO, &first, 1);
            continue;
        }
        uint32_t codepoint;
        if ((first & 0xE0) == 0xC0 && *cursor)
            codepoint = ((uint32_t)(first & 0x1F) << 6) |
                (*cursor++ & 0x3F);
        else if ((first & 0xF0) == 0xE0 && cursor[0] && cursor[1])
        {
            codepoint = ((uint32_t)(first & 0x0F) << 12) |
                ((uint32_t)(cursor[0] & 0x3F) << 6) |
                (cursor[1] & 0x3F);
            cursor += 2;
        }
        else if ((first & 0xF8) == 0xF0 &&
                 cursor[0] && cursor[1] && cursor[2])
        {
            codepoint = ((uint32_t)(first & 0x07) << 18) |
                ((uint32_t)(cursor[0] & 0x3F) << 12) |
                ((uint32_t)(cursor[1] & 0x3F) << 6) |
                (cursor[2] & 0x3F);
            cursor += 3;
        }
        else
        {
            put_text("?");
            continue;
        }

        char output = '?';
        if (codepoint >= 0x2800 && codepoint <= 0x28FF)
        {
            uint8_t dots = (uint8_t)(codepoint - 0x2800);
            uint32_t density = 0;
            while (dots)
            {
                density += dots & 1;
                dots >>= 1;
            }
            output = density == 0 ? ' ' :
                density < 3 ? '.' : density < 6 ? '+' : '#';
        }
        (void)write(STDOUT_FILENO, &output, 1);
    }
}

static char *neofetch_trim_value(char *value)
{
    while (*value == ' ' || *value == '\t')
        value++;
    size_t length = strlen(value);
    while (length &&
           (value[length - 1] == '\r' || value[length - 1] == '\n' ||
            value[length - 1] == ' ' || value[length - 1] == '\t'))
        value[--length] = '\0';
    return value;
}

static bool neofetch_read_desktop_value(
    const char *key,
    char *value,
    size_t capacity
)
{
    FILE *file = fopen("/etc/system/desktop", "rb");
    if (!file)
        return false;

    char line[256];
    bool found = false;
    while (fgets(line, sizeof(line), file))
    {
        char *separator = strchr(line, '=');
        if (!separator)
            continue;
        *separator++ = '\0';
        if (strcmp(neofetch_trim_value(line), key) != 0)
            continue;

        char *setting = neofetch_trim_value(separator);
        size_t length = strlen(setting);
        if (!length || length >= capacity)
            break;
        memcpy(value, setting, length + 1);
        found = true;
        break;
    }

    bool success = found && !ferror(file);
    if (fclose(file) != 0)
        success = false;
    return success;
}

static int command_neofetch(void)
{
    char buffer[2048];
    FILE *file = fopen("/etc/neofetch/logo", "rb");
    if (file)
    {
        size_t count = fread(buffer, 1, sizeof(buffer) - 1, file);
        if (count)
        {
            buffer[count] = '\0';
            put_logo(buffer);
            if (buffer[count - 1] != '\n')
                put_text("\n");
        }
        if (ferror(file))
            put_text("neofetch: could not read logo\n");
        (void)fclose(file);
    }
    else
    {
        put_text("VeRsitileOS\n");
    }

    static const char *labels[] = {
        "OS: ", "Host: ", "Kernel: ", "Desktop Environment: "
    };
    static const char *paths[] = {
        "/etc/system/os_name",
        "/etc/system/host",
        "/sys/kernel/osrelease",
        "/etc/system/desktop"
    };
    for (uint32_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++)
    {
        put_text(labels[i]);
        if (i == 3)
        {
            char desktop_name[128];
            char window_manager[128];
            if (!neofetch_read_desktop_value(
                    "Name", desktop_name, sizeof(desktop_name)) ||
                !neofetch_read_desktop_value(
                    "WM", window_manager, sizeof(window_manager)))
            {
                put_text("unknown\n");
                put_text(
                    "neofetch: desktop identity config is incomplete\n");
                continue;
            }
            put_text(desktop_name);
            put_text(" (WM: ");
            put_text(window_manager);
            put_text(")\n");
            continue;
        }
        file = fopen(paths[i], "rb");
        if (!file)
        {
            put_text("unknown\n");
            continue;
        }
        size_t count = fread(buffer, 1, sizeof(buffer) - 1, file);
        buffer[count] = '\0';
        while (count && (buffer[count - 1] == '\n' ||
                         buffer[count - 1] == '\r'))
            buffer[--count] = '\0';
        put_text(count ? buffer : "unknown");
        put_text("\n");
        if (ferror(file))
            put_text("neofetch: file read failed\n");
        (void)fclose(file);
    }

    file = fopen("/proc/cpuinfo", "rb");
    if (file)
    {
        size_t count = fread(buffer, 1, sizeof(buffer) - 1, file);
        buffer[count] = '\0';
        char *line = buffer;
        static const char key[] = "vendor_id";
        while (*line)
        {
            if (strncmp(line, key, sizeof(key) - 1) == 0)
            {
                line += sizeof(key) - 1;
                while (*line == ' ' || *line == '\t')
                    line++;
                if (*line == ':')
                    line++;
                while (*line == ' ' || *line == '\t')
                    line++;
                char *end = line;
                while (*end && *end != '\n')
                    end++;
                *end = '\0';
                put_text("CPU: ");
                put_text(line);
                put_text("\n");
                break;
            }
            while (*line && *line != '\n')
                line++;
            if (*line)
                line++;
        }
        (void)fclose(file);
    }

    file = fopen("/proc/meminfo", "rb");
    if (file)
    {
        size_t count = fread(buffer, 1, sizeof(buffer) - 1, file);
        buffer[count] = '\0';
        const char *key = "MemTotal:";
        char *line = buffer;
        while (*line)
        {
            if (strncmp(line, key, strlen(key)) == 0)
            {
                line += strlen(key);
                while (*line == ' ' || *line == '\t')
                    line++;
                put_text("Memory: ");
                while (*line >= '0' && *line <= '9')
                    (void)write(STDOUT_FILENO, line++, 1);
                put_text(" kB installed\n");
                break;
            }
            while (*line && *line != '\n')
                line++;
            if (*line)
                line++;
        }
        (void)fclose(file);
    }
    return 0;
}

int main(void)
{
    return command_neofetch();
}
