#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <os/gui.h>

#ifndef VOS_NATIVE_CHILD_BINARY
#define VOS_NATIVE_CHILD_BINARY "build/native-child.exe"
#endif

#define FIXTURE_PATH_CAPACITY 1024
#define OUTPUT_CAPACITY 32768
#define DOOM_START_ATTEMPTS 40

static wchar_t fixture_root[FIXTURE_PATH_CAPACITY];
static wchar_t hidden_path[FIXTURE_PATH_CAPACITY];
static wchar_t source_path[FIXTURE_PATH_CAPACITY];
static wchar_t native_app_path[FIXTURE_PATH_CAPACITY];
static wchar_t marker_path[FIXTURE_PATH_CAPACITY];
static wchar_t vos_app_path[FIXTURE_PATH_CAPACITY];
static char fixture_root_utf8[FIXTURE_PATH_CAPACITY];
static uint32_t doom_frame[VOS_DOOM_FRAME_PIXEL_COUNT];
static uint64_t files_pid;
static uint64_t doom_pid;

static bool join_path(
    const wchar_t *directory,
    const wchar_t *name,
    wchar_t *output,
    size_t capacity)
{
    int length = _snwprintf(
        output, capacity, L"%ls\\%ls", directory, name);
    return length >= 0 && (size_t)length < capacity;
}

static bool make_directory(void)
{
    wchar_t temporary_directory[FIXTURE_PATH_CAPACITY];
    DWORD length = GetTempPathW(
        (DWORD)(sizeof(temporary_directory) / sizeof(temporary_directory[0])),
        temporary_directory);
    if (!length ||
        length >= sizeof(temporary_directory) / sizeof(temporary_directory[0]))
        return false;

    if (!GetTempFileNameW(temporary_directory, L"vos", 0, fixture_root))
        return false;
    if (!DeleteFileW(fixture_root) || !CreateDirectoryW(fixture_root, NULL))
        return false;

    int bytes = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, fixture_root, -1,
        fixture_root_utf8, sizeof(fixture_root_utf8), NULL, NULL);
    return bytes > 0 && (size_t)bytes < sizeof(fixture_root_utf8);
}

static bool write_file(
    const wchar_t *path,
    const void *contents,
    size_t size)
{
    HANDLE file = CreateFileW(
        path, GENERIC_WRITE, 0, NULL, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return false;

    const uint8_t *bytes = contents;
    size_t written_total = 0;
    while (written_total < size)
    {
        DWORD written = 0;
        DWORD requested = size - written_total > UINT32_MAX
            ? UINT32_MAX : (DWORD)(size - written_total);
        if (!WriteFile(
                file, bytes + written_total, requested, &written, NULL) ||
            !written)
        {
            CloseHandle(file);
            return false;
        }
        written_total += written;
    }

    return CloseHandle(file) != 0;
}

static bool create_fixture(void)
{
    static const char hidden_contents[] = "hidden\n";
    static const char source_contents[] = "int main(void) { return 0; }\n";
    static const char vos_contents[] = "VOS app launch request fixture\n";

    if (!make_directory() ||
        !join_path(fixture_root, L".private", hidden_path,
                   sizeof(hidden_path) / sizeof(hidden_path[0])) ||
        !join_path(fixture_root, L"notes.c", source_path,
                   sizeof(source_path) / sizeof(source_path[0])) ||
        !join_path(fixture_root, L"native-child.exe", native_app_path,
                   sizeof(native_app_path) / sizeof(native_app_path[0])) ||
        !join_path(fixture_root, L"launched", marker_path,
                   sizeof(marker_path) / sizeof(marker_path[0])) ||
        !join_path(fixture_root, L"doom.elf", vos_app_path,
                   sizeof(vos_app_path) / sizeof(vos_app_path[0])))
        return false;

    wchar_t child_binary[FIXTURE_PATH_CAPACITY];
    int child_length = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, VOS_NATIVE_CHILD_BINARY, -1,
        child_binary, (int)(sizeof(child_binary) / sizeof(child_binary[0])));
    if (!child_length || !CopyFileW(child_binary, native_app_path, TRUE))
        return false;

    size_t root_length = strlen(fixture_root_utf8);
    if (root_length + sizeof("/doom.elf") >
        sizeof(((os_file_launch_request_t *)0)->path))
        return false;

    return write_file(
            hidden_path, hidden_contents, sizeof(hidden_contents) - 1) &&
        write_file(source_path, source_contents, sizeof(source_contents) - 1) &&
        write_file(vos_app_path, vos_contents, sizeof(vos_contents) - 1);
}

