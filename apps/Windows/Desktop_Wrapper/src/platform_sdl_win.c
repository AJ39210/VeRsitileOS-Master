#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <SDL.h>

#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include <os/gui.h>

#ifndef VOS_FILES_BINARY
#define VOS_FILES_BINARY "build/files.exe"
#endif
#ifndef VOS_DOOM_BINARY
#define VOS_DOOM_BINARY "build/doom.exe"
#endif
#ifndef VOS_DOOM_WADDIR
#define VOS_DOOM_WADDIR "assets/doom"
#endif
#ifndef VOS_DOOM_IWAD
#define VOS_DOOM_IWAD "assets/freedoom1.wad"
#endif
#ifndef VOS_DOOM_WORKDIR
#define VOS_DOOM_WORKDIR "build"
#endif

#define DESKTOP_WIDTH 1180
#define DESKTOP_HEIGHT 760
#define EVENT_QUEUE_CAPACITY 256
#define PROCESS_LIMIT 16

int desktop_main(void);

typedef struct
{
    DWORD pid;
    HANDLE process;
    HANDLE job;
    HANDLE output_pipe;
    HANDLE input_pipe;
    HANDLE request_pipe;
    HANDLE doom_input_pipe;
    HANDLE doom_mapping;
    vos_doom_shared_frame_t *doom_frame;
    uint32_t last_frame_sequence;
    bool exited;
} child_process_t;

typedef struct
{
    os_mouse_event_t values[EVENT_QUEUE_CAPACITY];
    size_t head;
    size_t count;
} mouse_queue_t;

typedef struct
{
    os_keyboard_event_t values[EVENT_QUEUE_CAPACITY];
    size_t head;
    size_t count;
} keyboard_queue_t;

static SDL_Window *window;
static SDL_Renderer *renderer;
static SDL_Texture *screen_texture;
static child_process_t children[PROCESS_LIMIT];
static mouse_queue_t mouse_queue;
static keyboard_queue_t keyboard_queue;
static bool window_should_close;
static bool queue_overflow_reported;
static uint8_t mouse_buttons;
static DWORD active_doom_pid;
static int32_t last_mouse_x = DESKTOP_WIDTH / 2;
static int32_t last_mouse_y = DESKTOP_HEIGHT / 2;

static int64_t windows_error(DWORD error)
{
    switch (error)
    {
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND: return -ENOENT;
        case ERROR_ACCESS_DENIED: return -EACCES;
        case ERROR_NOT_ENOUGH_MEMORY:
        case ERROR_OUTOFMEMORY: return -ENOMEM;
        case ERROR_BROKEN_PIPE:
        case ERROR_NO_DATA: return -EPIPE;
        default: return -EIO;
    }
}

static void report_queue_overflow(void)
{
    if (!queue_overflow_reported)
    {
        fprintf(stderr, "desktop: SDL input queue is full; events were dropped\n");
        queue_overflow_reported = true;
    }
}

static void enqueue_mouse(os_mouse_event_t event)
{
    if (mouse_queue.count == EVENT_QUEUE_CAPACITY)
    {
        report_queue_overflow();
        return;
    }
    size_t tail =
        (mouse_queue.head + mouse_queue.count) % EVENT_QUEUE_CAPACITY;
    mouse_queue.values[tail] = event;
    mouse_queue.count++;
}

static void enqueue_keyboard(os_keyboard_event_t event)
{
    if (keyboard_queue.count == EVENT_QUEUE_CAPACITY)
    {
        report_queue_overflow();
        return;
    }
    size_t tail =
        (keyboard_queue.head + keyboard_queue.count) % EVENT_QUEUE_CAPACITY;
    keyboard_queue.values[tail] = event;
    keyboard_queue.count++;
}

static int clamp_delta(int32_t value)
{
    if (value > INT16_MAX)
        return INT16_MAX;
    if (value < INT16_MIN)
        return INT16_MIN;
    return (int)value;
}

