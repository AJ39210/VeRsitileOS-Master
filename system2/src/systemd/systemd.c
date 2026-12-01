#include <stdbool.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <os/gui.h>
#include <unistd.h>

#include "../auth.h"

#define LINE_SIZE 256
#define COLOR_DEFAULT 0x00E6EDF3
#define COLOR_GREEN 0x0040FF40
#define COLOR_RED 0x00FF4040
#define COLOR_YELLOW 0x00FFFF00
#define COLOR_ORANGE 0x00FF8C00

static const char *systemd_config_path;
static uint32_t log_level = 4;
static uint32_t watchdog_seconds;
static bool watchdog_feed_error_reported;
static volatile uint32_t linux_signal_handler_count;
static volatile uintptr_t linux_signal_handler_stack;
static uint8_t linux_signal_altstack[4096] __attribute__((aligned(16)));

static int64_t linux_syscall6(
    int64_t number,
    int64_t argument1,
    int64_t argument2,
    int64_t argument3,
    int64_t argument4,
    int64_t argument5,
    int64_t argument6)
{
    register int64_t result __asm__("rax") = number;
    register int64_t fourth __asm__("r10") = argument4;
    register int64_t fifth __asm__("r8") = argument5;
    register int64_t sixth __asm__("r9") = argument6;
    __asm__ volatile (
        "syscall"
        : "+a"(result)
        : "D"(argument1),
          "S"(argument2),
          "d"(argument3),
          "r"(fourth),
          "r"(fifth),
          "r"(sixth)
        : "rcx", "r11", "memory", "cc"
    );
    return (int64_t)result;
}

static int64_t linux_syscall0(int64_t number)
{
    return linux_syscall6(number, 0, 0, 0, 0, 0, 0);
}

static void linux_signal_handler(int signal_number)
{
    volatile uint8_t stack_marker = 0;
    (void)signal_number;
    linux_signal_handler_stack = (uintptr_t)&stack_marker;
    linux_signal_handler_count++;
}

__attribute__((naked)) static void linux_signal_restorer(void)
{
    __asm__ volatile ("mov $15, %rax; syscall");
}

static bool linux_metadata_syscall_smoke_test(void)
{
    struct
    {
        int64_t seconds;
        int64_t nanoseconds;
    } now = {0};
    int64_t process_id = linux_syscall0(39);
    if (process_id <= 0 ||
        linux_syscall6(
            228, 1, (int64_t)(uintptr_t)&now, 0, 0, 0, 0) != 0)
        return false;

    char directory[96];
    char source_path[128];
    char destination_path[128];
    if (snprintf(
            directory,
            sizeof(directory),
            "/tmp/.linux-syscall-%lld-%lld-%lld",
            (long long)process_id,
            (long long)now.seconds,
            (long long)now.nanoseconds) < 0 ||
        snprintf(
            source_path,
            sizeof(source_path),
            "%s/source",
            directory) < 0 ||
        snprintf(
            destination_path,
            sizeof(destination_path),
            "%s/renamed",
            directory) < 0)
        return false;

    int64_t directory_fd = -1;
    int64_t file_fd = -1;
    bool directory_created = false;
    bool source_created = false;
    bool destination_created = false;
    bool success = false;
    if (linux_syscall6(
            258, -100, (int64_t)(uintptr_t)directory, 0755, 0, 0, 0) != 0)
        goto cleanup;
    directory_created = true;

    directory_fd = linux_syscall6(
        257, -100, (int64_t)(uintptr_t)directory, 0x10000, 0, 0, 0);
    file_fd = linux_syscall6(
        257, -100, (int64_t)(uintptr_t)source_path, 0x42, 0600, 0, 0);
    source_created = file_fd >= 0;
    if (directory_fd < 0 || file_fd < 0)
        goto cleanup;

    static const char contents[] = "meta";
    if (linux_syscall6(
            1, file_fd, (int64_t)(uintptr_t)contents,
            sizeof(contents) - 1, 0, 0, 0) != sizeof(contents) - 1 ||
        linux_syscall6(8, file_fd, 0, 0, 0, 0, 0) != 0)
        goto cleanup;

    int32_t available = -1;
    if (linux_syscall6(
            16, file_fd, 0x541B, (int64_t)(uintptr_t)&available,
            0, 0, 0) != 0 ||
        available != (int32_t)(sizeof(contents) - 1) ||
        linux_syscall6(72, file_fd, 1, 0, 0, 0, 0) != 0 ||
        linux_syscall6(72, file_fd, 2, 1, 0, 0, 0) != 0 ||
        linux_syscall6(72, file_fd, 1, 0, 0, 0, 0) != 1 ||
        linux_syscall6(72, file_fd, 3, 0, 0, 0, 0) != 2)
        goto cleanup;

    static const char vector_first[] = "te";
    static const char vector_second[] = "st";
    struct
    {
        uint64_t base;
        uint64_t length;
    } vectors[2] = {
        {(uint64_t)(uintptr_t)vector_first, sizeof(vector_first) - 1},
        {(uint64_t)(uintptr_t)vector_second, sizeof(vector_second) - 1}
    };
    char io_buffer[5] = {0};
    if (linux_syscall6(8, file_fd, 0, 0, 0, 0, 0) != 0 ||
        linux_syscall6(
            20, file_fd, (int64_t)(uintptr_t)vectors, 2, 0, 0, 0) != 4 ||
        linux_syscall6(
            17, file_fd, (int64_t)(uintptr_t)io_buffer, 4,
            0, 0, 0) != 4 ||
        strcmp(io_buffer, "test") != 0 ||
        linux_syscall6(8, file_fd, 0, 1, 0, 0, 0) != 4 ||
        linux_syscall6(
            8, file_fd, 0, 0, 0, 0, 0) != 0)
        goto cleanup;

    char first_read[3] = {0};
    char second_read[3] = {0};
    vectors[0].base = (uint64_t)(uintptr_t)first_read;
    vectors[1].base = (uint64_t)(uintptr_t)second_read;
    if (linux_syscall6(
            19, file_fd, (int64_t)(uintptr_t)vectors, 2, 0, 0, 0) != 4 ||
        strcmp(first_read, "te") != 0 ||
        strcmp(second_read, "st") != 0 ||
        linux_syscall6(18, file_fd, (int64_t)(uintptr_t)contents, 4,
                       0, 0, 0) != 4 ||
        linux_syscall6(17, file_fd, (int64_t)(uintptr_t)io_buffer, 4,
                       0, 0, 0) != 4 ||
        strcmp(io_buffer, "meta") != 0 ||
        linux_syscall6(8, file_fd, 0, 1, 0, 0, 0) != 4)
        goto cleanup;

    uint8_t status[256] = {0};
    uint32_t mode = 0;
    uint64_t inode = 0;
    int64_t size = -1;
    if (linux_syscall6(
            5, file_fd, (int64_t)(uintptr_t)status, 0, 0, 0, 0) != 0)
        goto cleanup;
    memcpy(&mode, status + 24, sizeof(mode));
    memcpy(&inode, status + 8, sizeof(inode));
    memcpy(&size, status + 48, sizeof(size));
    if ((mode & 0170000) != 0100000 || size != sizeof(contents) - 1)
        goto cleanup;

    memset(status, 0, sizeof(status));
    if (linux_syscall6(
            262, -100, (int64_t)(uintptr_t)source_path,
            (int64_t)(uintptr_t)status, 0, 0, 0) != 0)
        goto cleanup;
    uint64_t path_inode = 0;
    memcpy(&path_inode, status + 8, sizeof(path_inode));
    memcpy(&size, status + 48, sizeof(size));
    if (path_inode != inode || size != sizeof(contents) - 1 ||
        linux_syscall6(
            332, -100, (int64_t)(uintptr_t)source_path, 0,
            0x7FF, (int64_t)(uintptr_t)status, 0) != 0)
        goto cleanup;
    uint32_t statx_mask = 0;
    uint64_t statx_inode = 0;
    memcpy(&statx_mask, status, sizeof(statx_mask));
    memcpy(&statx_inode, status + 32, sizeof(statx_inode));
    memcpy(&size, status + 40, sizeof(size));
    if (statx_mask != 0x7FF || statx_inode != inode ||
        size != sizeof(contents) - 1)
        goto cleanup;

    char working_directory[2] = {0};
    if (linux_syscall6(
            79, (int64_t)(uintptr_t)working_directory,
            sizeof(working_directory), 0, 0, 0, 0) != 2 ||
        strcmp(working_directory, "/") != 0 ||
    linux_syscall6(
        21, (int64_t)(uintptr_t)source_path, 0, 0, 0, 0, 0) != 0 ||
        linux_syscall6(
            269, -100, (int64_t)(uintptr_t)source_path, 0, 0, 0, 0) != 0 ||
        linux_syscall6(
        89, (int64_t)(uintptr_t)source_path, 0, 0, 0, 0, 0) != -22 ||
    linux_syscall6(
        267, -100, (int64_t)(uintptr_t)source_path,
        0, 0, 0, 0) != -22)
        goto cleanup;

    bool found_source = false;
    uint8_t directory_entries[1024];
    for (;;)
    {
        int64_t bytes = linux_syscall6(
            217, directory_fd, (int64_t)(uintptr_t)directory_entries,
            sizeof(directory_entries), 0, 0, 0);
        if (bytes < 0)
            goto cleanup;
        if (!bytes)
            break;
        uint64_t offset = 0;
        while (offset < (uint64_t)bytes)
        {
            if ((uint64_t)bytes - offset < 20)
                goto cleanup;
            uint16_t record_length;
            memcpy(
                &record_length,
                directory_entries + offset + 16,
                sizeof(record_length));
            if (record_length < 20 ||
                record_length > (uint64_t)bytes - offset)
                goto cleanup;
            if (strcmp((char *)directory_entries + offset + 19, "source") == 0)
                found_source = true;
            offset += record_length;
        }
    }
    if (!found_source)
        goto cleanup;

    int64_t rename_result = linux_syscall6(
        316, -100, (int64_t)(uintptr_t)source_path, -100,
        (int64_t)(uintptr_t)destination_path, 1, 0);
    if (rename_result == 0)
    {
        source_created = false;
        destination_created = true;
    }
    else if (rename_result != -95)
        goto cleanup;
    success = true;

cleanup:
    if (file_fd >= 0 && linux_syscall6(3, file_fd, 0, 0, 0, 0, 0) != 0)
        success = false;
    if (directory_fd >= 0 &&
        linux_syscall6(3, directory_fd, 0, 0, 0, 0, 0) != 0)
        success = false;
    if (destination_created &&
        linux_syscall6(
            263, -100, (int64_t)(uintptr_t)destination_path,
            0, 0, 0, 0) != 0)
        success = false;
    if (source_created &&
        linux_syscall6(
            263, -100, (int64_t)(uintptr_t)source_path,
            0, 0, 0, 0) != 0)
        success = false;
    if (directory_created &&
        linux_syscall6(
            263, -100, (int64_t)(uintptr_t)directory,
            0x200, 0, 0, 0) != 0)
        success = false;
    return success;
}

