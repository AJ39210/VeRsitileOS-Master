#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "idt.h"
#include "installer.h"
#include "acpi.h"
#include "drm.h"
#include "heap.h"
#include "keyboard.h"
#include "module.h"
#include "mouse.h"
#include "panic.h"
#include "serial.h"
#include "syscall.h"
#include "linux_syscall.h"
#include "task.h"
#include "timer.h"
#include "vesa.h"
#include "network.h"
#include "vfs.h"
#include "rtc.h"
#include "os/gui.h"
#include "poll.h"
#include "sys/socket.h"
#include "hda.h"

#define SYSCALL_MAX_IO 65536
#define SYSCALL_PATH_MAX 256
#define SYSCALL_READDIR_MAX 8
#define SYSCALL_SCREEN_MAX_BYTES (64 * 1024 * 1024)
#define SYSCALL_DRAW_BATCH_MAX 128
#define SYSCALL_SCREEN_BLIT_BATCH_MAX 16
#define SYSCALL_AUDIO_MAX_FRAMES 1024

extern void syscall_stub(void);

static os_draw_command_t syscall_draw_batch_commands[
    SYSCALL_DRAW_BATCH_MAX
];
static uint32_t syscall_random_state[16];
static bool syscall_random_seeded;

static uint32_t syscall_rotate_left(uint32_t value, uint32_t amount)
{
    return (value << amount) | (value >> (32 - amount));
}

static void syscall_chacha_quarter_round(
    uint32_t state[16],
    uint32_t a,
    uint32_t b,
    uint32_t c,
    uint32_t d
)
{
    state[a] += state[b];
    state[d] = syscall_rotate_left(state[d] ^ state[a], 16);
    state[c] += state[d];
    state[b] = syscall_rotate_left(state[b] ^ state[c], 12);
    state[a] += state[b];
    state[d] = syscall_rotate_left(state[d] ^ state[a], 8);
    state[c] += state[d];
    state[b] = syscall_rotate_left(state[b] ^ state[c], 7);
}

bool syscall_random_seed(const uint64_t *values, uint64_t value_count)
{
    if (!values || value_count < 7)
        return false;

    syscall_random_state[0] = 0x61707865;
    syscall_random_state[1] = 0x3320646e;
    syscall_random_state[2] = 0x79622d32;
    syscall_random_state[3] = 0x6b206574;
    for (uint32_t i = 0; i < 4; i++)
    {
        syscall_random_state[4 + i * 2] = (uint32_t)values[i];
        syscall_random_state[5 + i * 2] = (uint32_t)(values[i] >> 32);
    }
    syscall_random_state[12] = 1;
    syscall_random_state[13] = (uint32_t)values[4];
    syscall_random_state[14] = (uint32_t)values[5];
    syscall_random_state[15] = (uint32_t)values[6];
    syscall_random_seeded = true;
    return true;
}

static void syscall_chacha_block(uint8_t output[64])
{
    uint32_t working[16];
    for (uint32_t i = 0; i < 16; i++)
        working[i] = syscall_random_state[i];

    for (uint32_t round = 0; round < 10; round++)
    {
        syscall_chacha_quarter_round(working, 0, 4, 8, 12);
        syscall_chacha_quarter_round(working, 1, 5, 9, 13);
        syscall_chacha_quarter_round(working, 2, 6, 10, 14);
        syscall_chacha_quarter_round(working, 3, 7, 11, 15);
        syscall_chacha_quarter_round(working, 0, 5, 10, 15);
        syscall_chacha_quarter_round(working, 1, 6, 11, 12);
        syscall_chacha_quarter_round(working, 2, 7, 8, 13);
        syscall_chacha_quarter_round(working, 3, 4, 9, 14);
    }

    for (uint32_t i = 0; i < 16; i++)
    {
        uint32_t word = working[i] + syscall_random_state[i];
        output[i * 4] = (uint8_t)word;
        output[i * 4 + 1] = (uint8_t)(word >> 8);
        output[i * 4 + 2] = (uint8_t)(word >> 16);
        output[i * 4 + 3] = (uint8_t)(word >> 24);
        working[i] = 0;
    }

    syscall_random_state[12]++;
    if (!syscall_random_state[12] && ++syscall_random_state[13] == 0 &&
        ++syscall_random_state[14] == 0)
        syscall_random_state[15]++;
}

static int64_t syscall_random_bytes_chacha(
    uint64_t user_buffer,
    uint64_t size
)
{
    uint8_t block[64];
    uint64_t completed = 0;
    while (completed < size)
    {
        syscall_chacha_block(block);
        uint64_t amount = size - completed;
        if (amount > sizeof(block))
            amount = sizeof(block);
        if (!task_copy_to_user(
                user_buffer + completed, block, amount))
        {
            for (uint32_t i = 0; i < sizeof(block); i++)
                block[i] = 0;
            return completed ? (int64_t)completed : -SYSCALL_EFAULT;
        }
        completed += amount;
    }
    for (uint32_t i = 0; i < sizeof(block); i++)
        block[i] = 0;
    return (int64_t)completed;
}