static uint8_t key_character(const SDL_Keysym *keysym)
{
    SDL_Keycode key = keysym->sym;
    SDL_Keymod modifiers = (SDL_Keymod)keysym->mod;
    bool shift = (modifiers & KMOD_SHIFT) != 0;
    bool control = (modifiers & KMOD_CTRL) != 0;
    if (control && key >= SDLK_a && key <= SDLK_z)
        return (uint8_t)(key - SDLK_a + 1);
    if (key == SDLK_RETURN || key == SDLK_KP_ENTER)
        return '\n';
    if (key == SDLK_BACKSPACE)
        return '\b';
    if (key == SDLK_TAB)
        return '\t';
    if (key == SDLK_ESCAPE)
        return 27;
    if (key >= SDLK_a && key <= SDLK_z)
    {
        if (shift != ((modifiers & KMOD_CAPS) != 0))
            key = key - SDLK_a + 'A';
        return (uint8_t)key;
    }
    if (key >= SDLK_SPACE && key <= SDLK_z)
    {
        static const char shifted[] = ")!@#$%^&*(";
        if (shift && key >= SDLK_0 && key <= SDLK_9)
            return (uint8_t)shifted[key - SDLK_0];
        if (shift)
        {
            switch (key)
            {
                case SDLK_MINUS: return '_';
                case SDLK_EQUALS: return '+';
                case SDLK_LEFTBRACKET: return '{';
                case SDLK_RIGHTBRACKET: return '}';
                case SDLK_BACKSLASH: return '|';
                case SDLK_SEMICOLON: return ':';
                case SDLK_QUOTE: return '"';
                case SDLK_COMMA: return '<';
                case SDLK_PERIOD: return '>';
                case SDLK_SLASH: return '?';
                case SDLK_BACKQUOTE: return '~';
                default: break;
            }
        }
        return (uint8_t)key;
    }
    return 0;
}

static uint8_t translate_button(uint8_t button)
{
    switch (button)
    {
        case SDL_BUTTON_LEFT: return 1U;
        case SDL_BUTTON_RIGHT: return 2U;
        case SDL_BUTTON_MIDDLE: return 4U;
        default: return 0;
    }
}

static void process_mouse_motion(int x, int y, uint8_t buttons)
{
    os_mouse_event_t event = {
        .dx = (int16_t)clamp_delta(x - last_mouse_x),
        .dy = (int16_t)clamp_delta(y - last_mouse_y),
        .buttons = buttons
    };
    last_mouse_x = x;
    last_mouse_y = y;
    mouse_buttons = buttons;
    enqueue_mouse(event);
}

static void pump_events(void)
{
    SDL_Event event;
    uint32_t window_id = window ? SDL_GetWindowID(window) : 0;
    while (SDL_PollEvent(&event))
    {
        switch (event.type)
        {
            case SDL_QUIT:
                window_should_close = true;
                break;
            case SDL_WINDOWEVENT:
                if (event.window.windowID == window_id &&
                    event.window.event == SDL_WINDOWEVENT_CLOSE)
                    window_should_close = true;
                else if (event.window.windowID == window_id &&
                         event.window.event == SDL_WINDOWEVENT_FOCUS_LOST)
                {
                    mouse_buttons = 0;
                    enqueue_mouse((os_mouse_event_t){0});
                }
                break;
            case SDL_MOUSEMOTION:
                if (event.motion.windowID == window_id)
                    process_mouse_motion(
                        event.motion.x, event.motion.y,
                        (event.motion.state & SDL_BUTTON_LMASK ? 1U : 0U) |
                        (event.motion.state & SDL_BUTTON_RMASK ? 2U : 0U) |
                        (event.motion.state & SDL_BUTTON_MMASK ? 4U : 0U));
                break;
            case SDL_MOUSEBUTTONDOWN:
            case SDL_MOUSEBUTTONUP:
                if (event.button.windowID == window_id)
                {
                    uint8_t button = translate_button(event.button.button);
                    if (event.type == SDL_MOUSEBUTTONDOWN)
                        mouse_buttons |= button;
                    else
                        mouse_buttons &= (uint8_t)~button;
                    process_mouse_motion(
                        event.button.x, event.button.y, mouse_buttons);
                }
                break;
            case SDL_KEYDOWN:
            case SDL_KEYUP:
                if (event.key.windowID == window_id)
                {
                    os_keyboard_event_t translated = {
                        .scancode = (uint8_t)event.key.keysym.scancode,
                        .character = key_character(&event.key.keysym),
                        .pressed = event.type == SDL_KEYDOWN,
                        .shift = (event.key.keysym.mod & KMOD_SHIFT) != 0,
                        .caps_lock = (event.key.keysym.mod & KMOD_CAPS) != 0,
                        .extended = 0
                    };
                    enqueue_keyboard(translated);
                }
                break;
            default:
                break;
        }
    }
}