static bool linux_wait_child_status(int64_t child, int expected_status)
{
    if (child == 0)
    {
        (void)linux_syscall6(231, expected_status, 0, 0, 0, 0, 0);
        return false;
    }
    if (child < 0)
        return false;

    int status = 0;
    int64_t result = linux_syscall6(
        61, child, (int64_t)(uintptr_t)&status, 1, 0, 0, 0);
    if (result == 0)
        result = linux_syscall6(
            61, child, (int64_t)(uintptr_t)&status, 0, 0, 0, 0);
    return result == child && status == (expected_status << 8);
}

static bool linux_process_io_syscall_smoke_test(void)
{
    int64_t child = linux_syscall0(57);
    if (!linux_wait_child_status(child, 21))
        return false;

    child = linux_syscall6(56, 17, 0, 0, 0, 0, 0);
    if (!linux_wait_child_status(child, 22))
        return false;

    struct
    {
        uint64_t flags;
        uint64_t pidfd;
        uint64_t child_tid;
        uint64_t parent_tid;
        uint64_t exit_signal;
        uint64_t stack;
        uint64_t stack_size;
        uint64_t tls;
        uint64_t set_tid;
        uint64_t set_tid_size;
        uint64_t cgroup;
    } clone_arguments = {.exit_signal = 17};
    child = linux_syscall6(
        435,
        (int64_t)(uintptr_t)&clone_arguments,
        sizeof(clone_arguments),
        0, 0, 0, 0);
    if (!linux_wait_child_status(child, 23))
        return false;

    child = linux_syscall0(58);
    if (!linux_wait_child_status(child, 24))
        return false;

    child = linux_syscall0(57);
    if (child == 0)
    {
        static const char missing_executable[] =
            "/.linux-syscall-executable-does-not-exist";
        int64_t exec_result = linux_syscall6(
            59,
            (int64_t)(uintptr_t)missing_executable,
            0,
            0,
            0, 0, 0);
        (void)linux_syscall6(
            231, exec_result == -2 ? 25 : 26, 0, 0, 0, 0, 0);
        return false;
    }
    if (!linux_wait_child_status(child, 25))
        return false;

    int descriptors[2] = {-1, -1};
    if (linux_syscall6(
            293, (int64_t)(uintptr_t)descriptors, 0x80800,
            0, 0, 0, 0) != 0 ||
        linux_syscall6(72, descriptors[0], 1, 0, 0, 0, 0) != 1 ||
        linux_syscall6(72, descriptors[1], 1, 0, 0, 0, 0) != 1)
        return false;

    int64_t duplicate_writer = linux_syscall6(
        33, descriptors[1], 17, 0, 0, 0, 0);
    int64_t duplicate_reader = linux_syscall6(
        292, descriptors[0], 16, 0x80000, 0, 0, 0);
    static const char pipe_data[] = "p";
    char pipe_result = 0;
    bool pipe_ok =
        duplicate_writer == 17 &&
        duplicate_reader == 16 &&
        linux_syscall6(72, duplicate_writer, 1, 0, 0, 0, 0) == 0 &&
        linux_syscall6(72, duplicate_reader, 1, 0, 0, 0, 0) == 1 &&
        linux_syscall6(
            1, duplicate_writer, (int64_t)(uintptr_t)pipe_data,
            1, 0, 0, 0) == 1 &&
        linux_syscall6(
            0, descriptors[0], (int64_t)(uintptr_t)&pipe_result,
            1, 0, 0, 0) == 1 &&
        pipe_result == 'p';
    if (duplicate_writer >= 3)
        (void)linux_syscall6(3, duplicate_writer, 0, 0, 0, 0, 0);
    if (linux_syscall6(3, descriptors[1], 0, 0, 0, 0, 0) != 0)
        pipe_ok = false;
    if (pipe_ok &&
        linux_syscall6(
            0, descriptors[0], (int64_t)(uintptr_t)&pipe_result,
            1, 0, 0, 0) != 0)
        pipe_ok = false;
    if (linux_syscall6(3, descriptors[0], 0, 0, 0, 0, 0) != 0)
        pipe_ok = false;
    if (duplicate_reader >= 3 &&
        linux_syscall6(3, duplicate_reader, 0, 0, 0, 0, 0) != 0)
        pipe_ok = false;
    if (!pipe_ok)
        return false;

    int saved_stdout = (int)linux_syscall6(
        33, 1, 17, 0, 0, 0, 0);
    int standard_pipe[2] = {-1, -1};
    char standard_pipe_result = 0;
    static const char standard_pipe_data[] = "d";
    bool standard_dup_ok =
        saved_stdout >= 3 &&
        linux_syscall6(
            293, (int64_t)(uintptr_t)standard_pipe, 0x80800,
            0, 0, 0, 0) == 0 &&
        linux_syscall6(
            33, standard_pipe[1], 1, 0, 0, 0, 0) == 1 &&
        linux_syscall6(
            1, 1, (int64_t)(uintptr_t)standard_pipe_data,
            1, 0, 0, 0) == 1 &&
        linux_syscall6(
            0, standard_pipe[0],
            (int64_t)(uintptr_t)&standard_pipe_result,
            1, 0, 0, 0) == 1 &&
        standard_pipe_result == 'd';
    if (saved_stdout >= 3)
    {
        if (linux_syscall6(
                33, saved_stdout, 1, 0, 0, 0, 0) != 1)
            standard_dup_ok = false;
        (void)linux_syscall6(3, saved_stdout, 0, 0, 0, 0, 0);
    }
    if (standard_pipe[0] >= 0)
        (void)linux_syscall6(3, standard_pipe[0], 0, 0, 0, 0, 0);
    if (standard_pipe[1] >= 0)
        (void)linux_syscall6(3, standard_pipe[1], 0, 0, 0, 0, 0);
    if (!standard_dup_ok)
        return false;

    uint8_t random_bytes[16];
    int64_t random_result = linux_syscall6(
        318, (int64_t)(uintptr_t)random_bytes,
        sizeof(random_bytes), 0, 0, 0, 0);
    if (random_result != sizeof(random_bytes) &&
        random_result != -38 &&
        random_result != -11)
        return false;

    int64_t shared_id = linux_syscall6(
        29, 0, 4096, 0600, 0, 0, 0);
    if (shared_id < 0)
        return false;
    int64_t shared_address = linux_syscall6(
        30, shared_id, 0, 0, 0, 0, 0);
    if (shared_address < 0)
    {
        (void)linux_syscall6(31, shared_id, 0, 0, 0, 0, 0);
        return false;
    }
    volatile uint32_t *shared_word =
        (volatile uint32_t *)(uintptr_t)shared_address;
    *shared_word = 0x13572468;
    child = linux_syscall0(57);
    if (child == 0)
    {
        *shared_word = 0x24681357;
        (void)linux_syscall6(231, 0, 0, 0, 0, 0, 0);
        return false;
    }
    bool shared_ok = linux_wait_child_status(child, 0) &&
                     *shared_word == 0x24681357;
    if (linux_syscall6(
            67, (int64_t)(uintptr_t)shared_word,
            0, 0, 0, 0, 0) != 0)
        shared_ok = false;
    if (linux_syscall6(31, shared_id, 0, 0, 0, 0, 0) != 0)
        shared_ok = false;
    if (!shared_ok)
        return false;

    struct
    {
        int64_t seconds;
        int64_t nanoseconds;
    } short_sleep = {0, 1000000};
    return linux_syscall6(
               35, (int64_t)(uintptr_t)&short_sleep, 0, 0, 0, 0, 0) == 0 &&
           linux_syscall6(
               230, 1, 0, (int64_t)(uintptr_t)&short_sleep,
               0, 0, 0) == 0;
}