static bool find_entry_index(
    const char *output,
    const char *name,
    uint32_t *index)
{
    const char *line = output;
    while (*line)
    {
        char *end = NULL;
        unsigned long parsed = strtoul(line, &end, 10);
        if (end != line && strncmp(end, " [F] ", 5) == 0 &&
            strncmp(end + 5, name, strlen(name)) == 0 &&
            (end[5 + strlen(name)] == '\r' ||
             end[5 + strlen(name)] == '\n' ||
             end[5 + strlen(name)] == '\0'))
        {
            *index = (uint32_t)parsed;
            return true;
        }
        const char *next = strchr(line, '\n');
        if (!next)
            break;
        line = next + 1;
    }
    return false;
}

static bool collect_files_output(
    uint64_t pid,
    char *output,
    size_t capacity,
    size_t *length,
    bool wait_for_exit)
{
    for (int attempt = 0; attempt < 400; attempt++)
    {
        char buffer[1024];
        int64_t count = os_read_task_output(pid, buffer, sizeof(buffer));
        if (count > 0)
        {
            if (*length + 1 >= capacity)
                return false;
            size_t available = capacity - *length - 1;
            size_t copied = (size_t)count < available
                ? (size_t)count : available;
            memcpy(output + *length, buffer, copied);
            *length += copied;
            output[*length] = '\0';
        }
        else if (count < 0 && count != -EAGAIN &&
                 count != -EIO && count != -EPIPE)
            return false;

        int64_t active = os_task_active(pid);
        if (active < 0)
            return false;
        if (wait_for_exit && active == 0 && count <= 0)
            return true;
        if (!wait_for_exit)
        {
            uint32_t ignored;
            if (find_entry_index(output, "notes.c", &ignored) &&
                find_entry_index(output, "native-child.exe", &ignored) &&
                find_entry_index(output, "doom.elf", &ignored))
                return true;
        }
        Sleep(10);
    }
    return false;
}