static child_process_t *find_child(uint64_t pid)
{
    for (size_t i = 0; i < PROCESS_LIMIT; i++)
        if (children[i].pid == (DWORD)pid)
            return &children[i];
    return NULL;
}

static child_process_t *available_child(void)
{
    for (size_t i = 0; i < PROCESS_LIMIT; i++)
        if (!children[i].pid)
            return &children[i];
    SetLastError(ERROR_TOO_MANY_OPEN_FILES);
    return NULL;
}

static bool add_handle(HANDLE *handles, size_t *count, HANDLE handle)
{
    if (!handle || handle == INVALID_HANDLE_VALUE)
        return true;
    for (size_t i = 0; i < *count; i++)
        if (handles[i] == handle)
            return true;
    if (*count >= 8)
        return false;
    handles[(*count)++] = handle;
    return true;
}

static bool make_job(HANDLE *job)
{
    *job = CreateJobObjectW(NULL, NULL);
    if (!*job)
        return false;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits;
    memset(&limits, 0, sizeof(limits));
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(*job, JobObjectExtendedLimitInformation,
                                 &limits, sizeof(limits)))
    {
        CloseHandle(*job);
        *job = NULL;
        return false;
    }
    return true;
}

static int64_t start_managed_child(
    bool files_app, HANDLE *output, HANDLE *input, HANDLE *request_reader)
{
    child_process_t *slot = available_child();
    if (!slot)
        return -EMFILE;
    *request_reader = NULL;
    HANDLE child_stdin = NULL, parent_stdin = NULL;
    HANDLE parent_stdout = NULL, child_stdout = NULL;
    HANDLE request_writer = NULL;
    SECURITY_ATTRIBUTES security = {
        .nLength = sizeof(security),
        .bInheritHandle = TRUE
    };
    if (!CreatePipe(&child_stdin, &parent_stdin, &security, 0) ||
        !CreatePipe(&parent_stdout, &child_stdout, &security, 0))
        goto failed;
    SetHandleInformation(parent_stdin, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(parent_stdout, HANDLE_FLAG_INHERIT, 0);
    if (files_app)
    {
        if (!CreatePipe(request_reader, &request_writer, &security, 0))
            goto failed;
        SetHandleInformation(*request_reader, HANDLE_FLAG_INHERIT, 0);
    }

    char command_line[1024];
    const char *application;
    if (files_app)
    {
        application = VOS_FILES_BINARY;
        int length = _snprintf(command_line, sizeof(command_line), "\"%s\"",
                               VOS_FILES_BINARY);
        if (length < 0 || (size_t)length >= sizeof(command_line))
        {
            SetLastError(ERROR_FILENAME_EXCED_RANGE);
            goto failed;
        }
        char handle_text[32];
        _snprintf(handle_text, sizeof(handle_text), "%llu",
                  (unsigned long long)(uintptr_t)request_writer);
        SetEnvironmentVariableA("VOS_DESKTOP_LAUNCH_HANDLE", handle_text);
    }
    else
    {
        application = getenv("COMSPEC");
        if (!application || !application[0])
            application = "C:\\Windows\\System32\\cmd.exe";
        strcpy(command_line, "\"cmd.exe\" /Q /D /K");
    }

    HANDLE inherited[8];
    size_t inherited_count = 0;
    if (!add_handle(inherited, &inherited_count, child_stdin) ||
        !add_handle(inherited, &inherited_count, child_stdout) ||
        (files_app && !add_handle(inherited, &inherited_count, request_writer)))
    {
        SetLastError(ERROR_TOO_MANY_OPEN_FILES);
        goto failed;
    }

    STARTUPINFOEXA startup;
    memset(&startup, 0, sizeof(startup));
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = child_stdin;
    startup.StartupInfo.hStdOutput = child_stdout;
    startup.StartupInfo.hStdError = child_stdout;

    SIZE_T attributes_size = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &attributes_size);
    startup.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)
        HeapAlloc(GetProcessHeap(), 0, attributes_size);
    if (!startup.lpAttributeList ||
        !InitializeProcThreadAttributeList(
            startup.lpAttributeList, 1, 0, &attributes_size))
    {
        HeapFree(GetProcessHeap(), 0, startup.lpAttributeList);
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        goto failed;
    }
    bool attributes_ok = UpdateProcThreadAttribute(
        startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
        inherited, inherited_count * sizeof(HANDLE), NULL, NULL) != 0;
    HANDLE job = NULL;
    PROCESS_INFORMATION process = {0};
    bool job_ok = attributes_ok && make_job(&job);
    bool created = job_ok && CreateProcessA(
        application, command_line, NULL, NULL, TRUE,
        CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, NULL, NULL,
        &startup.StartupInfo, &process);
    DWORD error = GetLastError();
    DeleteProcThreadAttributeList(startup.lpAttributeList);
    HeapFree(GetProcessHeap(), 0, startup.lpAttributeList);
    if (!created)
    {
        if (job)
            CloseHandle(job);
        SetLastError(error);
        goto failed;
    }
    if (!AssignProcessToJobObject(job, process.hProcess))
    {
        error = GetLastError();
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, INFINITE);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        CloseHandle(job);
        SetLastError(error);
        goto failed;
    }

    CloseHandle(child_stdin);
    CloseHandle(child_stdout);
    if (request_writer)
        CloseHandle(request_writer);
    *output = parent_stdout;
    *input = parent_stdin;
    *slot = (child_process_t){
        .pid = process.dwProcessId,
        .process = process.hProcess,
        .job = job,
        .output_pipe = parent_stdout,
        .input_pipe = parent_stdin,
        .request_pipe = files_app ? *request_reader : NULL,
        .doom_input_pipe = NULL,
        .doom_mapping = NULL,
        .doom_frame = NULL
    };
    CloseHandle(process.hThread);
    return process.dwProcessId;