static bool linux_unix_socket_smoke_test(void)
{
    struct
    {
        uint16_t family;
        char path[108];
    } address = {0};
    struct
    {
        uint16_t family;
        char path[108];
    } peer_address = {0};
    int64_t pid = linux_syscall0(39);
    if (pid <= 0 ||
        snprintf(
            address.path,
            sizeof(address.path),
            "/tmp/.vros-socket-%lld",
            (long long)pid) < 0)
        return false;
    address.family = 1;
    uint32_t address_length =
        (uint32_t)(sizeof(address.family) + strlen(address.path) + 1);
    int64_t listener = linux_syscall6(41, 1, 1, 0, 0, 0, 0);
    int64_t client = -1;
    int64_t accepted = -1;
    int64_t epoll = -1;
    bool success = false;
    if (listener < 0 ||
        linux_syscall6(
            49, listener, (int64_t)(uintptr_t)&address,
            address_length, 0, 0, 0) != 0 ||
        linux_syscall6(50, listener, 2, 0, 0, 0, 0) != 0)
        goto cleanup;

    epoll = linux_syscall6(291, 0, 0, 0, 0, 0, 0);
    struct __attribute__((packed))
    {
        uint32_t events;
        uint64_t data;
    } epoll_registration = {.events = 1, .data = 0xC0FFEE};
    struct __attribute__((packed))
    {
        uint32_t events;
        uint64_t data;
    } epoll_event = {0};
    if (epoll < 0 ||
        linux_syscall6(
            233, epoll, 1, listener,
            (int64_t)(uintptr_t)&epoll_registration, 0, 0) != 0 ||
        linux_syscall6(
            232, epoll, (int64_t)(uintptr_t)&epoll_event,
            1, 0, 0, 0) != 0)
        goto cleanup;

    client = linux_syscall6(41, 1, 1, 0, 0, 0, 0);
    if (client < 0 ||
        linux_syscall6(
            42, client, (int64_t)(uintptr_t)&address,
            address_length, 0, 0, 0) != 0 ||
        linux_syscall6(
            232, epoll, (int64_t)(uintptr_t)&epoll_event,
            1, 0, 0, 0) != 1 ||
        !(epoll_event.events & 1) ||
        epoll_event.data != epoll_registration.data)
        goto cleanup;
    accepted = linux_syscall6(43, listener, 0, 0, 0, 0, 0);
    if (accepted < 0 ||
        linux_syscall6(
            232, epoll, (int64_t)(uintptr_t)&epoll_event,
            1, 0, 0, 0) != 0)
        goto cleanup;

    const char message[] = "unix-stream";
    char received[sizeof(message)] = {0};
    uint32_t peer_length = sizeof(peer_address);
    int64_t socket_type = 0;
    uint32_t option_length = sizeof(socket_type);
    int reuse_address = 1;
    if (linux_syscall6(
            54, accepted, 1, 2,
            (int64_t)(uintptr_t)&reuse_address,
            sizeof(reuse_address), 0) != 0 ||
        linux_syscall6(
            55, accepted, 1, 3,
            (int64_t)(uintptr_t)&socket_type,
            (int64_t)(uintptr_t)&option_length, 0) != 0 ||
        socket_type != 1 ||
        linux_syscall6(
            44, client, (int64_t)(uintptr_t)message,
            sizeof(message), 0, 0, 0) != sizeof(message) ||
        linux_syscall6(
            45, accepted, (int64_t)(uintptr_t)received,
            sizeof(received), 0,
            (int64_t)(uintptr_t)&peer_address,
            (int64_t)(uintptr_t)&peer_length) != sizeof(message) ||
        memcmp(message, received, sizeof(message)) != 0 ||
        peer_address.family != 1 ||
        peer_length != sizeof(peer_address.family) ||
        linux_syscall6(
            48, client, 1, 0, 0, 0, 0) != 0)
        goto cleanup;

    success = linux_syscall6(
        45, accepted, (int64_t)(uintptr_t)received,
        sizeof(received), 0, 0, 0) == 0;

cleanup:
    if (epoll >= 0)
        (void)linux_syscall6(3, epoll, 0, 0, 0, 0, 0);
    if (accepted >= 0)
        (void)linux_syscall6(3, accepted, 0, 0, 0, 0, 0);
    if (client >= 0)
        (void)linux_syscall6(3, client, 0, 0, 0, 0, 0);
    if (listener >= 0)
        (void)linux_syscall6(3, listener, 0, 0, 0, 0, 0);
    return success;
}

