#define _GNU_SOURCE

#include <SDL.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pty.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <linux/memfd.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <os/gui.h>

#ifndef VOS_FILES_BINARY
#define VOS_FILES_BINARY "build/files"
#endif

#ifndef VOS_DOOM_BINARY
#define VOS_DOOM_BINARY "build/doom"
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
    pid_t pid;
    int pty;
    int request_pipe;
    int doom_input_pipe;
    int doom_frame_fd;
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
static pid_t active_doom_pid;
static int32_t last_mouse_x = DESKTOP_WIDTH / 2;
static int32_t last_mouse_y = DESKTOP_HEIGHT / 2;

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

static void translate_mouse_position(int x, int y, int32_t *logical_x,
                                     int32_t *logical_y)
{
    *logical_x = x;
    *logical_y = y;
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
    int32_t logical_x;
    int32_t logical_y;
    translate_mouse_position(x, y, &logical_x, &logical_y);
    os_mouse_event_t event = {
        .dx = (int16_t)clamp_delta(logical_x - last_mouse_x),
        .dy = (int16_t)clamp_delta(logical_y - last_mouse_y),
        .buttons = buttons
    };
    last_mouse_x = logical_x;
    last_mouse_y = logical_y;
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
                        event.motion.x,
                        event.motion.y,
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
                        .shift =
                            (event.key.keysym.mod & KMOD_SHIFT) != 0,
                        .caps_lock =
                            (event.key.keysym.mod & KMOD_CAPS) != 0,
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
        if (children[i].pid == (pid_t)pid)
            return &children[i];
    return NULL;
}

static child_process_t *available_child(void)
{
    for (size_t i = 0; i < PROCESS_LIMIT; i++)
        if (!children[i].pid)
            return &children[i];
    errno = EAGAIN;
    return NULL;
}

static void close_child_descriptors_except(int keep_first, int keep_second)
{
    long maximum = sysconf(_SC_OPEN_MAX);
    if (maximum < 0 || maximum > 65536)
        maximum = 4096;
    for (int descriptor = STDERR_FILENO + 1;
         descriptor < maximum;
         descriptor++)
        if (descriptor != keep_first && descriptor != keep_second)
            close(descriptor);
}

static void close_child_descriptors(void)
{
    close_child_descriptors_except(-1, -1);
}

static int64_t spawn_terminal_program(const char *path)
{
    child_process_t *slot = available_child();
    if (!slot)
        return -errno;

    bool files_app = strcmp(path, "/bin/files") == 0;
    if (!files_app && strcmp(path, "/bin/terminal") != 0)
        return -ENOENT;

    struct termios settings;
    memset(&settings, 0, sizeof(settings));
    settings.c_cflag = B38400 | CS8 | CREAD | CLOCAL;
    cfmakeraw(&settings);
    settings.c_cflag |= B38400 | CS8 | CREAD | CLOCAL;
    settings.c_cc[VMIN] = 1;
    settings.c_cc[VTIME] = 0;
    struct winsize terminal_size = {.ws_row = 24, .ws_col = 80};
    int request_pipe[2] = {-1, -1};
    if (files_app && pipe2(request_pipe, O_CLOEXEC | O_NONBLOCK) != 0)
        return -errno;
    int master = -1;
    pid_t pid = forkpty(&master, NULL, &settings, &terminal_size);
    if (pid < 0)
    {
        int error = errno;
        if (request_pipe[0] >= 0)
        {
            close(request_pipe[0]);
            close(request_pipe[1]);
        }
        errno = error;
        return -errno;
    }
    if (pid == 0)
    {
        if (files_app)
        {
            if (dup2(request_pipe[1], 3) < 0)
            {
                dprintf(STDERR_FILENO, "desktop: could not configure Files IPC: %s\n",
                        strerror(errno));
                _exit(126);
            }
            close_child_descriptors_except(3, -1);
        }
        else
            close_child_descriptors();
        setenv("TERM", "dumb", 1);
        if (files_app)
            setenv("VOS_DESKTOP_LAUNCH_FD", "3", 1);
        if (files_app)
        {
            char *const arguments[] = {(char *)VOS_FILES_BINARY, NULL};
            execv(VOS_FILES_BINARY, arguments);
        }
        else
        {
            setenv("PS1", "NT $ ", 1);
            execl("/bin/bash", "bash", "--noprofile", "--norc", "-i",
                  (char *)NULL);
            execl("/bin/sh", "sh", "-i", (char *)NULL);
        }
        dprintf(STDERR_FILENO, "desktop: could not start app: %s\n",
                strerror(errno));
        _exit(127);
    }

    int request_reader = -1;
    if (files_app)
    {
        close(request_pipe[1]);
        request_reader = request_pipe[0];
    }
    int flags = fcntl(master, F_GETFL);
    if (flags < 0 || fcntl(master, F_SETFL, flags | O_NONBLOCK) < 0)
    {
        int error = errno;
        kill(-pid, SIGTERM);
        waitpid(pid, NULL, 0);
        close(master);
        if (request_reader >= 0)
            close(request_reader);
        return -error;
    }
    *slot = (child_process_t){
        .pid = pid,
        .pty = master,
        .request_pipe = request_reader,
        .doom_input_pipe = -1,
        .doom_frame_fd = -1
    };
    return pid;
}