failed:
    {
        DWORD error = GetLastError();
        if (child_stdin) CloseHandle(child_stdin);
        if (parent_stdin) CloseHandle(parent_stdin);
        if (parent_stdout) CloseHandle(parent_stdout);
        if (child_stdout) CloseHandle(child_stdout);
        if (request_writer) CloseHandle(request_writer);
        if (*request_reader)
        {
            CloseHandle(*request_reader);
            *request_reader = NULL;
        }
        return windows_error(error);
    }
}

static int64_t spawn_doom(void)
{
    child_process_t *slot = available_child();
    if (!slot)
        return -EMFILE;
    wchar_t mapping_name[96];
    _snwprintf(mapping_name, sizeof(mapping_name) / sizeof(mapping_name[0]),
               L"Local\\VeRsitileOS-Doom-%lu-%lu",
               (unsigned long)GetCurrentProcessId(),
               (unsigned long)GetTickCount());
    SECURITY_ATTRIBUTES security = {
        .nLength = sizeof(security),
        .bInheritHandle = TRUE
    };
    HANDLE mapping = CreateFileMappingW(
        INVALID_HANDLE_VALUE, &security, PAGE_READWRITE, 0,
        (DWORD)sizeof(vos_doom_shared_frame_t), mapping_name);
    if (!mapping)
        return windows_error(GetLastError());
    vos_doom_shared_frame_t *frame = MapViewOfFile(
        mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(*frame));
    if (!frame)
    {
        DWORD error = GetLastError();
        CloseHandle(mapping);
        return windows_error(error);
    }
    memset(frame, 0, sizeof(*frame));

    HANDLE input_reader = NULL, input_writer = NULL;
    if (!CreatePipe(&input_reader, &input_writer, &security, 0))
    {
        DWORD error = GetLastError();
        UnmapViewOfFile(frame);
        CloseHandle(mapping);
        return windows_error(error);
    }
    SetHandleInformation(input_writer, HANDLE_FLAG_INHERIT, 0);
    char mapping_text[32], input_text[32];
    _snprintf(mapping_text, sizeof(mapping_text), "%llu",
              (unsigned long long)(uintptr_t)mapping);
    _snprintf(input_text, sizeof(input_text), "%llu",
              (unsigned long long)(uintptr_t)input_reader);
    SetEnvironmentVariableA("VOS_DOOM_FRAME_HANDLE", mapping_text);
    SetEnvironmentVariableA("VOS_DOOM_INPUT_HANDLE", input_text);
    SetEnvironmentVariableA("DOOMWADDIR", VOS_DOOM_WADDIR);
    const char *configured_iwad = getenv("VOS_DOOM_IWAD");
    const char *iwad = configured_iwad && configured_iwad[0]
        ? configured_iwad : VOS_DOOM_IWAD;

    char wad_path[MAX_PATH];
    DWORD wad_length = GetFullPathNameA(iwad, sizeof(wad_path),
                                        wad_path, NULL);
    if (!wad_length || wad_length >= sizeof(wad_path))
    {
        DWORD error = GetLastError();
        CloseHandle(input_reader);
        CloseHandle(input_writer);
        UnmapViewOfFile(frame);
        CloseHandle(mapping);
        return windows_error(error);
    }
    DWORD wad_attributes = GetFileAttributesA(wad_path);
    if (wad_attributes == INVALID_FILE_ATTRIBUTES ||
        (wad_attributes & FILE_ATTRIBUTE_DIRECTORY))
    {
        CloseHandle(input_reader);
        CloseHandle(input_writer);
        UnmapViewOfFile(frame);
        CloseHandle(mapping);
        return -ENOENT;
    }
    char command_line[2 * MAX_PATH + 64];
    int command_length = _snprintf(
        command_line, sizeof(command_line),
        "\"%s\" -iwad \"%s\"", VOS_DOOM_BINARY, wad_path);
    if (command_length < 0 ||
        (size_t)command_length >= sizeof(command_line))
    {
        CloseHandle(input_reader);
        CloseHandle(input_writer);
        UnmapViewOfFile(frame);
        CloseHandle(mapping);
        return -ENAMETOOLONG;
    }
    HANDLE inherited[4];
    size_t inherited_count = 0;
    if (!add_handle(inherited, &inherited_count, mapping) ||
        !add_handle(inherited, &inherited_count, input_reader))
    {
        CloseHandle(input_reader);
        CloseHandle(input_writer);
        UnmapViewOfFile(frame);
        CloseHandle(mapping);
        return -EMFILE;
    }

    SIZE_T attributes_size = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &attributes_size);
    LPPROC_THREAD_ATTRIBUTE_LIST attributes =
        (LPPROC_THREAD_ATTRIBUTE_LIST)HeapAlloc(
            GetProcessHeap(), 0, attributes_size);
    if (!attributes || !InitializeProcThreadAttributeList(
                           attributes, 1, 0, &attributes_size) ||
        !UpdateProcThreadAttribute(
            attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            inherited, inherited_count * sizeof(HANDLE), NULL, NULL))
    {
        HeapFree(GetProcessHeap(), 0, attributes);
        CloseHandle(input_reader);
        CloseHandle(input_writer);
        UnmapViewOfFile(frame);
        CloseHandle(mapping);
        return -ENOMEM;
    }
    HANDLE job = NULL;
    PROCESS_INFORMATION process = {0};
    STARTUPINFOEXA startup;
    memset(&startup, 0, sizeof(startup));
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = attributes;
    bool created = make_job(&job) && CreateProcessA(
        VOS_DOOM_BINARY, command_line, NULL, NULL, TRUE,
        CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, NULL,
        VOS_DOOM_WORKDIR, &startup.StartupInfo, &process);
    DWORD error = GetLastError();
    DeleteProcThreadAttributeList(attributes);
    HeapFree(GetProcessHeap(), 0, attributes);
    CloseHandle(input_reader);
    if (!created)
    {
        if (job) CloseHandle(job);
        CloseHandle(input_writer);
        UnmapViewOfFile(frame);
        CloseHandle(mapping);
        return windows_error(error);
    }
    if (!AssignProcessToJobObject(job, process.hProcess))
    {
        error = GetLastError();
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, INFINITE);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        CloseHandle(job);
        CloseHandle(input_writer);
        UnmapViewOfFile(frame);
        CloseHandle(mapping);
        return windows_error(error);
    }
    *slot = (child_process_t){
        .pid = process.dwProcessId,
        .process = process.hProcess,
        .job = job,
        .output_pipe = NULL,
        .input_pipe = NULL,
        .request_pipe = NULL,
        .doom_input_pipe = input_writer,
        .doom_mapping = mapping,
        .doom_frame = frame
    };
    active_doom_pid = process.dwProcessId;
    CloseHandle(process.hThread);
    return process.dwProcessId;
}