static bool linux_signal_delivery_smoke_test(void)
{
    struct
    {
        uint64_t handler;
        uint64_t flags;
        uint64_t restorer;
        uint64_t mask;
    } action = {
        .handler = (uint64_t)(uintptr_t)linux_signal_handler,
        .flags = 0x04000000ULL | 0x08000000ULL,
        .restorer = (uint64_t)(uintptr_t)linux_signal_restorer
    };
    struct
    {
        uint64_t stack_pointer;
        int32_t flags;
        uint32_t padding;
        uint64_t size;
    } alternate_stack = {
        .stack_pointer = (uint64_t)(uintptr_t)linux_signal_altstack,
        .size = sizeof(linux_signal_altstack)
    };
    uint64_t signal_mask = 1ULL << 9;
    uint64_t previous_mask = UINT64_MAX;
    uint64_t process_id = (uint64_t)linux_syscall0(39);
    bool success = false;
    linux_signal_handler_count = 0;
    linux_signal_handler_stack = 0;

    if (!process_id ||
        linux_syscall6(
            131,
            (int64_t)(uintptr_t)&alternate_stack,
            0, 0, 0, 0, 0) != 0 ||
        linux_syscall6(
            13, 10, (int64_t)(uintptr_t)&action,
            0, 8, 0, 0) != 0 ||
        linux_syscall6(
            14, 0, (int64_t)(uintptr_t)&signal_mask,
            (int64_t)(uintptr_t)&previous_mask, 8, 0, 0) != 0 ||
        previous_mask != 0 ||
        linux_syscall6(62, process_id, 10, 0, 0, 0, 0) != 0 ||
        linux_signal_handler_count != 0 ||
        linux_syscall6(
            14, 1, (int64_t)(uintptr_t)&signal_mask,
            0, 8, 0, 0) != 0 ||
        linux_signal_handler_count != 1 ||
        linux_signal_handler_stack <
            (uintptr_t)linux_signal_altstack ||
        linux_signal_handler_stack >=
            (uintptr_t)(linux_signal_altstack +
                        sizeof(linux_signal_altstack)) ||
        linux_syscall6(234, process_id, process_id, 10, 0, 0, 0) != 0 ||
        linux_signal_handler_count != 2)
        goto cleanup;

    struct
    {
        uint64_t stack_pointer;
        int32_t flags;
        uint32_t padding;
        uint64_t size;
    } current_stack = {0};
    struct
    {
        uint64_t current;
        uint64_t maximum;
    } file_limit = {0};
    action.handler = 0;
    action.flags = 0;
    action.restorer = 0;
    if (linux_syscall6(
            13, 10, (int64_t)(uintptr_t)&action,
            0, 8, 0, 0) != 0 ||
        linux_syscall6(
            131, 0, (int64_t)(uintptr_t)&current_stack,
            0, 0, 0, 0) != 0 ||
        current_stack.flags != 0 ||
        linux_syscall6(
            302, 0, 7, 0,
            (int64_t)(uintptr_t)&file_limit, 0, 0) != 0 ||
        file_limit.current != 19 ||
        file_limit.maximum != 19 ||
        linux_syscall6(62, process_id, 0, 0, 0, 0, 0) != 0)
        goto cleanup;

    success = true;
cleanup:
    action.handler = 1;
    action.flags = 0;
    action.restorer = 0;
    (void)linux_syscall6(
        13, 10, (int64_t)(uintptr_t)&action, 0, 8, 0, 0);
    if (previous_mask != UINT64_MAX)
        (void)linux_syscall6(
            14, 2, (int64_t)(uintptr_t)&previous_mask,
            0, 8, 0, 0);
    alternate_stack.flags = 2;
    (void)linux_syscall6(
        131,
        (int64_t)(uintptr_t)&alternate_stack,
        0, 0, 0, 0, 0);
    return success;
}