static int64_t syscall_write(
    int64_t descriptor,
    uint64_t buffer,
    uint64_t size
)
{
    if (descriptor != 1 && descriptor != 2 && descriptor < 3)
        return -SYSCALL_EBADF;

    if (size > SYSCALL_MAX_IO)
        return -SYSCALL_EINVAL;

    if (!task_user_range_valid(buffer, size, false))
        return -SYSCALL_EFAULT;

    char chunk[128];
    uint64_t written = 0;

    while (written < size)
    {
        uint64_t amount = size - written;
        if (amount > sizeof(chunk))
            amount = sizeof(chunk);

        if (!task_copy_from_user(
                chunk,
                buffer + written,
                amount))
            return written ? (int64_t)written : -SYSCALL_EFAULT;

        int64_t result;
        if (descriptor == 1 || descriptor == 2)
        {
            result = task_write_parent_output(chunk, amount);
            if (result == -SYSCALL_EBADF)
            {
                if (task_current_pid() == 1)
                    serial_systemd_log_write(chunk, amount);
                serial_console_write(chunk, amount);
                result = (int64_t)amount;
            }
        }
        else
        {
            result = task_write_file(
                descriptor,
                chunk,
                amount
            );
        }

        if (result < 0)
            return written ? (int64_t)written : result;
        written += (uint64_t)result;
        if ((uint64_t)result < amount)
            break;

    }

    return (int64_t)written;
}

static int64_t syscall_read(
    int64_t descriptor,
    uint64_t buffer,
    uint64_t size
)
{
    if (size > SYSCALL_MAX_IO)
        return -SYSCALL_EINVAL;

    if (size == 0)
    {
        return descriptor == 0
            ? 0
            : task_read_file(descriptor, buffer, 0);
    }

    if (!task_user_range_valid(buffer, size, true))
        return -SYSCALL_EFAULT;

    return task_read_file(descriptor, buffer, size);
}

static int64_t syscall_open(uint64_t user_path, uint64_t flags)
{
    if (flags > 0x7FFFFFFFULL)
        return -SYSCALL_EINVAL;
    char path[SYSCALL_PATH_MAX];

    for (uint64_t i = 0; i < sizeof(path); i++)
    {
        if (!task_copy_from_user(
                &path[i],
                user_path + i,
                sizeof(path[i])))
            return -SYSCALL_EFAULT;

        if (path[i] == '\0')
        {
            char resolved_path[SYSCALL_PATH_MAX];
            int64_t result = task_resolve_path(path, resolved_path);
            return result < 0
                ? result
                : task_open_file(resolved_path, (int)flags);
        }
    }

    return -SYSCALL_ENAMETOOLONG;
}

static int64_t syscall_copy_path(uint64_t user_path, char path[SYSCALL_PATH_MAX])
{
    for (uint64_t i = 0; i < SYSCALL_PATH_MAX; i++)
    {
        if (!task_copy_from_user(
                &path[i],
                user_path + i,
                sizeof(path[i])))
            return -SYSCALL_EFAULT;
        if (path[i] == '\0')
            return 0;
    }
    return -SYSCALL_ENAMETOOLONG;
}

static int64_t syscall_copy_scoped_path(
    uint64_t user_path,
    char path[SYSCALL_PATH_MAX]
)
{
    char unscoped[SYSCALL_PATH_MAX];
    int64_t result = syscall_copy_path(user_path, unscoped);
    if (result < 0)
        return result;
    return task_resolve_path(unscoped, path);
}

static int64_t syscall_random_bytes(uint64_t user_buffer, uint64_t size)
{
    if (size > SYSCALL_MAX_IO)
        return -SYSCALL_EINVAL;
    if (size && !task_user_range_valid(user_buffer, size, true))
        return -SYSCALL_EFAULT;
    if (!size)
        return 0;

    if (syscall_random_seeded)
        return syscall_random_bytes_chacha(user_buffer, size);

    uint32_t eax = 1;
    uint32_t ebx;
    uint32_t ecx;
    uint32_t edx;
    __asm__ volatile (
        "cpuid"
        : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
    );
    if (!(ecx & (1U << 30)))
        return -SYSCALL_ENOSYS;

    uint64_t completed = 0;
    while (completed < size)
    {
        uint64_t value = 0;
        uint8_t success = 0;
        for (uint32_t attempt = 0; attempt < 10 && !success; attempt++)
            __asm__ volatile (
                "rdrand %0; setc %1"
                : "=r"(value), "=qm"(success)
                :
                : "cc");
        if (!success)
            return completed
                ? (int64_t)completed
                : -SYSCALL_EAGAIN;
        uint64_t amount = size - completed;
        if (amount > sizeof(value))
            amount = sizeof(value);
        if (!task_copy_to_user(
                user_buffer + completed,
                &value,
                amount))
            return completed
                ? (int64_t)completed
                : -SYSCALL_EFAULT;
        completed += amount;
    }
    return (int64_t)completed;
}

