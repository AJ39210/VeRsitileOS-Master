#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <sys/socket.h>

#include "gdt.h"
#include "keyboard.h"
#include "linux_syscall.h"
#include "network.h"
#include "serial.h"
#include "syscall.h"
#include "task.h"
#include "timer.h"
#include "vfs.h"

#define LINUX_MAX_IO (1024ULL * 1024ULL)
#define LINUX_MAX_POLL_FDS 16
#define LINUX_PATH_MAX 256
#define LINUX_PATH_COMBINED_MAX (LINUX_PATH_MAX * 2)
#define LINUX_AT_FDCWD (-100)
#define LINUX_AT_SYMLINK_NOFOLLOW 0x100
#define LINUX_AT_NO_AUTOMOUNT 0x800
#define LINUX_AT_EMPTY_PATH 0x1000
#define LINUX_AT_EACCESS 0x200
#define LINUX_AT_REMOVEDIR 0x200
#define LINUX_RENAME_NOREPLACE 1
#define LINUX_O_NONBLOCK 0x800
#define LINUX_O_DIRECTORY 0x10000
#define LINUX_MAP_PRIVATE 0x02ULL
#define LINUX_MAP_ANONYMOUS 0x20ULL
#define LINUX_O_CLOEXEC 0x80000
#define LINUX_O_APPEND 0x400
#define LINUX_FIONREAD 0x541B
#define LINUX_S_IFMT 0170000
#define LINUX_S_IFCHR 0020000
#define LINUX_S_IFDIR 0040000
#define LINUX_S_IFREG 0100000
#define LINUX_STATX_BASIC_STATS 0x7FF
#define LINUX_ARCH_SET_GS 0x1001
#define LINUX_ARCH_SET_FS 0x1002
#define LINUX_ARCH_GET_FS 0x1003
#define LINUX_ARCH_GET_GS 0x1004
#define LINUX_FUTEX_WAIT 0
#define LINUX_FUTEX_WAKE 1
#define LINUX_FUTEX_PRIVATE_FLAG 128
#define LINUX_EPOLL_CLOEXEC 0x80000
#define LINUX_EFD_SEMAPHORE 0x1
#define LINUX_EFD_NONBLOCK 0x800
#define LINUX_EFD_CLOEXEC 0x80000
#define LINUX_EPOLLIN 0x001
#define LINUX_EPOLLPRI 0x002
#define LINUX_EPOLLOUT 0x004
#define LINUX_EPOLLERR 0x008
#define LINUX_EPOLLHUP 0x010
#define LINUX_EPOLLRDHUP 0x2000
#define LINUX_EPOLLONESHOT (1U << 30)
#define LINUX_EPOLLET (1U << 31)
#define LINUX_MAX_EPOLL_EVENTS 16
#define LINUX_SIGNAL_SET_SIZE 8
#define LINUX_SA_NOCLDSTOP 0x00000001ULL
#define LINUX_SA_NOCLDWAIT 0x00000002ULL
#define LINUX_SA_SIGINFO 0x00000004ULL
#define LINUX_SA_RESTORER 0x04000000ULL
#define LINUX_SA_ONSTACK 0x08000000ULL
#define LINUX_SA_RESTART 0x10000000ULL
#define LINUX_SA_NODEFER 0x40000000ULL
#define LINUX_SA_RESETHAND 0x80000000ULL
#define LINUX_SIG_BLOCK 0
#define LINUX_SIG_UNBLOCK 1
#define LINUX_SIG_SETMASK 2
#define LINUX_SS_DISABLE 2
#define LINUX_RLIMIT_COUNT 16
#define LINUX_SELECT_FD_LIMIT 1024
#define LINUX_MAX_IOV 1024
#define LINUX_EXEC_VECTOR_LIMIT 32
#define LINUX_EXEC_STRING_LIMIT 256
#define LINUX_CLONE_VM 0x00000100ULL
#define LINUX_CLONE_FS 0x00000200ULL
#define LINUX_CLONE_FILES 0x00000400ULL
#define LINUX_CLONE_SIGHAND 0x00000800ULL
#define LINUX_CLONE_VFORK 0x00004000ULL
#define LINUX_CLONE_PARENT 0x00008000ULL
#define LINUX_CLONE_THREAD 0x00010000ULL
#define LINUX_CLONE_SYSVSEM 0x00040000ULL
#define LINUX_CLONE_SETTLS 0x00080000ULL
#define LINUX_CLONE_PARENT_SETTID 0x00100000ULL
#define LINUX_CLONE_CHILD_CLEARTID 0x00200000ULL
#define LINUX_CLONE_DETACHED 0x00400000ULL
#define LINUX_CLONE_UNTRACED 0x00800000ULL
#define LINUX_CLONE_CHILD_SETTID 0x01000000ULL
#define LINUX_CLONE_SHARE_FLAGS \
    (LINUX_CLONE_VM | LINUX_CLONE_FS | LINUX_CLONE_FILES | \
     LINUX_CLONE_SIGHAND | LINUX_CLONE_THREAD | LINUX_CLONE_SYSVSEM)
#define LINUX_CLONE_SUPPORTED_FLAGS \
    (LINUX_CLONE_VFORK | LINUX_CLONE_SETTLS | \
     LINUX_CLONE_PARENT_SETTID | LINUX_CLONE_CHILD_CLEARTID | \
     LINUX_CLONE_CHILD_SETTID)
#define LINUX_CLONE_SIGCHLD 17
#define LINUX_WAIT_NOHANG 1
#define LINUX_TIMER_ABSTIME 1
#define LINUX_GRND_NONBLOCK 1U
#define LINUX_GRND_RANDOM 2U
#define LINUX_GRND_INSECURE 4U
#define LINUX_IPC_RMID 0
#define LINUX_IPC_STAT 2
#define LINUX_SHM_DEST 01000
#define LINUX_SOCK_TYPE_MASK 0xF
#define LINUX_SOCK_NONBLOCK 0x800
#define LINUX_SOCK_CLOEXEC 0x80000
#define LINUX_MSG_DONTWAIT 0x40
#define LINUX_MSG_NOSIGNAL 0x4000
#define LINUX_MSG_CMSG_CLOEXEC 0x40000000
#define LINUX_SOL_SOCKET 1
#define LINUX_SO_REUSEADDR 2
#define LINUX_SO_TYPE 3
#define LINUX_SO_ERROR 4
#define LINUX_SO_SNDBUF 7
#define LINUX_SO_RCVBUF 8
#define LINUX_SO_KEEPALIVE 9
#define LINUX_SO_ACCEPTCONN 30
#define LINUX_SO_DOMAIN 39

typedef struct
{
    int32_t key;
    uint32_t user_id;
    uint32_t group_id;
    uint32_t creator_user_id;
    uint32_t creator_group_id;
    uint32_t mode;
    uint16_t sequence;
    uint16_t padding;
    uint64_t unused[2];
} linux_ipc_perm_t;

typedef struct
{
    linux_ipc_perm_t permission;
    uint64_t size;
    int64_t attach_time;
    int64_t detach_time;
    int64_t change_time;
    int32_t creator_pid;
    int32_t last_pid;
    uint64_t attachments;
    uint64_t unused[2];
} linux_shmid_ds_t;

_Static_assert(sizeof(linux_ipc_perm_t) == 48, "unexpected ipc_perm size");
_Static_assert(sizeof(linux_shmid_ds_t) == 112, "unexpected shmid_ds size");

static bool linux_syscall_entry_reported;

typedef struct
{
    uint64_t base;
    uint64_t length;
} linux_iovec_t;

typedef struct
{
    uint64_t name;
    uint32_t name_length;
    uint32_t name_padding;
    uint64_t iov;
    uint64_t iov_length;
    uint64_t control;
    uint64_t control_length;
    int32_t flags;
    uint32_t padding;
} linux_msghdr_t;

_Static_assert(sizeof(linux_msghdr_t) == 56, "unexpected msghdr size");

typedef struct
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
} linux_clone_args_t;

_Static_assert(sizeof(linux_clone_args_t) == 88, "unexpected clone_args size");

typedef struct
{
    int32_t fd;
    int16_t events;
    int16_t revents;
} linux_pollfd_t;

typedef struct __attribute__((packed))
{
    uint32_t events;
    uint64_t data;
} linux_epoll_event_t;

typedef struct
{
    uint64_t device;
    uint64_t inode;
    uint64_t link_count;
    uint32_t mode;
    uint32_t user_id;
    uint32_t group_id;
    int32_t padding;
    uint64_t special_device;
    int64_t size;
    int64_t block_size;
    int64_t blocks;
    int64_t access_seconds;
    int64_t access_nanoseconds;
    int64_t modification_seconds;
    int64_t modification_nanoseconds;
    int64_t change_seconds;
    int64_t change_nanoseconds;
    int64_t reserved[3];
} linux_stat_t;

typedef struct
{
    int64_t seconds;
    uint32_t nanoseconds;
    int32_t reserved;
} linux_statx_timestamp_t;

typedef struct
{
    uint32_t mask;
    uint32_t block_size;
    uint64_t attributes;
    uint32_t link_count;
    uint32_t user_id;
    uint32_t group_id;
    uint16_t mode;
    uint16_t spare0;
    uint64_t inode;
    uint64_t size;
    uint64_t blocks;
    uint64_t attributes_mask;
    linux_statx_timestamp_t access_time;
    linux_statx_timestamp_t birth_time;
    linux_statx_timestamp_t change_time;
    linux_statx_timestamp_t modification_time;
    uint32_t device_major;
    uint32_t device_minor;
    uint32_t special_device_major;
    uint32_t special_device_minor;
    uint64_t mount_id;
    uint32_t direct_io_memory_alignment;
    uint32_t direct_io_offset_alignment;
    uint64_t spare[12];
} linux_statx_t;

_Static_assert(sizeof(linux_stat_t) == 144, "unexpected x86_64 stat size");
_Static_assert(sizeof(linux_statx_t) == 256, "unexpected statx size");

typedef struct
{
    int64_t seconds;
    int64_t nanoseconds;
} linux_timespec_t;

typedef struct
{
    char sysname[65];
    char nodename[65];
    char release[65];
    char version[65];
    char machine[65];
    char domainname[65];
} linux_utsname_t;

static uint64_t read_msr(uint32_t msr)
{
    uint32_t low;
    uint32_t high;
    __asm__ volatile (
        "rdmsr"
        : "=a"(low), "=d"(high)
        : "c"(msr)
    );
    return ((uint64_t)high << 32) | low;
}

static void write_msr(uint32_t msr, uint64_t value)
{
    __asm__ volatile (
        "wrmsr"
        :
        : "c"(msr),
          "a"((uint32_t)value),
          "d"((uint32_t)(value >> 32))
        : "memory"
    );
}

void linux_syscall_init(void)
{
    const uint32_t efer_msr = 0xC0000080;
    const uint32_t star_msr = 0xC0000081;
    const uint32_t lstar_msr = 0xC0000082;
    const uint32_t fmask_msr = 0xC0000084;
    const uint64_t efer_sce = 1;
    const uint64_t syscall_rflags_mask =
        (1ULL << 8) | (1ULL << 9) | (1ULL << 10) | (1ULL << 18);
    const uint16_t user_sysret_base =
        (GDT_USER_CODE | 3) - 16;
    uint64_t star =
        ((uint64_t)user_sysret_base << 48) |
        ((uint64_t)GDT_KERNEL_CODE << 32);

    write_msr(efer_msr, read_msr(efer_msr) | efer_sce);
    write_msr(star_msr, star);
    write_msr(
        lstar_msr,
        (uint64_t)(uintptr_t)linux_syscall_stub);
    write_msr(fmask_msr, syscall_rflags_mask);
}

static int64_t linux_read(
    int64_t descriptor,
    uint64_t buffer,
    uint64_t size
)
{
    if (size > LINUX_MAX_IO)
        return -SYSCALL_EINVAL;
    if (size && !task_user_range_valid(buffer, size, true))
        return -SYSCALL_EFAULT;

    if (descriptor == 0 && !task_standard_is_redirected(0))
    {
        if (task_standard_is_closed(0))
            return -SYSCALL_EBADF;
        uint64_t received = 0;
        while (received < size && keyboard_has_input())
        {
            char character = keyboard_getchar();
            if (!task_copy_to_user(
                    buffer + received,
                    &character,
                    sizeof(character)))
                return received
                    ? (int64_t)received
                    : -SYSCALL_EFAULT;
            received++;
        }
        return received ? (int64_t)received : -SYSCALL_EAGAIN;
    }

    if (descriptor < 0)
        return -SYSCALL_EBADF;
    if (descriptor > 0 && descriptor < 3 &&
        !task_standard_is_redirected((int)descriptor))
        return -SYSCALL_EBADF;
    if (descriptor < 3 && task_standard_is_closed((int)descriptor))
        return -SYSCALL_EBADF;
    return task_read_file(descriptor, buffer, size);
}