static bool linux_syscall_smoke_test(const char *config_path)
{
    struct
    {
        char sysname[65];
        char nodename[65];
        char release[65];
        char version[65];
        char machine[65];
        char domainname[65];
    } name = {0};
    if (linux_syscall6(
            63, (int64_t)(uintptr_t)&name, 0, 0, 0, 0, 0) != 0 ||
        strcmp(name.sysname, "VeRsitileOS") != 0)
        return false;

    int64_t descriptor = linux_syscall6(
        257,
        -100,
        (int64_t)(uintptr_t)config_path,
        0,
        0,
        0,
        0);
    if (descriptor < 0)
        return false;
    if (linux_syscall6(3, descriptor, 0, 0, 0, 0, 0) < 0)
        return false;

    int64_t mapping = linux_syscall6(
        9,
        0,
        4096,
        3,
        0x22,
        -1,
        0);
    if (mapping <= 0)
        return false;
    if (linux_syscall6(10, mapping, 4096, 1, 0, 0, 0) < 0)
    {
        (void)linux_syscall6(11, mapping, 4096, 0, 0, 0, 0);
        return false;
    }
    if (linux_syscall6(11, mapping, 4096, 0, 0, 0, 0) != 0)
        return false;

    int64_t initial_break = linux_syscall6(12, 0, 0, 0, 0, 0, 0);
    if (initial_break <= 0 ||
        linux_syscall6(12, initial_break + 4096, 0, 0, 0, 0, 0) !=
            initial_break + 4096 ||
        linux_syscall6(12, initial_break, 0, 0, 0, 0, 0) != initial_break)
        return false;

    uint64_t fs_base = 0;
    uint64_t gs_base = 0;
    if (linux_syscall6(158, 0x1003, (int64_t)(uintptr_t)&fs_base,
                       0, 0, 0, 0) != 0 ||
        linux_syscall6(158, 0x1002, (int64_t)fs_base, 0, 0, 0, 0) != 0 ||
        linux_syscall6(158, 0x1004, (int64_t)(uintptr_t)&gs_base,
                       0, 0, 0, 0) != 0 ||
        linux_syscall6(158, 0x1001, (int64_t)gs_base, 0, 0, 0, 0) != 0)
        return false;

    uint32_t clear_tid = 0;
    if (linux_syscall6(
            218, (int64_t)(uintptr_t)&clear_tid, 0, 0, 0, 0, 0) <= 0 ||
        linux_syscall6(218, 0, 0, 0, 0, 0, 0) <= 0)
        return false;

    uint64_t robust_head[3] = {0};
    if (linux_syscall6(
            273, (int64_t)(uintptr_t)robust_head, 24, 0, 0, 0, 0) != 0)
        return false;

    _Alignas(4) uint32_t futex_word = 0;
    if (linux_syscall6(
            202, (int64_t)(uintptr_t)&futex_word, 1, 1, 0, 0, 0) != 0 ||
        linux_syscall6(
            202, (int64_t)(uintptr_t)&futex_word, 0, 1, 0, 0, 0) != -11)
        return false;

    if (linux_syscall6(334, 0, 0, 0, 0, 0, 0) != -38)
        return false;

    int64_t event_fd = linux_syscall6(290, 0, 0x800, 0, 0, 0, 0);
    if (event_fd < 0)
        return false;
    uint64_t event_value = 0;
    if (linux_syscall6(
            0, event_fd, (int64_t)(uintptr_t)&event_value,
            sizeof(event_value), 0, 0, 0) != -11)
        return false;
    event_value = 2;
    if (linux_syscall6(
            1, event_fd, (int64_t)(uintptr_t)&event_value,
            sizeof(event_value), 0, 0, 0) != sizeof(event_value))
        return false;

    struct
    {
        int32_t fd;
        int16_t events;
        int16_t revents;
    } poll_fd = {.fd = (int32_t)event_fd, .events = 1};
    struct
    {
        int64_t seconds;
        int64_t nanoseconds;
    } zero_timeout = {0};
    if (linux_syscall6(
            271, (int64_t)(uintptr_t)&poll_fd, 1,
            (int64_t)(uintptr_t)&zero_timeout, 0, 0, 0) != 1 ||
        !(poll_fd.revents & 1))
        return false;

    int64_t semaphore_fd = linux_syscall6(290, 2, 0x801, 0, 0, 0, 0);
    if (semaphore_fd < 0 ||
        linux_syscall6(
            0, semaphore_fd, (int64_t)(uintptr_t)&event_value,
            sizeof(event_value), 0, 0, 0) != sizeof(event_value) ||
        event_value != 1 ||
        linux_syscall6(
            0, semaphore_fd, (int64_t)(uintptr_t)&event_value,
            sizeof(event_value), 0, 0, 0) != sizeof(event_value) ||
        event_value != 1 ||
        linux_syscall6(
            0, semaphore_fd, (int64_t)(uintptr_t)&event_value,
            sizeof(event_value), 0, 0, 0) != -11 ||
        linux_syscall6(3, semaphore_fd, 0, 0, 0, 0, 0) != 0)
        return false;

    int64_t epoll_fd = linux_syscall6(291, 0, 0, 0, 0, 0, 0);
    if (epoll_fd < 0)
        return false;
    struct __attribute__((packed))
    {
        uint32_t events;
        uint64_t data;
    } registration = {.events = 1, .data = 0x5A5A};
    if (linux_syscall6(
            233, epoll_fd, 1, event_fd,
            (int64_t)(uintptr_t)&registration, 0, 0) != 0)
        return false;

    struct __attribute__((packed))
    {
        uint32_t events;
        uint64_t data;
    } returned_event = {0};
    if (linux_syscall6(
            281, epoll_fd, (int64_t)(uintptr_t)&returned_event,
            1, 0, 0, 8) != 1 ||
        !(returned_event.events & 1) ||
        returned_event.data != registration.data)
        return false;

    if (linux_syscall6(
            232, epoll_fd, (int64_t)(uintptr_t)&returned_event,
            1, 0, 0, 0) != 1)
        return false;
    registration.events = 1 | (1U << 31) | (1U << 30);
    if (linux_syscall6(
            233, epoll_fd, 3, event_fd,
            (int64_t)(uintptr_t)&registration, 0, 0) != 0 ||
        linux_syscall6(
            232, epoll_fd, (int64_t)(uintptr_t)&returned_event,
            1, 0, 0, 0) != 1 ||
        linux_syscall6(
            232, epoll_fd, (int64_t)(uintptr_t)&returned_event,
            1, 0, 0, 0) != 0 ||
        linux_syscall6(
            233, epoll_fd, 3, event_fd,
            (int64_t)(uintptr_t)&registration, 0, 0) != 0 ||
        linux_syscall6(
            232, epoll_fd, (int64_t)(uintptr_t)&returned_event,
            1, 0, 0, 0) != 1)
        return false;

    if (linux_syscall6(
            0, event_fd, (int64_t)(uintptr_t)&event_value,
            sizeof(event_value), 0, 0, 0) != sizeof(event_value) ||
        event_value != 2 ||
        linux_syscall6(
            232, epoll_fd, (int64_t)(uintptr_t)&returned_event,
            1, 0, 0, 0) != 0)
        return false;

    if (linux_syscall6(
            233, epoll_fd, 2, event_fd, 0, 0, 0) != 0 ||
        linux_syscall6(3, event_fd, 0, 0, 0, 0, 0) != 0 ||
        linux_syscall6(3, epoll_fd, 0, 0, 0, 0, 0) != 0)
        return false;
    return linux_metadata_syscall_smoke_test() &&
           linux_unix_socket_smoke_test() &&
           linux_signal_delivery_smoke_test() &&
           linux_process_io_syscall_smoke_test();
}

typedef enum
{
    STATUS_ERROR,
    STATUS_WARNING,
    STATUS_INFO,
    STATUS_OK
} status_level_t;

static void trim_line(char *line)
{
    char *comment = strchr(line, '#');
    if (comment)
        *comment = '\0';
    size_t length = strlen(line);
    while (length &&
           (line[length - 1] == '\n' || line[length - 1] == '\r' ||
            line[length - 1] == ' ' || line[length - 1] == '\t'))
        line[--length] = '\0';

    size_t start = 0;
    while (line[start] == ' ' || line[start] == '\t')
        start++;
    if (start)
        memmove(line, line + start, strlen(line + start) + 1);
}

static bool config_value(
    const char *config_path,
    const char *key,
    char *value,
    size_t capacity)
{
    if (!config_path || !key || !value || capacity < 2)
        return false;
    FILE *config = fopen(config_path, "rb");
    if (!config)
        return false;

    char line[LINE_SIZE];
    bool found = false;
    size_t key_length = strlen(key);
    while (fgets(line, sizeof(line), config))
    {
        trim_line(line);
        if (!line[0] || line[0] == '[')
            continue;

        char *separator = strchr(line, '=');
        if (!separator)
            continue;
        *separator++ = '\0';
        trim_line(line);
        while (*separator == ' ' || *separator == '\t')
            separator++;
        char *end = separator + strlen(separator);
        while (end > separator &&
               (end[-1] == ' ' || end[-1] == '\t'))
            *--end = '\0';

        if (strlen(line) != key_length || strcmp(line, key) != 0)
            continue;
        size_t length = strlen(separator);
        if (!length || length >= capacity)
            break;
        memcpy(value, separator, length + 1);
        found = true;
        break;
    }

    if (ferror(config))
        found = false;
    (void)fclose(config);
    return found;
}

static bool status_enabled(status_level_t level)
{
    if (log_level == 0)
        return false;
    if (log_level == 4)
        return true;
    switch (level)
    {
        case STATUS_ERROR: return log_level == 1;
        case STATUS_WARNING: return log_level == 2;
        case STATUS_INFO: return log_level == 3;
        case STATUS_OK: return false;
        default: return false;
    }
}