static int64_t syscall_execute_draw(const os_draw_command_t *command)
{
    if (command->type == OS_DRAW_RECTANGLE)
    {
        if (!drm_fill_rect(
            command->x,
            command->y,
            command->width,
            command->height,
            command->color
        ))
            return -SYSCALL_ENODEV;
        return 0;
    }
    if (command->type == OS_DRAW_TEXT)
    {
        if (command->text_length > sizeof(command->text))
            return -SYSCALL_EINVAL;
        if (!drm_draw_text(
            command->x,
            command->y,
            command->color,
            command->text,
            command->text_length
        ))
            return -SYSCALL_ENODEV;
        return 0;
    }
    return -SYSCALL_EINVAL;
}

static int64_t syscall_draw(uint64_t user_command)
{
    os_draw_command_t command;
    if (!task_copy_from_user(
            &command,
            user_command,
            sizeof(command)))
        return -SYSCALL_EFAULT;
    if (!serial_console_is_graphical())
        return 0;
    return syscall_execute_draw(&command);
}

static int64_t syscall_draw_batch(uint64_t user_commands, uint64_t count)
{
    if (!count || count > SYSCALL_DRAW_BATCH_MAX)
        return -SYSCALL_EINVAL;

    uint64_t bytes = count * sizeof(syscall_draw_batch_commands[0]);
    if (!task_user_range_valid(user_commands, bytes, false) ||
        !task_copy_from_user(
            syscall_draw_batch_commands,
            user_commands,
            bytes))
        return -SYSCALL_EFAULT;

    for (uint64_t i = 0; i < count; i++)
    {
        const os_draw_command_t *command =
            &syscall_draw_batch_commands[i];
        if ((command->type != OS_DRAW_RECTANGLE &&
             command->type != OS_DRAW_TEXT) ||
            (command->type == OS_DRAW_TEXT &&
             command->text_length > sizeof(command->text)))
            return -SYSCALL_EINVAL;
    }

    if (!serial_console_is_graphical())
        return 0;

    vesa_draw_batch_begin();
    int64_t result = 0;
    for (uint64_t i = 0; i < count; i++)
    {
        result = syscall_execute_draw(&syscall_draw_batch_commands[i]);
        if (result < 0)
            break;
    }
    vesa_draw_batch_end();
    return result;
}

static int64_t syscall_screen_region_data(
    const os_screen_region_t *region,
    bool read_screen
)
{
    if (!region || region->width == 0 || region->height == 0 ||
        region->stride < region->width ||
        region->width > UINT64_MAX / sizeof(uint32_t) ||
        region->y > UINT64_MAX - (region->height - 1) ||
        (region->height - 1) >
            (UINT64_MAX / sizeof(uint32_t) - region->width) /
                region->stride)
        return -SYSCALL_EINVAL;

    uint64_t bytes = (
        (region->height - 1) * region->stride + region->width
    ) * sizeof(uint32_t);
    if (bytes > SYSCALL_SCREEN_MAX_BYTES)
        return -SYSCALL_EINVAL;

    if (!task_user_range_valid(
            (uint64_t)(uintptr_t)region->pixels,
            bytes,
            read_screen))
        return -SYSCALL_EFAULT;
    if (!read_screen && !serial_console_is_graphical())
        return 0;

    uint64_t row_size = region->width * sizeof(uint32_t);
    uint32_t *row = kmalloc(row_size);
    if (!row)
        return -SYSCALL_ENOMEM;

    int64_t result = 0;
    for (uint64_t current_row = 0;
         current_row < region->height;
         current_row++)
    {
        uint64_t user_row =
            (uint64_t)(uintptr_t)region->pixels +
            current_row * region->stride * sizeof(uint32_t);
        if (read_screen)
        {
            if (!drm_read_pixels(
                region->x,
                region->y + current_row,
                region->width,
                1,
                row,
                region->width))
            {
                result = -SYSCALL_EINVAL;
                break;
            }
            if (!task_copy_to_user(user_row, row, row_size))
            {
                result = -SYSCALL_EFAULT;
                break;
            }
        }
        else
        {
            if (!task_copy_from_user(row, user_row, row_size))
            {
                result = -SYSCALL_EFAULT;
                break;
            }
            if (!drm_blit(
                    region->x,
                    region->y + current_row,
                    region->width,
                    1,
                    row,
                    region->width))
            {
                result = -SYSCALL_EINVAL;
                break;
            }
        }
    }

    kfree(row);
    return result;
}

static int64_t syscall_screen_region(uint64_t user_region, bool read_screen)
{
    os_screen_region_t region;
    if (!task_copy_from_user(&region, user_region, sizeof(region)))
        return -SYSCALL_EFAULT;
    if (!read_screen)
        vesa_draw_batch_begin();
    int64_t result = syscall_screen_region_data(&region, read_screen);
    if (!read_screen)
        vesa_draw_batch_end();
    return result;
}

