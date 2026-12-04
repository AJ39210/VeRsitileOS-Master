#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <os/gui.h>

int desktop_main(void);

static bool mouse_events_sent;
static uint32_t keyboard_events_sent;
static bool rendered_doom_pixel;
static bool files_spawned;
static bool file_request_sent;
static bool doom_spawned;
static bool doom_key_received;
static uint32_t doom_key_events;
static uint32_t close_checks;

int64_t os_screen_info(os_screen_info_t *info)
{
    *info = (os_screen_info_t){.width = 1180, .height = 760};
    return 0;
}

int64_t os_screen_blit_batch(const os_screen_region_t *regions, uint64_t count)
{
    for (uint64_t i = 0; i < count; i++)
        for (uint64_t y = 0; y < regions[i].height; y++)
            for (uint64_t x = 0; x < regions[i].width; x++)
                if (regions[i].pixels[y * regions[i].stride + x] == 0x123456U)
                    rendered_doom_pixel = true;
    return 0;
}

int64_t os_mouse_read(os_mouse_event_t *events, uint64_t size)
{
    if (mouse_events_sent)
        return -EAGAIN;
    static const os_mouse_event_t clicks[] = {
        {.dx = -565, .dy = -370},
        {.buttons = 1},
        {0}
    };
    if (size < sizeof(clicks))
        return -EINVAL;
    memcpy(events, clicks, sizeof(clicks));
    mouse_events_sent = true;
    return sizeof(clicks);
}

int64_t os_keyboard_read(os_keyboard_event_t *events, uint64_t size)
{
    if (!doom_spawned || keyboard_events_sent == 2)
        return -EAGAIN;
    if (size < sizeof(*events))
        return -EINVAL;
    *events = (os_keyboard_event_t){
        .scancode = 82,
        .pressed = keyboard_events_sent == 0
    };
    keyboard_events_sent++;
    return sizeof(*events);
}

int64_t os_display_is_graphical(void)
{
    return 1;
}

int64_t os_spawn_terminal(const char *path)
{
    if (!path || strcmp(path, "/bin/files") != 0)
        return -ENOSYS;
    files_spawned = true;
    return 7;
}

int64_t os_spawn_elf_command(const char *path, const char *argument)
{
    (void)argument;
    if (strcmp(path, "/bin/doom") != 0)
        return -ENOENT;
    doom_spawned = true;
    return 42;
}

int64_t os_task_active(uint64_t pid)
{
    return pid == 7 || pid == 42 ? 1 : -ESRCH;
}

int64_t os_read_task_output(uint64_t pid, void *buffer, uint64_t size)
{
    (void)pid;
    (void)buffer;
    (void)size;
    return 0;
}

int64_t os_write_terminal_input(uint64_t pid, const void *buffer, uint64_t size)
{
    (void)pid;
    (void)buffer;
    return (int64_t)size;
}

int64_t os_terminate_child(uint64_t pid)
{
    (void)pid;
    return 0;
}

void os_release_child(uint64_t pid)
{
    (void)pid;
}

int64_t os_readdir(os_directory_request_t *request, os_directory_entry_t *entries)
{
    (void)request;
    (void)entries;
    return -ENOSYS;
}

int64_t os_isdir(const char *path)
{
    (void)path;
    return 0;
}

int64_t os_launch_file(const char *path)
{
    (void)path;
    return -ENOSYS;
}

int64_t os_read_file_launch_request(
    uint64_t pid,
    os_file_launch_request_t *request)
{
    if (pid != 7 || !request || file_request_sent)
        return -EAGAIN;
    snprintf(request->path, sizeof(request->path), "/tmp/doom.elf");
    file_request_sent = true;
    return 0;
}

int64_t os_doom_frame_read(uint32_t *pixels, uint64_t capacity)
{
    if (capacity < VOS_DOOM_FRAME_PIXEL_COUNT)
        return -ENOBUFS;
    for (uint64_t i = 0; i < VOS_DOOM_FRAME_PIXEL_COUNT; i++)
        pixels[i] = 0x123456U;
    return 1;
}

int64_t os_doom_key_event(const os_keyboard_event_t *event)
{
    doom_key_received |= event->pressed != 0;
    doom_key_events++;
    return 0;
}

int64_t os_read(int descriptor, void *buffer, uint64_t size)
{
    (void)descriptor;
    (void)buffer;
    (void)size;
    return -ENOSYS;
}

int os_window_should_close(void)
{
    return ++close_checks > 20;
}

void yield(void)
{
}

int main(void)
{
    if (desktop_main() != 0)
    {
        fprintf(stderr, "Desktop manager did not exit cleanly\n");
        return 1;
    }
    if (!files_spawned || !file_request_sent || !doom_spawned ||
        !doom_key_received || doom_key_events != 2 || !rendered_doom_pixel)
    {
        fprintf(
            stderr,
            "Managed app checks failed: Files=%d request=%d Doom=%d input=%d frame=%d\n",
            files_spawned,
            file_request_sent,
            doom_spawned,
            doom_key_received,
            rendered_doom_pixel);
        return 1;
    }

    puts("Files-to-managed-Doom window-manager smoke test passed.");
    return 0;
}