int64_t os_screen_info(os_screen_info_t *info)
{
    if (!info || !window)
        return -EINVAL;
    info->width = DESKTOP_WIDTH;
    info->height = DESKTOP_HEIGHT;
    return 0;
}

int64_t os_screen_blit_batch(const os_screen_region_t *regions, uint64_t count)
{
    if (!screen_texture || (!regions && count))
        return -EINVAL;
    for (uint64_t i = 0; i < count; i++)
    {
        if (!regions[i].pixels || regions[i].x > DESKTOP_WIDTH ||
            regions[i].y > DESKTOP_HEIGHT ||
            regions[i].width > DESKTOP_WIDTH - regions[i].x ||
            regions[i].height > DESKTOP_HEIGHT - regions[i].y ||
            regions[i].stride < regions[i].width ||
            regions[i].stride > INT_MAX / sizeof(uint32_t))
            return -EINVAL;
        SDL_Rect rectangle = {
            (int)regions[i].x, (int)regions[i].y,
            (int)regions[i].width, (int)regions[i].height
        };
        if (SDL_UpdateTexture(
                screen_texture, &rectangle, regions[i].pixels,
                (int)(regions[i].stride * sizeof(uint32_t))) != 0)
            return -EIO;
    }
    if (SDL_RenderClear(renderer) != 0 ||
        SDL_RenderCopy(renderer, screen_texture, NULL, NULL) != 0)
        return -EIO;
    SDL_RenderPresent(renderer);
    return 0;
}