static int64_t spawn_doom(void)
{
    child_process_t *slot = available_child();
    if (!slot)
        return -errno;
    if (access(VOS_DOOM_BINARY, X_OK) != 0)
        return -errno;

    static const char *const wad_names[] = {
        "freedoom1.wad", "freedoom2.wad", "freedm.wad",
        "doom1.wad", "doom.wad", "doom2.wad", "plutonia.wad", "tnt.wad"
    };
    char iwad_path[PATH_MAX];
    const char *configured_iwad = getenv("VOS_DOOM_IWAD");
    const char *wad_directory = getenv("DOOMWADDIR");
    bool found_iwad = false;
    if (configured_iwad && configured_iwad[0])
        found_iwad = realpath(configured_iwad, iwad_path) != NULL;
    else if (wad_directory && wad_directory[0])
    {
        for (size_t i = 0; i < sizeof(wad_names) / sizeof(wad_names[0]); i++)
        {
            char candidate[PATH_MAX];
            int length = snprintf(
                candidate,
                sizeof(candidate),
                "%s/%s",
                wad_directory,
                wad_names[i]);
            if (length >= 0 && (size_t)length < sizeof(candidate) &&
                realpath(candidate, iwad_path))
            {
                found_iwad = true;
                break;
            }
        }
    }
    else
        found_iwad = realpath(VOS_DOOM_IWAD, iwad_path) != NULL;
    if (!found_iwad)
    {
        fprintf(stderr, "desktop: could not locate a Doom IWAD\n");
        return -ENOENT;
    }

    int frame_fd = memfd_create("vos-doom-frame", MFD_CLOEXEC);
    if (frame_fd < 0)
        return -errno;
    if (ftruncate(frame_fd, (off_t)sizeof(vos_doom_shared_frame_t)) != 0)
    {
        int error = errno;
        close(frame_fd);
        return -error;
    }
    vos_doom_shared_frame_t *frame = mmap(
        NULL,
        sizeof(*frame),
        PROT_READ | PROT_WRITE,
        MAP_SHARED,
        frame_fd,
        0);
    if (frame == MAP_FAILED)
    {
        int error = errno;
        close(frame_fd);
        return -error;
    }
    memset(frame, 0, sizeof(*frame));

    int input_pipe[2];
    if (pipe2(input_pipe, O_CLOEXEC | O_NONBLOCK) != 0)
    {
        int error = errno;
        munmap(frame, sizeof(*frame));
        close(frame_fd);
        return -error;
    }

    pid_t pid = fork();
    if (pid < 0)
    {
        int error = errno;
        close(input_pipe[0]);
        close(input_pipe[1]);
        munmap(frame, sizeof(*frame));
        close(frame_fd);
        return -error;
    }
    if (pid == 0)
    {
        (void)setpgid(0, 0);
        if (dup2(frame_fd, 3) < 0 || dup2(input_pipe[0], 4) < 0)
        {
            dprintf(STDERR_FILENO, "desktop: could not configure Doom IPC: %s\n",
                    strerror(errno));
            _exit(126);
        }
        close_child_descriptors_except(3, 4);
        setenv("VOS_DOOM_FRAME_FD", "3", 1);
        setenv("VOS_DOOM_INPUT_FD", "4", 1);
        const char *wad_directory = getenv("DOOMWADDIR");
        if (!wad_directory || !wad_directory[0])
            setenv("DOOMWADDIR", VOS_DOOM_WADDIR, 1);
        if (chdir(VOS_DOOM_WORKDIR) != 0)
        {
            dprintf(STDERR_FILENO, "desktop: could not enter Doom work directory: %s\n",
                    strerror(errno));
            _exit(126);
        }
        execl(
            VOS_DOOM_BINARY,
            VOS_DOOM_BINARY,
            "-iwad",
            iwad_path,
            (char *)NULL);
        dprintf(STDERR_FILENO, "desktop: could not start Doom: %s\n",
                strerror(errno));
        _exit(127);
    }
    close(input_pipe[0]);
    (void)setpgid(pid, pid);
    *slot = (child_process_t){
        .pid = pid,
        .pty = -1,
        .request_pipe = -1,
        .doom_input_pipe = input_pipe[1],
        .doom_frame_fd = frame_fd,
        .doom_frame = frame
    };
    active_doom_pid = pid;
    return pid;
}