static void status_message(
    status_level_t level,
    uint32_t color,
    const char *tag,
    const char *format,
    ...)
{
    if (!status_enabled(level))
        return;

    (void)os_console_set_color(color);
    printf("%s", tag);
    (void)os_console_set_color(COLOR_DEFAULT);
    va_list arguments;
    va_start(arguments, format);
    (void)vprintf(format, arguments);
    va_end(arguments);
    putchar('\n');
}

static void status_ok(const char *message)
{
    status_message(STATUS_OK, COLOR_GREEN, "[  OK  ] ", "%s", message);
}

static void status_failed(const char *message)
{
    status_message(STATUS_ERROR, COLOR_RED, "[FAILED] ", "%s", message);
}

static void status_info(const char *message)
{
    status_message(STATUS_INFO, COLOR_YELLOW, "[ INFO ] ", "%s", message);
}

static void status_warning(const char *message)
{
    status_message(STATUS_WARNING, COLOR_ORANGE, "[WARN ] ", "%s", message);
}

static void watchdog_heartbeat(void)
{
    if (!watchdog_seconds ||
        os_systemd_watchdog(watchdog_seconds) >= 0)
        return;
    if (!watchdog_feed_error_reported)
    {
        status_failed("could not feed the systemd watchdog");
        watchdog_feed_error_reported = true;
    }
}

static bool parse_unsigned(
    const char *text,
    uint32_t maximum,
    uint32_t *value)
{
    if (!text || !*text || !value)
        return false;
    uint32_t parsed = 0;
    for (const char *cursor = text; *cursor; cursor++)
    {
        if (*cursor < '0' || *cursor > '9')
            return false;
        uint32_t digit = (uint32_t)(*cursor - '0');
        if (digit > maximum)
            return false;
        if (parsed > (maximum - digit) / 10)
            return false;
        parsed = parsed * 10 + digit;
    }
    if (parsed > maximum)
        return false;
    *value = parsed;
    return true;
}

static bool load_settings(void)
{
    char value[LINE_SIZE];
    if (!config_value(
            systemd_config_path, "Log_Level", value, sizeof(value)) ||
        !parse_unsigned(value, 4, &log_level))
    {
        status_failed("Log_Level must be a value from 0 through 4");
        return false;
    }

    char watchdog_enabled[LINE_SIZE];
    if (!config_value(systemd_config_path, "RebootWatchdog",
                      watchdog_enabled, sizeof(watchdog_enabled)) ||
        (strcmp(watchdog_enabled, "y") != 0 &&
         strcmp(watchdog_enabled, "n") != 0))
    {
        status_failed("RebootWatchdog must be y or n");
        return false;
    }
    if (!config_value(systemd_config_path, "RebootWatchdogSec",
                      value, sizeof(value)) ||
        !parse_unsigned(value, 3600, &watchdog_seconds) ||
        (strcmp(watchdog_enabled, "y") == 0 && watchdog_seconds == 0))
    {
        status_failed("RebootWatchdogSec must be between 1 and 3600");
        return false;
    }
    if (strcmp(watchdog_enabled, "n") == 0)
        watchdog_seconds = 0;
    if (os_systemd_watchdog(watchdog_seconds) < 0)
    {
        status_failed("could not configure the systemd watchdog");
        return false;
    }
    if (watchdog_seconds)
        status_message(
            STATUS_INFO, COLOR_YELLOW, "[ INFO ] ",
            "software watchdog enabled (%u seconds)", watchdog_seconds);
    else
        status_info("software watchdog disabled");

    return true;
}

static bool read_setting(const char *path, char *value, size_t capacity)
{
    if (!value || capacity < 2)
        return false;
    FILE *file = fopen(path, "rb");
    if (!file)
        return false;

    size_t length = fread(value, 1, capacity - 1, file);
    bool failed = ferror(file) != 0;
    value[length] = '\0';
    while (length &&
           (value[length - 1] == '\n' || value[length - 1] == '\r'))
        value[--length] = '\0';
    (void)fclose(file);
    return !failed && length != 0;
}

static uint32_t directory_entry_count(const char *path)
{
    os_directory_entry_t entries[8];
    os_directory_request_t request = {
        .capacity = sizeof(entries) / sizeof(entries[0])
    };
    size_t length = strlen(path);
    if (!length || length >= sizeof(request.path))
        return UINT32_MAX;
    memcpy(request.path, path, length + 1);
    while (length > 1 && request.path[length - 1] == '/')
        request.path[--length] = '\0';

    uint32_t total = 0;
    for (;;)
    {
        watchdog_heartbeat();
        int64_t count = os_readdir(&request, entries);
        if (count < 0 || (uint64_t)count > request.capacity ||
            (uint64_t)count > UINT32_MAX - total)
            return UINT32_MAX;
        if (!count)
            return total;
        total += (uint32_t)count;
        request.offset += (uint64_t)count;
    }
}

static bool parse_module_version(
    const char *text,
    uint32_t components[8],
    size_t *component_count
)
{
    size_t count = 0;
    const char *cursor = text;
    while (*cursor)
    {
        if (count == 8 || *cursor < '0' || *cursor > '9')
            return false;
        uint32_t component = 0;
        do
        {
            uint32_t digit = (uint32_t)(*cursor - '0');
            if (component > (UINT32_MAX - digit) / 10)
                return false;
            component = component * 10 + digit;
            cursor++;
        } while (*cursor >= '0' && *cursor <= '9');
        components[count++] = component;
        if (!*cursor)
            break;
        if (*cursor != '.' || !cursor[1])
            return false;
        cursor++;
    }
    if (count < 2)
        return false;
    *component_count = count;
    return true;
}

static bool module_version_is_newer(
    const char *candidate,
    const char *current
)
{
    uint32_t candidate_components[8] = {0};
    uint32_t current_components[8] = {0};
    size_t candidate_count = 0;
    size_t current_count = 0;
    if (!parse_module_version(
            candidate, candidate_components, &candidate_count))
        return false;
    if (!parse_module_version(current, current_components, &current_count))
        return true;

    size_t count = candidate_count > current_count
        ? candidate_count
        : current_count;
    for (size_t i = 0; i < count; i++)
    {
        uint32_t candidate_part =
            i < candidate_count ? candidate_components[i] : 0;
        uint32_t current_part =
            i < current_count ? current_components[i] : 0;
        if (candidate_part != current_part)
            return candidate_part > current_part;
    }
    return false;
}

static bool select_module_directory(
    const char *root,
    char *selected_path,
    size_t selected_capacity,
    bool *version_found
)
{
    size_t root_length = strlen(root);
    if (!root_length || root_length >= LINE_SIZE ||
        root_length >= selected_capacity)
        return false;

    char root_path[LINE_SIZE];
    memcpy(root_path, root, root_length + 1);
    while (root_length > 1 && root_path[root_length - 1] == '/')
        root_path[--root_length] = '\0';

    os_directory_entry_t entries[8];
    os_directory_request_t request = {
        .capacity = sizeof(entries) / sizeof(entries[0])
    };
    memcpy(request.path, root_path, root_length + 1);
    char latest_version[LINE_SIZE] = {0};
    bool found = false;
    for (;;)
    {
        watchdog_heartbeat();
        int64_t count = os_readdir(&request, entries);
        if (count < 0 || (uint64_t)count > request.capacity)
            return false;
        if (!count)
            break;
        for (int64_t i = 0; i < count; i++)
        {
            uint32_t components[8] = {0};
            size_t component_count = 0;
            if (!entries[i].is_directory ||
                !parse_module_version(
                    entries[i].name, components, &component_count))
                continue;
            if (!found || module_version_is_newer(
                    entries[i].name, latest_version))
            {
                size_t version_length = strlen(entries[i].name);
                if (version_length >= sizeof(latest_version))
                    return false;
                memcpy(latest_version, entries[i].name, version_length + 1);
                found = true;
            }
        }
        request.offset += (uint64_t)count;
    }

    int path_length = found
        ? snprintf(
              selected_path, selected_capacity, "%s/%s",
              root_path, latest_version)
        : snprintf(selected_path, selected_capacity, "%s", root_path);
    if (path_length < 0 || (size_t)path_length >= selected_capacity)
        return false;
    *version_found = found;
    return true;
}