int64_t os_mouse_read(os_mouse_event_t *events, uint64_t size)
{
    if (!events && size)
        return -EINVAL;
    pump_events();
    size_t capacity = (size_t)(size / sizeof(*events));
    size_t count = mouse_queue.count < capacity ? mouse_queue.count : capacity;
    for (size_t i = 0; i < count; i++)
    {
        events[i] = mouse_queue.values[mouse_queue.head];
        mouse_queue.head = (mouse_queue.head + 1) % EVENT_QUEUE_CAPACITY;
        mouse_queue.count--;
    }
    return count ? (int64_t)(count * sizeof(*events)) : -EAGAIN;
}

int64_t os_keyboard_read(os_keyboard_event_t *events, uint64_t size)
{
    if (!events && size)
        return -EINVAL;
    pump_events();
    size_t capacity = (size_t)(size / sizeof(*events));
    size_t count =
        keyboard_queue.count < capacity ? keyboard_queue.count : capacity;
    for (size_t i = 0; i < count; i++)
    {
        events[i] = keyboard_queue.values[keyboard_queue.head];
        keyboard_queue.head =
            (keyboard_queue.head + 1) % EVENT_QUEUE_CAPACITY;
        keyboard_queue.count--;
    }
    return count ? (int64_t)(count * sizeof(*events)) : -EAGAIN;
}

int64_t os_display_is_graphical(void)
{
    return 1;
}

int os_window_should_close(void)
{
    pump_events();
    return window_should_close;
}

int64_t os_spawn_terminal(const char *path)
{
    if (!path)
        return -EINVAL;
    bool files_app = strcmp(path, "/bin/files") == 0;
    if (!files_app && strcmp(path, "/bin/terminal") != 0)
        return -ENOENT;
    HANDLE output = NULL, input = NULL, request = NULL;
    int64_t pid = start_managed_child(files_app, &output, &input, &request);
    return pid;
}

int64_t os_spawn_elf_command(const char *path, const char *argument)
{
    (void)argument;
    if (!path || strcmp(path, "/bin/doom") != 0)
        return -ENOENT;
    return spawn_doom();
}

int64_t os_read_file_launch_request(
    uint64_t pid, os_file_launch_request_t *request)
{
    child_process_t *child = find_child(pid);
    if (!child || !request)
        return -EINVAL;
    if (!child->request_pipe)
        return -EBADF;
    DWORD available = 0;
    if (!PeekNamedPipe(child->request_pipe, NULL, 0, NULL, &available, NULL))
        return windows_error(GetLastError());
    if (available < sizeof(*request))
        return -EAGAIN;
    DWORD received = 0;
    if (!ReadFile(child->request_pipe, request, sizeof(*request), &received,
                  NULL))
        return windows_error(GetLastError());
    return received == sizeof(*request) ? 0 : -EIO;
}