static int64_t syscall_screen_blit_batch(
    uint64_t user_regions,
    uint64_t count
)
{
    if (!count || count > SYSCALL_SCREEN_BLIT_BATCH_MAX)
        return -SYSCALL_EINVAL;
    os_screen_region_t regions[SYSCALL_SCREEN_BLIT_BATCH_MAX];
    uint64_t bytes = count * sizeof(regions[0]);
    if (!task_user_range_valid(user_regions, bytes, false) ||
        !task_copy_from_user(
            regions,
            user_regions,
            bytes))
        return -SYSCALL_EFAULT;

    vesa_draw_batch_begin();
    int64_t result = 0;
    for (uint64_t i = 0; i < count; i++)
    {
        result = syscall_screen_region_data(
            &regions[i],
            false);
        if (result < 0)
            break;
    }
    vesa_draw_batch_end();
    return result;
}

static int64_t syscall_mouse_read(uint64_t user_buffer, uint64_t size)
{
    if (!mouse_is_initialized())
        return -SYSCALL_ENODEV;
    if (size < sizeof(mouse_event_t) ||
        size > 16 * sizeof(mouse_event_t) ||
        size % sizeof(mouse_event_t) != 0)
        return -SYSCALL_EINVAL;
    if (!task_user_range_valid(user_buffer, size, true))
        return -SYSCALL_EFAULT;

    mouse_event_t events[16];
    int64_t result = mouse_read_events(events, size);
    if (result < 0)
        return result;
    if (!task_copy_to_user(user_buffer, events, (uint64_t)result))
        return -SYSCALL_EFAULT;
    return result;
}

static int64_t syscall_audio_write(uint64_t user_samples, uint64_t frames)
{
    if (!frames || frames > SYSCALL_AUDIO_MAX_FRAMES)
        return -SYSCALL_EINVAL;
    if (!hda_audio_is_ready())
        return -SYSCALL_ENODEV;

    uint64_t bytes = frames * 2 * sizeof(int16_t);
    if (!task_user_range_valid(user_samples, bytes, false))
        return -SYSCALL_EFAULT;

    int16_t samples[SYSCALL_AUDIO_MAX_FRAMES * 2];
    if (!task_copy_from_user(samples, user_samples, bytes))
        return -SYSCALL_EFAULT;
    return hda_audio_write(samples, frames);
}

static int64_t syscall_keyboard_read(uint64_t user_buffer, uint64_t size)
{
    if (size < sizeof(keyboard_event_t) ||
        size > 16 * sizeof(keyboard_event_t) ||
        size % sizeof(keyboard_event_t) != 0)
        return -SYSCALL_EINVAL;
    if (!task_user_range_valid(user_buffer, size, true))
        return -SYSCALL_EFAULT;

    keyboard_poll();
    keyboard_event_t events[16];
    int64_t result = keyboard_read_events(events, size);
    if (result < 0)
        return -SYSCALL_EINVAL;
    if (result == 0)
        return -SYSCALL_EAGAIN;
    if (!task_copy_to_user(user_buffer, events, (uint64_t)result))
        return -SYSCALL_EFAULT;
    return result;
}

static int64_t syscall_socketpair(
    int domain,
    int type,
    int protocol,
    uint64_t user_descriptors
)
{
    int descriptors[2];
    int64_t result = task_socketpair(
        domain,
        type,
        protocol,
        false,
        false,
        descriptors);
    if (result < 0)
        return result;
    if (!task_copy_to_user(
            user_descriptors,
            descriptors,
            sizeof(descriptors)))
    {
        task_close_file(descriptors[0]);
        task_close_file(descriptors[1]);
        return -SYSCALL_EFAULT;
    }
    return 0;
}

static int64_t syscall_poll(uint64_t user_fds, uint64_t count)
{
    if (count > 16)
        return -SYSCALL_EINVAL;
    if (count && !task_user_range_valid(
            user_fds,
            count * sizeof(struct pollfd),
            true))
        return -SYSCALL_EFAULT;

    struct pollfd fds[16];
    if (count && !task_copy_from_user(
            fds,
            user_fds,
            count * sizeof(struct pollfd)))
        return -SYSCALL_EFAULT;

    int64_t ready_count = 0;
    for (uint64_t i = 0; i < count; i++)
    {
        fds[i].revents = 0;
        short revents = 0;
        int64_t result = task_socket_readiness(
            fds[i].fd,
            fds[i].events,
            &revents);
        if (result < 0)
        {
            if (result == -SYSCALL_EBADF)
                fds[i].revents = POLLNVAL;
            else
                return result;
        }
        else
        {
            fds[i].revents = revents;
        }
        if (fds[i].revents)
            ready_count++;
    }

    if (count && !task_copy_to_user(
            user_fds,
            fds,
            count * sizeof(struct pollfd)))
        return -SYSCALL_EFAULT;
    return ready_count;
}

