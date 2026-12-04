#ifndef VOS_WINDOWS_DESKTOP_GUI_COMPAT_H
#define VOS_WINDOWS_DESKTOP_GUI_COMPAT_H

#include <stddef.h>
#include <stdint.h>

#include <os/doom_frame.h>

typedef struct
{
    uint64_t width;
    uint64_t height;
} os_screen_info_t;

typedef struct
{
    int16_t dx;
    int16_t dy;
    uint8_t buttons;
    uint8_t reserved[3];
} os_mouse_event_t;

typedef struct
{
    uint8_t scancode;
    uint8_t character;
    uint8_t pressed;
    uint8_t shift;
    uint8_t caps_lock;
    uint8_t extended;
} os_keyboard_event_t;

typedef struct
{
    char name[256];
    uint64_t size;
    uint8_t is_directory;
    uint8_t reserved[7];
} os_directory_entry_t;

typedef struct
{
    char path[256];
    uint64_t offset;
    uint64_t capacity;
} os_directory_request_t;

typedef struct
{
    char path[256];
} os_file_launch_request_t;

typedef struct
{
    uint64_t x;
    uint64_t y;
    uint64_t width;
    uint64_t height;
    uint64_t stride;
    const uint32_t *pixels;
} os_screen_region_t;

int64_t os_screen_info(os_screen_info_t *info);
int64_t os_screen_blit_batch(const os_screen_region_t *regions, uint64_t count);
int64_t os_mouse_read(os_mouse_event_t *events, uint64_t size);
int64_t os_keyboard_read(os_keyboard_event_t *events, uint64_t size);
int64_t os_display_is_graphical(void);
int64_t os_spawn_terminal(const char *path);
int64_t os_spawn_elf_command(const char *path, const char *argument);
int64_t os_task_active(uint64_t pid);
int64_t os_read_task_output(uint64_t pid, void *buffer, uint64_t size);
int64_t os_write_terminal_input(
    uint64_t pid, const void *buffer, uint64_t size);
int64_t os_terminate_child(uint64_t pid);
void os_release_child(uint64_t pid);
int64_t os_readdir(
    os_directory_request_t *request, os_directory_entry_t *entries);
int64_t os_isdir(const char *path);
int64_t os_launch_file(const char *path);
static inline int64_t os_spawn_elf(const char *path)
{
    return os_launch_file(path);
}
int64_t os_read_file_launch_request(
    uint64_t pid, os_file_launch_request_t *request);
int64_t os_doom_frame_read(uint32_t *pixels, uint64_t capacity);
int64_t os_doom_key_event(const os_keyboard_event_t *event);
int64_t os_read(int descriptor, void *buffer, uint64_t size);
int os_window_should_close(void);
void yield(void);

#endif
