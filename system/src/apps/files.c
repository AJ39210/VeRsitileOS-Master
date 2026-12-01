#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>

#include <os/gui.h>

#define FILES_ENTRY_LIMIT 64
#define FILES_BATCH_SIZE 8
#define FILES_PATH_SIZE 256
#define FILES_LINE_SIZE 128

typedef struct
{
    char name[256];
    bool is_directory;
} files_entry_t;

static char current_path[FILES_PATH_SIZE] = "/";
static files_entry_t entries[FILES_ENTRY_LIMIT];
static uint32_t entry_count;

static bool output_bytes(const char *buffer, size_t size)
{
    size_t written = 0;
    while (written < size)
    {
        ssize_t result = write(STDOUT_FILENO, buffer + written, size - written);
        if (result <= 0)
            return false;
        written += (size_t)result;
    }
    return true;
}

static bool output_text(const char *text)
{
    return output_bytes(text, strlen(text));
}

static bool output_number(uint32_t value)
{
    char digits[10];
    size_t length = 0;
    do
    {
        digits[length++] = (char)('0' + value % 10);
        value /= 10;
    } while (value && length < sizeof(digits));

    while (length)
    {
        char digit = digits[--length];
        if (!output_bytes(&digit, 1))
            return false;
    }
    return true;
}

static bool load_directory(void)
{
    entry_count = 0;
    uint64_t offset = 0;
    while (entry_count < FILES_ENTRY_LIMIT)
    {
        os_directory_request_t request = {
            .offset = offset,
            .capacity = FILES_BATCH_SIZE
        };
        size_t path_length = strlen(current_path);
        if (path_length >= sizeof(request.path))
            return false;
        memcpy(request.path, current_path, path_length + 1);

        os_directory_entry_t batch[FILES_BATCH_SIZE];
        int64_t count = os_readdir(&request, batch);
        if (count < 0 || (uint64_t)count > request.capacity)
            return false;

        for (int64_t i = 0; i < count; i++)
        {
            files_entry_t *entry = &entries[entry_count++];
            memcpy(entry->name, batch[i].name, sizeof(entry->name));
            entry->name[sizeof(entry->name) - 1] = '\0';
            entry->is_directory = batch[i].is_directory != 0;
        }

        offset += (uint64_t)count;
        if (count < (int64_t)request.capacity || count == 0)
            break;
        yield();
    }
    return true;
}

static bool print_entry(uint32_t index, const char *name, bool directory)
{
    size_t name_length = strlen(name);
    bool truncated = name_length > 60;
    if (truncated)
    {
        name_length = 60;
        while (name_length &&
               ((uint8_t)name[name_length] & 0xC0U) == 0x80U)
            name_length--;
    }

    return output_number(index) &&
        output_text(directory ? " [D] " : " [F] ") &&
        output_bytes(name, name_length) &&
        (!truncated || output_text("...")) &&
        (!directory || output_text("/")) &&
        output_text("\n");
}

static bool show_directory(void)
{
    if (!output_text("\fFiles (click rows; type help):\nPath: ") ||
        !output_text(current_path) ||
        !output_text("\n"))
        return false;

    uint32_t index = 0;
    if (strcmp(current_path, "/") != 0)
    {
        if (!print_entry(index++, "..", true))
            return false;
    }
    for (uint32_t i = 0; i < entry_count; i++)
    {
        if (!print_entry(index++, entries[i].name, entries[i].is_directory))
            return false;
    }
    return output_text("\n");
}

static bool set_directory(const char *path)
{
    if (!path || !*path)
        return false;

    char next_path[FILES_PATH_SIZE];
    size_t path_length = strlen(path);
    if (path[0] == '/')
    {
        if (path_length >= sizeof(next_path))
            return false;
        memcpy(next_path, path, path_length + 1);
    }
    else
    {
        size_t current_length = strlen(current_path);
        size_t separator = current_length > 1 ? 1 : 0;
        if (current_length + separator + path_length >= sizeof(next_path))
            return false;
        memcpy(next_path, current_path, current_length);
        size_t offset = current_length;
        if (separator)
            next_path[offset++] = '/';
        memcpy(next_path + offset, path, path_length + 1);
    }

    if (os_isdir(next_path) != 1)
        return false;
    memcpy(current_path, next_path, strlen(next_path) + 1);
    return load_directory();
}