static bool verify_configured_paths(void)
{
    FILE *config = fopen(systemd_config_path, "rb");
    if (!config)
    {
        status_failed("could not read configured systemd file");
        return false;
    }

    char line[LINE_SIZE];
    uint32_t directories_checked = 0;
    uint32_t files_checked = 0;
    uint32_t failures = 0;
    while (fgets(line, sizeof(line), config))
    {
        watchdog_heartbeat();
        trim_line(line);
        if (line[0] == '#' || !line[0])
            continue;
        if (line[0] == '[')
            continue;

        char *separator = strchr(line, '=');
        if (separator)
        {
            *separator++ = '\0';
            trim_line(separator);
            if (separator[0] != '/')
                continue;
            memmove(line, separator, strlen(separator) + 1);
        }

        size_t length = strlen(line);
        if (line[0] != '/' || length >= sizeof(line) - 1)
        {
            status_failed("invalid path entry in main.cfg");
            failures++;
            continue;
        }

        if (line[length - 1] == '/')
        {
            uint32_t count = directory_entry_count(line);
            if (count == UINT32_MAX)
            {
                status_message(
                    STATUS_ERROR, COLOR_RED, "[FAILED] ",
                    "directory scan failed: %s", line);
                failures++;
            }
            else
            {
                status_message(
                    STATUS_OK, COLOR_GREEN, "[  OK  ] ",
                    "verified %s (%u entries)", line, count);
            }
            directories_checked++;
        }
        else
        {
            FILE *file = fopen(line, "rb");
            if (!file)
            {
                status_message(
                    STATUS_ERROR, COLOR_RED, "[FAILED] ",
                    "required file missing: %s", line);
                failures++;
            }
            else
            {
                if (fgetc(file) == EOF && ferror(file))
                {
                    status_message(
                        STATUS_ERROR, COLOR_RED, "[FAILED] ",
                        "could not read: %s", line);
                    failures++;
                }
                else
                {
                    status_message(
                        STATUS_OK, COLOR_GREEN, "[  OK  ] ",
                        "verified %s", line);
                }
                (void)fclose(file);
            }
            files_checked++;
        }
    }

    if (ferror(config))
        failures++;
    (void)fclose(config);

    status_message(
        STATUS_INFO, COLOR_YELLOW, "[ INFO ] ",
        "checked %u directories and %u files",
        directories_checked, files_checked);
    return failures == 0;
}

static void report_system_identity(void)
{
    static const struct
    {
        const char *label;
        const char *key;
    } settings[] = {
        { "OS", "OSName" },
        { "Host", "Host" },
        { "Desktop", "Desktop" }
    };

    char value_path[LINE_SIZE];
    char value[LINE_SIZE];
    for (size_t i = 0; i < sizeof(settings) / sizeof(settings[0]); i++)
    {
        watchdog_heartbeat();
        if (!config_value(
                systemd_config_path, settings[i].key,
                value_path, sizeof(value_path)))
        {
            status_message(
                STATUS_ERROR, COLOR_RED, "[FAILED] ",
                "%s identity setting unavailable: %s",
                settings[i].label, settings[i].key);
            continue;
        }
        if (strcmp(settings[i].key, "Desktop") == 0)
        {
            char window_manager[LINE_SIZE];
            if (!config_value(
                    value_path, "Name", value, sizeof(value)) ||
                !config_value(
                    value_path, "WM",
                    window_manager, sizeof(window_manager)))
            {
                status_message(
                    STATUS_ERROR, COLOR_RED, "[FAILED] ",
                    "Desktop identity config is missing Name or WM");
                continue;
            }
            status_message(
                STATUS_OK, COLOR_GREEN, "[  OK  ] ",
                "Desktop: %s", value);
            status_message(
                STATUS_OK, COLOR_GREEN, "[  OK  ] ",
                "Window manager: %s", window_manager);
            continue;
        }
        if (!read_setting(value_path, value, sizeof(value)))
        {
            status_message(
                STATUS_ERROR, COLOR_RED, "[FAILED] ",
                "%s identity setting unavailable: %s",
                settings[i].label, settings[i].key);
            continue;
        }
        status_message(
            STATUS_OK, COLOR_GREEN, "[  OK  ] ",
            "%s: %s", settings[i].label, value);
    }

    if (config_value(
            systemd_config_path, "Version",
            value_path, sizeof(value_path)) &&
        read_setting(value_path, value, sizeof(value)))
        status_message(
            STATUS_OK, COLOR_GREEN, "[  OK  ] ",
            "Systemd: %s", value);
    else
        status_failed("systemd version file unavailable");
}

static void report_kernel_modules(void)
{
    char modules_root[LINE_SIZE];
    if (!config_value(systemd_config_path, "Modules", modules_root,
                      sizeof(modules_root)))
    {
        status_failed("kernel module directory is not configured");
        return;
    }

    uint32_t entries = directory_entry_count(modules_root);
    if (entries == UINT32_MAX)
    {
        status_info("kernel module directory is absent; drivers are built in");
        return;
    }

    char modules_path[LINE_SIZE];
    bool version_found = false;
    if (!select_module_directory(
            modules_root,
            modules_path,
            sizeof(modules_path),
            &version_found))
    {
        status_failed("could not select kernel module directory");
        return;
    }
    if (version_found)
        status_message(
            STATUS_INFO, COLOR_YELLOW, "[ INFO ] ",
            "using newest kernel module directory %s", modules_path);

    os_directory_entry_t items[8];
    os_directory_request_t request = {
        .capacity = sizeof(items) / sizeof(items[0])
    };
    size_t length = strlen(modules_path);
    memcpy(request.path, modules_path, length + 1);
    uint32_t ko_count = 0;
    uint32_t loaded_count = 0;
    uint32_t failed_count = 0;
    bool scan_failed = false;
    for (;;)
    {
        watchdog_heartbeat();
        int64_t count = os_readdir(&request, items);
        if (count < 0 || (uint64_t)count > request.capacity)
        {
            scan_failed = true;
            break;
        }
        if (count == 0)
            break;
        for (int64_t i = 0; i < count; i++)
        {
            size_t name_length = strlen(items[i].name);
            if (name_length >= 3 &&
                !items[i].is_directory &&
                strcmp(items[i].name + name_length - 3, ".ko") == 0)
            {
                char module_path[LINE_SIZE];
                int path_length = snprintf(
                    module_path,
                    sizeof(module_path),
                    "%s/%s",
                    modules_path,
                    items[i].name);
                ko_count++;
                if (path_length < 0 ||
                    (size_t)path_length >= sizeof(module_path))
                {
                    status_message(
                        STATUS_ERROR, COLOR_RED, "[FAILED] ",
                        "module path is too long: %s", items[i].name);
                    failed_count++;
                    continue;
                }

                watchdog_heartbeat();
                int64_t result = os_module_load(module_path);
                watchdog_heartbeat();
                if (result == 0)
                {
                    status_message(
                        STATUS_OK, COLOR_GREEN, "[  OK  ] ",
                        "loaded kernel module %s", items[i].name);
                    loaded_count++;
                }
                else
                {
                    status_message(
                        STATUS_ERROR, COLOR_RED, "[FAILED] ",
                        "could not load %s (error %ld)",
                        items[i].name,
                        (long)result);
                    failed_count++;
                }
            }
        }
        request.offset += (uint64_t)count;
    }

    if (scan_failed)
    {
        status_failed("could not enumerate kernel module directory");
        return;
    }
    if (!ko_count)
        status_info("no .ko modules; remaining drivers are built in");
    else
        status_message(
            failed_count ? STATUS_WARNING : STATUS_INFO,
            failed_count ? COLOR_ORANGE : COLOR_YELLOW,
            failed_count ? "[WARN ] " : "[ INFO ] ",
            "loaded %u of %u kernel modules (%u failures)",
            loaded_count,
            ko_count,
            failed_count);
}