static int64_t syscall_readdir(uint64_t user_request, uint64_t user_entries)
{
    os_directory_request_t request;
    if (!task_copy_from_user(
            &request,
            user_request,
            sizeof(request)))
        return -SYSCALL_EFAULT;
    if (request.capacity == 0 ||
        request.capacity > SYSCALL_READDIR_MAX)
        return -SYSCALL_EINVAL;
    if (request.path[sizeof(request.path) - 1] != '\0')
        return -SYSCALL_EINVAL;

    char resolved_path[SYSCALL_PATH_MAX];
    int64_t result = task_resolve_path(request.path, resolved_path);
    if (result < 0)
        return result;

    vfs_dirent_t entries[SYSCALL_READDIR_MAX];
    int64_t count = vfs_list(
        resolved_path,
        request.offset,
        entries,
        request.capacity
    );
    if (count < 0)
        return count;

    uint64_t bytes = (uint64_t)count * sizeof(os_directory_entry_t);
    if (!task_user_range_valid(user_entries, bytes, true))
        return -SYSCALL_EFAULT;

    for (int64_t i = 0; i < count; i++)
    {
        os_directory_entry_t output = {0};
        for (uint32_t j = 0; j < sizeof(output.name); j++)
        {
            output.name[j] = entries[i].name[j];
            if (entries[i].name[j] == '\0')
                break;
        }
        output.size = entries[i].size;
        output.is_directory = entries[i].is_directory;
        if (!task_copy_to_user(
                user_entries + (uint64_t)i * sizeof(output),
                &output,
                sizeof(output)))
            return -SYSCALL_EFAULT;
    }
    return count;
}