int64_t os_screen_info(os_screen_info_t *info)
{
    if (!info || !window)
        return -EINVAL;
    info->width = DESKTOP_WIDTH;
    info->height = DESKTOP_HEIGHT;
    return 0;
}

int64_t os_screen_blit_batch(
    const os_screen_region_t *regions,
    uint64_t count)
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
            .x = (int)regions[i].x,
            .y = (int)regions[i].y,
            .w = (int)regions[i].width,
            .h = (int)regions[i].height
        };
        if (SDL_UpdateTexture(
                screen_texture,
                &rectangle,
                regions[i].pixels,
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
    return spawn_terminal_program(path);
}

int64_t os_spawn_elf_command(const char *path, const char *argument)
{
    (void)argument;
    if (!path || strcmp(path, "/bin/doom") != 0)
        return -ENOENT;
    return spawn_doom();
}

int64_t os_read_file_launch_request(
    uint64_t pid,
    os_file_launch_request_t *request)
{
    child_process_t *child = find_child(pid);
    if (!child || !request)
        return -EINVAL;
    if (child->request_pipe < 0)
        return -EBADF;

    ssize_t result = read(child->request_pipe, request, sizeof(*request));
    if (result == (ssize_t)sizeof(*request))
        return 0;
    if (result < 0)
        return -errno;
    if (result == 0)
        return -EPIPE;
    return -EIO;
}

int64_t os_doom_frame_read(uint32_t *pixels, uint64_t capacity)
{
    child_process_t *child = find_child((uint64_t)active_doom_pid);
    if (!child || !child->doom_frame || !pixels)
        return -ENOENT;
    if (capacity < VOS_DOOM_FRAME_PIXEL_COUNT)
        return -ENOBUFS;

    for (int attempt = 0; attempt < 3; attempt++)
    {
        uint32_t before = __atomic_load_n(
            &child->doom_frame->sequence,
            __ATOMIC_ACQUIRE);
        if (!before || (before & 1U) || before == child->last_frame_sequence)
            return 0;
        memcpy(
            pixels,
            child->doom_frame->pixels,
            VOS_DOOM_FRAME_PIXEL_COUNT * sizeof(*pixels));
        uint32_t after = __atomic_load_n(
            &child->doom_frame->sequence,
            __ATOMIC_ACQUIRE);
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
    child_process_t *child = find_child((uint64_t)active_doom_pid);
    if (!child || child->doom_input_pipe < 0 || !event)
        return -ENOENT;

    vos_doom_key_event_t input = {
        .keycode = (uint32_t)SDL_GetKeyFromScancode(
            (SDL_Scancode)event->scancode),
        .pressed = event->pressed != 0
    };
    ssize_t written = write(
        child->doom_input_pipe,
        &input,
        sizeof(input));
    if (written == (ssize_t)sizeof(input))
        return 0;
    return written < 0 ? -errno : -EIO;
}

int64_t os_task_active(uint64_t pid)
{
    child_process_t *child = find_child(pid);
    if (!child)
        return -ESRCH;
    if (child->exited)
        return 0;

    int status;
    pid_t result = waitpid(child->pid, &status, WNOHANG);
    if (result == 0)
        return 1;
    if (result == child->pid)
    {
        child->exited = true;
        return 0;
    }
    if (result < 0 && errno == EINTR)
        return 1;
    if (result < 0 && errno == ECHILD)
    {
        child->exited = true;
        return 0;
    }
    return -errno;
}

int64_t os_read_task_output(uint64_t pid, void *buffer, uint64_t size)
{
    child_process_t *child = find_child(pid);
    if (!child)
        return -ESRCH;
    if (child->pty < 0)
        return 0;
    if (size > SIZE_MAX)
        return -EINVAL;
    ssize_t result = read(child->pty, buffer, (size_t)size);
    if (result >= 0)
        return result;
    return -errno;
}

int64_t os_write_terminal_input(
    uint64_t pid,
    const void *buffer,
    uint64_t size)
{
    child_process_t *child = find_child(pid);
    if (!child)
        return -ESRCH;
    if (child->pty < 0)
        return -EBADF;
    if (size > SIZE_MAX)
        return -EINVAL;
    ssize_t result = write(child->pty, buffer, (size_t)size);
    return result < 0 ? -errno : result;
}

int64_t os_terminate_child(uint64_t pid)
{
    child_process_t *child = find_child(pid);
    if (!child)
        return -ESRCH;

    if (!child->exited)
    {
        if (kill(-child->pid, SIGTERM) != 0 && errno != ESRCH)
            return -errno;
        struct timespec pause = {.tv_sec = 0, .tv_nsec = 10000000};
        for (int attempt = 0; attempt < 20; attempt++)
        {
            int64_t active = os_task_active(pid);
            if (active == 0)
                break;
            if (active < 0)
                return active;
            nanosleep(&pause, NULL);
        }
        if (!child->exited)
        {
            if (kill(-child->pid, SIGKILL) != 0 && errno != ESRCH)
                return -errno;
            while (waitpid(child->pid, NULL, 0) < 0 && errno == EINTR)
                ;
            child->exited = true;
        }
    }
    os_release_child(pid);
    return 0;
}

void os_release_child(uint64_t pid)
{
    child_process_t *child = find_child(pid);
    if (!child)
        return;
    if (child->pty >= 0)
        close(child->pty);
    if (child->request_pipe >= 0)
        close(child->request_pipe);
    if (child->doom_input_pipe >= 0)
        close(child->doom_input_pipe);
    if (child->doom_frame)
        munmap(child->doom_frame, sizeof(*child->doom_frame));
    if (child->doom_frame_fd >= 0)
        close(child->doom_frame_fd);
    if (child->pid == active_doom_pid)
        active_doom_pid = 0;
    memset(child, 0, sizeof(*child));
}

void yield(void)
{
    SDL_Delay(8);
}

static bool initialize_sdl(void)
{
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_TIMER) != 0)
    {
        fprintf(stderr, "desktop: SDL initialization failed: %s\n",
                SDL_GetError());
        return false;
    }
    window = SDL_CreateWindow(
        "NT Desktop",
        SDL_WINDOWPOS_CENTERED,
        SDL_WINDOWPOS_CENTERED,
        DESKTOP_WIDTH,
        DESKTOP_HEIGHT,
        SDL_WINDOW_RESIZABLE);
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
    if (SDL_RenderSetLogicalSize(
            renderer, DESKTOP_WIDTH, DESKTOP_HEIGHT) != 0)
    {
        fprintf(stderr, "desktop: could not set SDL logical size: %s\n",
                SDL_GetError());
        return false;
    }
    screen_texture = SDL_CreateTexture(
        renderer,
        SDL_PIXELFORMAT_RGB888,
        SDL_TEXTUREACCESS_STREAMING,
        DESKTOP_WIDTH,
        DESKTOP_HEIGHT);
    if (!screen_texture)
    {
        fprintf(stderr, "desktop: SDL texture creation failed: %s\n",
                SDL_GetError());
        return false;
    }
    SDL_SetTextureBlendMode(screen_texture, SDL_BLENDMODE_NONE);
    SDL_ShowCursor(SDL_DISABLE);
    return true;
}

int main(void)
{
    if (!initialize_sdl())
        return 1;

    int result = desktop_main();
    for (size_t i = 0; i < PROCESS_LIMIT; i++)
        if (children[i].pid)
            os_terminate_child((uint64_t)children[i].pid);

    if (screen_texture)
        SDL_DestroyTexture(screen_texture);
    if (renderer)
        SDL_DestroyRenderer(renderer);
    if (window)
        SDL_DestroyWindow(window);
    SDL_Quit();
    return result;
}