static void systemd_yield(void)
{
    watchdog_heartbeat();
    yield();
}

static bool first_time_setup_complete(void)
{
    FILE *domain = fopen("/etc/system/domain", "rb");
    if (!domain)
        return false;
    if (fclose(domain) != 0)
    {
        status_failed("could not close the setup completion marker");
        return false;
    }
    FILE *accounts = fopen("/etc/passwd", "rb");
    FILE *passwords = fopen("/etc/shadow", "rb");
    FILE *groups = fopen("/etc/group", "rb");
    if (!accounts || !passwords || !groups)
    {
        if (accounts)
            fclose(accounts);
        if (passwords)
            fclose(passwords);
        if (groups)
            fclose(groups);
        return false;
    }

    char line[LINE_SIZE];
    bool root_account = false;
    while (fgets(line, sizeof(line), accounts))
        if (strncmp(line, "root:", 5) == 0)
            root_account = true;
    bool account_error = ferror(accounts);
    if (fclose(accounts) != 0)
        account_error = true;

    bool root_password = false;
    while (fgets(line, sizeof(line), passwords))
        if (strncmp(line, "root:$pbkdf2-sha256$", 20) == 0)
            root_password = true;
    bool password_error = ferror(passwords);
    if (fclose(passwords) != 0)
        password_error = true;
    bool group_error = ferror(groups);
    if (fclose(groups) != 0)
        group_error = true;
    return root_account && root_password &&
        !account_error && !password_error && !group_error;
}

static void run_sessions(void)
{
    char terminal_path[LINE_SIZE];
    char desktop_path[LINE_SIZE];
    if (!config_value(
            systemd_config_path, "Terminal",
            terminal_path, sizeof(terminal_path)))
    {
        status_failed("Terminal path is not configured in main.cfg");
        for (;;)
            systemd_yield();
    }
    if (!config_value(
            systemd_config_path, "DesktopProgram",
            desktop_path, sizeof(desktop_path)))
    {
        status_failed("DesktopProgram path is not configured in main.cfg");
        for (;;)
            systemd_yield();
    }

    int64_t desktop_pid = -1;
    int64_t terminal_pid = -1;
    uint32_t desktop_retry = 0;
    uint32_t terminal_retry = 0;
    bool waiting_for_setup_reported = false;
    for (;;)
    {
        if (desktop_pid > 0 &&
            os_task_active((uint64_t)desktop_pid) <= 0)
        {
            status_warning("Desktop exited; restarting");
            desktop_pid = -1;
        }
        if (terminal_pid > 0 &&
            os_task_active((uint64_t)terminal_pid) <= 0)
        {
            status_warning("TTY1 terminal exited; restarting");
            terminal_pid = -1;
        }

        if (desktop_pid < 0 && !desktop_retry)
        {
            desktop_pid = os_spawn_elf(desktop_path);
            if (desktop_pid < 0)
            {
                status_failed("Desktop could not start; retrying");
                desktop_pid = -1;
                desktop_retry = 1000;
            }
        }

        if (desktop_pid > 0 && terminal_pid < 0 &&
            !terminal_retry && first_time_setup_complete())
        {
            if (!waiting_for_setup_reported)
            {
                status_ok("first-time setup completed");
                waiting_for_setup_reported = true;
            }
            terminal_pid = os_spawn_tty_command(
                terminal_path, "--login");
            if (terminal_pid < 0)
            {
                status_failed("TTY1 terminal could not start; retrying");
                terminal_pid = -1;
                terminal_retry = 1000;
            }
        }
        else if (desktop_pid > 0 && terminal_pid < 0 &&
                 !waiting_for_setup_reported)
        {
            status_info("waiting for graphical first-time setup");
            waiting_for_setup_reported = true;
        }

        if (desktop_retry)
            desktop_retry--;
        if (terminal_retry)
            terminal_retry--;
        systemd_yield();
    }
}

int main(int argc, char **argv)
{
    if (argc < 2 || !argv[1] || !argv[1][0])
    {
        status_failed("systemd config path argument is missing");
        for (;;)
            systemd_yield();
    }
    systemd_config_path = argv[1];
    if (linux_syscall0(39) > 0 &&
        linux_syscall_smoke_test(systemd_config_path))
        status_ok("Linux x86_64 syscall ABI verified");
    else
        status_failed("Linux x86_64 syscall ABI failed");
    if (os_systemd_log_control(1) < 0)
    {
        status_failed("could not enable the systemd log");
        for (;;)
            systemd_yield();
    }

    (void)os_console_clear();
    char configured_path[LINE_SIZE];
    FILE *config = fopen(systemd_config_path, "rb");
    if (!config ||
        !config_value(systemd_config_path, "Config", configured_path,
                      sizeof(configured_path)) ||
        strcmp(configured_path, systemd_config_path) != 0)
    {
        status_failed("systemd configuration is missing or unreadable");
        if (config)
            (void)fclose(config);
        for (;;)
            systemd_yield();
    }
    (void)fclose(config);
    if (!load_settings())
        for (;;)
            systemd_yield();

    status_ok("systemd configuration found");
    if (log_level != 0)
        status_info("VeRsitileOS systemd starting");

    report_system_identity();
    bool paths_ok = verify_configured_paths();
    report_kernel_modules();
    int64_t network_result = os_network_init();
    if (network_result == 0)
        status_ok("network stack initialized");
    else
        status_warning("network stack unavailable");
    if (paths_ok)
        status_ok("system paths verified");
    else
        status_failed("some configured paths failed verification");

    char log_directory[LINE_SIZE];
    if (config_value(systemd_config_path, "Write_Logs_At",
                     log_directory, sizeof(log_directory)))
        status_ok("systemd log configured");
    else
        status_info("systemd log directory is not configured in main.cfg");

    bool account_databases_ready = true;
    if (watchdog_seconds &&
        os_systemd_watchdog(60) < 0)
        account_databases_ready = false;
    if (account_databases_ready &&
        (!auth_recover_databases() || !auth_migrate_legacy_passwd()))
        account_databases_ready = false;
    if (watchdog_seconds &&
        os_systemd_watchdog(watchdog_seconds) < 0)
        account_databases_ready = false;
    if (!account_databases_ready)
    {
        status_failed("could not recover or migrate account databases");
        for (;;)
            systemd_yield();
    }

    status_ok("starting desktop and TTY1 sessions");
    run_sessions();
}