irq_frame_t *syscall_dispatch(irq_frame_t *frame)
{
    if (!frame || (frame->cs & 3) != 3)
        return frame;

    int64_t result;
    bool terminate = false;
    bool schedule_now = false;

    switch (frame->rax)
    {
        case SYS_WRITE:
            result = syscall_write(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx
            );
            break;

        case SYS_READ:
            result = syscall_read(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx
            );
            break;

        case SYS_TIME_MS:
            result = (int64_t)timer_get_milliseconds();
            break;

        case SYS_RTC_READ:
        {
            if (!task_user_range_valid(
                    frame->rdi, sizeof(os_rtc_time_t), true))
            {
                result = -SYSCALL_EFAULT;
                break;
            }
            os_rtc_time_t time;
            if (!rtc_read_time(&time))
            {
                result = -SYSCALL_EIO;
                break;
            }
            result = task_copy_to_user(
                frame->rdi, &time, sizeof(time))
                ? 0 : -SYSCALL_EFAULT;
            break;
        }

        case SYS_ALLOC:
            result = (int64_t)task_allocate_user(frame->rdi);
            if (!result)
                result = -SYSCALL_ENOMEM;
            break;

        case SYS_FREE:
            result = task_free_user(frame->rdi)
                ? 0
                : -SYSCALL_EINVAL;
            break;

        case SYS_MMAP:
        {
            uint64_t protection = frame->rdx;
            uint64_t flags = frame->r10;
            int64_t descriptor = (int64_t)frame->r8;
            uint64_t offset = frame->r9;
            const uint64_t anonymous_private =
                0x02ULL | 0x20ULL;

            if (flags & 0x01ULL)
                result = -SYSCALL_ENOTSUP;
            else if (flags != anonymous_private ||
                     descriptor != -1 || offset != 0 ||
                     (protection & ~0x7ULL))
                result = -SYSCALL_EINVAL;
            else if (protection == 0)
                result = -SYSCALL_ENOTSUP;
            else
                result = task_map_user(
                    frame->rdi,
                    frame->rsi,
                    protection);
            break;
        }

        case SYS_MUNMAP:
            result = task_unmap_user(frame->rdi, frame->rsi);
            break;

        case SYS_MPROTECT:
            result = (frame->rdx & ~0x7ULL)
                ? -SYSCALL_EINVAL
                : task_protect_user(
                    frame->rdi,
                    frame->rsi,
                    frame->rdx);
            break;

        case SYS_SOCKETPAIR:
            result = syscall_socketpair(
                (int)frame->rdi,
                (int)frame->rsi,
                (int)frame->rdx,
                frame->r10);
            break;

        case SYS_POLL:
            result = syscall_poll(frame->rdi, frame->rsi);
            break;

        case SYS_OPEN:
            result = syscall_open(frame->rdi, frame->rsi);
            break;

        case SYS_CLOSE:
            result = task_close_file((int64_t)frame->rdi);
            break;

        case SYS_SEEK:
            result = task_seek_file(
                (int64_t)frame->rdi,
                (int64_t)frame->rsi,
                (int)frame->rdx
            );
            break;

        case SYS_SCREEN_INFO:
        {
            drm_device_info_t device_info;
            os_screen_info_t info;
            result = 0;
            if (!drm_get_device_info(&device_info))
                result = -SYSCALL_ENODEV;
            else
            {
                info.width = device_info.mode.width;
                info.height = device_info.mode.height;
            }
            if (result == 0 && !task_copy_to_user(
                         frame->rdi,
                         &info,
                         sizeof(info)))
                result = -SYSCALL_EFAULT;
            else if (result == 0)
                result = 0;
            break;
        }

        case SYS_DISPLAY_MODE:
            serial_console_sync_display();
            result = serial_console_is_graphical() ? 1 : 0;
            break;

        case SYS_POWER_CONTROL:
            if (task_current_euid() != 0)
                result = -SYSCALL_EPERM;
            else if (frame->rdi == OS_POWER_ACTION_REBOOT)
                acpi_reboot();
            else if (frame->rdi != OS_POWER_ACTION_SHUTDOWN)
                result = -SYSCALL_EINVAL;
            else if (!acpi_power_off())
                result = -SYSCALL_ENOTSUP;
            else
            {
                uint64_t deadline = timer_get_milliseconds() + 3000;
                while (timer_get_milliseconds() < deadline)
                    __asm__ volatile ("sti; hlt; cli" ::: "memory");
                result = -SYSCALL_EIO;
            }
            break;

        case SYS_DRAW:
            result = syscall_draw(frame->rdi);
            break;

        case SYS_DRAW_BATCH:
            result = syscall_draw_batch(frame->rdi, frame->rsi);
            break;

        case SYS_SCREEN_BLIT:
            result = syscall_screen_region(frame->rdi, false);
            break;

        case SYS_SCREEN_BLIT_BATCH:
            result = syscall_screen_blit_batch(frame->rdi, frame->rsi);
            break;

        case SYS_SCREEN_READ:
            result = syscall_screen_region(frame->rdi, true);
            break;

        case SYS_CONSOLE_CLEAR:
            if (!serial_console_is_graphical())
                vesa_clear(0x000000);
            serial_console_reset_cursor();
            result = 0;
            break;

        case SYS_CONSOLE_SET_COLOR:
            serial_console_set_color((uint32_t)frame->rdi);
            result = 0;
            break;

        case SYS_SYSTEMD_LOG_CONTROL:
            if (task_current_pid() != 1 || frame->rdi > 1)
                result = -SYSCALL_EPERM;
            else
            {
                serial_systemd_log_control(frame->rdi != 0);
                result = 0;
            }
            break;

        case SYS_SYSTEMD_WATCHDOG:
            if (task_current_pid() != 1 || frame->rdi > 3600)
                result = -SYSCALL_EPERM;
            else
            {
                timer_systemd_watchdog_feed((uint32_t)frame->rdi);
                result = 0;
            }
            break;

        case SYS_PANIC:
        {
            char message[SYSCALL_PATH_MAX];
            result = syscall_copy_path(frame->rdi, message);
            if (result == 0)
                kernel_panic(message);
            break;
        }

        case SYS_NETWORK_INFO:
        {
            if (!task_user_range_valid(
                    frame->rdi,
                    sizeof(network_info_t),
                    true))
            {
                result = -SYSCALL_EFAULT;
                break;
            }
            network_info_t info;
            network_get_info(&info);
            result = task_copy_to_user(
                frame->rdi,
                &info,
                sizeof(info))
                ? 0
                : -SYSCALL_EFAULT;
            break;
        }

        case SYS_NETWORK_PING:
        {
            network_ping_request_t request;
            if (!task_copy_from_user(
                    &request,
                    frame->rdi,
                    sizeof(request)))
            {
                result = -SYSCALL_EFAULT;
                break;
            }
            uint64_t round_trip_ms = 0;
            if (!network_ping(request.address, &round_trip_ms))
            {
                result = -SYSCALL_ETIMEDOUT;
                break;
            }
            request.round_trip_ms = round_trip_ms;
            result = task_copy_to_user(
                frame->rdi,
                &request,
                sizeof(request))
                ? 0
                : -SYSCALL_EFAULT;
            break;
        }

        case SYS_NETWORK_RESOLVE:
        {
            network_resolve_request_t request;
            if (!task_copy_from_user(
                    &request,
                    frame->rdi,
                    sizeof(request)))
            {
                result = -SYSCALL_EFAULT;
                break;
            }
            bool terminated = false;
            for (size_t i = 0; i < sizeof(request.hostname); i++)
            {
                if (!request.hostname[i])
                {
                    terminated = true;
                    break;
                }
            }
            if (!request.hostname[0] || !terminated)
            {
                result = -SYSCALL_EINVAL;
                break;
            }
            if (!network_resolve(request.hostname, request.address))
            {
                result = -SYSCALL_ETIMEDOUT;
                break;
            }
            result = task_copy_to_user(
                frame->rdi,
                &request,
                sizeof(request))
                ? 0
                : -SYSCALL_EFAULT;
            break;
        }

        case SYS_SPAWN_ELF_COMMAND:
        {
            os_spawn_command_t request;
            if (!task_copy_from_user(
                    &request,
                    frame->rdi,
                    sizeof(request)))
            {
                result = -SYSCALL_EFAULT;
                break;
            }
            if (!request.path[0] ||
                request.path[sizeof(request.path) - 1] != '\0' ||
                request.argument[sizeof(request.argument) - 1] != '\0')
            {
                result = -SYSCALL_EINVAL;
                break;
            }
            char resolved_path[SYSCALL_PATH_MAX];
            result = task_resolve_path(request.path, resolved_path);
            if (result < 0)
                break;
            result = task_spawn_elf_command(
                resolved_path,
                request.argument[0] ? request.argument : NULL);
            if (result < 0)
            {
                serial_write("Command ELF spawn failed: ");
                serial_write(request.path);
                serial_write(" error=");
                serial_write_hex((uint64_t)-result);
                serial_putc('\n');
            }
            break;
        }

        case SYS_SPAWN_TERMINAL:
        {
            char path[SYSCALL_PATH_MAX];
            result = syscall_copy_scoped_path(frame->rdi, path);
            if (result == 0)
                result = task_spawn_terminal(path);
            break;
        }

        case SYS_SPAWN_TTY_COMMAND:
        {
            os_spawn_command_t request;
            if (!task_copy_from_user(
                    &request,
                    frame->rdi,
                    sizeof(request)))
            {
                result = -SYSCALL_EFAULT;
                break;
            }
            if (!request.path[0] ||
                request.path[sizeof(request.path) - 1] != '\0' ||
                request.argument[sizeof(request.argument) - 1] != '\0')
            {
                result = -SYSCALL_EINVAL;
                break;
            }
            char resolved_path[SYSCALL_PATH_MAX];
            result = task_resolve_path(request.path, resolved_path);
            if (result == 0)
                result = task_spawn_tty_command(
                    resolved_path,
                    request.argument[0] ? request.argument : NULL);
            break;
        }

        case SYS_READ_CHILD_OUTPUT:
            result = task_read_child_output(frame->rdi, frame->rsi);
            break;

        case SYS_READ_TASK_OUTPUT:
            result = task_read_task_output(
                frame->rdi,
                frame->rsi,
                frame->rdx);
            break;

        case SYS_WRITE_TERMINAL_INPUT:
            result = task_write_terminal_input(
                frame->rdi,
                frame->rsi,
                frame->rdx);
            break;

        case SYS_TERMINATE_CHILD:
            result = task_terminate_child(frame->rdi);
            break;

        case SYS_MOUSE_READ:
            result = syscall_mouse_read(frame->rdi, frame->rsi);
            break;

        case SYS_AUDIO_WRITE:
            result = syscall_audio_write(frame->rdi, frame->rsi);
            break;

        case SYS_KEYBOARD_READ:
            result = syscall_keyboard_read(frame->rdi, frame->rsi);
            break;

        case SYS_READDIR:
            result = syscall_readdir(frame->rdi, frame->rsi);
            break;

        case SYS_INSTALL:
        {
            os_install_request_t request;
            if (!task_copy_from_user(
                    &request,
                    frame->rdi,
                    sizeof(request)))
                result = -SYSCALL_EFAULT;
            else
            {
                uint64_t interrupt_flags;
                /* The syscall gate masks PIT ticks during installation. */
                __asm__ volatile (
                    "pushfq\n\t"
                    "popq %0\n\t"
                    "sti"
                    : "=r"(interrupt_flags)
                    :
                    : "memory"
                );
                result = installer_run(&request);
                if (!(interrupt_flags & (1ULL << 9)))
                    __asm__ volatile ("cli" ::: "memory");
            }
            break;
        }

        case SYS_MAINTENANCE:
        {
            os_maintenance_request_t request;
            if (!task_copy_from_user(
                    &request,
                    frame->rdi,
                    sizeof(request)))
                result = -SYSCALL_EFAULT;
            else
            {
                uint64_t interrupt_flags;
                __asm__ volatile (
                    "pushfq\n\t"
                    "popq %0\n\t"
                    "sti"
                    : "=r"(interrupt_flags)
                    :
                    : "memory"
                );
                result = installer_maintenance_run(&request);
                if (!(interrupt_flags & (1ULL << 9)))
                    __asm__ volatile ("cli" ::: "memory");
            }
            break;
        }

        case SYS_MODULE_LOAD:
        {
            char path[SYSCALL_PATH_MAX];
            result = syscall_copy_scoped_path(frame->rdi, path);
            if (result == 0)
                result = kernel_module_load(path);
            break;
        }

        case SYS_NETWORK_INIT:
            result = task_current_pid() == 1
                ? (network_init() ? 0 : -SYSCALL_ENODEV)
                : -SYSCALL_EPERM;
            break;

        case SYS_MKDIR:
        case SYS_RMDIR:
        case SYS_UNLINK:
        case SYS_ISDIR:
        {
            char path[SYSCALL_PATH_MAX];
            result = syscall_copy_scoped_path(frame->rdi, path);
            if (result == 0)
            {
                if (frame->rax == SYS_MKDIR)
                    result = vfs_mkdir(path);
                else if (frame->rax == SYS_RMDIR)
                    result = vfs_rmdir(path);
                else if (frame->rax == SYS_UNLINK)
                    result = vfs_unlink(path);
                else
                    result = vfs_is_directory(path)
                        ? 1
                        : -SYSCALL_ENOENT;
            }
            break;
        }

        case SYS_TASK_ACTIVE:
            result = task_pid_is_active(frame->rdi) ? 1 : 0;
            break;

        case SYS_SPAWN:
            result = task_spawn_user(frame->rdi);
            break;

        case SYS_SPAWN_ELF:
        {
            char path[SYSCALL_PATH_MAX];
            result = syscall_copy_scoped_path(frame->rdi, path);
            if (result == 0)
            {
                result = task_spawn_elf(path);
                if (result < 0)
                {
                    serial_write("ELF spawn failed: ");
                    serial_write(path);
                    serial_write(" error=");
                    serial_write_hex((uint64_t)-result);
                    serial_putc('\n');
                }
            }
            break;
        }

        case SYS_EXIT:
            result = 0;
            terminate = true;
            schedule_now = true;
            break;

        case SYS_GETPID:
            result = (int64_t)task_current_pid();
            break;

        case SYS_GETUID:
            result = (int64_t)task_current_uid();
            break;

        case SYS_GETEUID:
            result = (int64_t)task_current_euid();
            break;

        case SYS_GETGID:
            result = (int64_t)task_current_gid();
            break;

        case SYS_GETEGID:
            result = (int64_t)task_current_egid();
            break;

        case SYS_SETUID:
            result = frame->rdi > UINT32_MAX
                ? -SYSCALL_EINVAL
                : task_set_uid((uint32_t)frame->rdi);
            break;

        case SYS_SETGID:
            result = frame->rdi > UINT32_MAX
                ? -SYSCALL_EINVAL
                : task_set_gid((uint32_t)frame->rdi);
            break;

        case SYS_GETGROUPS:
            result = frame->rsi > UINT32_MAX
                ? -SYSCALL_EINVAL
                : task_get_groups(frame->rdi, (uint32_t)frame->rsi);
            break;

        case SYS_SETGROUPS:
            result = frame->rsi > UINT32_MAX
                ? -SYSCALL_EINVAL
                : task_set_groups(frame->rdi, (uint32_t)frame->rsi);
            break;

        case SYS_CHMOD:
        {
            char path[SYSCALL_PATH_MAX];
            result = syscall_copy_scoped_path(frame->rdi, path);
            if (result == 0 && frame->rsi > UINT32_MAX)
                result = -SYSCALL_EINVAL;
            if (result == 0)
                result = vfs_chmod(path, (uint32_t)frame->rsi);
            break;
        }

        case SYS_CHOWN:
        {
            char path[SYSCALL_PATH_MAX];
            result = syscall_copy_scoped_path(frame->rdi, path);
            if (result == 0 &&
                (frame->rsi > UINT32_MAX || frame->rdx > UINT32_MAX))
                result = -SYSCALL_EINVAL;
            if (result == 0)
                result = vfs_chown(
                    path,
                    (uint32_t)frame->rsi,
                    (uint32_t)frame->rdx);
            break;
        }

        case SYS_RENAME:
        {
            char old_path[SYSCALL_PATH_MAX];
            char new_path[SYSCALL_PATH_MAX];
            result = syscall_copy_scoped_path(frame->rdi, old_path);
            if (result == 0)
                result = syscall_copy_scoped_path(frame->rsi, new_path);
            if (result == 0 && frame->rdx > 1)
                result = -SYSCALL_EINVAL;
            if (result == 0)
                result = vfs_rename(
                    old_path,
                    new_path,
                    frame->rdx != 0);
            break;
        }

        case SYS_CHROOT:
        {
            char path[SYSCALL_PATH_MAX];
            result = syscall_copy_path(frame->rdi, path);
            if (result == 0)
                result = task_change_root(path);
            break;
        }

        case SYS_RANDOM_BYTES:
            result = syscall_random_bytes(frame->rdi, frame->rsi);
            break;

        case SYS_YIELD:
            network_poll();
            result = 0;
            schedule_now = true;
            break;

        default:
            result = -SYSCALL_ENOSYS;
            break;
    }

    frame->rax = (uint64_t)result;

    if (schedule_now)
        return task_schedule_from_syscall(frame, terminate);

    return frame;
}

void syscall_init(void)
{
    idt_set_user_gate(SYSCALL_VECTOR, syscall_stub);
    linux_syscall_init();
}
