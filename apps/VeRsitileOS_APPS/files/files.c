#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>

#ifdef VOS_LINUX_DESKTOP
#include <pwd.h>
#include <stdlib.h>
#elif defined(VOS_WINDOWS_DESKTOP)
#include <windows.h>
#include <stdlib.h>
#endif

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
static char open_message[FILES_LINE_SIZE];
static files_entry_t entries[FILES_ENTRY_LIMIT];
static uint32_t entry_count;

static bool is_path_separator(char character)
{
#ifdef VOS_WINDOWS_DESKTOP
    return character == '/' || character == '\\';
#else
    return character == '/';
#endif
}

static bool is_absolute_path(const char *path)
{
    if (path[0] == '/')
        return true;
#ifdef VOS_WINDOWS_DESKTOP
    if (path[0] == '\\')
        return true;
    if (((path[0] >= 'A' && path[0] <= 'Z') ||
         (path[0] >= 'a' && path[0] <= 'z')) &&
        path[1] == ':' && is_path_separator(path[2]))
        return true;
#endif
    return false;
}

static bool is_root_path(const char *path)
{
    if (strcmp(path, "/") == 0)
        return true;
#ifdef VOS_WINDOWS_DESKTOP
    if (((path[0] >= 'A' && path[0] <= 'Z') ||
         (path[0] >= 'a' && path[0] <= 'z')) &&
        path[1] == ':' && is_path_separator(path[2]) && path[3] == '\0')
        return true;
#endif
    return false;
}

static void normalize_path_separators(char *path)
{
#ifdef VOS_WINDOWS_DESKTOP
    for (; *path; path++)
        if (*path == '\\')
            *path = '/';
#else
    (void)path;
#endif
}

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
    if (!is_root_path(current_path))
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

static void set_initial_directory(void)
{
#ifdef VOS_LINUX_DESKTOP
    const char *home = getenv("HOME");
    if (!home || !home[0])
    {
        struct passwd *user = getpwuid(getuid());
        if (user)
            home = user->pw_dir;
    }
    if (home && home[0] && strlen(home) < sizeof(current_path) &&
        os_isdir(home) == 1)
        memcpy(current_path, home, strlen(home) + 1);
#elif defined(VOS_WINDOWS_DESKTOP)
    wchar_t wide_home[512];
    char home[FILES_PATH_SIZE];
    DWORD length = GetEnvironmentVariableW(
        L"USERPROFILE", wide_home,
        (DWORD)(sizeof(wide_home) / sizeof(wide_home[0])));
    if (length && length < sizeof(wide_home) / sizeof(wide_home[0]))
    {
        int bytes = WideCharToMultiByte(
            CP_UTF8, WC_ERR_INVALID_CHARS, wide_home, -1,
            home, sizeof(home), NULL, NULL);
        if (bytes > 0 && (size_t)bytes < sizeof(current_path) &&
            os_isdir(home) == 1)
        {
            normalize_path_separators(home);
            memcpy(current_path, home, (size_t)bytes);
        }
    }
#endif
}

static bool set_directory(const char *path)
{
    if (!path || !*path)
        return false;

    char next_path[FILES_PATH_SIZE];
    size_t path_length = strlen(path);
    if (is_absolute_path(path))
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

    normalize_path_separators(next_path);
    if (os_isdir(next_path) != 1)
        return false;
    memcpy(current_path, next_path, strlen(next_path) + 1);
    return load_directory();
}

static bool open_entry(uint32_t index)
{
    open_message[0] = '\0';
    if (!is_root_path(current_path))
    {
        if (index == 0)
        {
            size_t length = strlen(current_path);
            while (length > 1 && is_path_separator(current_path[length - 1]))
                current_path[--length] = '\0';
#ifdef VOS_WINDOWS_DESKTOP
            if (length >= 3 && current_path[1] == ':' &&
                is_path_separator(current_path[2]))
            {
                if (length > 3)
                {
                    while (length > 3 &&
                           !is_path_separator(current_path[length - 1]))
                        current_path[--length] = '\0';
                    if (length > 3)
                        current_path[--length] = '\0';
                    else
                        current_path[3] = '\0';
                }
            }
            else
#endif
            {
                while (length > 1 &&
                       !is_path_separator(current_path[length - 1]))
                    current_path[--length] = '\0';
                if (length > 1)
                    current_path[--length] = '\0';
                if (!length)
                    memcpy(current_path, "/", sizeof("/"));
            }
            return load_directory();
        }
        index--;
    }

    if (index >= entry_count)
        return false;

    char next_path[FILES_PATH_SIZE];
    size_t current_length = strlen(current_path);
    size_t name_length = strlen(entries[index].name);
    bool root = is_root_path(current_path);
    size_t separator = root ? 0 : 1;
    if (current_length + separator + name_length >= sizeof(next_path))
        return false;

    memcpy(next_path, current_path, current_length);
    size_t offset = current_length;
    if (separator)
        next_path[offset++] = '/';
    memcpy(next_path + offset, entries[index].name, name_length + 1);
    if (entries[index].is_directory)
    {
        memcpy(current_path, next_path, offset + name_length + 1);
        return load_directory();
    }

#ifdef VOS_LINUX_DESKTOP
    int64_t result = os_launch_file(next_path);
#else
    int64_t result = os_spawn_elf(next_path);
#endif
    if (result == -EACCES || result == -ENOEXEC)
        strcpy(open_message, "Cannot open this file (not an executable)");
    else if (result < 0)
        strcpy(open_message, "files: cannot launch this app");
    else
        strcpy(open_message, "Launching app");
    return true;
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
        if (!show_directory())
            return false;
        if (!open_message[0])
            return true;
        bool displayed = output_text("\n") &&
            output_text(open_message) &&
            output_text("\n");
        open_message[0] = '\0';
        return displayed;
    }

    if (!output_text("\nfiles: unknown command; type 'help'\nfiles> "))
        return false;
    return true;
}

int main(void)
{
    set_initial_directory();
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
