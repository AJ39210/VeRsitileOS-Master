#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include <os/gui.h>
#include <unistd.h>

static int windows_error(DWORD error)
{
    switch (error)
    {
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND: return ENOENT;
        case ERROR_ACCESS_DENIED: return EACCES;
        case ERROR_FILENAME_EXCED_RANGE: return ENAMETOOLONG;
        case ERROR_NOT_ENOUGH_MEMORY:
        case ERROR_OUTOFMEMORY: return ENOMEM;
        default: return EIO;
    }
}

static int wide_path(const char *path, wchar_t *output, size_t capacity)
{
    int required = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                       path, -1, NULL, 0);
    if (!required || (size_t)required > capacity)
        return required ? -ENAMETOOLONG : -EINVAL;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1,
                             output, required))
        return -EINVAL;
    return 0;
}

static int utf8_name(const wchar_t *name, char *output, size_t capacity)
{
    int required = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name,
                                       -1, NULL, 0, NULL, NULL);
    if (!required || (size_t)required > capacity)
        return -ENAMETOOLONG;
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name, -1,
                             output, required, NULL, NULL))
        return -EINVAL;
    return 0;
}

static int join_path(
    const wchar_t *directory, const wchar_t *name, wchar_t *output,
    size_t capacity)
{
    size_t directory_length = wcslen(directory);
    int length = _snwprintf(output, capacity, L"%ls%ls%ls", directory,
                            directory_length &&
                                    directory[directory_length - 1] != L'/' &&
                                    directory[directory_length - 1] != L'\\'
                                ? L"\\" : L"",
                            name);
    return length < 0 || (size_t)length >= capacity ? -ENAMETOOLONG : 0;
}

int64_t os_readdir(
    os_directory_request_t *request,
    os_directory_entry_t *entries)
{
    if (!request || !entries || !request->capacity ||
        request->capacity > SIZE_MAX / sizeof(*entries))
        return -EINVAL;
    wchar_t directory[1024];
    int result = wide_path(request->path, directory,
                           sizeof(directory) / sizeof(directory[0]));
    if (result < 0)
        return result;

    wchar_t pattern[1100];
    if (join_path(directory, L"*", pattern,
                  sizeof(pattern) / sizeof(pattern[0])) < 0)
        return -ENAMETOOLONG;
    WIN32_FIND_DATAW data;
    HANDLE search = FindFirstFileW(pattern, &data);
    if (search == INVALID_HANDLE_VALUE)
        return -windows_error(GetLastError());

    uint64_t skipped = 0;
    uint64_t written = 0;
    do
    {
        if (wcscmp(data.cFileName, L".") == 0 ||
            wcscmp(data.cFileName, L"..") == 0 ||
            data.cFileName[0] == L'.')
            continue;
        if (skipped++ < request->offset)
            continue;

        os_directory_entry_t *entry = &entries[written];
        memset(entry, 0, sizeof(*entry));
        if (utf8_name(data.cFileName, entry->name, sizeof(entry->name)) < 0)
        {
            FindClose(search);
            return -ENAMETOOLONG;
        }
        entry->is_directory =
            (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        entry->size = (uint64_t)data.nFileSizeHigh << 32 | data.nFileSizeLow;
        written++;
    } while (written < request->capacity && FindNextFileW(search, &data));

    DWORD error = GetLastError();
    FindClose(search);
    if (error != ERROR_NO_MORE_FILES && written < request->capacity)
        return -windows_error(error);
    return (int64_t)written;
}

int64_t os_isdir(const char *path)
{
    wchar_t wide[1024];
    int result = wide_path(path, wide, sizeof(wide) / sizeof(wide[0]));
    if (result < 0)
        return result;
    DWORD attributes = GetFileAttributesW(wide);
    if (attributes == INVALID_FILE_ATTRIBUTES)
        return -windows_error(GetLastError());
    return (attributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
}

static bool supported_native_executable(const char *path)
{
    const char *extension = strrchr(path, '.');
    return extension &&
        (_stricmp(extension, ".exe") == 0 ||
         _stricmp(extension, ".com") == 0);
}

static int64_t launch_native_executable(const char *path)
{
    wchar_t executable[1024];
    wchar_t command_line[2200];
    int result = wide_path(path, executable,
                           sizeof(executable) / sizeof(executable[0]));
    if (result < 0)
        return result;
    DWORD attributes = GetFileAttributesW(executable);
    if (attributes == INVALID_FILE_ATTRIBUTES)
        return -windows_error(GetLastError());
    if (attributes & FILE_ATTRIBUTE_DIRECTORY)
        return -EACCES;

    int length = _snwprintf(command_line,
                            sizeof(command_line) / sizeof(command_line[0]),
                            L"\"%ls\"", executable);
    if (length < 0 || (size_t)length >=
                          sizeof(command_line) / sizeof(command_line[0]))
        return -ENAMETOOLONG;

    STARTUPINFOW startup = {.cb = sizeof(startup)};
    PROCESS_INFORMATION process;
    if (!CreateProcessW(executable, command_line, NULL, NULL, FALSE,
                        DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP,
                        NULL, NULL, &startup, &process))
        return -windows_error(GetLastError());
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return 0;
}

int64_t os_launch_file(const char *path)
{
    if (!path || !path[0])
        return -EINVAL;
    if (supported_native_executable(path))
        return launch_native_executable(path);

    const char *extension = strrchr(path, '.');
    if (!extension || _stricmp(extension, ".elf") != 0)
        return -ENOEXEC;

    const char *base = strrchr(path, '/');
    const char *backslash = strrchr(path, '\\');
    if (!base || (backslash && backslash > base))
        base = backslash;
    base = base ? base + 1 : path;
    if (_stricmp(base, "doom.elf") != 0 &&
        _stricmp(base, "files.elf") != 0 &&
        _stricmp(base, "terminal.elf") != 0)
        return -ENOEXEC;

    const char *handle_text = getenv("VOS_DESKTOP_LAUNCH_HANDLE");
    if (!handle_text || !handle_text[0])
        return -ENOTCONN;
    char *end = NULL;
    uintptr_t handle_value = (uintptr_t)_strtoui64(handle_text, &end, 10);
    if (!end || *end)
        return -EINVAL;
    os_file_launch_request_t request = {0};
    int count = snprintf(request.path, sizeof(request.path), "%s", path);
    if (count < 0 || (size_t)count >= sizeof(request.path))
        return -ENAMETOOLONG;
    DWORD written = 0;
    if (!WriteFile((HANDLE)handle_value, &request, sizeof(request), &written,
                   NULL))
        return -windows_error(GetLastError());
    return written == sizeof(request) ? 0 : -EIO;
}

int64_t os_read(int descriptor, void *buffer, uint64_t size)
{
    if (descriptor != STDIN_FILENO)
        return -EBADF;
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    if (!input || input == INVALID_HANDLE_VALUE)
        return -EIO;
    if (GetFileType(input) == FILE_TYPE_PIPE)
    {
        DWORD available = 0;
        if (!PeekNamedPipe(input, NULL, 0, NULL, &available, NULL))
        {
            DWORD error = GetLastError();
            return error == ERROR_BROKEN_PIPE ? 0 : -windows_error(error);
        }
        if (!available)
            return -EAGAIN;
    }
    DWORD requested = size > UINT32_MAX ? UINT32_MAX : (DWORD)size;
    DWORD received = 0;
    if (!ReadFile(input, buffer, requested, &received, NULL))
        return -windows_error(GetLastError());
    return received;
}

void yield(void)
{
    Sleep(1);
}