int64_t os_doom_frame_read(uint32_t *pixels, uint64_t capacity)
{
    child_process_t *child = find_child(active_doom_pid);
    if (!child || !child->doom_frame || !pixels)
        return -ENOENT;
    if (capacity < VOS_DOOM_FRAME_PIXEL_COUNT)
        return -ENOBUFS;
    for (int attempt = 0; attempt < 3; attempt++)
    {
        uint32_t before = (uint32_t)InterlockedCompareExchange(
            (volatile LONG *)&child->doom_frame->sequence, 0, 0);
        if (!before || (before & 1U) || before == child->last_frame_sequence)
            return 0;
        memcpy(pixels, child->doom_frame->pixels,
               VOS_DOOM_FRAME_PIXEL_COUNT * sizeof(*pixels));
        MemoryBarrier();
        uint32_t after = (uint32_t)InterlockedCompareExchange(
            (volatile LONG *)&child->doom_frame->sequence, 0, 0);
        if (before == after)
        {
            child->last_frame_sequence = after;
            return 1;
        }
    }
    return 0;
}

int64_t os_doom_key_event(const os_keyboard_event_t *event)
{
    child_process_t *child = find_child(active_doom_pid);
    if (!child || !child->doom_input_pipe || !event)
        return -ENOENT;
    vos_doom_key_event_t input = {
        .keycode = (uint32_t)SDL_GetKeyFromScancode(
            (SDL_Scancode)event->scancode),
        .pressed = event->pressed != 0
    };
    DWORD written = 0;
    if (!WriteFile(child->doom_input_pipe, &input, sizeof(input), &written,
                   NULL))
        return windows_error(GetLastError());
    return written == sizeof(input) ? 0 : -EIO;
}

int64_t os_task_active(uint64_t pid)
{
    child_process_t *child = find_child(pid);
    if (!child)
        return -ESRCH;
    if (child->exited)
        return 0;
    DWORD status = 0;
    if (!GetExitCodeProcess(child->process, &status))
        return windows_error(GetLastError());
    if (status == STILL_ACTIVE)
        return 1;
    child->exited = true;
    return 0;
}

int64_t os_read_task_output(uint64_t pid, void *buffer, uint64_t size)
{
    child_process_t *child = find_child(pid);
    if (!child)
        return -ESRCH;
    if (!child->output_pipe)
        return 0;
    DWORD available = 0;
    if (!PeekNamedPipe(child->output_pipe, NULL, 0, NULL, &available, NULL))
        return windows_error(GetLastError());
    if (!available)
        return os_task_active(pid) == 0 ? 0 : -EAGAIN;
    DWORD request = size > UINT32_MAX ? UINT32_MAX : (DWORD)size;
    if (request > available)
        request = available;
    DWORD received = 0;
    if (!ReadFile(child->output_pipe, buffer, request, &received, NULL))
        return windows_error(GetLastError());
    return received;
}

int64_t os_write_terminal_input(
    uint64_t pid, const void *buffer, uint64_t size)
{
    child_process_t *child = find_child(pid);
    if (!child)
        return -ESRCH;
    if (!child->input_pipe)
        return -EBADF;
    if (size == 1 && *(const char *)buffer == '\n')
    {
        const char *line_ending = child->request_pipe ? "\r" : "\r\n";
        DWORD written = 0;
        if (!WriteFile(child->input_pipe, line_ending,
                       (DWORD)strlen(line_ending), &written, NULL))
            return windows_error(GetLastError());
        return written == strlen(line_ending) ? 1 : -EIO;
    }
    DWORD request = size > UINT32_MAX ? UINT32_MAX : (DWORD)size;
    DWORD written = 0;
    if (!WriteFile(child->input_pipe, buffer, request, &written, NULL))
        return windows_error(GetLastError());
    return written;
}

int64_t os_terminate_child(uint64_t pid)
{
    child_process_t *child = find_child(pid);
    if (!child)
        return -ESRCH;
    if (!child->exited)
    {
        if (!TerminateJobObject(child->job, 1))
            return windows_error(GetLastError());
        WaitForSingleObject(child->process, 2000);
        child->exited = true;
    }
    os_release_child(pid);
    return 0;
}