static bool open_entry(uint32_t index)
{
    if (strcmp(current_path, "/") != 0)
    {
        if (index == 0)
        {
            size_t length = strlen(current_path);
            while (length > 1 && current_path[length - 1] == '/')
                current_path[--length] = '\0';
            while (length > 1 && current_path[length - 1] != '/')
                current_path[--length] = '\0';
            if (length > 1)
                current_path[--length] = '\0';
            if (!length)
                memcpy(current_path, "/", sizeof("/"));
            return load_directory();
        }
        index--;
    }

    if (index >= entry_count || !entries[index].is_directory)
        return false;

    char next_path[FILES_PATH_SIZE];
    size_t current_length = strlen(current_path);
    size_t name_length = strlen(entries[index].name);
    bool root = current_length == 1 && current_path[0] == '/';
    size_t separator = root ? 0 : 1;
    if (current_length + separator + name_length >= sizeof(next_path))
        return false;

    memcpy(next_path, current_path, current_length);
    size_t offset = current_length;
    if (separator)
        next_path[offset++] = '/';
    memcpy(next_path + offset, entries[index].name, name_length + 1);
    memcpy(current_path, next_path, offset + name_length + 1);
    return load_directory();
}

static bool parse_index(const char *text, uint32_t *index)
{
    if (!*text)
        return false;
    uint32_t value = 0;
    for (const char *cursor = text; *cursor; cursor++)
    {
        if (*cursor < '0' || *cursor > '9' ||
            value > (UINT32_MAX - (uint32_t)(*cursor - '0')) / 10)
            return false;
        value = value * 10 + (uint32_t)(*cursor - '0');
    }
    *index = value;
    return true;
}

static bool run_command(char *line)
{
    while (*line == ' ')
        line++;
    if (!*line || strcmp(line, "ls") == 0)
        return load_directory() && show_directory();
    if (strcmp(line, "help") == 0)
        return output_text(
            "\nCommands: ls, cd PATH, open INDEX, help, exit\nfiles> ");
    if (strcmp(line, "exit") == 0)
        return false;

    if (strncmp(line, "cd ", 3) == 0)
    {
        if (!set_directory(line + 3))
        {
            if (!output_text("\nfiles: cannot open directory\n"))
                return false;
            return show_directory();
        }
        return show_directory();
    }

    if (strncmp(line, "open ", 5) == 0)
    {
        uint32_t index;
        if (!parse_index(line + 5, &index) || !open_entry(index))
        {
            if (!output_text("\nfiles: entry is not a directory\n"))
                return false;
            return show_directory();
        }
        return show_directory();
    }

    if (!output_text("\nfiles: unknown command; type 'help'\nfiles> "))
        return false;
    return true;
}

int main(void)
{
    if (!load_directory() || !show_directory())
    {
        (void)output_text("Files: could not read the initial directory\n");
        return 1;
    }

    char line[FILES_LINE_SIZE];
    size_t length = 0;
    for (;;)
    {
        char character;
        int64_t result = os_read(STDIN_FILENO, &character, 1);
        if (result == -EAGAIN)
        {
            yield();
            continue;
        }
        if (result <= 0)
        {
            (void)output_text("\nFiles: input failed\n");
            return 1;
        }
        if (character == '\r' || character == '\n')
        {
            line[length] = '\0';
            if (!run_command(line))
                return 0;
            length = 0;
            continue;
        }
        if (character == '\b' || character == 127)
        {
            if (length)
            {
                length--;
                if (!output_text("\b \b"))
                    return 1;
            }
            continue;
        }
        if (character < 32 || character > 126 || length + 1 >= sizeof(line))
            continue;
        line[length++] = character;
        if (!output_bytes(&character, 1))
            return 1;
    }
}