static int64_t linux_write(
    int64_t descriptor,
    uint64_t buffer,
    uint64_t size
)
{
    if (size > LINUX_MAX_IO)
        return -SYSCALL_EINVAL;
    if (size && !task_user_range_valid(buffer, size, false))
        return -SYSCALL_EFAULT;
    if (descriptor < 0)
        return -SYSCALL_EBADF;
    if (descriptor == 0 && !task_standard_is_redirected(0))
        return -SYSCALL_EBADF;
    if (descriptor < 3 && task_standard_is_closed((int)descriptor))
        return -SYSCALL_EBADF;

    uint8_t chunk[128];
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
        if ((descriptor == 1 || descriptor == 2) &&
            !task_standard_is_redirected((int)descriptor))
        {
            if (task_standard_is_closed((int)descriptor))
                return written ? (int64_t)written : -SYSCALL_EBADF;
            result = task_write_parent_output(chunk, amount);
            if (result == -SYSCALL_EBADF)
            {
                serial_console_write((const char *)chunk, amount);
                result = (int64_t)amount;
            }
        }
        else
            result = task_write_file(descriptor, chunk, amount);

        if (result < 0)
            return written ? (int64_t)written : result;
        written += (uint64_t)result;
        if ((uint64_t)result < amount)
            break;
    }
    return (int64_t)written;
}

static int64_t linux_readv(
    int64_t descriptor,
    uint64_t user_iovecs,
    uint64_t count
)
{
    if (count > LINUX_MAX_IOV)
        return -SYSCALL_EINVAL;
    linux_iovec_t iovecs[LINUX_MAX_IOV];
    if (count && !task_copy_from_user(
            iovecs,
            user_iovecs,
            count * sizeof(iovecs[0])))
        return -SYSCALL_EFAULT;

    uint64_t total_size = 0;
    for (uint64_t i = 0; i < count; i++)
    {
        if (iovecs[i].length > LINUX_MAX_IO - total_size)
            return -SYSCALL_EINVAL;
        if (iovecs[i].length &&
            !task_user_range_valid(
                iovecs[i].base,
                iovecs[i].length,
                true))
            return -SYSCALL_EFAULT;
        total_size += iovecs[i].length;
    }

    uint64_t total = 0;
    for (uint64_t i = 0; i < count; i++)
    {
        if (!iovecs[i].length)
            continue;
        int64_t result = linux_read(
            descriptor,
            iovecs[i].base,
            iovecs[i].length);
        if (result < 0)
            return total ? (int64_t)total : result;
        total += (uint64_t)result;
        if ((uint64_t)result < iovecs[i].length)
            break;
    }
    return (int64_t)total;
}

static int64_t linux_writev(
    int64_t descriptor,
    uint64_t user_iovecs,
    uint64_t count
)
{
    if (count > LINUX_MAX_IOV)
        return -SYSCALL_EINVAL;
    linux_iovec_t iovecs[LINUX_MAX_IOV];
    if (count && !task_copy_from_user(
            iovecs,
            user_iovecs,
            count * sizeof(iovecs[0])))
        return -SYSCALL_EFAULT;

    uint64_t total_size = 0;
    for (uint64_t i = 0; i < count; i++)
    {
        if (iovecs[i].length > LINUX_MAX_IO - total_size)
            return -SYSCALL_EINVAL;
        if (iovecs[i].length &&
            !task_user_range_valid(
                iovecs[i].base,
                iovecs[i].length,
                false))
            return -SYSCALL_EFAULT;
        total_size += iovecs[i].length;
    }

    uint64_t total = 0;
    for (uint64_t i = 0; i < count; i++)
    {
        if (!iovecs[i].length)
            continue;
        int64_t result = linux_write(
            descriptor,
            iovecs[i].base,
            iovecs[i].length);
        if (result < 0)
            return total ? (int64_t)total : result;
        total += (uint64_t)result;
        if ((uint64_t)result < iovecs[i].length)
            break;
    }
    return (int64_t)total;
}

static int64_t linux_pread64(
    int64_t descriptor,
    uint64_t user_buffer,
    uint64_t size,
    uint64_t offset
)
{
    if (size > LINUX_MAX_IO)
        return -SYSCALL_EINVAL;
    return task_pread_file(descriptor, user_buffer, size, offset);
}

static int64_t linux_pwrite64(
    int64_t descriptor,
    uint64_t user_buffer,
    uint64_t size,
    uint64_t offset
)
{
    if (size > LINUX_MAX_IO ||
        offset > INT64_MAX ||
        size > (uint64_t)INT64_MAX - offset)
        return -SYSCALL_EINVAL;
    if (size && !task_user_range_valid(user_buffer, size, false))
        return -SYSCALL_EFAULT;

    uint8_t chunk[128];
    uint64_t written = 0;
    while (written < size)
    {
        uint64_t amount = size - written;
        if (amount > sizeof(chunk))
            amount = sizeof(chunk);
        if (!task_copy_from_user(
                chunk,
                user_buffer + written,
                amount))
            return written ? (int64_t)written : -SYSCALL_EFAULT;
        int64_t result = task_pwrite_file(
            descriptor,
            chunk,
            amount,
            offset + written);
        if (result < 0)
            return written ? (int64_t)written : result;
        written += (uint64_t)result;
        if ((uint64_t)result < amount)
            break;
    }
    return (int64_t)written;
}

static int64_t linux_copy_user_path(
    uint64_t user_path,
    char path[LINUX_PATH_MAX]
)
{
    for (uint64_t i = 0; i < LINUX_PATH_MAX; i++)
    {
        if (!task_copy_from_user(
                &path[i],
                user_path + i,
                sizeof(path[i])))
            return -SYSCALL_EFAULT;
        if (!path[i])
            return 0;
    }
    return -SYSCALL_ENAMETOOLONG;
}

static int64_t linux_resolve_path_at(
    int64_t directory_descriptor,
    const char *path,
    char output[LINUX_PATH_MAX]
);

static int64_t linux_copy_user_string(
    uint64_t address,
    char *destination,
    uint64_t capacity
)
{
    if (!address || !destination || !capacity)
        return -SYSCALL_EFAULT;
    for (uint64_t i = 0; i < capacity; i++)
    {
        if (address > UINT64_MAX - i ||
            !task_copy_from_user(
                &destination[i],
                address + i,
                sizeof(destination[i])))
            return -SYSCALL_EFAULT;
        if (!destination[i])
            return 0;
    }
    return -SYSCALL_E2BIG;
}

static int64_t linux_copy_exec_vector(
    uint64_t user_vector,
    char storage[LINUX_EXEC_VECTOR_LIMIT][LINUX_EXEC_STRING_LIMIT],
    const char *output[LINUX_EXEC_VECTOR_LIMIT],
    uint64_t *count
)
{
    *count = 0;
    if (!user_vector)
        return 0;
    for (uint64_t i = 0; i <= LINUX_EXEC_VECTOR_LIMIT; i++)
    {
        if (user_vector > UINT64_MAX - i * sizeof(uint64_t))
            return -SYSCALL_EFAULT;
        uint64_t user_string = 0;
        if (!task_copy_from_user(
                &user_string,
                user_vector + i * sizeof(uint64_t),
                sizeof(user_string)))
            return -SYSCALL_EFAULT;
        if (!user_string)
        {
            *count = i;
            return 0;
        }
        if (i == LINUX_EXEC_VECTOR_LIMIT)
            return -SYSCALL_E2BIG;
        int64_t result = linux_copy_user_string(
            user_string,
            storage[i],
            LINUX_EXEC_STRING_LIMIT);
        if (result < 0)
            return result;
        output[i] = storage[i];
    }
    return -SYSCALL_E2BIG;
}

static int64_t linux_execve(uint64_t user_path, uint64_t user_argv, uint64_t user_envp)
{
    char path[LINUX_PATH_MAX];
    char normalized_path[LINUX_PATH_MAX];
    int64_t result = linux_copy_user_path(user_path, path);
    if (result < 0)
        return result;
    result = linux_resolve_path_at(
        LINUX_AT_FDCWD,
        path,
        normalized_path);
    if (result < 0)
        return result;

    char argument_storage[LINUX_EXEC_VECTOR_LIMIT][LINUX_EXEC_STRING_LIMIT];
    char environment_storage[LINUX_EXEC_VECTOR_LIMIT][LINUX_EXEC_STRING_LIMIT];
    const char *arguments[LINUX_EXEC_VECTOR_LIMIT] = {0};
    const char *environment[LINUX_EXEC_VECTOR_LIMIT] = {0};
    uint64_t argument_count;
    uint64_t environment_count;
    result = linux_copy_exec_vector(
        user_argv,
        argument_storage,
        arguments,
        &argument_count);
    if (result < 0)
        return result;
    result = linux_copy_exec_vector(
        user_envp,
        environment_storage,
        environment,
        &environment_count);
    if (result < 0)
        return result;
    return task_linux_execve(
        normalized_path,
        arguments,
        argument_count,
        environment,
        environment_count);
}

static int64_t linux_clone(
    uint64_t flags,
    uint64_t child_stack,
    uint64_t parent_tid,
    uint64_t child_tid,
    uint64_t tls,
    irq_frame_t *frame
)
{
    uint64_t exit_signal = flags & 0xFF;
    uint64_t clone_flags = flags & ~0xFFULL;
    if (exit_signal != 0 && exit_signal != LINUX_CLONE_SIGCHLD)
        return -SYSCALL_EINVAL;
    if (clone_flags & LINUX_CLONE_SHARE_FLAGS)
        return -SYSCALL_ENOSYS;
    if (clone_flags & (LINUX_CLONE_PARENT |
                       LINUX_CLONE_DETACHED |
                       LINUX_CLONE_UNTRACED))
        return -SYSCALL_ENOSYS;
    if (clone_flags & ~LINUX_CLONE_SUPPORTED_FLAGS)
        return -SYSCALL_ENOSYS;

    return task_linux_clone(
        frame,
        child_stack,
        parent_tid,
        child_tid,
        tls,
        (clone_flags & LINUX_CLONE_SETTLS) != 0,
        (clone_flags & LINUX_CLONE_PARENT_SETTID) != 0,
        (clone_flags & LINUX_CLONE_CHILD_SETTID) != 0,
        (clone_flags & LINUX_CLONE_CHILD_CLEARTID) != 0,
        (clone_flags & LINUX_CLONE_VFORK) != 0);
}

static int64_t linux_clone3(uint64_t user_arguments, uint64_t size, irq_frame_t *frame)
{
    if (size < 64 || size > sizeof(linux_clone_args_t))
        return -SYSCALL_EINVAL;
    linux_clone_args_t arguments = {0};
    if (!task_copy_from_user(
            &arguments,
            user_arguments,
            size))
        return -SYSCALL_EFAULT;
    if (arguments.pidfd || arguments.set_tid ||
        arguments.set_tid_size || arguments.cgroup ||
        (arguments.flags & 0xFF))
        return -SYSCALL_ENOSYS;
    if (arguments.exit_signal > 0xFF)
        return -SYSCALL_EINVAL;

    uint64_t child_stack = arguments.stack;
    if (arguments.stack_size)
    {
        if (arguments.stack > UINT64_MAX - arguments.stack_size)
            return -SYSCALL_EINVAL;
        child_stack += arguments.stack_size;
    }
    return linux_clone(
        arguments.flags | arguments.exit_signal,
        child_stack,
        arguments.parent_tid,
        arguments.child_tid,
        arguments.tls,
        frame);
}