static bool wait_for_marker(void)
{
    for (int attempt = 0; attempt < 100; attempt++)
    {
        HANDLE marker = CreateFileW(
            marker_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE |
            FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (marker != INVALID_HANDLE_VALUE)
        {
            char contents[8];
            DWORD received = 0;
            BOOL read_ok = ReadFile(
                marker, contents, sizeof(contents), &received, NULL);
            CloseHandle(marker);
            return read_ok && received == sizeof(contents) &&
                memcmp(contents, "started\n", sizeof(contents)) == 0;
        }
        Sleep(10);
    }
    return false;
}

static void cleanup_fixture(void)
{
    if (files_pid)
        os_terminate_child(files_pid);
    if (doom_pid)
        os_terminate_child(doom_pid);
    if (marker_path[0]) DeleteFileW(marker_path);
    if (hidden_path[0]) DeleteFileW(hidden_path);
    if (source_path[0]) DeleteFileW(source_path);
    if (native_app_path[0]) DeleteFileW(native_app_path);
    if (vos_app_path[0]) DeleteFileW(vos_app_path);
    if (fixture_root[0]) DeleteFileW(fixture_root);
    if (fixture_root[0]) RemoveDirectoryW(fixture_root);
}

static bool run_files_smoke(void)
{
    if (!SetEnvironmentVariableW(L"USERPROFILE", fixture_root) ||
        !SetEnvironmentVariableW(L"VOS_WINDOWS_SMOKE_MARKER", marker_path))
        return false;

    int64_t started = os_spawn_terminal("/bin/files");
    if (started < 0)
    {
        fprintf(stderr, "Could not start Files app: %lld\n",
                (long long)started);
        return false;
    }
    files_pid = (uint64_t)started;

    char output[OUTPUT_CAPACITY] = {0};
    size_t output_length = 0;
    if (!collect_files_output(
            files_pid, output, sizeof(output), &output_length, false))
    {
        fprintf(stderr, "Files app did not list the home directory\n");
        return false;
    }

    uint32_t source_index;
    uint32_t native_app_index;
    uint32_t vos_app_index;
    if (!strstr(output, "notes.c") || strstr(output, ".private") ||
        !find_entry_index(output, "notes.c", &source_index) ||
        !find_entry_index(
            output, "native-child.exe", &native_app_index) ||
        !find_entry_index(output, "doom.elf", &vos_app_index))
    {
        fprintf(stderr, "Files did not show the expected home entries\n");
        return false;
    }

    char commands[160];
    int commands_length = snprintf(
        commands, sizeof(commands),
        "open %u\nopen %u\nopen %u\nhelp\nexit\n",
        source_index, native_app_index, vos_app_index);
    if (commands_length < 0 || (size_t)commands_length >= sizeof(commands) ||
        os_write_terminal_input(
            files_pid, commands, (uint64_t)commands_length) != commands_length ||
        !collect_files_output(
            files_pid, output, sizeof(output), &output_length, true))
    {
        fprintf(stderr, "Files app did not complete its open requests\n");
        return false;
    }

    char expected_vos_path[sizeof(((os_file_launch_request_t *)0)->path)];
    size_t root_length = strlen(fixture_root_utf8);
    memcpy(expected_vos_path, fixture_root_utf8, root_length + 1);
    for (size_t i = 0; i < root_length; i++)
        if (expected_vos_path[i] == '\\')
            expected_vos_path[i] = '/';
    memcpy(expected_vos_path + root_length, "/doom.elf", sizeof("/doom.elf"));

    os_file_launch_request_t request;
    if (os_read_file_launch_request(files_pid, &request) != 0 ||
        strcmp(request.path, expected_vos_path) != 0 ||
        !strstr(output, "Cannot open this file (not an executable)") ||
        !strstr(output, "Launching app") ||
        !strstr(output, "Commands: ls, cd PATH, open INDEX") ||
        strstr(output, ".private"))
    {
        fprintf(stderr, "Files did not enforce launch rules or hide dotfiles\n");
        return false;
    }

    os_release_child(files_pid);
    files_pid = 0;
    if (!wait_for_marker())
    {
        fprintf(stderr, "Native Windows app did not launch through Files\n");
        return false;
    }
    return true;
}

static bool run_doom_smoke(void)
{
    int64_t started = os_spawn_elf_command("/bin/doom", "");
    if (started < 0)
    {
        fprintf(stderr, "Could not start Doom app: %lld\n",
                (long long)started);
        return false;
    }
    doom_pid = (uint64_t)started;

    int64_t active = 0;
    bool frame_received = false;
    for (int attempt = 0; attempt < DOOM_START_ATTEMPTS; attempt++)
    {
        Sleep(100);
        active = os_task_active(doom_pid);
        if (os_doom_frame_read(doom_frame, VOS_DOOM_FRAME_PIXEL_COUNT) == 1)
            frame_received = true;
        if (active <= 0)
            break;
    }
    if (active != 1)
    {
        fprintf(stderr, "Doom did not remain active after startup\n");
        return false;
    }
    if (!frame_received)
    {
        fprintf(stderr, "Doom did not publish an embedded framebuffer\n");
        return false;
    }

    os_keyboard_event_t key_event = {
        .scancode = 4,
        .pressed = 1
    };
    if (os_doom_key_event(&key_event) != 0)
    {
        fprintf(stderr, "Could not deliver keyboard input to Doom\n");
        return false;
    }
    if (os_terminate_child(doom_pid) != 0)
    {
        fprintf(stderr, "Could not stop the Doom test process\n");
        return false;
    }
    doom_pid = 0;
    return true;
}

int main(void)
{
    if (!create_fixture())
    {
        fprintf(stderr, "Could not create Windows Files smoke-test fixture\n");
        cleanup_fixture();
        return 1;
    }

    bool files_ok = run_files_smoke();
    bool doom_ok = files_ok && run_doom_smoke();
    cleanup_fixture();
    if (!files_ok || !doom_ok)
        return 1;

    puts("Windows Files home, hidden-file, and app-launch smoke test passed.");
    puts("Windows embedded Doom frame, input, and process smoke test passed.");
    return 0;
}