void os_release_child(uint64_t pid)
{
    child_process_t *child = find_child(pid);
    if (!child)
        return;
    if (child->process) CloseHandle(child->process);
    if (child->job) CloseHandle(child->job);
    if (child->output_pipe) CloseHandle(child->output_pipe);
    if (child->input_pipe) CloseHandle(child->input_pipe);
    if (child->request_pipe) CloseHandle(child->request_pipe);
    if (child->doom_input_pipe) CloseHandle(child->doom_input_pipe);
    if (child->doom_frame) UnmapViewOfFile(child->doom_frame);
    if (child->doom_mapping) CloseHandle(child->doom_mapping);
    if (child->pid == active_doom_pid)
        active_doom_pid = 0;
    memset(child, 0, sizeof(*child));
}

int64_t os_read(int descriptor, void *buffer, uint64_t size)
{
    if (descriptor != STDIN_FILENO)
        return -EBADF;
    if (size > UINT32_MAX)
        size = UINT32_MAX;
    DWORD available = 0;
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    if (!input || input == INVALID_HANDLE_VALUE)
        return -EIO;
    if (GetFileType(input) == FILE_TYPE_PIPE)
    {
        if (!PeekNamedPipe(input, NULL, 0, NULL, &available, NULL))
            return windows_error(GetLastError());
        if (!available)
            return -EAGAIN;
    }
    DWORD received = 0;
    if (!ReadFile(input, buffer, (DWORD)size, &received, NULL))
        return windows_error(GetLastError());
    return received;
}

void yield(void)
{
    pump_events();
    SDL_Delay(8);
}

static bool initialize_sdl(void)
{
    wchar_t executable_path[32768];
    DWORD path_length = GetModuleFileNameW(
        NULL, executable_path,
        (DWORD)(sizeof(executable_path) / sizeof(executable_path[0])));
    if (!path_length ||
        path_length >= sizeof(executable_path) / sizeof(executable_path[0]))
    {
        fprintf(stderr, "desktop: could not locate the application directory\n");
        return false;
    }
    wchar_t *separator = wcsrchr(executable_path, L'\\');
    if (!separator)
        separator = wcsrchr(executable_path, L'/');
    if (!separator)
    {
        fprintf(stderr, "desktop: executable path has no parent directory\n");
        return false;
    }
    *separator = L'\0';
    if (!SetCurrentDirectoryW(executable_path))
    {
        fprintf(stderr, "desktop: could not enter the application directory (%lu)\n",
                (unsigned long)GetLastError());
        return false;
    }

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_TIMER) != 0)
    {
        fprintf(stderr, "desktop: SDL initialization failed: %s\n",
                SDL_GetError());
        return false;
    }
    window = SDL_CreateWindow("NT Desktop", SDL_WINDOWPOS_CENTERED,
                              SDL_WINDOWPOS_CENTERED, DESKTOP_WIDTH,
                              DESKTOP_HEIGHT, SDL_WINDOW_RESIZABLE);
    if (!window)
    {
        fprintf(stderr, "desktop: SDL window creation failed: %s\n",
                SDL_GetError());
        return false;
    }
    SDL_SetWindowMinimumSize(window, 640, 480);
    SDL_SetWindowMaximumSize(window, 2560, 1600);
    renderer = SDL_CreateRenderer(
        window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!renderer)
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    if (!renderer)
    {
        fprintf(stderr, "desktop: SDL renderer creation failed: %s\n",
                SDL_GetError());
        return false;
    }
    if (SDL_RenderSetLogicalSize(renderer, DESKTOP_WIDTH, DESKTOP_HEIGHT) != 0)
        return false;
    screen_texture = SDL_CreateTexture(
        renderer, SDL_PIXELFORMAT_RGB888, SDL_TEXTUREACCESS_STREAMING,
        DESKTOP_WIDTH, DESKTOP_HEIGHT);
    if (!screen_texture)
        return false;
    SDL_SetTextureBlendMode(screen_texture, SDL_BLENDMODE_NONE);
    SDL_ShowCursor(SDL_DISABLE);
    return true;
}

#ifndef VOS_WINDOWS_PROCESS_SMOKE_TEST
int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    if (!initialize_sdl())
        return 1;
    int result = desktop_main();
    for (size_t i = 0; i < PROCESS_LIMIT; i++)
        if (children[i].pid)
            os_terminate_child(children[i].pid);
    if (screen_texture) SDL_DestroyTexture(screen_texture);
    if (renderer) SDL_DestroyRenderer(renderer);
    if (window) SDL_DestroyWindow(window);
    SDL_Quit();
    return result;
}
#endif