static int64_t linux_pipe2(uint64_t user_descriptors, uint64_t flags)
{
    const uint64_t allowed_flags = LINUX_O_NONBLOCK | LINUX_O_CLOEXEC;
    if (flags & ~allowed_flags)
        return -SYSCALL_EINVAL;
    int descriptors[2];
    int64_t result = task_pipe2(
        descriptors,
        (flags & LINUX_O_NONBLOCK) != 0,
        (flags & LINUX_O_CLOEXEC) != 0);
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

static int64_t linux_sleep(
    int64_t clock_id,
    uint64_t flags,
    uint64_t user_request,
    irq_frame_t *frame,
    bool clock_sleep
)
{
    if (clock_sleep &&
        (clock_id != 1 || (flags & ~LINUX_TIMER_ABSTIME)))
        return clock_id != 1
            ? -SYSCALL_ENOTSUP
            : -SYSCALL_EINVAL;
    linux_timespec_t request;
    if (!task_copy_from_user(
            &request,
            user_request,
            sizeof(request)))
        return -SYSCALL_EFAULT;
    if (request.seconds < 0 || request.nanoseconds < 0 ||
        request.nanoseconds >= 1000000000)
        return -SYSCALL_EINVAL;
    if ((uint64_t)request.seconds > UINT64_MAX / 1000)
        return -SYSCALL_EINVAL;
    uint64_t target = (uint64_t)request.seconds * 1000;
    uint64_t fractional_milliseconds =
        ((uint64_t)request.nanoseconds + 999999) / 1000000;
    if (fractional_milliseconds > UINT64_MAX - target)
        return -SYSCALL_EINVAL;
    target += fractional_milliseconds;
    uint64_t now = timer_get_milliseconds();
    if (clock_sleep && (flags & LINUX_TIMER_ABSTIME))
        return task_linux_sleep_until(target, frame);
    if (target > UINT64_MAX - now)
        return -SYSCALL_EINVAL;
    return task_linux_sleep_until(now + target, frame);
}

static bool linux_rdrand_supported(void)
{
    uint32_t eax = 1;
    uint32_t ebx;
    uint32_t ecx;
    uint32_t edx;
    __asm__ volatile (
        "cpuid"
        : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
    );
    return (ecx & (1U << 30)) != 0;
}

static int64_t linux_getrandom(
    uint64_t user_buffer,
    uint64_t size,
    uint64_t flags
)
{
    const uint64_t supported_flags =
        LINUX_GRND_NONBLOCK | LINUX_GRND_RANDOM | LINUX_GRND_INSECURE;
    if (flags & ~supported_flags)
        return -SYSCALL_EINVAL;
    if (size > LINUX_MAX_IO)
        return -SYSCALL_EINVAL;
    if (size && !task_user_range_valid(user_buffer, size, true))
        return -SYSCALL_EFAULT;
    if (!size)
        return 0;
    if (!linux_rdrand_supported())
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

static int64_t linux_normalize_path(
    const char *input,
    char output[LINUX_PATH_MAX]
)
{
    if (!input || input[0] != '/')
        return -SYSCALL_EINVAL;

    uint64_t input_length = 0;
    while (input_length < LINUX_PATH_COMBINED_MAX &&
           input[input_length])
        input_length++;
    if (input_length == LINUX_PATH_COMBINED_MAX)
        return -SYSCALL_ENAMETOOLONG;
    bool trailing_slash =
        input_length > 1 && input[input_length - 1] == '/';

    uint64_t output_length = 1;
    output[0] = '/';
    for (uint64_t cursor = 1; cursor < input_length;)
    {
        while (cursor < input_length && input[cursor] == '/')
            cursor++;
        uint64_t component_start = cursor;
        while (cursor < input_length && input[cursor] != '/')
            cursor++;
        uint64_t component_length = cursor - component_start;
        if (!component_length)
            continue;
        if (component_length == 1 && input[component_start] == '.')
            continue;
        if (component_length == 2 &&
            input[component_start] == '.' &&
            input[component_start + 1] == '.')
        {
            while (output_length > 1 &&
                   output[output_length - 1] != '/')
                output_length--;
            if (output_length > 1)
                output_length--;
            continue;
        }

        uint64_t separator = output_length > 1 ? 1 : 0;
        uint64_t available = LINUX_PATH_MAX - 1 - output_length;
        if (separator > available ||
            component_length > available - separator)
            return -SYSCALL_ENAMETOOLONG;
        if (separator)
            output[output_length++] = '/';
        for (uint64_t i = 0; i < component_length; i++)
            output[output_length++] = input[component_start + i];
    }
    if (trailing_slash && output_length > 1)
    {
        if (output_length + 1 >= LINUX_PATH_MAX)
            return -SYSCALL_ENAMETOOLONG;
        output[output_length++] = '/';
    }
    output[output_length] = '\0';
    return 0;
}

static bool linux_has_trailing_slash(const char *path)
{
    uint64_t length = 0;
    while (path[length])
        length++;
    return length > 1 && path[length - 1] == '/';
}

static void linux_trim_trailing_slash(char *path)
{
    uint64_t length = 0;
    while (path[length])
        length++;
    while (length > 1 && path[length - 1] == '/')
        path[--length] = '\0';
}

static int64_t linux_resolve_path_at(
    int64_t directory_descriptor,
    const char *path,
    char output[LINUX_PATH_MAX]
)
{
    if (!path || !path[0])
        return -SYSCALL_ENOENT;

    char combined[LINUX_PATH_COMBINED_MAX];
    uint64_t length = 0;
    if (path[0] == '/')
    {
        while (path[length] && length < sizeof(combined) - 1)
        {
            combined[length] = path[length];
            length++;
        }
        if (path[length])
            return -SYSCALL_ENAMETOOLONG;
    }
    else
    {
        char base[LINUX_PATH_MAX];
        if (directory_descriptor == LINUX_AT_FDCWD)
        {
            base[0] = '/';
            base[1] = '\0';
        }
        else
        {
            int64_t result = task_get_file_path(
                directory_descriptor,
                base,
                sizeof(base),
                true);
            if (result < 0)
                return result;
        }
        uint64_t base_length = 0;
        while (base[base_length])
            base_length++;
        uint64_t path_length = 0;
        while (path[path_length])
            path_length++;
        bool add_separator =
            base_length && base[base_length - 1] != '/';
        if (base_length + path_length + (add_separator ? 1 : 0) >=
            sizeof(combined))
            return -SYSCALL_ENAMETOOLONG;
        for (uint64_t i = 0; i < base_length; i++)
            combined[length++] = base[i];
        if (add_separator)
            combined[length++] = '/';
        for (uint64_t i = 0; i < path_length; i++)
            combined[length++] = path[i];
    }
    combined[length] = '\0';
    char normalized[LINUX_PATH_MAX];
    int64_t result = linux_normalize_path(combined, normalized);
    if (result < 0)
        return result;
    return task_resolve_path(normalized, output);
}

static int64_t linux_chroot(uint64_t user_path)
{
    char path[LINUX_PATH_MAX];
    int64_t result = linux_copy_user_path(user_path, path);
    return result < 0 ? result : task_change_root(path);
}

static int64_t linux_open_path(const char *path, uint64_t flags)
{
    uint64_t allowed_flags =
        3 | 0x40 | 0x200 | LINUX_O_APPEND | LINUX_O_NONBLOCK |
        LINUX_O_DIRECTORY | LINUX_O_CLOEXEC;
    if (flags & ~allowed_flags)
        return -SYSCALL_EINVAL;
    char normalized[LINUX_PATH_MAX];
    uint64_t i = 0;
    while (path[i] && i < sizeof(normalized) - 1)
    {
        normalized[i] = path[i];
        i++;
    }
    if (path[i])
        return -SYSCALL_ENAMETOOLONG;
    normalized[i] = '\0';
    bool require_directory = linux_has_trailing_slash(normalized);
    linux_trim_trailing_slash(normalized);
    if (require_directory && !vfs_is_directory(normalized))
        return -SYSCALL_ENOTDIR;
    return task_open_file(normalized, (int)flags);
}

static int64_t linux_openat(
    int64_t directory_descriptor,
    uint64_t user_path,
    uint64_t flags
)
{
    char input[LINUX_PATH_MAX];
    char path[LINUX_PATH_MAX];
    int64_t result = linux_copy_user_path(user_path, input);
    if (result < 0)
        return result;
    result = linux_resolve_path_at(directory_descriptor, input, path);
    if (result < 0)
        return result;
    return linux_open_path(path, flags);
}

static uint64_t linux_path_inode(const char *path)
{
    uint64_t inode = 1469598103934665603ULL;
    while (*path)
    {
        inode ^= (uint8_t)*path++;
        inode *= 1099511628211ULL;
    }
    return inode ? inode : 1;
}

static void linux_fill_stat(
    linux_stat_t *status,
    const task_file_metadata_t *metadata,
    uint64_t inode_hint
)
{
    uint32_t type = metadata->is_directory
        ? LINUX_S_IFDIR
        : metadata->is_character_device
            ? LINUX_S_IFCHR
            : LINUX_S_IFREG;
    uint32_t permissions = metadata->is_directory
        ? 0755
        : metadata->is_special || metadata->is_character_device
            ? 0600
            : 0644;
    status->device = metadata->is_character_device ? 2 : 1;
    status->inode = metadata->inode
        ? metadata->inode
        : metadata->path[0]
            ? linux_path_inode(metadata->path)
            : (inode_hint ? inode_hint : 1);
    status->link_count = metadata->is_directory ? 2 : 1;
    status->mode = type | permissions;
    status->size = metadata->size > INT64_MAX
        ? INT64_MAX
        : (int64_t)metadata->size;
    status->block_size = 4096;
    status->blocks = metadata->size > UINT64_MAX - 511
        ? INT64_MAX
        : (int64_t)((metadata->size + 511) / 512);
}

static int64_t linux_stat_path(const char *path, linux_stat_t *status)
{
    char normalized[LINUX_PATH_MAX];
    uint64_t path_length = 0;
    while (path[path_length] && path_length < sizeof(normalized) - 1)
    {
        normalized[path_length] = path[path_length];
        path_length++;
    }
    if (path[path_length])
        return -SYSCALL_ENAMETOOLONG;
    normalized[path_length] = '\0';
    bool require_directory = linux_has_trailing_slash(normalized);
    linux_trim_trailing_slash(normalized);
    if (require_directory && !vfs_is_directory(normalized))
        return -SYSCALL_ENOTDIR;

    task_file_metadata_t metadata = {0};
    if (vfs_is_directory(normalized))
    {
        metadata.is_directory = true;
        uint64_t i = 0;
        while (normalized[i] && i < sizeof(metadata.path) - 1)
        {
            metadata.path[i] = normalized[i];
            i++;
        }
    }
    else
    {
        vfs_file_t file;
        int64_t result = vfs_open(normalized, &file);
        if (result < 0)
            return result;
        metadata.is_character_device = file.backend == VFS_BACKEND_DEVFS;
        metadata.size = metadata.is_character_device ? 0 : file.size;
        if (file.backend == VFS_BACKEND_RAMFS)
            metadata.inode = (uint64_t)file.ram_file_index + 1;
        for (uint64_t i = 0; i < sizeof(metadata.path); i++)
        {
            metadata.path[i] = file.path[i];
            if (!file.path[i])
                break;
        }
        vfs_close_file(&file);
    }
    linux_fill_stat(status, &metadata, 0);
    return 0;
}

static int64_t linux_stat_descriptor(
    int64_t descriptor,
    linux_stat_t *status
)
{
    if (descriptor >= 0 && descriptor < 3 &&
        task_standard_is_closed((int)descriptor))
        return -SYSCALL_EBADF;
    if (descriptor >= 0 && descriptor < 3 &&
        !task_standard_is_redirected((int)descriptor))
    {
        task_file_metadata_t metadata = {
            .is_special = true,
            .is_character_device = true
        };
        linux_fill_stat(status, &metadata, (uint64_t)descriptor + 1);
        return 0;
    }
    task_file_metadata_t metadata;
    int64_t result = task_get_file_metadata(descriptor, &metadata);
    if (result < 0)
        return result;
    linux_fill_stat(status, &metadata, (uint64_t)descriptor + 1);
    return 0;
}

static void linux_statx_from_stat(
    linux_statx_t *extended,
    const linux_stat_t *status
)
{
    extended->mask = LINUX_STATX_BASIC_STATS;
    extended->block_size = (uint32_t)status->block_size;
    extended->link_count = (uint32_t)status->link_count;
    extended->user_id = status->user_id;
    extended->group_id = status->group_id;
    extended->mode = (uint16_t)status->mode;
    extended->inode = status->inode;
    extended->size = (uint64_t)status->size;
    extended->blocks = (uint64_t)status->blocks;
    extended->access_time.seconds = status->access_seconds;
    extended->access_time.nanoseconds =
        (uint32_t)status->access_nanoseconds;
    extended->change_time.seconds = status->change_seconds;
    extended->change_time.nanoseconds =
        (uint32_t)status->change_nanoseconds;
    extended->modification_time.seconds =
        status->modification_seconds;
    extended->modification_time.nanoseconds =
        (uint32_t)status->modification_nanoseconds;
}

static int64_t linux_stat_at(
    int64_t directory_descriptor,
    uint64_t user_path,
    uint64_t user_buffer,
    uint32_t flags,
    uint32_t allowed_flags,
    bool extended,
    uint32_t mask
)
{
    if (flags & ~allowed_flags)
        return -SYSCALL_EINVAL;

    char input[LINUX_PATH_MAX];
    int64_t result = linux_copy_user_path(user_path, input);
    if (result < 0)
        return result;

    linux_stat_t status = {0};
    if (!input[0])
    {
        if (!(flags & LINUX_AT_EMPTY_PATH))
            return -SYSCALL_ENOENT;
        if (directory_descriptor == LINUX_AT_FDCWD)
            result = linux_stat_path("/", &status);
        else
            result = linux_stat_descriptor(directory_descriptor, &status);
    }
    else
    {
        char path[LINUX_PATH_MAX];
        result = linux_resolve_path_at(directory_descriptor, input, path);
        if (result >= 0)
            result = linux_stat_path(path, &status);
    }
    if (result < 0)
        return result;

    if (!extended)
        return task_copy_to_user(user_buffer, &status, sizeof(status))
            ? 0
            : -SYSCALL_EFAULT;

    linux_statx_t statx = {0};
    linux_statx_from_stat(&statx, &status);
    statx.mask &= mask;
    return task_copy_to_user(user_buffer, &statx, sizeof(statx))
        ? 0
        : -SYSCALL_EFAULT;
}

static int64_t linux_access_at(
    int64_t directory_descriptor,
    uint64_t user_path,
    uint64_t mode,
    uint64_t flags
)
{
    const uint64_t allowed_flags =
        LINUX_AT_EACCESS | LINUX_AT_SYMLINK_NOFOLLOW |
        LINUX_AT_EMPTY_PATH;
    if ((mode & ~7ULL) || (flags & ~allowed_flags))
        return -SYSCALL_EINVAL;

    char input[LINUX_PATH_MAX];
    int64_t result = linux_copy_user_path(user_path, input);
    if (result < 0)
        return result;
    if (!input[0])
    {
        if (!(flags & LINUX_AT_EMPTY_PATH))
            return -SYSCALL_ENOENT;
        if (directory_descriptor == LINUX_AT_FDCWD)
            return 0;
        task_file_metadata_t metadata;
        return task_get_file_metadata(
            directory_descriptor,
            &metadata);
    }

    char path[LINUX_PATH_MAX];
    result = linux_resolve_path_at(directory_descriptor, input, path);
    if (result < 0)
        return result;
    linux_stat_t status = {0};
    return linux_stat_path(path, &status);
}

static int64_t linux_getcwd(uint64_t user_buffer, uint64_t size)
{
    static const char cwd[] = "/";
    if (size < sizeof(cwd))
        return -SYSCALL_ERANGE;
    return task_copy_to_user(user_buffer, cwd, sizeof(cwd))
        ? (int64_t)sizeof(cwd)
        : -SYSCALL_EFAULT;
}

static int64_t linux_readlink_at(
    int64_t directory_descriptor,
    uint64_t user_path
)
{
    char input[LINUX_PATH_MAX];
    int64_t result = linux_copy_user_path(user_path, input);
    if (result < 0)
        return result;
    if (!input[0])
        return -SYSCALL_ENOENT;

    char path[LINUX_PATH_MAX];
    result = linux_resolve_path_at(directory_descriptor, input, path);
    if (result < 0)
        return result;
    if (vfs_is_directory(path))
        return -SYSCALL_EINVAL;

    vfs_file_t file;
    result = vfs_open(path, &file);
    if (result < 0)
        return result;
    vfs_close_file(&file);
    return -SYSCALL_EINVAL;
}

static int64_t linux_mkdirat(
    int64_t directory_descriptor,
    uint64_t user_path
)
{
    char input[LINUX_PATH_MAX];
    char path[LINUX_PATH_MAX];
    int64_t result = linux_copy_user_path(user_path, input);
    if (result < 0)
        return result;
    result = linux_resolve_path_at(directory_descriptor, input, path);
    if (result < 0)
        return result;
    linux_trim_trailing_slash(path);
    return vfs_mkdir(path);
}

static int64_t linux_unlinkat(
    int64_t directory_descriptor,
    uint64_t user_path,
    uint64_t flags
)
{
    if (flags & ~LINUX_AT_REMOVEDIR)
        return -SYSCALL_EINVAL;
    char input[LINUX_PATH_MAX];
    char path[LINUX_PATH_MAX];
    int64_t result = linux_copy_user_path(user_path, input);
    if (result < 0)
        return result;
    result = linux_resolve_path_at(directory_descriptor, input, path);
    if (result < 0)
        return result;
    bool require_directory = linux_has_trailing_slash(path);
    linux_trim_trailing_slash(path);
    if (require_directory && !vfs_is_directory(path))
        return -SYSCALL_ENOTDIR;
    return flags & LINUX_AT_REMOVEDIR
        ? vfs_rmdir(path)
        : vfs_unlink(path);
}

static int64_t linux_renameat2(
    int64_t old_directory_descriptor,
    uint64_t user_old_path,
    int64_t new_directory_descriptor,
    uint64_t user_new_path,
    uint64_t flags
)
{
    if (flags & ~LINUX_RENAME_NOREPLACE)
        return -SYSCALL_EINVAL;
    char old_input[LINUX_PATH_MAX];
    char new_input[LINUX_PATH_MAX];
    char old_path[LINUX_PATH_MAX];
    char new_path[LINUX_PATH_MAX];
    int64_t result = linux_copy_user_path(user_old_path, old_input);
    if (result < 0)
        return result;
    result = linux_copy_user_path(user_new_path, new_input);
    if (result < 0)
        return result;
    result = linux_resolve_path_at(
        old_directory_descriptor,
        old_input,
        old_path);
    if (result < 0)
        return result;
    result = linux_resolve_path_at(
        new_directory_descriptor,
        new_input,
        new_path);
    if (result < 0)
        return result;
    bool old_requires_directory = linux_has_trailing_slash(old_path);
    bool new_requires_directory = linux_has_trailing_slash(new_path);
    linux_trim_trailing_slash(old_path);
    linux_trim_trailing_slash(new_path);
    if ((old_requires_directory && !vfs_is_directory(old_path)) ||
        (new_requires_directory && !vfs_is_directory(new_path)))
        return -SYSCALL_ENOTDIR;
    return vfs_rename(
        old_path,
        new_path,
        (flags & LINUX_RENAME_NOREPLACE) != 0);
}

static int64_t linux_fcntl(
    int64_t descriptor,
    int command,
    uint64_t argument
)
{
    if (descriptor >= 0 && descriptor < 3)
    {
        if (task_standard_is_closed((int)descriptor))
            return -SYSCALL_EBADF;
        if (task_standard_is_redirected((int)descriptor))
            return task_fcntl(descriptor, command, argument);
        switch (command)
        {
            case 1:
                return 0;
            case 2:
                return argument & ~1ULL
                    ? -SYSCALL_EINVAL
                    : 0;
            case 3:
                return descriptor == 0 ? 0 : 1;
            case 4:
                return 0;
            case 0:
            case 1030:
                return -SYSCALL_ENOTSUP;
            default:
                return -SYSCALL_EINVAL;
        }
    }
    return task_fcntl(descriptor, command, argument);
}

static int64_t linux_ioctl(
    int64_t descriptor,
    uint64_t request,
    uint64_t user_argument
)
{
    if (request != LINUX_FIONREAD)
        return -SYSCALL_ENOTTY;
    if (descriptor < 0)
        return -SYSCALL_EBADF;
    uint64_t available = 0;
    int64_t result;
    if (descriptor < 3)
    {
        if (task_standard_is_closed((int)descriptor))
            return -SYSCALL_EBADF;
        result = task_standard_is_redirected((int)descriptor)
            ? task_get_available_bytes(descriptor, &available)
            : 0;
    }
    else
        result = task_get_available_bytes(descriptor, &available);
    if (result < 0)
        return result;
    int32_t bytes = available > INT32_MAX
        ? INT32_MAX
        : (int32_t)available;
    return task_copy_to_user(user_argument, &bytes, sizeof(bytes))
        ? 0
        : -SYSCALL_EFAULT;
}

static int64_t linux_poll_fds(
    uint64_t user_fds,
    uint64_t count
)
{
    if (count > LINUX_MAX_POLL_FDS)
        return -SYSCALL_EINVAL;
    if (count && !task_user_range_valid(
            user_fds,
            count * sizeof(linux_pollfd_t),
            true))
        return -SYSCALL_EFAULT;

    linux_pollfd_t fds[LINUX_MAX_POLL_FDS];
    if (count && !task_copy_from_user(
            fds,
            user_fds,
            count * sizeof(linux_pollfd_t)))
        return -SYSCALL_EFAULT;

    int64_t ready = 0;
    for (uint64_t i = 0; i < count; i++)
    {
        int64_t status = task_socket_readiness(
            fds[i].fd,
            fds[i].events,
            &fds[i].revents);
        if (status == -SYSCALL_EBADF)
            fds[i].revents = 0x20;
        else if (status < 0)
            return status;
        if (fds[i].revents)
            ready++;
    }
    if (count && !task_copy_to_user(
            user_fds,
            fds,
            count * sizeof(linux_pollfd_t)))
        return -SYSCALL_EFAULT;
    return ready;
}

static void linux_wait_for_interrupt(void)
{
    __asm__ volatile ("sti; hlt; cli" ::: "memory");
}

static int64_t linux_poll(
    uint64_t user_fds,
    uint64_t count,
    int64_t timeout
)
{
    if (timeout < -1)
        return -SYSCALL_EINVAL;
    uint64_t started = timer_get_milliseconds();
    for (;;)
    {
        int64_t ready = linux_poll_fds(user_fds, count);
        if (ready != 0 || timeout == 0)
            return ready;
        if (timeout > 0 &&
            timer_get_milliseconds() - started >= (uint64_t)timeout)
            return 0;
        network_poll();
        linux_wait_for_interrupt();
        if (task_linux_signal_pending())
            return -SYSCALL_EINTR;
    }
}

static int64_t linux_ppoll(
    uint64_t user_fds,
    uint64_t count,
    uint64_t user_timeout,
    uint64_t user_signal_mask,
    uint64_t signal_set_size
)
{
    uint64_t timeout_milliseconds = 0;
    bool infinite_timeout = user_timeout == 0;
    if (user_timeout)
    {
        linux_timespec_t timeout;
        if (!task_copy_from_user(
                &timeout,
                user_timeout,
                sizeof(timeout)))
            return -SYSCALL_EFAULT;
        if (timeout.seconds < 0 ||
            timeout.nanoseconds < 0 ||
            timeout.nanoseconds >= 1000000000)
            return -SYSCALL_EINVAL;
        if ((uint64_t)timeout.seconds > UINT64_MAX / 1000)
            return -SYSCALL_EINVAL;
        uint64_t whole_milliseconds =
            (uint64_t)timeout.seconds * 1000;
        uint64_t partial_milliseconds =
            ((uint64_t)timeout.nanoseconds + 999999) / 1000000;
        if (whole_milliseconds >
            UINT64_MAX - partial_milliseconds)
            return -SYSCALL_EINVAL;
        timeout_milliseconds =
            whole_milliseconds + partial_milliseconds;
    }

    if (user_signal_mask)
    {
        if (signal_set_size != LINUX_SIGNAL_SET_SIZE)
            return -SYSCALL_EINVAL;
        return -SYSCALL_ENOSYS;
    }

    uint64_t started = timer_get_milliseconds();
    for (;;)
    {
        int64_t ready = linux_poll_fds(user_fds, count);
        if (ready != 0 || (!infinite_timeout && !timeout_milliseconds))
            return ready;
        if (!infinite_timeout &&
            timer_get_milliseconds() - started >= timeout_milliseconds)
            return 0;
        network_poll();
        linux_wait_for_interrupt();
        if (task_linux_signal_pending())
            return -SYSCALL_EINTR;
    }
}

typedef struct
{
    uint64_t seconds;
    uint64_t microseconds;
} linux_timeval_t;

typedef struct
{
    uint8_t bytes[LINUX_SELECT_FD_LIMIT / 8];
} linux_fd_set_t;

_Static_assert(sizeof(linux_timeval_t) == 16, "unexpected timeval size");

static bool linux_fd_is_set(const linux_fd_set_t *set, uint32_t descriptor)
{
    return (set->bytes[descriptor / 8] &
            (uint8_t)(1U << (descriptor % 8))) != 0;
}

static void linux_fd_set(linux_fd_set_t *set, uint32_t descriptor)
{
    set->bytes[descriptor / 8] |=
        (uint8_t)(1U << (descriptor % 8));
}

static int64_t linux_select_probe(
    int descriptor_count,
    const linux_fd_set_t *input_read,
    const linux_fd_set_t *input_write,
    const linux_fd_set_t *input_exception,
    linux_fd_set_t *output_read,
    linux_fd_set_t *output_write,
    linux_fd_set_t *output_exception,
    int64_t *ready_count
)
{
    for (uint32_t i = 0; i < sizeof(output_read->bytes); i++)
    {
        output_read->bytes[i] = 0;
        output_write->bytes[i] = 0;
        output_exception->bytes[i] = 0;
    }

    *ready_count = 0;
    for (uint32_t descriptor = 0;
         descriptor < LINUX_SELECT_FD_LIMIT;
         descriptor++)
    {
        bool want_read = descriptor < (uint32_t)descriptor_count &&
            input_read && linux_fd_is_set(input_read, descriptor);
        bool want_write = descriptor < (uint32_t)descriptor_count &&
            input_write && linux_fd_is_set(input_write, descriptor);
        bool want_exception = descriptor < (uint32_t)descriptor_count &&
            input_exception &&
            linux_fd_is_set(input_exception, descriptor);
        if (!want_read && !want_write && !want_exception)
            continue;

        short events = (want_read ? 0x001 : 0) |
                       (want_write ? 0x004 : 0) |
                       (want_exception ? 0x002 : 0);
        short revents = 0;
        int64_t result = task_socket_readiness(
            descriptor,
            events,
            &revents);
        if (result < 0)
            return result == -SYSCALL_EBADF
                ? -SYSCALL_EBADF
                : result;
        if (want_read && (revents & 0x001))
        {
            linux_fd_set(output_read, descriptor);
            (*ready_count)++;
        }
        if (want_write && (revents & 0x004))
        {
            linux_fd_set(output_write, descriptor);
            (*ready_count)++;
        }
        if (want_exception && (revents & 0x002))
        {
            linux_fd_set(output_exception, descriptor);
            (*ready_count)++;
        }
    }

    return 0;
}

static int64_t linux_select(
    int64_t descriptor_count,
    uint64_t user_read_set,
    uint64_t user_write_set,
    uint64_t user_exception_set,
    uint64_t user_timeout,
    bool timeout_is_timespec,
    bool update_timeout
)
{
    if (descriptor_count < 0 ||
        descriptor_count > LINUX_SELECT_FD_LIMIT)
        return -SYSCALL_EINVAL;
    uint64_t set_bytes =
        ((uint64_t)descriptor_count + 7) / 8;
    if ((user_read_set &&
         !task_user_range_valid(user_read_set, set_bytes, true)) ||
        (user_write_set &&
         !task_user_range_valid(user_write_set, set_bytes, true)) ||
        (user_exception_set &&
         !task_user_range_valid(user_exception_set, set_bytes, true)))
        return -SYSCALL_EFAULT;
    linux_fd_set_t input_read = {0};
    linux_fd_set_t input_write = {0};
    linux_fd_set_t input_exception = {0};
    linux_fd_set_t output_read = {0};
    linux_fd_set_t output_write = {0};
    linux_fd_set_t output_exception = {0};
    if ((user_read_set &&
         !task_copy_from_user(
             &input_read,
             user_read_set,
             set_bytes)) ||
        (user_write_set &&
         !task_copy_from_user(
             &input_write,
             user_write_set,
             set_bytes)) ||
        (user_exception_set &&
         !task_copy_from_user(
             &input_exception,
             user_exception_set,
             set_bytes)))
        return -SYSCALL_EFAULT;

    uint64_t timeout_milliseconds = 0;
    bool infinite_timeout = user_timeout == 0;
    linux_timeval_t original_timeval = {0};
    if (user_timeout && !timeout_is_timespec)
    {
        if (!task_copy_from_user(
                &original_timeval,
                user_timeout,
                sizeof(original_timeval)))
            return -SYSCALL_EFAULT;
        if ((int64_t)original_timeval.seconds < 0 ||
            (int64_t)original_timeval.microseconds < 0 ||
            original_timeval.microseconds >= 1000000)
            return -SYSCALL_EINVAL;
        if (original_timeval.seconds > UINT64_MAX / 1000)
            return -SYSCALL_EINVAL;
        uint64_t whole_milliseconds =
            original_timeval.seconds * 1000;
        uint64_t partial_milliseconds =
            (original_timeval.microseconds + 999) / 1000;
        if (whole_milliseconds >
            UINT64_MAX - partial_milliseconds)
            return -SYSCALL_EINVAL;
        timeout_milliseconds = whole_milliseconds + partial_milliseconds;
        infinite_timeout = false;
    }
    else if (user_timeout)
    {
        linux_timespec_t timeout;
        if (!task_copy_from_user(&timeout, user_timeout, sizeof(timeout)))
            return -SYSCALL_EFAULT;
        if (timeout.seconds < 0 || timeout.nanoseconds < 0 ||
            timeout.nanoseconds >= 1000000000 ||
            (uint64_t)timeout.seconds > UINT64_MAX / 1000)
            return -SYSCALL_EINVAL;
        uint64_t whole = (uint64_t)timeout.seconds * 1000;
        uint64_t partial =
            ((uint64_t)timeout.nanoseconds + 999999) / 1000000;
        if (whole > UINT64_MAX - partial)
            return -SYSCALL_EINVAL;
        timeout_milliseconds = whole + partial;
        infinite_timeout = false;
    }
    if (update_timeout && user_timeout &&
        !task_user_range_valid(
            user_timeout,
            sizeof(original_timeval),
            true))
        return -SYSCALL_EFAULT;

    uint64_t started = timer_get_milliseconds();
    int64_t ready_count = 0;
    int64_t result;
    for (;;)
    {
        result = linux_select_probe(
            (int)descriptor_count,
            user_read_set ? &input_read : NULL,
            user_write_set ? &input_write : NULL,
            user_exception_set ? &input_exception : NULL,
            &output_read,
            &output_write,
            &output_exception,
            &ready_count);
        if (result < 0 || ready_count ||
            (!infinite_timeout && !timeout_milliseconds))
            break;
        uint64_t elapsed = timer_get_milliseconds() - started;
        if (!infinite_timeout && elapsed >= timeout_milliseconds)
            break;
        network_poll();
        linux_wait_for_interrupt();
        if (task_linux_signal_pending())
        {
            result = -SYSCALL_EINTR;
            break;
        }
    }
    if (result < 0)
        return result;

    if ((user_read_set &&
         !task_copy_to_user(user_read_set, &output_read, set_bytes)) ||
        (user_write_set &&
         !task_copy_to_user(user_write_set, &output_write, set_bytes)) ||
        (user_exception_set &&
         !task_copy_to_user(
             user_exception_set,
             &output_exception,
             set_bytes)))
        return -SYSCALL_EFAULT;

    if (update_timeout && user_timeout)
    {
        uint64_t elapsed = timer_get_milliseconds() - started;
        uint64_t remaining =
            elapsed >= timeout_milliseconds
                ? 0
                : timeout_milliseconds - elapsed;
        linux_timeval_t updated = {
            .seconds = remaining / 1000,
            .microseconds = (remaining % 1000) * 1000
        };
        if (!task_copy_to_user(
                user_timeout,
                &updated,
                sizeof(updated)))
            return -SYSCALL_EFAULT;
    }
    return ready_count;
}

static int64_t linux_pselect6(
    int64_t descriptor_count,
    uint64_t user_read_set,
    uint64_t user_write_set,
    uint64_t user_exception_set,
    uint64_t user_timeout,
    uint64_t user_signal_data
)
{
    uint64_t new_mask = 0;
    uint64_t old_mask = 0;
    bool change_mask = false;
    if (user_signal_data)
    {
        struct
        {
            uint64_t mask;
            uint64_t size;
        } signal_data;
        if (!task_copy_from_user(
                &signal_data,
                user_signal_data,
                sizeof(signal_data)))
            return -SYSCALL_EFAULT;
        if (signal_data.size != LINUX_SIGNAL_SET_SIZE)
            return -SYSCALL_EINVAL;
        if (signal_data.mask &&
            !task_copy_from_user(
                &new_mask,
                signal_data.mask,
                sizeof(new_mask)))
            return -SYSCALL_EFAULT;
        if (signal_data.mask)
        {
            int64_t result = task_linux_rt_sigprocmask(
                LINUX_SIG_SETMASK,
                &new_mask,
                &old_mask);
            if (result < 0)
                return result;
            change_mask = true;
        }
    }
    int64_t result = linux_select(
        descriptor_count,
        user_read_set,
        user_write_set,
        user_exception_set,
        user_timeout,
        true,
        false);
    if (change_mask)
    {
        int64_t restore_result = task_linux_rt_sigprocmask(
            LINUX_SIG_SETMASK,
            &old_mask,
            NULL);
        if (restore_result < 0)
            return restore_result;
    }
    return result;
}

static int64_t linux_epoll_ctl(
    int64_t epoll_descriptor,
    int operation,
    int64_t descriptor,
    uint64_t user_event
)
{
    uint32_t events = 0;
    uint64_t data = 0;
    if (operation != 2)
    {
        linux_epoll_event_t event;
        if (!task_copy_from_user(
                &event,
                user_event,
                sizeof(event)))
            return -SYSCALL_EFAULT;
        const uint32_t supported_events =
            LINUX_EPOLLIN | LINUX_EPOLLPRI | LINUX_EPOLLOUT |
            LINUX_EPOLLERR | LINUX_EPOLLHUP | LINUX_EPOLLRDHUP |
            LINUX_EPOLLONESHOT | LINUX_EPOLLET;
        if (event.events & ~supported_events)
            return -SYSCALL_EINVAL;
        events = event.events;
        data = event.data;
    }
    return task_epoll_ctl(
        epoll_descriptor,
        operation,
        descriptor,
        events,
        data);
}

static int64_t linux_epoll_wait(
    int64_t epoll_descriptor,
    uint64_t user_events,
    int64_t max_events,
    int64_t timeout
)
{
    if (max_events <= 0 || timeout < -1)
        return -SYSCALL_EINVAL;

    task_epoll_event_t events[LINUX_MAX_EPOLL_EVENTS];
    uint32_t capacity = max_events > LINUX_MAX_EPOLL_EVENTS
        ? LINUX_MAX_EPOLL_EVENTS
        : (uint32_t)max_events;
    uint64_t started = timer_get_milliseconds();
    int64_t ready;
    for (;;)
    {
        ready = task_epoll_wait(
            epoll_descriptor,
            events,
            capacity);
        if (ready < 0 || ready || timeout == 0)
            break;
        if (timeout > 0 &&
            timer_get_milliseconds() - started >= (uint64_t)timeout)
            return 0;
        network_poll();
        linux_wait_for_interrupt();
        if (task_linux_signal_pending())
        {
            ready = -SYSCALL_EINTR;
            break;
        }
    }
    if (ready < 0)
        return ready;
    if (!ready)
        return 0;

    linux_epoll_event_t user_buffer[LINUX_MAX_EPOLL_EVENTS];
    for (int64_t i = 0; i < ready; i++)
    {
        user_buffer[i].events = events[i].events;
        user_buffer[i].data = events[i].data;
    }
    return task_copy_to_user(
        user_events,
        user_buffer,
        (uint64_t)ready * sizeof(user_buffer[0]))
        ? ready
        : -SYSCALL_EFAULT;
}

static int64_t linux_epoll_pwait(
    int64_t epoll_descriptor,
    uint64_t user_events,
    int64_t max_events,
    int64_t timeout,
    uint64_t user_signal_mask,
    uint64_t signal_set_size
)
{
    if (user_signal_mask)
    {
        if (signal_set_size != LINUX_SIGNAL_SET_SIZE)
            return -SYSCALL_EINVAL;
        return -SYSCALL_ENOSYS;
    }
    return linux_epoll_wait(
        epoll_descriptor,
        user_events,
        max_events,
        timeout);
}

static int64_t linux_eventfd2(uint32_t initial_value, uint32_t flags)
{
    const uint32_t supported_flags =
        LINUX_EFD_SEMAPHORE | LINUX_EFD_NONBLOCK | LINUX_EFD_CLOEXEC;
    if (flags & ~supported_flags)
        return -SYSCALL_EINVAL;
    return task_eventfd_create(
        initial_value,
        (flags & LINUX_EFD_SEMAPHORE) != 0,
        (flags & LINUX_EFD_NONBLOCK) != 0,
        (flags & LINUX_EFD_CLOEXEC) != 0);
}

static int64_t linux_socket_address_path(
    uint64_t user_address,
    uint32_t address_length,
    char path[108]
);

static int64_t linux_socketpair(
    int domain,
    int type,
    int protocol,
    uint64_t user_descriptors
)
{
    const uint32_t type_flags =
        LINUX_SOCK_NONBLOCK | LINUX_SOCK_CLOEXEC;
    if ((type & LINUX_SOCK_TYPE_MASK) != SOCK_STREAM ||
        ((uint32_t)type & ~(LINUX_SOCK_TYPE_MASK | type_flags)))
        return -SYSCALL_EPROTONOSUPPORT;

    int descriptors[2];
    int64_t result = task_socketpair(
        domain,
        type & LINUX_SOCK_TYPE_MASK,
        protocol,
        ((uint32_t)type & LINUX_SOCK_NONBLOCK) != 0,
        ((uint32_t)type & LINUX_SOCK_CLOEXEC) != 0,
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

static int64_t linux_socket_create(int domain, int type, int protocol)
{
    const uint32_t flags = LINUX_SOCK_NONBLOCK | LINUX_SOCK_CLOEXEC;
    uint32_t raw_type = (uint32_t)type;
    if (raw_type & ~(LINUX_SOCK_TYPE_MASK | flags))
        return -SYSCALL_EINVAL;
    return task_socket_create(
        domain,
        (int)(raw_type & LINUX_SOCK_TYPE_MASK),
        protocol,
        (raw_type & LINUX_SOCK_NONBLOCK) != 0,
        (raw_type & LINUX_SOCK_CLOEXEC) != 0);
}

static int64_t linux_socket_bind(
    int64_t descriptor,
    uint64_t user_address,
    uint64_t address_length
)
{
    if (address_length > UINT32_MAX)
        return -SYSCALL_EINVAL;
    char path[108];
    int64_t result = linux_socket_address_path(
        user_address,
        (uint32_t)address_length,
        path);
    return result < 0
        ? result
        : task_socket_bind_unix(descriptor, path);
}

static int64_t linux_socket_connect(
    int64_t descriptor,
    uint64_t user_address,
    uint64_t address_length
)
{
    if (address_length > UINT32_MAX)
        return -SYSCALL_EINVAL;
    char path[108];
    int64_t result = linux_socket_address_path(
        user_address,
        (uint32_t)address_length,
        path);
    return result < 0
        ? result
        : task_socket_connect_unix(descriptor, path);
}

static int64_t linux_socket_listen(int64_t descriptor, int64_t backlog)
{
    if (backlog < 0)
        return -SYSCALL_EINVAL;
    return task_socket_listen(descriptor, (uint32_t)backlog);
}

static int64_t linux_socket_shutdown(int64_t descriptor, int how)
{
    return task_socket_shutdown(descriptor, how);
}

static int64_t linux_socket_address_path(
    uint64_t user_address,
    uint32_t address_length,
    char path[108]
)
{
    if (!user_address)
        return -SYSCALL_EFAULT;
    if (address_length < sizeof(uint16_t) + 1 ||
        address_length > sizeof(uint16_t) + 108)
        return -SYSCALL_EINVAL;
    uint16_t family;
    if (!task_copy_from_user(
            &family,
            user_address,
            sizeof(family)))
        return -SYSCALL_EFAULT;
    if (family != AF_UNIX)
        return -SYSCALL_EAFNOSUPPORT;

    uint64_t path_length = address_length - sizeof(family);
    if (!task_copy_from_user(
            path,
            user_address + sizeof(family),
            path_length))
        return -SYSCALL_EFAULT;
    if (!path[0])
        return -SYSCALL_EAFNOSUPPORT;

    uint64_t length = 0;
    while (length < path_length && path[length])
        length++;
    if (length >= 108)
        return -SYSCALL_ENAMETOOLONG;
    path[length] = '\0';
    if (path[0] != '/')
        return -SYSCALL_EINVAL;
    return 0;
}

static int64_t linux_validate_stream_socket(int64_t descriptor)
{
    int domain;
    int type;
    bool listening;
    int64_t result = task_socket_get_info(
        descriptor,
        &domain,
        &type,
        &listening);
    if (result < 0)
        return result;
    (void)listening;
    if (domain != AF_UNIX)
        return -SYSCALL_EAFNOSUPPORT;
    return type == SOCK_STREAM
        ? 0
        : -SYSCALL_EPROTONOSUPPORT;
}

static int64_t linux_copy_socket_name(
    int64_t descriptor,
    bool peer,
    uint64_t user_address,
    uint64_t user_length
)
{
    if (!user_address || !user_length)
        return -SYSCALL_EFAULT;
    uint32_t capacity;
    if (!task_copy_from_user(
            &capacity,
            user_length,
            sizeof(capacity)))
        return -SYSCALL_EFAULT;

    char path[108];
    int64_t result = task_socket_get_path(descriptor, peer, path);
    if (result < 0)
        return result;
    uint16_t family = AF_UNIX;
    uint8_t address[sizeof(family) + sizeof(path)] = {0};
    for (uint64_t i = 0; i < sizeof(family); i++)
        address[i] = ((const uint8_t *)&family)[i];
    uint64_t path_length = 0;
    while (path_length < sizeof(path) && path[path_length])
        path_length++;
    uint32_t required = (uint32_t)(sizeof(family) +
        (path_length ? path_length + 1 : 0));
    if (path_length)
        for (uint64_t i = 0; i <= path_length; i++)
            address[sizeof(family) + i] = (uint8_t)path[i];
    uint32_t amount = capacity < required ? capacity : required;
    if (amount &&
        !task_copy_to_user(user_address, address, amount))
        return -SYSCALL_EFAULT;
    return task_copy_to_user(user_length, &required, sizeof(required))
        ? 0
        : -SYSCALL_EFAULT;
}

static int64_t linux_accept_socket(
    int64_t descriptor,
    uint64_t user_address,
    uint64_t user_length,
    uint32_t flags
)
{
    const uint32_t supported_flags =
        LINUX_SOCK_NONBLOCK | LINUX_SOCK_CLOEXEC;
    if (flags & ~supported_flags)
        return -SYSCALL_EINVAL;
    if (user_address && !user_length)
        return -SYSCALL_EFAULT;
    if (user_address)
    {
        uint32_t ignored_capacity;
        if (!task_copy_from_user(
                &ignored_capacity,
                user_length,
                sizeof(ignored_capacity)))
            return -SYSCALL_EFAULT;
    }

    bool listener_nonblocking;
    int64_t result = task_socket_is_nonblocking(
        descriptor,
        &listener_nonblocking);
    if (result < 0)
        return result;
    int64_t accepted;
    for (;;)
    {
        accepted = task_socket_accept(
            descriptor,
            (flags & LINUX_SOCK_NONBLOCK) != 0,
            (flags & LINUX_SOCK_CLOEXEC) != 0);
        if (accepted != -SYSCALL_EAGAIN || listener_nonblocking)
            break;
        network_poll();
        linux_wait_for_interrupt();
        if (task_linux_signal_pending())
        {
            accepted = -SYSCALL_EINTR;
            break;
        }
    }
    if (accepted < 0)
        return accepted;
    if (user_address)
    {
        int64_t result = linux_copy_socket_name(
            accepted,
            true,
            user_address,
            user_length);
        if (result < 0)
        {
            task_close_file(accepted);
            return result;
        }
    }
    return accepted;
}

static int64_t linux_socket_sendto(
    int64_t descriptor,
    uint64_t user_buffer,
    uint64_t size,
    uint32_t flags,
    uint64_t user_address,
    uint32_t address_length
)
{
    if (flags & ~(LINUX_MSG_DONTWAIT | LINUX_MSG_NOSIGNAL))
        return -SYSCALL_EINVAL;
    if (size > LINUX_MAX_IO)
        return -SYSCALL_EINVAL;
    int64_t result = linux_validate_stream_socket(descriptor);
    if (result < 0)
        return result;
    if (user_address)
    {
        char path[108];
        result = linux_socket_address_path(
            user_address,
            address_length,
            path);
        if (result < 0)
            return result;
        return -SYSCALL_EISCONN;
    }
    return linux_write(descriptor, user_buffer, size);
}

static int64_t linux_socket_recvfrom(
    int64_t descriptor,
    uint64_t user_buffer,
    uint64_t size,
    uint32_t flags,
    uint64_t user_address,
    uint64_t user_length
)
{
    if (flags & ~LINUX_MSG_DONTWAIT)
        return -SYSCALL_EINVAL;
    if (size > LINUX_MAX_IO)
        return -SYSCALL_EINVAL;
    int64_t result = linux_validate_stream_socket(descriptor);
    if (result < 0)
        return result;
    if (user_address && !user_length)
        return -SYSCALL_EFAULT;
    if (user_address)
    {
        uint32_t capacity;
        if (!task_copy_from_user(
                &capacity,
                user_length,
                sizeof(capacity)))
            return -SYSCALL_EFAULT;
    }
    int64_t received = linux_read(descriptor, user_buffer, size);
    if (received <= 0 || !user_address)
        return received;
    result = linux_copy_socket_name(
        descriptor,
        true,
        user_address,
        user_length);
    return result < 0 ? result : received;
}

static int64_t linux_socket_sendmsg(
    int64_t descriptor,
    uint64_t user_message,
    uint32_t flags
)
{
    if (flags & ~(LINUX_MSG_DONTWAIT | LINUX_MSG_NOSIGNAL))
        return -SYSCALL_EINVAL;
    int64_t result = linux_validate_stream_socket(descriptor);
    if (result < 0)
        return result;
    linux_msghdr_t message;
    if (!task_copy_from_user(
            &message,
            user_message,
            sizeof(message)))
        return -SYSCALL_EFAULT;
    if (message.control || message.control_length)
        return -SYSCALL_ENOTSUP;
    if (message.name)
    {
        char path[108];
        result = linux_socket_address_path(
            message.name,
            message.name_length,
            path);
        if (result < 0)
            return result;
        return -SYSCALL_EISCONN;
    }
    return linux_writev(
        descriptor,
        message.iov,
        message.iov_length);
}

static int64_t linux_socket_recvmsg(
    int64_t descriptor,
    uint64_t user_message,
    uint32_t flags
)
{
    if (flags & ~(LINUX_MSG_DONTWAIT | LINUX_MSG_CMSG_CLOEXEC))
        return -SYSCALL_EINVAL;
    int64_t result = linux_validate_stream_socket(descriptor);
    if (result < 0)
        return result;
    linux_msghdr_t message;
    if (!task_copy_from_user(
            &message,
            user_message,
            sizeof(message)))
        return -SYSCALL_EFAULT;
    if (message.control || message.control_length)
        return -SYSCALL_ENOTSUP;

    int64_t received = linux_readv(
        descriptor,
        message.iov,
        message.iov_length);
    if (received < 0)
        return received;
    if (message.name)
    {
        result = linux_copy_socket_name(
            descriptor,
            true,
            message.name,
            user_message + offsetof(linux_msghdr_t, name_length));
        if (result < 0)
            return result;
        if (!task_copy_from_user(
                &message.name_length,
                user_message + offsetof(linux_msghdr_t, name_length),
                sizeof(message.name_length)))
            return -SYSCALL_EFAULT;
    }
    message.flags = 0;
    return task_copy_to_user(user_message, &message, sizeof(message))
        ? received
        : -SYSCALL_EFAULT;
}

static int64_t linux_socket_setsockopt(
    int64_t descriptor,
    int level,
    int option,
    uint64_t user_value,
    uint32_t value_length
)
{
    if (level != LINUX_SOL_SOCKET)
        return -SYSCALL_ENOPROTOOPT;
    int domain;
    int type;
    bool listening;
    int64_t result = task_socket_get_info(
        descriptor,
        &domain,
        &type,
        &listening);
    if (result < 0)
        return result;
    if (option != LINUX_SO_REUSEADDR &&
        option != LINUX_SO_KEEPALIVE)
        return -SYSCALL_ENOPROTOOPT;
    int value;
    if (value_length < sizeof(value) ||
        !task_copy_from_user(&value, user_value, sizeof(value)))
        return value_length < sizeof(value)
            ? -SYSCALL_EINVAL
            : -SYSCALL_EFAULT;
    (void)domain;
    (void)type;
    (void)listening;
    return value == 0 || value == 1
        ? 0
        : -SYSCALL_EINVAL;
}

static int64_t linux_socket_getsockopt(
    int64_t descriptor,
    int level,
    int option,
    uint64_t user_value,
    uint64_t user_length
)
{
    if (level != LINUX_SOL_SOCKET)
        return -SYSCALL_ENOPROTOOPT;
    int domain;
    int type;
    bool listening;
    int64_t result = task_socket_get_info(
        descriptor,
        &domain,
        &type,
        &listening);
    if (result < 0)
        return result;

    int value;
    switch (option)
    {
        case LINUX_SO_TYPE:
            value = type;
            break;
        case LINUX_SO_ERROR:
            value = 0;
            break;
        case LINUX_SO_DOMAIN:
            value = domain;
            break;
        case LINUX_SO_ACCEPTCONN:
            value = listening ? 1 : 0;
            break;
        case LINUX_SO_SNDBUF:
        case LINUX_SO_RCVBUF:
            value = 8192;
            break;
        default:
            return -SYSCALL_ENOPROTOOPT;
    }
    if (!user_value || !user_length)
        return -SYSCALL_EFAULT;
    uint32_t length;
    if (!task_copy_from_user(&length, user_length, sizeof(length)))
        return -SYSCALL_EFAULT;
    uint32_t amount = length < sizeof(value) ? length : sizeof(value);
    if (amount &&
        !task_copy_to_user(user_value, &value, amount))
        return -SYSCALL_EFAULT;
    length = sizeof(value);
    return task_copy_to_user(user_length, &length, sizeof(length))
        ? 0
        : -SYSCALL_EFAULT;
}

static void copy_string(char destination[65], const char *source)
{
    size_t i = 0;
    for (; i < 64 && source[i]; i++)
        destination[i] = source[i];
    destination[i] = '\0';
}

static int64_t linux_uname(uint64_t user_name)
{
    linux_utsname_t name = {0};
    copy_string(name.sysname, "VeRsitileOS");
    copy_string(name.nodename, "localhost");
    copy_string(name.release, "5.1.7");
    copy_string(name.version, "VeRsitileOS");
    copy_string(name.machine, "x86_64");
    copy_string(name.domainname, "(none)");
    return task_copy_to_user(user_name, &name, sizeof(name))
        ? 0
        : -SYSCALL_EFAULT;
}

static int64_t linux_futex(
    uint64_t address,
    uint64_t operation,
    uint32_t expected
)
{
    uint64_t flags = operation & ~0x7FULL;
    uint64_t command = operation & 0x7FULL;
    if (flags & ~LINUX_FUTEX_PRIVATE_FLAG)
        return -SYSCALL_ENOSYS;
    if (command != LINUX_FUTEX_WAIT &&
        command != LINUX_FUTEX_WAKE)
        return -SYSCALL_ENOSYS;
    if (address & (sizeof(uint32_t) - 1))
        return -SYSCALL_EINVAL;

    uint32_t value;
    if (!task_copy_from_user(&value, address, sizeof(value)))
        return -SYSCALL_EFAULT;
    if (command == LINUX_FUTEX_WAKE)
        return 0;
    if (value != expected)
        return -SYSCALL_EAGAIN;
    return -SYSCALL_ENOSYS;
}

static int64_t linux_rt_sigaction(
    int signal_number,
    uint64_t user_action,
    uint64_t user_old_action,
    uint64_t signal_set_size
)
{
    const uint64_t supported_flags =
        LINUX_SA_NOCLDSTOP | LINUX_SA_NOCLDWAIT | LINUX_SA_SIGINFO |
        LINUX_SA_RESTORER | LINUX_SA_ONSTACK | LINUX_SA_RESTART |
        LINUX_SA_NODEFER | LINUX_SA_RESETHAND;
    if (signal_set_size != LINUX_SIGNAL_SET_SIZE)
        return -SYSCALL_EINVAL;
    if (user_action &&
        !task_user_range_valid(
            user_action,
            sizeof(task_linux_sigaction_t),
            false))
        return -SYSCALL_EFAULT;
    if (user_old_action &&
        !task_user_range_valid(
            user_old_action,
            sizeof(task_linux_sigaction_t),
            true))
        return -SYSCALL_EFAULT;

    task_linux_sigaction_t action = {0};
    if (user_action &&
        !task_copy_from_user(
            &action,
            user_action,
            sizeof(action)))
        return -SYSCALL_EFAULT;
    if (user_action && (action.flags & ~supported_flags))
        return -SYSCALL_EINVAL;

    task_linux_sigaction_t old_action;
    int64_t result = task_linux_rt_sigaction(
        signal_number,
        user_action ? &action : NULL,
        user_old_action ? &old_action : NULL);
    if (result < 0)
        return result;
    return !user_old_action ||
           task_copy_to_user(
               user_old_action,
               &old_action,
               sizeof(old_action))
        ? 0
        : -SYSCALL_EFAULT;
}

static int64_t linux_rt_sigprocmask(
    int how,
    uint64_t user_set,
    uint64_t user_old_set,
    uint64_t signal_set_size
)
{
    if (signal_set_size != LINUX_SIGNAL_SET_SIZE)
        return -SYSCALL_EINVAL;
    if (user_set &&
        !task_user_range_valid(
            user_set,
            sizeof(uint64_t),
            false))
        return -SYSCALL_EFAULT;
    if (user_old_set &&
        !task_user_range_valid(
            user_old_set,
            sizeof(uint64_t),
            true))
        return -SYSCALL_EFAULT;
    uint64_t new_set = 0;
    if (user_set &&
        !task_copy_from_user(&new_set, user_set, sizeof(new_set)))
        return -SYSCALL_EFAULT;

    uint64_t old_set;
    int64_t result = task_linux_rt_sigprocmask(
        how,
        user_set ? &new_set : NULL,
        user_old_set ? &old_set : NULL);
    if (result < 0)
        return result;
    return !user_old_set ||
           task_copy_to_user(user_old_set, &old_set, sizeof(old_set))
        ? 0
        : -SYSCALL_EFAULT;
}

static int64_t linux_sigaltstack(
    uint64_t user_new_stack,
    uint64_t user_old_stack
)
{
    if (user_new_stack &&
        !task_user_range_valid(
            user_new_stack,
            sizeof(task_linux_altstack_t),
            false))
        return -SYSCALL_EFAULT;
    if (user_old_stack &&
        !task_user_range_valid(
            user_old_stack,
            sizeof(task_linux_altstack_t),
            true))
        return -SYSCALL_EFAULT;
    task_linux_altstack_t new_stack = {0};
    if (user_new_stack &&
        !task_copy_from_user(
            &new_stack,
            user_new_stack,
            sizeof(new_stack)))
        return -SYSCALL_EFAULT;
    task_linux_altstack_t old_stack;
    int64_t result = task_linux_sigaltstack(
        user_new_stack ? &new_stack : NULL,
        user_old_stack ? &old_stack : NULL);
    if (result < 0)
        return result;
    return !user_old_stack ||
           task_copy_to_user(
               user_old_stack,
               &old_stack,
               sizeof(old_stack))
        ? 0
        : -SYSCALL_EFAULT;
}

static int64_t linux_prlimit64(
    int64_t pid,
    uint32_t resource,
    uint64_t user_new_limit,
    uint64_t user_old_limit
)
{
    if (pid < 0 || resource >= LINUX_RLIMIT_COUNT)
        return -SYSCALL_EINVAL;
    if (user_new_limit &&
        !task_user_range_valid(
            user_new_limit,
            sizeof(task_linux_rlimit_t),
            false))
        return -SYSCALL_EFAULT;
    if (user_old_limit &&
        !task_user_range_valid(
            user_old_limit,
            sizeof(task_linux_rlimit_t),
            true))
        return -SYSCALL_EFAULT;
    task_linux_rlimit_t new_limit = {0};
    if (user_new_limit &&
        !task_copy_from_user(
            &new_limit,
            user_new_limit,
            sizeof(new_limit)))
        return -SYSCALL_EFAULT;
    task_linux_rlimit_t old_limit;
    int64_t result = task_linux_prlimit64(
        (uint64_t)pid,
        resource,
        user_new_limit ? &new_limit : NULL,
        user_old_limit ? &old_limit : NULL);
    if (result < 0)
        return result;
    return !user_old_limit ||
           task_copy_to_user(
               user_old_limit,
               &old_limit,
               sizeof(old_limit))
        ? 0
        : -SYSCALL_EFAULT;
}

static int64_t linux_getdents(
    int64_t descriptor,
    uint64_t user_buffer,
    uint64_t size
)
{
    if (size > LINUX_MAX_IO)
        return -SYSCALL_EINVAL;
    if (size &&
        !task_user_range_valid(user_buffer, size, true))
        return -SYSCALL_EFAULT;
    int64_t result = task_getdents64(descriptor, user_buffer, size);
    if (result <= 0)
        return result;

    uint64_t offset = 0;
    while (offset < (uint64_t)result)
    {
        uint16_t record_length;
        uint8_t type;
        if (offset > UINT64_MAX - 19 ||
            !task_copy_from_user(
                &record_length,
                user_buffer + offset + 16,
                sizeof(record_length)) ||
            !task_copy_from_user(
                &type,
                user_buffer + offset + 18,
                sizeof(type)))
            return -SYSCALL_EFAULT;
        if (record_length < 24 ||
            record_length > (uint64_t)result - offset)
            return -SYSCALL_EIO;

        for (uint64_t i = 0; i < (uint64_t)record_length - 19; i++)
        {
            uint8_t byte;
            if (!task_copy_from_user(
                    &byte,
                    user_buffer + offset + 19 + i,
                    sizeof(byte)) ||
                !task_copy_to_user(
                    user_buffer + offset + 18 + i,
                    &byte,
                    sizeof(byte)))
                return -SYSCALL_EFAULT;
        }
        if (!task_copy_to_user(
                user_buffer + offset + record_length - 1,
                &type,
                sizeof(type)))
            return -SYSCALL_EFAULT;
        offset += record_length;
    }
    return result;
}

static int64_t linux_shmctl(
    int32_t id,
    int command,
    uint64_t user_buffer
)
{
    if (command == LINUX_IPC_RMID)
        return task_shm_remove(id);
    if (command != LINUX_IPC_STAT)
        return -SYSCALL_EINVAL;

    task_shm_info_t info;
    int64_t result = task_shm_stat(id, &info);
    if (result < 0)
        return result;
    linux_shmid_ds_t status = {
        .permission = {
            .key = info.key,
            .mode = info.mode |
                (info.removed
                    ? LINUX_SHM_DEST
                    : 0)
        },
        .size = info.size,
        .attachments = info.attachments
    };
    return task_copy_to_user(user_buffer, &status, sizeof(status))
        ? 0
        : -SYSCALL_EFAULT;
}

irq_frame_t *linux_syscall_dispatch(irq_frame_t *frame)
{
    if (!frame || (frame->cs & 3) != 3)
        return frame;

    int64_t result;
    switch (frame->rax)
    {
        case LINUX_SYS_READ:
            result = linux_read(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx);
            break;

        case LINUX_SYS_FSTAT:
        {
            linux_stat_t status = {0};
            result = linux_stat_descriptor(
                (int64_t)frame->rdi,
                &status);
            if (result == 0 &&
                !task_copy_to_user(frame->rsi, &status, sizeof(status)))
                result = -SYSCALL_EFAULT;
            break;
        }

        case LINUX_SYS_WRITE:
            result = linux_write(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx);
            break;

        case LINUX_SYS_PREAD64:
            result = linux_pread64(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx,
                frame->r10);
            break;

        case LINUX_SYS_PWRITE64:
            result = linux_pwrite64(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx,
                frame->r10);
            break;

        case LINUX_SYS_READV:
            result = linux_readv(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx);
            break;

        case LINUX_SYS_WRITEV:
            result = linux_writev(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx);
            break;

        case LINUX_SYS_PIPE2:
            result = linux_pipe2(frame->rdi, frame->rsi);
            break;

        case LINUX_SYS_DUP2:
            result = task_duplicate_file(
                (int64_t)frame->rdi,
                (int64_t)frame->rsi,
                false);
            break;

        case LINUX_SYS_DUP3:
            if (frame->rdi == frame->rsi)
                result = -SYSCALL_EINVAL;
            else if (frame->rdx & ~LINUX_O_CLOEXEC)
                result = -SYSCALL_EINVAL;
            else
                result = task_duplicate_file(
                    (int64_t)frame->rdi,
                    (int64_t)frame->rsi,
                    (frame->rdx & LINUX_O_CLOEXEC) != 0);
            break;

        case LINUX_SYS_OPEN:
            result = linux_openat(
                LINUX_AT_FDCWD,
                frame->rdi,
                frame->rsi);
            break;

        case LINUX_SYS_OPENAT:
            result = linux_openat(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx);
            break;

        case LINUX_SYS_ACCESS:
            result = linux_access_at(
                LINUX_AT_FDCWD,
                frame->rdi,
                frame->rsi,
                0);
            break;

        case LINUX_SYS_FACCESSAT:
            result = linux_access_at(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx,
                frame->r10);
            break;

        case LINUX_SYS_GETCWD:
            result = linux_getcwd(frame->rdi, frame->rsi);
            break;

        case LINUX_SYS_SELECT:
            result = linux_select(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx,
                frame->r10,
                frame->r8,
                false,
                true);
            break;

        case LINUX_SYS_PSELECT6:
            result = linux_pselect6(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx,
                frame->r10,
                frame->r8,
                frame->r9);
            break;

        case LINUX_SYS_READLINK:
            result = linux_readlink_at(
                LINUX_AT_FDCWD,
                frame->rdi);
            break;

        case LINUX_SYS_READLINKAT:
            result = linux_readlink_at(
                (int64_t)frame->rdi,
                frame->rsi);
            break;

        case LINUX_SYS_GETDENTS64:
            result = task_getdents64(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx);
            break;

        case LINUX_SYS_GETDENTS:
            result = linux_getdents(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx);
            break;

        case LINUX_SYS_NEWFSTATAT:
            result = linux_stat_at(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx,
                (uint32_t)frame->r10,
                LINUX_AT_SYMLINK_NOFOLLOW |
                    LINUX_AT_NO_AUTOMOUNT |
                    LINUX_AT_EMPTY_PATH,
                false,
                0);
            break;

        case LINUX_SYS_STATX:
            result = linux_stat_at(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->r8,
                (uint32_t)frame->rdx,
                LINUX_AT_SYMLINK_NOFOLLOW |
                    LINUX_AT_NO_AUTOMOUNT |
                    LINUX_AT_EMPTY_PATH |
                    0x6000,
                true,
                (uint32_t)frame->r10);
            break;

        case LINUX_SYS_MKDIRAT:
            result = linux_mkdirat(
                (int64_t)frame->rdi,
                frame->rsi);
            break;

        case LINUX_SYS_UNLINKAT:
            result = linux_unlinkat(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx);
            break;

        case LINUX_SYS_RENAMEAT2:
            result = linux_renameat2(
                (int64_t)frame->rdi,
                frame->rsi,
                (int64_t)frame->rdx,
                frame->r10,
                frame->r8);
            break;

        case LINUX_SYS_FCHOWNAT:
        case LINUX_SYS_FCHMODAT:
        case LINUX_SYS_UTIMENSAT:
            result = -SYSCALL_ENOTSUP;
            break;

        case LINUX_SYS_FCNTL:
            result = linux_fcntl(
                (int64_t)frame->rdi,
                (int)frame->rsi,
                frame->rdx);
            break;

        case LINUX_SYS_IOCTL:
            result = linux_ioctl(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx);
            break;

        case LINUX_SYS_CLOSE:
            result = task_close_file((int64_t)frame->rdi);
            break;

        case LINUX_SYS_FTRUNCATE:
            result = -SYSCALL_ENOTSUP;
            break;

        case LINUX_SYS_SHMGET:
            result = task_shm_get(
                (int32_t)frame->rdi,
                frame->rsi,
                (uint32_t)frame->rdx);
            break;

        case LINUX_SYS_SHMAT:
            result = task_shm_attach(
                (int32_t)frame->rdi,
                frame->rsi,
                (uint32_t)frame->rdx);
            break;

        case LINUX_SYS_SHMDT:
            result = task_shm_detach(frame->rdi);
            break;

        case LINUX_SYS_SHMCTL:
            result = linux_shmctl(
                (int32_t)frame->rdi,
                (int)frame->rsi,
                frame->rdx);
            break;

        case LINUX_SYS_POLL:
            result = linux_poll(
                frame->rdi,
                frame->rsi,
                (int64_t)frame->rdx);
            break;

        case LINUX_SYS_PPOLL:
            result = linux_ppoll(
                frame->rdi,
                frame->rsi,
                frame->rdx,
                frame->r10,
                frame->r8);
            break;

        case LINUX_SYS_EPOLL_CREATE1:
            result = frame->rdi & ~LINUX_EPOLL_CLOEXEC
                ? -SYSCALL_EINVAL
                : task_epoll_create(
                    (frame->rdi & LINUX_EPOLL_CLOEXEC) != 0);
            break;

        case LINUX_SYS_EPOLL_CTL:
            result = linux_epoll_ctl(
                (int64_t)frame->rdi,
                (int)frame->rsi,
                (int64_t)frame->rdx,
                frame->r10);
            break;

        case LINUX_SYS_EPOLL_WAIT:
            result = linux_epoll_wait(
                (int64_t)frame->rdi,
                frame->rsi,
                (int64_t)frame->rdx,
                (int64_t)frame->r10);
            break;

        case LINUX_SYS_EPOLL_PWAIT:
            result = linux_epoll_pwait(
                (int64_t)frame->rdi,
                frame->rsi,
                (int64_t)frame->rdx,
                (int64_t)frame->r10,
                frame->r8,
                frame->r9);
            break;

        case LINUX_SYS_EVENTFD2:
            result = linux_eventfd2(
                (uint32_t)frame->rdi,
                (uint32_t)frame->rsi);
            break;

        case LINUX_SYS_LSEEK:
            result = task_seek_file(
                (int64_t)frame->rdi,
                (int64_t)frame->rsi,
                (int)frame->rdx);
            break;

        case LINUX_SYS_MMAP:
        {
            const uint64_t supported_flags =
                LINUX_MAP_PRIVATE | LINUX_MAP_ANONYMOUS;
            if (frame->r10 != supported_flags ||
                (int64_t)frame->r8 != -1 ||
                frame->r9 != 0 ||
                (frame->rdx & ~0x7ULL))
                result = -SYSCALL_ENOTSUP;
            else
                result = task_map_user(
                    frame->rdi,
                    frame->rsi,
                    frame->rdx);
            break;
        }

        case LINUX_SYS_MPROTECT:
            result = (frame->rdx & ~0x7ULL)
                ? -SYSCALL_EINVAL
                : task_protect_user(
                    frame->rdi,
                    frame->rsi,
                    frame->rdx);
            break;

        case LINUX_SYS_MUNMAP:
            result = task_unmap_user(frame->rdi, frame->rsi);
            break;

        case LINUX_SYS_BRK:
            result = (int64_t)task_linux_brk(frame->rdi);
            break;

        case LINUX_SYS_CLONE:
        {
            bool block_parent = (frame->rdi & LINUX_CLONE_VFORK) != 0;
            result = linux_clone(
                frame->rdi,
                frame->rsi,
                frame->rdx,
                frame->r10,
                frame->r8,
                frame);
            if (result >= 0 && block_parent)
            {
                frame->rax = (uint64_t)result;
                return task_schedule_from_syscall(frame, false);
            }
            break;
        }

        case LINUX_SYS_CLONE3:
        {
            bool block_parent = false;
            linux_clone_args_t arguments = {0};
            if (frame->rsi >= 64 &&
                frame->rsi <= sizeof(arguments) &&
                task_copy_from_user(
                    &arguments,
                    frame->rdi,
                    frame->rsi))
                block_parent =
                    (arguments.flags & LINUX_CLONE_VFORK) != 0;
            result = linux_clone3(frame->rdi, frame->rsi, frame);
            if (result >= 0 && block_parent)
            {
                frame->rax = (uint64_t)result;
                return task_schedule_from_syscall(frame, false);
            }
            break;
        }

        case LINUX_SYS_FORK:
            result = linux_clone(
                LINUX_CLONE_SIGCHLD,
                0,
                0,
                0,
                0,
                frame);
            break;

        case LINUX_SYS_VFORK:
            result = linux_clone(
                LINUX_CLONE_VFORK | LINUX_CLONE_SIGCHLD,
                0,
                0,
                0,
                0,
                frame);
            if (result >= 0)
            {
                frame->rax = (uint64_t)result;
                return task_schedule_from_syscall(frame, false);
            }
            break;

        case LINUX_SYS_EXECVE:
            result = linux_execve(frame->rdi, frame->rsi, frame->rdx);
            break;

        case LINUX_SYS_CHROOT:
            result = linux_chroot(frame->rdi);
            break;

        case LINUX_SYS_WAIT4:
            if (frame->rdx & ~LINUX_WAIT_NOHANG)
                result = -SYSCALL_EINVAL;
            else
                result = task_linux_wait4(
                    (int64_t)frame->rdi,
                    frame->rsi,
                    frame->r10,
                    (frame->rdx & LINUX_WAIT_NOHANG) != 0,
                    frame);
            if (result == -SYSCALL_EINPROGRESS)
                return task_schedule_from_syscall(frame, false);
            break;

        case LINUX_SYS_NANOSLEEP:
            result = linux_sleep(
                1,
                0,
                frame->rdi,
                frame,
                false);
            if (result == -SYSCALL_EINPROGRESS)
                return task_schedule_from_syscall(frame, false);
            break;

        case LINUX_SYS_CLOCK_NANOSLEEP:
            result = linux_sleep(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx,
                frame,
                true);
            if (result == -SYSCALL_EINPROGRESS)
                return task_schedule_from_syscall(frame, false);
            break;

        case LINUX_SYS_GETRANDOM:
            result = linux_getrandom(
                frame->rdi,
                frame->rsi,
                frame->rdx);
            break;

        case LINUX_SYS_SCHED_YIELD:
            network_poll();
            return task_schedule_from_syscall(frame, false);

        case LINUX_SYS_GETPID:
        case LINUX_SYS_GETTID:
            if (!linux_syscall_entry_reported)
            {
                serial_log(
                    SERIAL_LOG_INFO,
                    "Linux x86_64 syscall entry active");
                linux_syscall_entry_reported = true;
            }
            result = (int64_t)task_current_pid();
            break;

        case LINUX_SYS_ARCH_PRCTL:
            switch (frame->rdi)
            {
                case LINUX_ARCH_SET_FS:
                    result = task_set_user_segment_base(false, frame->rsi);
                    break;
                case LINUX_ARCH_SET_GS:
                    result = task_set_user_segment_base(true, frame->rsi);
                    break;
                case LINUX_ARCH_GET_FS:
                case LINUX_ARCH_GET_GS:
                {
                    uint64_t base = task_get_user_segment_base(
                        frame->rdi == LINUX_ARCH_GET_GS);
                    result = task_copy_to_user(
                        frame->rsi,
                        &base,
                        sizeof(base))
                        ? 0
                        : -SYSCALL_EFAULT;
                    break;
                }
                default:
                    result = -SYSCALL_EINVAL;
                    break;
            }
            break;

        case LINUX_SYS_SET_TID_ADDRESS:
            result = task_linux_set_tid_address(frame->rdi);
            break;

        case LINUX_SYS_FUTEX:
            result = linux_futex(
                frame->rdi,
                frame->rsi,
                (uint32_t)frame->rdx);
            break;

        case LINUX_SYS_RT_SIGACTION:
            result = linux_rt_sigaction(
                (int)frame->rdi,
                frame->rsi,
                frame->rdx,
                frame->r10);
            break;

        case LINUX_SYS_RT_SIGPROCMASK:
            result = linux_rt_sigprocmask(
                (int)frame->rdi,
                frame->rsi,
                frame->rdx,
                frame->r10);
            break;

        case LINUX_SYS_RT_SIGRETURN:
            if (task_linux_sigreturn(frame))
            {
                int signal_result = task_linux_deliver_pending(frame);
                if (signal_result == 2)
                    return task_schedule_from_syscall(frame, true);
                if (signal_result == 3)
                    return task_schedule_from_syscall(frame, false);
                return frame;
            }
            result = -SYSCALL_EFAULT;
            break;

        case LINUX_SYS_SIGALTSTACK:
            result = linux_sigaltstack(frame->rdi, frame->rsi);
            break;

        case LINUX_SYS_KILL:
            result = task_linux_kill(
                (int64_t)frame->rdi,
                (int)frame->rsi);
            break;

        case LINUX_SYS_TGKILL:
            result = task_linux_tgkill(
                frame->rdi,
                frame->rsi,
                (int)frame->rdx);
            break;

        case LINUX_SYS_PRLIMIT64:
            result = linux_prlimit64(
                (int64_t)frame->rdi,
                (uint32_t)frame->rsi,
                frame->rdx,
                frame->r10);
            break;

        case LINUX_SYS_SOCKETPAIR:
            result = linux_socketpair(
                (int)frame->rdi,
                (int)frame->rsi,
                (int)frame->rdx,
                frame->r10);
            break;

        case LINUX_SYS_SOCKET:
            result = linux_socket_create(
                (int)frame->rdi,
                (int)frame->rsi,
                (int)frame->rdx);
            break;

        case LINUX_SYS_BIND:
            result = linux_socket_bind(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx);
            break;

        case LINUX_SYS_CONNECT:
            result = linux_socket_connect(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx);
            break;

        case LINUX_SYS_LISTEN:
            result = linux_socket_listen(
                (int64_t)frame->rdi,
                (int64_t)frame->rsi);
            break;

        case LINUX_SYS_ACCEPT:
            result = linux_accept_socket(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx,
                0);
            break;

        case LINUX_SYS_ACCEPT4:
            result = linux_accept_socket(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx,
                (uint32_t)frame->r10);
            break;

        case LINUX_SYS_GETSOCKNAME:
            result = linux_copy_socket_name(
                (int64_t)frame->rdi,
                false,
                frame->rsi,
                frame->rdx);
            break;

        case LINUX_SYS_GETPEERNAME:
            result = linux_copy_socket_name(
                (int64_t)frame->rdi,
                true,
                frame->rsi,
                frame->rdx);
            break;

        case LINUX_SYS_SHUTDOWN:
            result = linux_socket_shutdown(
                (int64_t)frame->rdi,
                (int)frame->rsi);
            break;

        case LINUX_SYS_SENDTO:
            result = linux_socket_sendto(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx,
                (uint32_t)frame->r10,
                frame->r8,
                (uint32_t)frame->r9);
            break;

        case LINUX_SYS_RECVFROM:
            result = linux_socket_recvfrom(
                (int64_t)frame->rdi,
                frame->rsi,
                frame->rdx,
                (uint32_t)frame->r10,
                frame->r8,
                frame->r9);
            break;

        case LINUX_SYS_SENDMSG:
            result = linux_socket_sendmsg(
                (int64_t)frame->rdi,
                frame->rsi,
                (uint32_t)frame->rdx);
            break;

        case LINUX_SYS_RECVMSG:
            result = linux_socket_recvmsg(
                (int64_t)frame->rdi,
                frame->rsi,
                (uint32_t)frame->rdx);
            break;

        case LINUX_SYS_SETSOCKOPT:
            if (frame->r8 > UINT32_MAX)
                result = -SYSCALL_EINVAL;
            else
                result = linux_socket_setsockopt(
                    (int64_t)frame->rdi,
                    (int)frame->rsi,
                    (int)frame->rdx,
                    frame->r10,
                    (uint32_t)frame->r8);
            break;

        case LINUX_SYS_GETSOCKOPT:
            result = linux_socket_getsockopt(
                (int64_t)frame->rdi,
                (int)frame->rsi,
                (int)frame->rdx,
                frame->r10,
                frame->r8);
            break;

        case LINUX_SYS_EXIT:
        case LINUX_SYS_EXIT_GROUP:
            (void)task_linux_clear_tid_address();
            task_linux_set_exit_status((int)frame->rdi);
            frame->rax = 0;
            return task_schedule_from_syscall(frame, true);

        case LINUX_SYS_SET_ROBUST_LIST:
            result = task_linux_set_robust_list(
                frame->rdi,
                frame->rsi);
            break;

        case LINUX_SYS_RSEQ:
            result = -SYSCALL_ENOSYS;
            break;

        case LINUX_SYS_UNAME:
            result = linux_uname(frame->rdi);
            break;

        case LINUX_SYS_GETUID:
        case LINUX_SYS_GETGID:
        case LINUX_SYS_GETEUID:
        case LINUX_SYS_GETEGID:
            result = 0;
            break;

        case LINUX_SYS_CLOCK_GETTIME:
        {
            if (frame->rdi != 1)
            {
                result = -SYSCALL_ENOTSUP;
                break;
            }
            uint64_t milliseconds = timer_get_milliseconds();
            linux_timespec_t time = {
                .seconds = (int64_t)(milliseconds / 1000),
                .nanoseconds = (int64_t)(milliseconds % 1000) * 1000000
            };
            result = task_copy_to_user(
                frame->rsi,
                &time,
                sizeof(time))
                ? 0
                : -SYSCALL_EFAULT;
            break;
        }

        default:
            result = -SYSCALL_ENOSYS;
            break;
    }

    frame->rax = (uint64_t)result;
    int signal_result = task_linux_deliver_pending(frame);
    if (signal_result == 2)
        return task_schedule_from_syscall(frame, true);
    if (signal_result == 3)
        return task_schedule_from_syscall(frame, false);
    return frame;
}
