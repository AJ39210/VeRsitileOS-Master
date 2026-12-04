#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gdt.h"
#include "elf_loader.h"
#include "heap.h"
#include "keyboard.h"
#include "kpti.h"
#include "paging.h"
#include "pmm.h"
#include "serial.h"
#include "syscall.h"
#include "task.h"
#include "timer.h"
#include "vfs.h"
#include "vmm.h"
#include <sys/socket.h>

#define TASK_LIMIT 32
#define TASK_KERNEL_STACK_SIZE (16 * VMM_PAGE_SIZE)
#define TASK_USER_STACK_PAGES 4

#define USER_STACK_BASE 0x7FFFC000ULL
#define USER_STACK_TOP  (USER_STACK_BASE + TASK_USER_STACK_PAGES * VMM_PAGE_SIZE)
#define USER_ALLOC_BASE 0x10000000ULL
#define USER_ALLOC_LIMIT 0x20000000ULL
#define TASK_LINUX_BRK_BASE 0x20000000ULL
#define TASK_LINUX_BRK_LIMIT 0x30000000ULL
#define TASK_MAX_ALLOCS 64
#define TASK_MAX_FILES  16
#define TASK_MAX_GROUPS 16
#define TASK_MAX_EPOLL_EVENTS TASK_MAX_FILES
#define TASK_MAX_LOCAL_CONNECTIONS 32
#define TASK_UNIX_SOCKET_LIMIT 16
#define TASK_UNIX_PENDING_LIMIT 8
#define TASK_SHM_LIMIT 16
#define TASK_SHM_MAX_BYTES (16ULL * 1024 * 1024)
#define TASK_SOCKET_BUFFER_SIZE 4096
#define TASK_CHILD_OUTPUT_SIZE 16384
#define TASK_TERMINAL_INPUT_SIZE 2048
#define TASK_COMMAND_ARGUMENT_MAX 255
#define TASK_O_APPEND 0x400
#define TASK_O_NONBLOCK 0x800
#define TASK_O_DIRECTORY 0x10000
#define TASK_O_CLOEXEC 0x80000
#define TASK_SHUT_RD 0
#define TASK_SHUT_WR 1
#define TASK_SHUT_RDWR 2
#define TASK_LINUX_SIGNAL_COUNT 64
#define TASK_LINUX_SIGNAL_CONTEXT_DEPTH 8
#define TASK_LINUX_SIGNAL_SETMASK 2
#define TASK_LINUX_SIGKILL 9
#define TASK_LINUX_SIGSTOP 19
#define TASK_LINUX_SIGCONT 18
#define TASK_LINUX_SIGCHLD 17
#define TASK_LINUX_SIGURG 23
#define TASK_LINUX_SIGWINCH 28
#define TASK_LINUX_SA_ONSTACK 0x08000000ULL
#define TASK_LINUX_SA_RESETHAND 0x80000000ULL

enum
{
    TASK_POLLIN = 0x001,
    TASK_POLLPRI = 0x002,
    TASK_POLLOUT = 0x004,
    TASK_POLLERR = 0x008,
    TASK_POLLHUP = 0x010,
    TASK_EPOLL_CTL_ADD = 1,
    TASK_EPOLL_CTL_DEL = 2,
    TASK_EPOLL_CTL_MOD = 3,
    TASK_EPOLL_EDGE_TRIGGERED = 1U << 31,
    TASK_EPOLL_ONESHOT = 1U << 30,
    TASK_EPOLL_RDHUP = 0x2000
};

typedef struct
{
    bool used;
    bool oneshot_disabled;
    int32_t descriptor;
    uint32_t events;
    uint32_t last_ready;
    uint64_t data;
} task_epoll_entry_t;

typedef struct
{
    bool used;
    uint8_t open_ends;
    uint32_t open_references[2];
    uint32_t read_offset[2];
    uint32_t used_bytes[2];
    bool shutdown_read[2];
    bool shutdown_write[2];
    uint8_t data[2][TASK_SOCKET_BUFFER_SIZE];
} task_local_connection_t;

typedef struct
{
    bool used;
    bool listening;
    uint32_t references;
    uint8_t backlog;
    char path[108];
    uint8_t pending[TASK_UNIX_PENDING_LIMIT];
    char pending_peer_paths[TASK_UNIX_PENDING_LIMIT][108];
    uint8_t pending_head;
    uint8_t pending_count;
} task_unix_listener_t;

typedef enum
{
    TASK_UNUSED,
    TASK_READY,
    TASK_RUNNING,
    TASK_IDLE,
    TASK_ZOMBIE,
    TASK_SLEEPING,
    TASK_WAITING,
    TASK_VFORK_WAIT,
    TASK_STOPPED
} task_state_t;

typedef struct
{
    uint64_t return_address;
    uint8_t siginfo[128];
    struct
    {
        uint64_t flags;
        uint64_t link;
        task_linux_altstack_t stack;
        uint64_t registers[23];
        uint64_t fpstate;
        uint64_t reserved[8];
        uint64_t signal_mask[16];
        uint8_t fpstate_storage[512];
        uint64_t ssp[4];
    } context;
} task_linux_signal_frame_t;

typedef struct
{
    irq_frame_t saved_frame;
    uint64_t frame_address;
    uint64_t saved_mask;
    task_linux_altstack_t saved_altstack;
} task_linux_signal_context_t;

_Static_assert(
    sizeof(((task_linux_signal_frame_t *)0)->context) == 968,
    "unexpected x86_64 ucontext size");

typedef struct
{
    bool used;
    bool is_socket;
    bool readable;
    bool writable;
    bool append;
    bool is_eventfd;
    bool eventfd_semaphore;
    bool eventfd_nonblocking;
    bool is_epoll;
    bool is_directory;
    bool is_standard;
    bool close_on_exec;
    bool nonblocking;
    uint8_t socket_side;
    uint8_t socket_connection;
    uint8_t socket_domain;
    uint8_t socket_type;
    uint8_t socket_listener;
    uint8_t standard_descriptor;
    bool socket_bound;
    bool socket_listening;
    uint64_t eventfd_counter;
    uint64_t directory_offset;
    char directory_path[256];
    char socket_local_path[108];
    char socket_peer_path[108];
    task_epoll_entry_t epoll_entries[TASK_MAX_EPOLL_EVENTS];
    vfs_file_t file;
} task_file_t;

typedef struct
{
    uint64_t address;
    uint64_t pages;
    int32_t shared_segment_id;
    bool shared_read_only;
} task_allocation_t;

typedef struct
{
    bool used;
    bool removed;
    int32_t id;
    int32_t key;
    uint32_t mode;
    uint64_t size;
    uint64_t page_count;
    uint64_t attachments;
    uint64_t *physical_pages;
} task_shm_segment_t;

typedef struct
{
    uint64_t pid;
    uint64_t parent_pid;
    uint32_t real_uid;
    uint32_t effective_uid;
    uint32_t saved_uid;
    uint32_t real_gid;
    uint32_t effective_gid;
    uint32_t saved_gid;
    uint32_t supplementary_groups[TASK_MAX_GROUPS];
    uint32_t supplementary_group_count;
    char root_directory[256];
    task_state_t state;
    bool linux_waitable;
    bool linux_waited;
    bool wait_blocked;
    bool vfork_child;
    bool linux_terminated_by_signal;
    int32_t linux_exit_status;
    int32_t linux_term_signal;
    int64_t wait_target;
    uint64_t wait_status_address;
    uint64_t wait_usage_address;
    uint64_t sleep_deadline;
    uint64_t vfork_parent_pid;
    vmm_address_space_t address_space;
    void *kernel_stack;
    uint64_t kernel_stack_top;
    irq_frame_t *frame;
    task_allocation_t allocations[TASK_MAX_ALLOCS];
    bool linux_brk_initialized;
    uint64_t linux_brk_current;
    uint64_t linux_brk_mapped_end;
    uint32_t linux_brk_allocation_slot;
    uint64_t user_fs_base;
    uint64_t user_gs_base;
    uint64_t clear_tid_address;
    uint64_t robust_list_head;
    uint64_t robust_list_length;
    task_linux_sigaction_t signal_actions[TASK_LINUX_SIGNAL_COUNT];
    uint64_t signal_mask;
    uint64_t pending_signals;
    task_linux_altstack_t signal_altstack;
    task_linux_signal_context_t signal_contexts[
        TASK_LINUX_SIGNAL_CONTEXT_DEPTH
    ];
    uint8_t signal_context_depth;
    task_linux_rlimit_t resource_limits[16];
    task_file_t files[TASK_MAX_FILES];
    bool capture_output;
    bool terminal_session;
    uint64_t terminal_input_pid;
    uint32_t terminal_input_read;
    uint32_t terminal_input_write;
    uint32_t terminal_input_used;
    char terminal_input[TASK_TERMINAL_INPUT_SIZE];
    task_file_t standard_files[3];
    bool standard_closed[3];
    uint32_t child_output_read;
    uint32_t child_output_write;
    uint32_t child_output_used;
    char child_output[TASK_CHILD_OUTPUT_SIZE];
    uint32_t own_output_read;
    uint32_t own_output_write;
    uint32_t own_output_used;
    char own_output[TASK_CHILD_OUTPUT_SIZE];
} task_t;

static task_t tasks[TASK_LIMIT];
static task_t *current_task;
static task_t *idle_task;
static uint64_t next_pid = 1;
static bool tasking_ready;
static task_local_connection_t local_connections[
    TASK_MAX_LOCAL_CONNECTIONS
];
static task_unix_listener_t unix_listeners[TASK_UNIX_SOCKET_LIMIT];
static task_shm_segment_t shared_segments[TASK_SHM_LIMIT];
static int32_t next_shared_segment_id = 1;

static void release_task(task_t *task);
static bool task_has_live_parent(const task_t *task);
static task_file_t *task_file_from_descriptor(int64_t descriptor);
static void release_task_shared_segments(task_t *task);
static bool clone_task_shared_segments(task_t *parent, task_t *child);
static void release_unix_listener(task_file_t *file);
static bool retain_unix_listener(const task_file_t *source);
static int deliver_task_signal(task_t *task, irq_frame_t *frame);
static void terminate_task_by_signal(task_t *task, int signal_number);
static bool find_user_mapping_range(
    uint64_t start,
    uint64_t pages,
    uint64_t *address);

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

static void restore_user_segment_bases(const task_t *task)
{
    write_msr(0xC0000100, task ? task->user_fs_base : 0);
    write_msr(0xC0000101, task ? task->user_gs_base : 0);
}

static void bytes_zero(void *pointer, uint64_t size)
{
    uint8_t *bytes = pointer;
    for (uint64_t i = 0; i < size; i++)
        bytes[i] = 0;
}

static void bytes_copy(void *destination, const void *source, uint64_t size)
{
    uint8_t *dst = destination;
    const uint8_t *src = source;
    for (uint64_t i = 0; i < size; i++)
        dst[i] = src[i];
}

static bool task_string_equal(const char *left, const char *right)
{
    while (*left && *right)
    {
        if (*left++ != *right++)
            return false;
    }
    return *left == *right;
}

static void release_local_connection_endpoint(
    uint8_t connection_index,
    uint8_t side
)
{
    if (connection_index >= TASK_MAX_LOCAL_CONNECTIONS || side > 1)
        return;
    task_local_connection_t *connection =
        &local_connections[connection_index];
    if (!connection->used)
        return;
    if (connection->open_references[side])
        connection->open_references[side]--;
    if (!connection->open_references[side])
        connection->open_ends &= (uint8_t)~(1U << side);
    if (!connection->open_ends)
        bytes_zero(connection, sizeof(*connection));
}

static void release_local_socket(task_file_t *file)
{
    if (!file || !file->used || !file->is_socket ||
        file->socket_connection >= TASK_MAX_LOCAL_CONNECTIONS)
        return;

    release_local_connection_endpoint(
        file->socket_connection,
        file->socket_side);
}

static void release_unix_listener(task_file_t *file)
{
    if (!file || !file->socket_listener)
        return;
    uint32_t index = file->socket_listener - 1;
    file->socket_listener = 0;
    if (index >= TASK_UNIX_SOCKET_LIMIT)
        return;
    task_unix_listener_t *listener = &unix_listeners[index];
    if (!listener->used)
        return;
    if (listener->references)
        listener->references--;
    if (listener->references)
        return;
    while (listener->pending_count)
    {
        uint8_t pending_slot = listener->pending_head;
        uint8_t connection_index = listener->pending[pending_slot];
        listener->pending[pending_slot] = 0;
        bytes_zero(listener->pending_peer_paths[pending_slot],
                   sizeof(listener->pending_peer_paths[pending_slot]));
        listener->pending_head =
            (listener->pending_head + 1) % TASK_UNIX_PENDING_LIMIT;
        listener->pending_count--;
        release_local_connection_endpoint(connection_index, 1);
    }
    bytes_zero(listener, sizeof(*listener));
}

static bool retain_unix_listener(const task_file_t *source)
{
    if (!source || !source->socket_listener)
        return true;
    uint32_t index = source->socket_listener - 1;
    if (index >= TASK_UNIX_SOCKET_LIMIT)
        return false;
    task_unix_listener_t *listener = &unix_listeners[index];
    if (!listener->used || listener->references == UINT32_MAX)
        return false;
    listener->references++;
    return true;
}

static int64_t socket_read_file(
    task_file_t *file,
    uint64_t buffer,
    uint64_t size
)
{
    task_local_connection_t *connection =
        &local_connections[file->socket_connection];
    uint8_t incoming = (uint8_t)(1U - file->socket_side);
    if (connection->shutdown_read[file->socket_side])
        return 0;
    uint32_t available = connection->used_bytes[incoming];
    if (!available)
        return (connection->open_ends & (1U << incoming)) &&
               !connection->shutdown_write[incoming]
            ? -SYSCALL_EAGAIN
            : 0;

    uint64_t amount = size < available ? size : available;
    uint32_t offset = connection->read_offset[incoming];
    uint32_t first = TASK_SOCKET_BUFFER_SIZE - offset;
    if (first > amount)
        first = (uint32_t)amount;
    if (!task_copy_to_user(
            buffer,
            connection->data[incoming] + offset,
            first))
        return -SYSCALL_EFAULT;
    if (amount > first &&
        !task_copy_to_user(
            buffer + first,
            connection->data[incoming],
            amount - first))
        return -SYSCALL_EFAULT;

    connection->read_offset[incoming] =
        (offset + (uint32_t)amount) % TASK_SOCKET_BUFFER_SIZE;
    connection->used_bytes[incoming] -= (uint32_t)amount;
    return (int64_t)amount;
}

static int64_t socket_write_file(
    task_file_t *file,
    const void *buffer,
    uint64_t size
)
{
    task_local_connection_t *connection =
        &local_connections[file->socket_connection];
    uint8_t outgoing = file->socket_side;
    uint8_t peer_mask = (uint8_t)(1U << (1U - outgoing));
    if (!(connection->open_ends & peer_mask) ||
        connection->shutdown_read[1U - outgoing])
        return -SYSCALL_EPIPE;
    if (connection->shutdown_write[outgoing])
        return -SYSCALL_EPIPE;

    uint32_t available =
        TASK_SOCKET_BUFFER_SIZE - connection->used_bytes[outgoing];
    if (!available)
        return -SYSCALL_EAGAIN;
    uint64_t amount = size < available ? size : available;

    uint32_t write_offset =
        (connection->read_offset[outgoing] +
         connection->used_bytes[outgoing]) %
        TASK_SOCKET_BUFFER_SIZE;
    uint32_t first = TASK_SOCKET_BUFFER_SIZE - write_offset;
    if (first > amount)
        first = (uint32_t)amount;
    bytes_copy(
        connection->data[outgoing] + write_offset,
        buffer,
        first);
    if (amount > first)
        bytes_copy(
            connection->data[outgoing],
            (const uint8_t *)buffer + first,
            amount - first);
    connection->used_bytes[outgoing] += (uint32_t)amount;
    return (int64_t)amount;
}

static task_t *allocate_task_slot(void)
{
    for (uint32_t i = 0; i < TASK_LIMIT; i++)
    {
        if (tasks[i].state == TASK_UNUSED)
        {
            bytes_zero(&tasks[i], sizeof(tasks[i]));
            tasks[i].linux_brk_allocation_slot = TASK_MAX_ALLOCS;
            tasks[i].signal_altstack.flags = 2;
            for (uint32_t resource = 0; resource < 16; resource++)
            {
                tasks[i].resource_limits[resource].current = UINT64_MAX;
                tasks[i].resource_limits[resource].maximum = UINT64_MAX;
            }
            tasks[i].resource_limits[3].current =
                TASK_USER_STACK_PAGES * VMM_PAGE_SIZE;
            tasks[i].resource_limits[3].maximum =
                TASK_USER_STACK_PAGES * VMM_PAGE_SIZE;
            tasks[i].resource_limits[7].current = TASK_MAX_FILES + 3;
            tasks[i].resource_limits[7].maximum = TASK_MAX_FILES + 3;
            return &tasks[i];
        }
    }

    return NULL;
}

static bool allocate_kernel_stack(task_t *task)
{
    task->kernel_stack = kmemalign(
        VMM_PAGE_SIZE,
        TASK_KERNEL_STACK_SIZE
    );

    if (!task->kernel_stack)
        return false;

    task->kernel_stack_top =
        (uint64_t)(uintptr_t)task->kernel_stack +
        TASK_KERNEL_STACK_SIZE;

    return true;
}

static uint64_t allocate_user_page(
    vmm_address_space_t address_space,
    uint64_t virtual_address,
    uint64_t protection
)
{
    uint64_t physical = pmm_alloc_page();
    if (!physical)
        return 0;

    uint64_t flags = VMM_PRESENT | VMM_USER;
    if (protection & 0x2)
        flags |= VMM_WRITABLE;
    if (!(protection & 0x4) && paging_nx_supported())
        flags |= VMM_NO_EXECUTE;

    if (!vmm_map_page_in(
            address_space,
            virtual_address,
            physical,
            flags))
    {
        pmm_free_page(physical);
        return 0;
    }

    void *page = paging_phys_to_virt(physical);
    if (!page)
    {
        vmm_unmap_page_in(address_space, virtual_address);
        pmm_free_page(physical);
        return 0;
    }

    bytes_zero(page, VMM_PAGE_SIZE);
    return physical;
}

static bool map_user_stack(
    vmm_address_space_t address_space,
    bool replace_existing
)
{
    for (uint64_t i = 0; i < TASK_USER_STACK_PAGES; i++)
    {
        uint64_t virtual_address =
            USER_STACK_BASE + i * VMM_PAGE_SIZE;

        if (replace_existing)
        {
            uint64_t old_physical =
                vmm_translate_in(address_space, virtual_address);

            if (!old_physical ||
                !vmm_unmap_page_in(address_space, virtual_address) ||
                !pmm_free_page(old_physical))
            {
                return false;
            }
        }

        if (!allocate_user_page(address_space, virtual_address, 0x3))
            return false;
    }

    return true;
}

static irq_frame_t *make_user_frame(
    task_t *task,
    uint64_t entry,
    uint64_t initial_argument
)
{
    irq_frame_t *frame =
        (irq_frame_t *)(uintptr_t)(
            task->kernel_stack_top - sizeof(irq_frame_t)
        );

    bytes_zero(frame, sizeof(*frame));
    frame->rdi = initial_argument;
    frame->rip = entry;
    frame->cs = GDT_USER_CODE | 3;
    frame->rflags = 0x202;
    frame->user_rsp = USER_STACK_TOP - 16;
    frame->user_ss = GDT_USER_DATA | 3;
    return frame;
}

static bool write_address_space(
    vmm_address_space_t address_space,
    uint64_t destination,
    const void *source,
    uint64_t size
)
{
    const uint8_t *input = source;
    while (size)
    {
        uint64_t physical = vmm_translate_in(address_space, destination);
        if (!physical)
            return false;
        uint64_t amount = VMM_PAGE_SIZE -
            (destination & (VMM_PAGE_SIZE - 1));
        if (amount > size)
            amount = size;
        uint8_t *output = paging_phys_to_virt(physical);
        if (!output)
            return false;
        bytes_copy(output, input, amount);
        destination += amount;
        input += amount;
        size -= amount;
    }
    return true;
}

static bool prepare_command_stack(
    task_t *task,
    const char *path,
    const char *argument,
    uint64_t *stack_pointer
)
{
    uint64_t path_length = 0;
    while (path[path_length])
        path_length++;
    uint64_t argument_length = 0;
    if (argument)
        while (argument[argument_length])
            argument_length++;
    if (!path_length || path_length >= 256 ||
        argument_length > TASK_COMMAND_ARGUMENT_MAX)
        return false;

    uint64_t sp = USER_STACK_TOP;
    uint64_t path_address = sp - path_length - 1;
    if (!write_address_space(
            task->address_space,
            path_address,
            path,
            path_length + 1))
        return false;
    sp = path_address;

    uint64_t argument_address = 0;
    uint64_t argc = argument_length ? 2 : 1;
    if (argument_length)
    {
        argument_address = sp - argument_length - 1;
        if (!write_address_space(
                task->address_space,
                argument_address,
                argument,
                argument_length + 1))
            return false;
        sp = argument_address;
    }

    uint64_t words[5] = {
        argc,
        path_address,
        argument_address,
        0,
        0
    };
    uint64_t word_count = argc + 3;
    sp = (sp - word_count * sizeof(uint64_t)) & ~0xFULL;
    if (!write_address_space(
            task->address_space,
            sp,
            words,
            word_count * sizeof(uint64_t)))
        return false;
    *stack_pointer = sp;
    return true;
}

static bool prepare_linux_exec_stack(
    vmm_address_space_t address_space,
    const char *const *arguments,
    uint64_t argument_count,
    const char *const *environment,
    uint64_t environment_count,
    uint64_t entry,
    uint64_t *stack_pointer
)
{
    if (argument_count > 32 || environment_count > 32)
        return false;
    uint64_t argument_addresses[32] = {0};
    uint64_t environment_addresses[32] = {0};
    uint64_t sp = USER_STACK_TOP;

    for (uint64_t i = environment_count; i > 0; i--)
    {
        uint64_t length = 0;
        while (environment[i - 1][length] && length < 256)
            length++;
        if (length == 256 || length + 1 > sp - USER_STACK_BASE)
            return false;
        sp -= length + 1;
        if (!write_address_space(
                address_space,
                sp,
                environment[i - 1],
                length + 1))
            return false;
        environment_addresses[i - 1] = sp;
    }

    for (uint64_t i = argument_count; i > 0; i--)
    {
        uint64_t length = 0;
        while (arguments[i - 1][length] && length < 256)
            length++;
        if (length == 256 || length + 1 > sp - USER_STACK_BASE)
            return false;
        sp -= length + 1;
        if (!write_address_space(
                address_space,
                sp,
                arguments[i - 1],
                length + 1))
            return false;
        argument_addresses[i - 1] = sp;
    }

    uint64_t word_count =
        1 + argument_count + 1 + environment_count + 1 + 6;
    uint64_t word_bytes = word_count * sizeof(uint64_t);
    if (word_bytes > sp - USER_STACK_BASE)
        return false;
    sp = (sp - word_bytes) & ~0xFULL;

    uint64_t words[78] = {0};
    uint64_t index = 0;
    words[index++] = argument_count;
    for (uint64_t i = 0; i < argument_count; i++)
        words[index++] = argument_addresses[i];
    words[index++] = 0;
    for (uint64_t i = 0; i < environment_count; i++)
        words[index++] = environment_addresses[i];
    words[index++] = 0;
    words[index++] = 6;
    words[index++] = VMM_PAGE_SIZE;
    words[index++] = 9;
    words[index++] = entry;
    words[index++] = 0;
    words[index++] = 0;

    if (index != word_count ||
        !write_address_space(
            address_space,
            sp,
            words,
            word_bytes))
        return false;
    *stack_pointer = sp;
    return true;
}

static void idle_loop(void) __attribute__((noreturn));

static void idle_loop(void)
{
    for (;;)
        __asm__ volatile ("sti; hlt" ::: "memory");
}

static bool initialize_idle_task(void)
{
    task_t *task = allocate_task_slot();
    if (!task || !allocate_kernel_stack(task))
        return false;

    task->pid = 0;
    task->state = TASK_IDLE;
    task->address_space = vmm_current_address_space();
    task->frame = NULL;
    idle_task = task;
    return true;
}

static bool initialize_first_user_task(void)
{
    task_t *task = allocate_task_slot();
    if (!task)
        return false;

    task->address_space = vmm_create_address_space();
    if (!task->address_space)
        return false;

    if (!allocate_kernel_stack(task))
    {
        vmm_destroy_address_space(task->address_space);
        bytes_zero(task, sizeof(*task));
        return false;
    }
    if (!kpti_map_address_space(
            task->address_space,
            (uint64_t)(uintptr_t)task->kernel_stack,
            TASK_KERNEL_STACK_SIZE))
        goto fail;

    uint64_t entry;
    if (elf_load_executable(
            task->address_space,
            "/init/systemd",
            &entry) < 0)
        goto fail;

    if (!map_user_stack(task->address_space, false))
        goto fail;

    uint64_t user_stack_pointer;
    if (!prepare_command_stack(
            task,
            "/init/systemd",
            "/etc/system/systemd/main.cfg",
            &user_stack_pointer))
        goto fail;

    task->pid = next_pid++;
    task->parent_pid = 0;
    task->state = TASK_READY;
    task->frame = make_user_frame(task, entry, 0);
    task->frame->user_rsp = user_stack_pointer;
    return true;

fail:
    if (task->address_space != 0)
        vmm_destroy_address_space(task->address_space);
    if (task->kernel_stack)
        kfree(task->kernel_stack);
    bytes_zero(task, sizeof(*task));
    return false;
}

bool tasking_init(void)
{
    if (tasking_ready)
        return true;

    bytes_zero(tasks, sizeof(tasks));
    bytes_zero(local_connections, sizeof(local_connections));
    current_task = NULL;
    idle_task = NULL;
    next_pid = 1;

    if (!initialize_idle_task() ||
        !initialize_first_user_task())
    {
        if (idle_task && idle_task->kernel_stack)
            kfree(idle_task->kernel_stack);
        bytes_zero(tasks, sizeof(tasks));
        idle_task = NULL;
        return false;
    }

    tasking_ready = true;
    return true;
}

static void reap_zombie_tasks(void)
{
    for (uint32_t i = 0; i < TASK_LIMIT; i++)
    {
        task_t *task = &tasks[i];

        if (task == current_task ||
            task->state != TASK_ZOMBIE ||
            (task->terminal_session && task->own_output_used &&
             task_has_live_parent(task)) ||
            (task->linux_waitable && !task->linux_waited &&
             task_has_live_parent(task)))
            continue;
        release_task(task);
    }
}

static task_t *next_ready_task(task_t *after)
{
    uint32_t start = 0;
    if (after)
        start = (uint32_t)(after - tasks);

    for (uint32_t step = 1; step <= TASK_LIMIT; step++)
    {
        uint32_t index = (start + step) % TASK_LIMIT;
        if (tasks[index].state == TASK_READY)
            return &tasks[index];
    }

    return idle_task;
}

static task_t *task_by_pid(uint64_t pid)
{
    for (uint32_t i = 0; i < TASK_LIMIT; i++)
        if (tasks[i].state != TASK_UNUSED && tasks[i].pid == pid)
            return &tasks[i];
    return NULL;
}

static bool task_has_live_parent(const task_t *task)
{
    task_t *parent = task_by_pid(task->parent_pid);
    return parent && parent->state != TASK_ZOMBIE;
}

static void release_task(task_t *task)
{
    release_task_shared_segments(task);
    if (task->address_space)
        vmm_destroy_address_space(task->address_space);
    for (uint32_t i = 0; i < TASK_MAX_FILES + 3; i++)
    {
        task_file_t *file = i < 3
            ? &task->standard_files[i]
            : &task->files[i - 3];
        if (!file->used)
            continue;
        release_local_socket(file);
        release_unix_listener(file);
        if (!file->is_socket && !file->is_eventfd && !file->is_epoll)
            vfs_close_file(&file->file);
    }
    if (task->kernel_stack)
        kfree(task->kernel_stack);
    bytes_zero(task, sizeof(*task));
}

static bool wait_child_matches(
    const task_t *child,
    const task_t *parent,
    int64_t target
)
{
    if (child->parent_pid != parent->pid ||
        !child->linux_waitable ||
        child->state == TASK_UNUSED)
        return false;
    return target == -1 || child->pid == (uint64_t)target;
}

static task_t *find_waitable_zombie(task_t *parent, int64_t target)
{
    for (uint32_t i = 0; i < TASK_LIMIT; i++)
        if (tasks[i].state == TASK_ZOMBIE &&
            wait_child_matches(&tasks[i], parent, target))
            return &tasks[i];
    return NULL;
}

static bool task_has_waitable_child(task_t *parent, int64_t target)
{
    for (uint32_t i = 0; i < TASK_LIMIT; i++)
        if (wait_child_matches(&tasks[i], parent, target))
            return true;
    return false;
}

static bool write_wait_result(
    task_t *parent,
    task_t *child,
    uint64_t status_address,
    uint64_t usage_address
)
{
    int32_t status = child->linux_terminated_by_signal
        ? child->linux_term_signal & 0x7F
        : (child->linux_exit_status & 0xFF) << 8;
    if (status_address &&
        !write_address_space(
            parent->address_space,
            status_address,
            &status,
            sizeof(status)))
        return false;
    if (usage_address)
    {
        uint8_t usage[144] = {0};
        if (!write_address_space(
                parent->address_space,
                usage_address,
                usage,
                sizeof(usage)))
            return false;
    }
    return true;
}

static void wake_blocked_tasks(void)
{
    uint64_t now = timer_get_milliseconds();
    for (uint32_t i = 0; i < TASK_LIMIT; i++)
    {
        task_t *task = &tasks[i];
        if (task->state == TASK_SLEEPING &&
            now >= task->sleep_deadline)
        {
            if (task->frame)
                task->frame->rax = 0;
            task->state = TASK_READY;
        }
        if (task->state != TASK_WAITING || !task->wait_blocked)
            continue;

        task_t *child = find_waitable_zombie(task, task->wait_target);
        if (child)
        {
            if (!write_wait_result(
                    task,
                    child,
                    task->wait_status_address,
                    task->wait_usage_address))
                task->frame->rax = (uint64_t)-SYSCALL_EFAULT;
            else
            {
                task->frame->rax = (uint64_t)child->pid;
                child->linux_waited = true;
            }
            task->wait_blocked = false;
            task->state = TASK_READY;
        }
        else if (!task_has_waitable_child(task, task->wait_target))
        {
            task->frame->rax = (uint64_t)-SYSCALL_ECHILD;
            task->wait_blocked = false;
            task->state = TASK_READY;
        }
    }
}

static void wake_vfork_parent(uint64_t parent_pid)
{
    task_t *parent = task_by_pid(parent_pid);
    if (parent && parent->state == TASK_VFORK_WAIT)
        parent->state = TASK_READY;
}

static irq_frame_t *schedule(
    irq_frame_t *frame,
    bool terminate
)
{
    reap_zombie_tasks();

    task_t *previous = current_task;

    if (previous && previous != idle_task)
    {
        if (terminate)
        {
            previous->state = TASK_ZOMBIE;
            previous->frame = NULL;
            wake_vfork_parent(previous->vfork_parent_pid);
        }
        else
        {
            previous->frame = frame;
            if (previous->state == TASK_RUNNING)
                previous->state = TASK_READY;
        }
    }
    else if (previous == idle_task && frame)
    {
        previous->frame = frame;
    }

    wake_blocked_tasks();
    task_t *next = next_ready_task(previous);

    if (!next)
        next = idle_task;

    for (uint32_t attempt = 0;
         next && next != idle_task && attempt < TASK_LIMIT;
         attempt++)
    {
        int signal_result = deliver_task_signal(next, next->frame);
        if (signal_result == 2 || signal_result == 3)
        {
            next = next_ready_task(next);
            continue;
        }
        break;
    }

    if (!terminate && next == previous)
    {
        previous->state =
            previous == idle_task ? TASK_IDLE : TASK_RUNNING;
        return frame;
    }

    if (!terminate && previous != idle_task &&
        next == idle_task &&
        previous->state != TASK_ZOMBIE &&
        previous->state != TASK_STOPPED)
    {
        previous->state = TASK_RUNNING;
        return frame;
    }

    if (next == previous && terminate)
        next = idle_task;

    if (!next || !next->frame)
        return frame;

    current_task = next;
    next->state =
        next == idle_task ? TASK_IDLE : TASK_RUNNING;

    gdt_set_kernel_stack(next->kernel_stack_top);
    restore_user_segment_bases(next);
    return next->frame;
}

irq_frame_t *task_schedule_from_interrupt(irq_frame_t *frame)
{
    if (!tasking_ready || !frame)
        return frame;

    if ((frame->cs & 3) != 3 && current_task != idle_task)
        return frame;

    return schedule(frame, false);
}

irq_frame_t *task_schedule_from_syscall(
    irq_frame_t *frame,
    bool terminate
)
{
    if (!tasking_ready || !frame ||
        (frame->cs & 3) != 3 ||
        !current_task || current_task == idle_task)
        return frame;

    return schedule(frame, terminate);
}

void tasking_start(void)
{
    if (!tasking_ready || !idle_task)
        for (;;)
            __asm__ volatile ("cli; hlt");

    current_task = idle_task;
    gdt_set_kernel_stack(idle_task->kernel_stack_top);
    restore_user_segment_bases(idle_task);
    idle_loop();
}

uint64_t task_current_pid(void)
{
    if (!current_task || current_task == idle_task)
        return 0;
    return current_task->pid;
}

uint32_t task_current_uid(void)
{
    return current_task && current_task != idle_task
        ? current_task->real_uid
        : 0;
}

uint32_t task_current_euid(void)
{
    return current_task && current_task != idle_task
        ? current_task->effective_uid
        : 0;
}

uint32_t task_current_gid(void)
{
    return current_task && current_task != idle_task
        ? current_task->real_gid
        : 0;
}

uint32_t task_current_egid(void)
{
    return current_task && current_task != idle_task
        ? current_task->effective_gid
        : 0;
}

int64_t task_resolve_path(const char *path, char output[256])
{
    if (!path || !path[0] || !output)
        return -SYSCALL_EINVAL;

    const char *root = current_task && current_task != idle_task &&
            current_task->root_directory[0]
        ? current_task->root_directory
        : "/";
    uint64_t root_length = 0;
    while (root[root_length])
        root_length++;
    if (!root_length || root_length >= 256)
        return -SYSCALL_EINVAL;

    uint64_t output_length = root_length;
    bytes_copy(output, root, root_length);
    uint64_t cursor = 0;
    if (path[0] == '/')
    {
        bool already_scoped = root_length == 1;
        if (!already_scoped)
        {
            uint64_t i = 0;
            while (i < root_length && path[i] == root[i])
                i++;
            already_scoped = i == root_length &&
                (path[i] == '\0' || path[i] == '/');
        }
        cursor = already_scoped ? root_length : 1;
        while (path[cursor] == '/')
            cursor++;
    }

    while (path[cursor])
    {
        uint64_t start = cursor;
        while (path[cursor] && path[cursor] != '/')
            cursor++;
        uint64_t component_length = cursor - start;
        while (path[cursor] == '/')
            cursor++;
        if (!component_length ||
            (component_length == 1 && path[start] == '.'))
            continue;
        if (component_length == 2 && path[start] == '.' &&
            path[start + 1] == '.')
        {
            if (output_length > root_length)
            {
                while (output_length > root_length &&
                       output[output_length - 1] != '/')
                    output_length--;
                if (output_length > root_length &&
                    output[output_length - 1] == '/')
                    output_length--;
            }
            continue;
        }

        bool separator = output_length > 1;
        if (output_length + (separator ? 1 : 0) +
                component_length >= 256)
            return -SYSCALL_ENAMETOOLONG;
        if (separator)
            output[output_length++] = '/';
        bytes_copy(output + output_length, path + start, component_length);
        output_length += component_length;
    }
    output[output_length] = '\0';
    return 0;
}

int64_t task_change_root(const char *path)
{
    if (!current_task || current_task == idle_task)
        return -SYSCALL_ESRCH;
    if (current_task->effective_uid != 0)
        return -SYSCALL_EPERM;
    char resolved[256];
    int64_t result = task_resolve_path(path, resolved);
    if (result < 0)
        return result;
    if (!vfs_is_directory(resolved))
        return -SYSCALL_ENOENT;
    uint64_t length = 0;
    while (resolved[length])
        length++;
    bytes_copy(current_task->root_directory, resolved, length + 1);
    return 0;
}

bool task_current_in_group(uint32_t gid)
{
    if (!current_task || current_task == idle_task)
        return gid == 0;
    if (current_task->effective_gid == gid)
        return true;
    for (uint32_t i = 0;
         i < current_task->supplementary_group_count;
         i++)
    {
        if (current_task->supplementary_groups[i] == gid)
            return true;
    }
    return false;
}

int64_t task_set_uid(uint32_t uid)
{
    if (!current_task || current_task == idle_task)
        return -SYSCALL_ESRCH;
    if (!current_task->effective_uid)
    {
        current_task->real_uid = uid;
        current_task->effective_uid = uid;
        current_task->saved_uid = uid;
        return 0;
    }
    if (uid != current_task->real_uid && uid != current_task->saved_uid)
        return -SYSCALL_EPERM;
    current_task->effective_uid = uid;
    return 0;
}

int64_t task_set_gid(uint32_t gid)
{
    if (!current_task || current_task == idle_task)
        return -SYSCALL_ESRCH;
    if (!current_task->effective_uid)
    {
        current_task->real_gid = gid;
        current_task->effective_gid = gid;
        current_task->saved_gid = gid;
        return 0;
    }
    if (gid != current_task->real_gid && gid != current_task->saved_gid)
        return -SYSCALL_EPERM;
    current_task->effective_gid = gid;
    return 0;
}

int64_t task_get_groups(uint64_t user_groups, uint32_t capacity)
{
    if (!current_task || current_task == idle_task)
        return -SYSCALL_ESRCH;
    uint32_t count = current_task->supplementary_group_count;
    if (!capacity)
        return count;
    if (capacity < count)
        return -SYSCALL_EINVAL;
    if (count && !user_groups)
        return -SYSCALL_EFAULT;
    if (count && !task_copy_to_user(
            user_groups,
            current_task->supplementary_groups,
            count * sizeof(uint32_t)))
        return -SYSCALL_EFAULT;
    return count;
}

int64_t task_set_groups(uint64_t user_groups, uint32_t count)
{
    if (!current_task || current_task == idle_task)
        return -SYSCALL_ESRCH;
    if (current_task->effective_uid != 0)
        return -SYSCALL_EPERM;
    if (count > TASK_MAX_GROUPS)
        return -SYSCALL_EINVAL;
    if (count && !user_groups)
        return -SYSCALL_EFAULT;
    uint32_t groups[TASK_MAX_GROUPS];
    if (count && !task_copy_from_user(
            groups,
            user_groups,
            count * sizeof(uint32_t)))
        return -SYSCALL_EFAULT;
    bytes_zero(current_task->supplementary_groups,
        sizeof(current_task->supplementary_groups));
    if (count)
        bytes_copy(
            current_task->supplementary_groups,
            groups,
            count * sizeof(uint32_t));
    current_task->supplementary_group_count = count;
    return 0;
}

static uint64_t linux_signal_bit(int signal_number)
{
    return 1ULL << (signal_number - 1);
}

static uint64_t linux_unblockable_signals(void)
{
    return linux_signal_bit(TASK_LINUX_SIGKILL) |
           linux_signal_bit(TASK_LINUX_SIGSTOP);
}

static bool linux_default_ignored_signal(int signal_number)
{
    return signal_number == TASK_LINUX_SIGCHLD ||
           signal_number == TASK_LINUX_SIGURG ||
           signal_number == TASK_LINUX_SIGWINCH ||
           signal_number == TASK_LINUX_SIGCONT;
}

static bool linux_signal_valid(int signal_number)
{
    return signal_number >= 0 &&
           signal_number <= TASK_LINUX_SIGNAL_COUNT;
}

int64_t task_linux_rt_sigaction(
    int signal_number,
    const task_linux_sigaction_t *new_action,
    task_linux_sigaction_t *old_action
)
{
    if (!current_task || current_task == idle_task ||
        signal_number < 1 ||
        signal_number > TASK_LINUX_SIGNAL_COUNT)
        return -SYSCALL_EINVAL;
    if (new_action &&
        (signal_number == TASK_LINUX_SIGKILL ||
         signal_number == TASK_LINUX_SIGSTOP))
        return -SYSCALL_EINVAL;
    if (new_action && new_action->handler > 1 &&
        (new_action->handler >= 0x0000800000000000ULL ||
         !task_user_range_valid(new_action->handler, 1, false)))
        return -SYSCALL_EFAULT;
    if (new_action && new_action->handler > 1 &&
        !new_action->restorer)
        return -SYSCALL_EINVAL;
    if (new_action && new_action->handler > 1 &&
        (new_action->restorer >= 0x0000800000000000ULL ||
         !task_user_range_valid(new_action->restorer, 1, false)))
        return -SYSCALL_EFAULT;

    task_linux_sigaction_t previous =
        current_task->signal_actions[signal_number - 1];
    if (old_action)
        *old_action = previous;
    if (new_action)
    {
        current_task->signal_actions[signal_number - 1] = *new_action;
        if (new_action->handler == 1)
            current_task->pending_signals &=
                ~linux_signal_bit(signal_number);
    }
    return 0;
}

int64_t task_linux_rt_sigprocmask(
    int how,
    const uint64_t *new_mask,
    uint64_t *old_mask
)
{
    if (!current_task || current_task == idle_task)
        return -SYSCALL_EINVAL;
    if (old_mask)
        *old_mask = current_task->signal_mask;
    if (!new_mask)
        return 0;
    uint64_t mask = *new_mask & ~linux_unblockable_signals();
    switch (how)
    {
        case 0:
            current_task->signal_mask |= mask;
            break;
        case 1:
            current_task->signal_mask &= ~mask;
            break;
        case TASK_LINUX_SIGNAL_SETMASK:
            current_task->signal_mask = mask;
            break;
        default:
            return -SYSCALL_EINVAL;
    }
    return 0;
}

int64_t task_linux_sigaltstack(
    const task_linux_altstack_t *new_stack,
    task_linux_altstack_t *old_stack
)
{
    if (!current_task || current_task == idle_task)
        return -SYSCALL_EINVAL;
    task_linux_altstack_t previous = current_task->signal_altstack;
    if (current_task->signal_altstack.flags & 1)
        previous.flags |= 1;
    if (old_stack)
        *old_stack = previous;
    if (!new_stack)
        return 0;
    if (current_task->signal_altstack.flags & 1)
        return -SYSCALL_EPERM;
    if (new_stack->flags == 2)
    {
        current_task->signal_altstack = (task_linux_altstack_t){
            .flags = 2
        };
        return 0;
    }
    if (new_stack->flags != 0 ||
        new_stack->size < sizeof(task_linux_signal_frame_t) + 512 ||
        new_stack->stack_pointer >
            UINT64_MAX - new_stack->size ||
        !task_user_range_valid(
            new_stack->stack_pointer,
            new_stack->size,
            true))
        return -SYSCALL_EINVAL;
    current_task->signal_altstack = *new_stack;
    current_task->signal_altstack.flags = 0;
    return 0;
}

static bool signal_target_exists(const task_t *task)
{
    return task && task->state != TASK_UNUSED &&
           task->state != TASK_ZOMBIE;
}

static int64_t queue_task_signal(task_t *task, int signal_number)
{
    if (!signal_target_exists(task))
        return -SYSCALL_ESRCH;
    if (!signal_number)
        return 0;
    if (signal_number == TASK_LINUX_SIGCONT)
    {
        task->pending_signals &=
            ~(linux_signal_bit(19) | linux_signal_bit(20) |
              linux_signal_bit(21) | linux_signal_bit(22));
        if (task->state == TASK_STOPPED)
            task->state = TASK_READY;
    }
    task_linux_sigaction_t *action =
        &task->signal_actions[signal_number - 1];
    if (action->handler == 1 &&
        signal_number != TASK_LINUX_SIGKILL &&
        signal_number != TASK_LINUX_SIGSTOP)
        return 0;
    if (action->handler == 0 &&
        linux_default_ignored_signal(signal_number))
    {
        if (signal_number == TASK_LINUX_SIGCONT &&
            task->state == TASK_STOPPED)
            task->state = TASK_READY;
        return 0;
    }
    task->pending_signals |= linux_signal_bit(signal_number);
    if ((task->state == TASK_SLEEPING || task->state == TASK_WAITING) &&
        !(task->signal_mask & linux_signal_bit(signal_number)))
    {
        if (task->frame)
            task->frame->rax = (uint64_t)-SYSCALL_EINTR;
        task->wait_blocked = false;
        task->state = TASK_READY;
    }
    return 0;
}

int64_t task_linux_kill(int64_t pid, int signal_number)
{
    if (!current_task || current_task == idle_task ||
        !linux_signal_valid(signal_number))
        return -SYSCALL_EINVAL;
    if (pid > 0)
        return queue_task_signal(task_by_pid((uint64_t)pid), signal_number);
    if (pid == 0)
        return queue_task_signal(current_task, signal_number);
    if (pid == -1)
    {
        bool found = false;
        for (uint32_t i = 0; i < TASK_LIMIT; i++)
            if (&tasks[i] != current_task &&
                signal_target_exists(&tasks[i]))
            {
                found = true;
                (void)queue_task_signal(&tasks[i], signal_number);
            }
        return found ? 0 : -SYSCALL_ESRCH;
    }
    return -SYSCALL_ESRCH;
}

int64_t task_linux_tgkill(
    uint64_t thread_group,
    uint64_t tid,
    int signal_number
)
{
    if (!current_task || current_task == idle_task ||
        !linux_signal_valid(signal_number))
        return -SYSCALL_EINVAL;
    task_t *target = task_by_pid(tid);
    if (!signal_target_exists(target) ||
        thread_group != tid)
        return -SYSCALL_ESRCH;
    return queue_task_signal(target, signal_number);
}

int64_t task_linux_prlimit64(
    uint64_t pid,
    uint32_t resource,
    const task_linux_rlimit_t *new_limit,
    task_linux_rlimit_t *old_limit
)
{
    if (!current_task || current_task == idle_task || resource >= 16)
        return -SYSCALL_EINVAL;
    if (pid && pid != current_task->pid)
        return task_by_pid(pid)
            ? -SYSCALL_EPERM
            : -SYSCALL_ESRCH;
    task_linux_rlimit_t previous =
        current_task->resource_limits[resource];
    if (new_limit)
    {
        if (new_limit->current > new_limit->maximum)
            return -SYSCALL_EINVAL;
        if (resource == 7 &&
            new_limit->maximum > TASK_MAX_FILES + 3)
            return -SYSCALL_EINVAL;
        if (resource == 3 &&
            new_limit->maximum >
                TASK_USER_STACK_PAGES * VMM_PAGE_SIZE)
            return -SYSCALL_EINVAL;
        current_task->resource_limits[resource] = *new_limit;
    }
    if (old_limit)
        *old_limit = previous;
    return 0;
}

static void terminate_task_by_signal(task_t *task, int signal_number)
{
    if (!task || task == idle_task || task->state == TASK_ZOMBIE)
        return;
    task->linux_terminated_by_signal = true;
    task->linux_term_signal = signal_number;
    task->state = TASK_ZOMBIE;
    task->frame = NULL;
    wake_vfork_parent(task->vfork_parent_pid);
}

static void save_signal_registers(
    uint64_t registers[23],
    const irq_frame_t *frame
)
{
    registers[0] = frame->r8;
    registers[1] = frame->r9;
    registers[2] = frame->r10;
    registers[3] = frame->r11;
    registers[4] = frame->r12;
    registers[5] = frame->r13;
    registers[6] = frame->r14;
    registers[7] = frame->r15;
    registers[8] = frame->rdi;
    registers[9] = frame->rsi;
    registers[10] = frame->rbp;
    registers[11] = frame->rbx;
    registers[12] = frame->rdx;
    registers[13] = frame->rax;
    registers[14] = frame->rcx;
    registers[15] = frame->user_rsp;
    registers[16] = frame->rip;
    registers[17] = frame->rflags;
    registers[18] = (frame->cs & 0xFFFF) |
                     ((frame->user_ss & 0xFFFF) << 16);
    registers[19] = frame->error_code;
    registers[20] = frame->vector;
    registers[21] = 0;
    registers[22] = 0;
}

static int deliver_task_signal(task_t *task, irq_frame_t *frame)
{
    if (!task || !frame || task == idle_task ||
        (frame->cs & 3) != 3)
        return 0;

    for (;;)
    {
        uint64_t available =
            task->pending_signals & ~task->signal_mask;
        if (!available)
            return 0;
        int signal_number = __builtin_ctzll(available) + 1;
        uint64_t bit = linux_signal_bit(signal_number);
        task->pending_signals &= ~bit;
        task_linux_sigaction_t action =
            task->signal_actions[signal_number - 1];

        if (action.handler == 1 &&
            signal_number != TASK_LINUX_SIGKILL &&
            signal_number != TASK_LINUX_SIGSTOP)
            continue;
        if (action.handler == 0)
        {
            if (linux_default_ignored_signal(signal_number))
                continue;
            if (signal_number == TASK_LINUX_SIGSTOP ||
                signal_number == 20 ||
                signal_number == 21 ||
                signal_number == 22)
            {
                task->state = TASK_STOPPED;
                return 3;
            }
            terminate_task_by_signal(task, signal_number);
            return 2;
        }

        if (task->signal_context_depth >=
            TASK_LINUX_SIGNAL_CONTEXT_DEPTH)
        {
            terminate_task_by_signal(task, 11);
            return 2;
        }

        bool use_alternate_stack =
            (action.flags & TASK_LINUX_SA_ONSTACK) &&
            !(task->signal_altstack.flags & 2) &&
            !(task->signal_altstack.flags & 1);
        uint64_t stack_top = use_alternate_stack
            ? task->signal_altstack.stack_pointer +
                  task->signal_altstack.size
            : frame->user_rsp;
        if (stack_top < sizeof(task_linux_signal_frame_t) + 8)
        {
            terminate_task_by_signal(task, 11);
            return 2;
        }
        uint64_t frame_address =
            (stack_top - sizeof(task_linux_signal_frame_t) - 8) &
            ~0xFULL;
        frame_address += 8;
        if (!vmm_user_range_valid(
                task->address_space,
                frame_address,
                sizeof(task_linux_signal_frame_t),
                true))
        {
            terminate_task_by_signal(task, 11);
            return 2;
        }

        task_linux_signal_frame_t signal_frame = {0};
        signal_frame.return_address = action.restorer;
        int32_t info_header[3] = {signal_number, 0, 0};
        bytes_copy(signal_frame.siginfo, info_header, sizeof(info_header));
        signal_frame.context.stack = task->signal_altstack;
        save_signal_registers(signal_frame.context.registers, frame);
        signal_frame.context.signal_mask[0] = task->signal_mask;
        if (!write_address_space(
                task->address_space,
                frame_address,
                &signal_frame,
                sizeof(signal_frame)))
        {
            terminate_task_by_signal(task, 11);
            return 2;
        }

        task_linux_signal_context_t *saved =
            &task->signal_contexts[task->signal_context_depth++];
        saved->saved_frame = *frame;
        saved->frame_address = frame_address;
        saved->saved_mask = task->signal_mask;
        saved->saved_altstack = task->signal_altstack;
        if (use_alternate_stack)
            task->signal_altstack.flags |= 1;

        task->signal_mask |= action.mask;
        if (!(action.flags & 0x40000000ULL))
            task->signal_mask |= bit;
        task->signal_mask &= ~linux_unblockable_signals();
        if (action.flags & TASK_LINUX_SA_RESETHAND)
            task->signal_actions[signal_number - 1] =
                (task_linux_sigaction_t){0};

        frame->rdi = (uint64_t)signal_number;
        frame->rsi = frame_address +
            offsetof(task_linux_signal_frame_t, siginfo);
        frame->rdx = frame_address +
            offsetof(task_linux_signal_frame_t, context);
        frame->rip = action.handler;
        frame->user_rsp = frame_address;
        return 1;
    }
}

int task_linux_deliver_pending(irq_frame_t *frame)
{
    return current_task && current_task != idle_task
        ? deliver_task_signal(current_task, frame)
        : 0;
}

bool task_linux_signal_pending(void)
{
    return current_task && current_task != idle_task &&
           (current_task->pending_signals & ~current_task->signal_mask);
}

bool task_linux_sigreturn(irq_frame_t *frame)
{
    if (!current_task || current_task == idle_task || !frame ||
        !current_task->signal_context_depth ||
        frame->user_rsp < sizeof(uint64_t))
        return false;
    task_linux_signal_context_t *saved =
        &current_task->signal_contexts[
            current_task->signal_context_depth - 1];
    uint64_t frame_address = frame->user_rsp - sizeof(uint64_t);
    if (frame_address != saved->frame_address ||
        !task_user_range_valid(
            frame_address,
            sizeof(task_linux_signal_frame_t),
            false))
        return false;

    task_linux_signal_frame_t signal_frame;
    if (!task_copy_from_user(
            &signal_frame,
            frame_address,
            sizeof(signal_frame)))
        return false;
    uint64_t *registers = signal_frame.context.registers;
    uint64_t restored_rip = registers[16];
    uint64_t restored_rsp = registers[15];
    if (!restored_rip || !restored_rsp ||
        restored_rip >= 0x0000800000000000ULL ||
        restored_rsp >= 0x0000800000000000ULL)
        return false;

    *frame = saved->saved_frame;
    frame->r8 = registers[0];
    frame->r9 = registers[1];
    frame->r10 = registers[2];
    frame->r11 = registers[3];
    frame->r12 = registers[4];
    frame->r13 = registers[5];
    frame->r14 = registers[6];
    frame->r15 = registers[7];
    frame->rdi = registers[8];
    frame->rsi = registers[9];
    frame->rbp = registers[10];
    frame->rbx = registers[11];
    frame->rdx = registers[12];
    frame->rax = registers[13];
    frame->rcx = registers[14];
    frame->user_rsp = restored_rsp;
    frame->rip = restored_rip;
    frame->rflags = (registers[17] & 0xCD5) | 0x202;
    current_task->signal_mask =
        signal_frame.context.signal_mask[0] &
        ~linux_unblockable_signals();
    current_task->signal_altstack = saved->saved_altstack;
    bytes_zero(saved, sizeof(*saved));
    current_task->signal_context_depth--;
    return true;
}

uint64_t task_user_address_space(void)
{
    if (!current_task || current_task == idle_task)
        return 0;
    return current_task->address_space;
}

uint64_t task_linux_brk(uint64_t requested)
{
    if (!current_task || current_task == idle_task)
        return 0;
    if (!current_task->linux_brk_initialized)
    {
        current_task->linux_brk_initialized = true;
        current_task->linux_brk_current = TASK_LINUX_BRK_BASE;
        current_task->linux_brk_mapped_end = TASK_LINUX_BRK_BASE;
        current_task->linux_brk_allocation_slot = TASK_MAX_ALLOCS;
    }

    uint64_t current = current_task->linux_brk_current;
    if (!requested)
        return current;
    if (requested < TASK_LINUX_BRK_BASE ||
        requested > TASK_LINUX_BRK_LIMIT ||
        requested > UINT64_MAX - (VMM_PAGE_SIZE - 1))
        return current;

    uint64_t new_mapped_end =
        (requested + VMM_PAGE_SIZE - 1) & ~(VMM_PAGE_SIZE - 1);
    uint64_t old_mapped_end = current_task->linux_brk_mapped_end;

    if (new_mapped_end > old_mapped_end)
    {
        uint32_t slot = current_task->linux_brk_allocation_slot;
        if (slot == TASK_MAX_ALLOCS)
        {
            for (slot = 0; slot < TASK_MAX_ALLOCS; slot++)
                if (!current_task->allocations[slot].address)
                    break;
            if (slot == TASK_MAX_ALLOCS)
                return current;
        }

        uint64_t mapped_end = old_mapped_end;
        while (mapped_end < new_mapped_end)
        {
            if (!allocate_user_page(
                    current_task->address_space,
                    mapped_end,
                    0x3))
            {
                while (mapped_end > old_mapped_end)
                {
                    mapped_end -= VMM_PAGE_SIZE;
                    uint64_t physical = vmm_translate_in(
                        current_task->address_space,
                        mapped_end);
                    if (vmm_unmap_page_in(
                            current_task->address_space,
                            mapped_end) &&
                        physical)
                        pmm_free_page(physical);
                }
                return current;
            }
            mapped_end += VMM_PAGE_SIZE;
        }

        current_task->linux_brk_allocation_slot = slot;
        current_task->allocations[slot] = (task_allocation_t){
            .address = TASK_LINUX_BRK_BASE,
            .pages =
                (new_mapped_end - TASK_LINUX_BRK_BASE) / VMM_PAGE_SIZE
        };
        current_task->linux_brk_mapped_end = new_mapped_end;
    }
    else if (new_mapped_end < old_mapped_end)
    {
        for (uint64_t address = new_mapped_end;
             address < old_mapped_end;
             address += VMM_PAGE_SIZE)
        {
            if (!vmm_translate_in(current_task->address_space, address))
                return current;
        }
        for (uint64_t address = new_mapped_end;
             address < old_mapped_end;
             address += VMM_PAGE_SIZE)
        {
            uint64_t physical = vmm_translate_in(
                current_task->address_space,
                address);
            if (!vmm_unmap_page_in(
                    current_task->address_space,
                    address) ||
                !pmm_free_page(physical))
                return current;
        }

        current_task->linux_brk_mapped_end = new_mapped_end;
        if (new_mapped_end == TASK_LINUX_BRK_BASE)
        {
            uint32_t slot = current_task->linux_brk_allocation_slot;
            if (slot < TASK_MAX_ALLOCS)
                current_task->allocations[slot] =
                    (task_allocation_t){0};
            current_task->linux_brk_allocation_slot = TASK_MAX_ALLOCS;
        }
        else
        {
            uint32_t slot = current_task->linux_brk_allocation_slot;
            if (slot < TASK_MAX_ALLOCS)
                current_task->allocations[slot].pages =
                    (new_mapped_end - TASK_LINUX_BRK_BASE) /
                    VMM_PAGE_SIZE;
        }
    }

    current_task->linux_brk_current = requested;
    return requested;
}

int64_t task_linux_set_tid_address(uint64_t address)
{
    if (!current_task || current_task == idle_task)
        return -SYSCALL_EINVAL;
    if (address &&
        !task_user_range_valid(address, sizeof(uint32_t), true))
        return -SYSCALL_EFAULT;
    current_task->clear_tid_address = address;
    return (int64_t)current_task->pid;
}

bool task_linux_clear_tid_address(void)
{
    if (!current_task || current_task == idle_task ||
        !current_task->clear_tid_address)
        return true;
    uint32_t cleared = 0;
    bool success = task_copy_to_user(
        current_task->clear_tid_address,
        &cleared,
        sizeof(cleared));
    current_task->clear_tid_address = 0;
    return success;
}

int64_t task_linux_set_robust_list(uint64_t head, uint64_t length)
{
    if (!current_task || current_task == idle_task)
        return -SYSCALL_EINVAL;
    if (length != 24)
        return -SYSCALL_EINVAL;
    if (!task_user_range_valid(head, length, false))
        return -SYSCALL_EFAULT;
    current_task->robust_list_head = head;
    current_task->robust_list_length = length;
    return 0;
}

int64_t task_set_user_segment_base(bool gs, uint64_t base)
{
    if (!current_task || current_task == idle_task)
        return -SYSCALL_EINVAL;
    if (base >= 0x0000800000000000ULL)
        return -SYSCALL_EINVAL;
    if (gs)
    {
        current_task->user_gs_base = base;
        write_msr(0xC0000101, base);
    }
    else
    {
        current_task->user_fs_base = base;
        write_msr(0xC0000100, base);
    }
    return 0;
}

uint64_t task_get_user_segment_base(bool gs)
{
    if (!current_task || current_task == idle_task)
        return 0;
    return gs ? current_task->user_gs_base : current_task->user_fs_base;
}

static const char *task_state_name(task_state_t state)
{
    switch (state)
    {
        case TASK_READY: return "Ready";
        case TASK_RUNNING: return "Running";
        case TASK_IDLE: return "Idle";
        case TASK_ZOMBIE: return "Zombie";
        case TASK_SLEEPING: return "Sleeping";
        case TASK_WAITING: return "Waiting";
        case TASK_VFORK_WAIT: return "Vfork";
        default: return "Unused";
    }
}

uint32_t task_count(void)
{
    uint32_t count = 0;
    for (uint32_t i = 0; i < TASK_LIMIT; i++)
    {
        if (tasks[i].state == TASK_READY ||
            tasks[i].state == TASK_RUNNING ||
            tasks[i].state == TASK_SLEEPING ||
            tasks[i].state == TASK_WAITING ||
            tasks[i].state == TASK_VFORK_WAIT)
            count++;
    }
    return count;
}

bool task_get_info(uint32_t index, task_info_t *info)
{
    if (!info)
        return false;

    uint32_t active_index = 0;
    for (uint32_t i = 0; i < TASK_LIMIT; i++)
    {
        task_t *task = &tasks[i];
        if (task->state != TASK_READY &&
            task->state != TASK_RUNNING &&
            task->state != TASK_SLEEPING &&
            task->state != TASK_WAITING &&
            task->state != TASK_VFORK_WAIT)
            continue;

        if (active_index++ != index)
            continue;

        info->pid = task->pid;
        info->parent_pid = task->parent_pid;

        const char *state = task_state_name(task->state);
        uint32_t character = 0;
        while (state[character] && character + 1 < sizeof(info->state))
        {
            info->state[character] = state[character];
            character++;
        }
        info->state[character] = '\0';
        return true;
    }

    return false;
}

bool task_user_range_valid(
    uint64_t address,
    uint64_t size,
    bool writable
)
{
    return current_task &&
           current_task != idle_task &&
           vmm_user_range_valid(
               current_task->address_space,
               address,
               size,
               writable
           );
}

bool task_copy_from_user(void *destination, uint64_t source, uint64_t size)
{
    if ((!destination && size) ||
        !task_user_range_valid(source, size, false))
        return false;

    uint8_t *output = destination;
    while (size)
    {
        uint64_t physical =
            vmm_translate_in(current_task->address_space, source);
        if (!physical)
            return false;
        const uint8_t *input = paging_phys_to_virt(physical);
        if (!input)
            return false;

        uint64_t amount =
            VMM_PAGE_SIZE - (source & (VMM_PAGE_SIZE - 1));
        if (amount > size)
            amount = size;
        bytes_copy(output, input, amount);
        output += amount;
        source += amount;
        size -= amount;
    }
    return true;
}

bool task_copy_to_user(uint64_t destination, const void *source, uint64_t size)
{
    if ((!source && size) ||
        !task_user_range_valid(destination, size, true))
        return false;

    const uint8_t *input = source;
    while (size)
    {
        uint64_t physical =
            vmm_translate_in(current_task->address_space, destination);
        if (!physical)
            return false;
        uint8_t *output = paging_phys_to_virt(physical);
        if (!output)
            return false;

        uint64_t amount =
            VMM_PAGE_SIZE - (destination & (VMM_PAGE_SIZE - 1));
        if (amount > size)
            amount = size;
        bytes_copy(output, input, amount);
        input += amount;
        destination += amount;
        size -= amount;
    }
    return true;
}

uint64_t task_allocate_user(uint64_t size)
{
    if (!current_task || current_task == idle_task ||
        size == 0 || size > UINT64_MAX - (VMM_PAGE_SIZE - 1))
        return 0;

    int64_t address = task_map_user(0, size, 0x3);
    return address < 0 ? 0 : (uint64_t)address;
}

static bool user_range_unmapped(uint64_t address, uint64_t pages)
{
    uint64_t end = address + pages * VMM_PAGE_SIZE;
    for (uint32_t i = 0; i < TASK_MAX_ALLOCS; i++)
    {
        const task_allocation_t *allocation =
            &current_task->allocations[i];
        if (!allocation->address)
            continue;
        uint64_t allocation_end =
            allocation->address + allocation->pages * VMM_PAGE_SIZE;
        if (address < allocation_end && allocation->address < end)
            return false;
    }
    return true;
}

static task_shm_segment_t *find_shared_segment(int32_t id)
{
    for (uint32_t i = 0; i < TASK_SHM_LIMIT; i++)
        if (shared_segments[i].used && shared_segments[i].id == id)
            return &shared_segments[i];
    return NULL;
}

static void destroy_shared_segment(task_shm_segment_t *segment)
{
    if (!segment || !segment->used)
        return;
    for (uint64_t i = 0; i < segment->page_count; i++)
        if (segment->physical_pages[i])
            pmm_free_page(segment->physical_pages[i]);
    kfree(segment->physical_pages);
    bytes_zero(segment, sizeof(*segment));
}

static void release_task_shared_segments(task_t *task)
{
    if (!task)
        return;
    for (uint32_t i = 0; i < TASK_MAX_ALLOCS; i++)
    {
        int32_t id = task->allocations[i].shared_segment_id;
        if (id <= 0)
            continue;
        task_shm_segment_t *segment = find_shared_segment(id);
        if (!segment)
            continue;
        if (segment->attachments)
            segment->attachments--;
        if (segment->removed && !segment->attachments)
            destroy_shared_segment(segment);
        task->allocations[i].shared_segment_id = 0;
    }
}

static bool clone_task_shared_segments(task_t *parent, task_t *child)
{
    for (uint32_t i = 0; i < TASK_MAX_ALLOCS; i++)
    {
        int32_t id = parent->allocations[i].shared_segment_id;
        if (id <= 0)
            continue;
        task_shm_segment_t *segment = find_shared_segment(id);
        if (!segment || segment->attachments == UINT64_MAX)
            return false;
    }

    bytes_copy(
        child->allocations,
        parent->allocations,
        sizeof(child->allocations));
    for (uint32_t i = 0; i < TASK_MAX_ALLOCS; i++)
    {
        task_shm_segment_t *segment = find_shared_segment(
            child->allocations[i].shared_segment_id);
        if (segment)
            segment->attachments++;
    }
    return true;
}

int64_t task_shm_get(int32_t key, uint64_t size, uint32_t flags)
{
    const uint32_t ipc_create = 01000;
    const uint32_t ipc_exclusive = 02000;
    const uint32_t allowed_flags = 0777 | ipc_create | ipc_exclusive;
    if (flags & ~allowed_flags)
        return -SYSCALL_EINVAL;

    task_shm_segment_t *existing = NULL;
    if (key != 0)
    {
        for (uint32_t i = 0; i < TASK_SHM_LIMIT; i++)
            if (shared_segments[i].used &&
                !shared_segments[i].removed &&
                shared_segments[i].key == key)
            {
                existing = &shared_segments[i];
                break;
            }
    }
    if (existing)
    {
        if ((flags & ipc_create) && (flags & ipc_exclusive))
            return -SYSCALL_EEXIST;
        if (size > existing->size)
            return -SYSCALL_EINVAL;
        return existing->id;
    }
    if (key != 0 && !(flags & ipc_create))
        return -SYSCALL_ENOENT;
    if (!size || size > TASK_SHM_MAX_BYTES ||
        size > UINT64_MAX - (VMM_PAGE_SIZE - 1))
        return -SYSCALL_EINVAL;
    if (next_shared_segment_id <= 0 ||
        next_shared_segment_id == INT32_MAX)
        return -SYSCALL_ENOSPC;

    task_shm_segment_t *segment = NULL;
    for (uint32_t i = 0; i < TASK_SHM_LIMIT; i++)
        if (!shared_segments[i].used)
        {
            segment = &shared_segments[i];
            break;
        }
    if (!segment)
        return -SYSCALL_ENOSPC;

    uint64_t page_count =
        (size + VMM_PAGE_SIZE - 1) / VMM_PAGE_SIZE;
    if (page_count > SIZE_MAX / sizeof(uint64_t))
        return -SYSCALL_ENOMEM;
    uint64_t *physical_pages =
        kmalloc((size_t)(page_count * sizeof(uint64_t)));
    if (!physical_pages)
        return -SYSCALL_ENOMEM;
    bytes_zero(physical_pages, page_count * sizeof(uint64_t));

    uint64_t allocated = 0;
    for (; allocated < page_count; allocated++)
    {
        physical_pages[allocated] = pmm_alloc_page();
        if (!physical_pages[allocated])
            break;
        void *page = paging_phys_to_virt(physical_pages[allocated]);
        if (!page)
        {
            pmm_free_page(physical_pages[allocated]);
            physical_pages[allocated] = 0;
            break;
        }
        bytes_zero(page, VMM_PAGE_SIZE);
    }
    if (allocated != page_count)
    {
        while (allocated)
            pmm_free_page(physical_pages[--allocated]);
        kfree(physical_pages);
        return -SYSCALL_ENOMEM;
    }

    *segment = (task_shm_segment_t){
        .used = true,
        .id = next_shared_segment_id++,
        .key = key,
        .mode = flags & 0777,
        .size = size,
        .page_count = page_count,
        .physical_pages = physical_pages
    };
    return segment->id;
}

int64_t task_shm_attach(int32_t id, uint64_t hint, uint32_t flags)
{
    const uint32_t shm_read_only = 010000;
    const uint32_t shm_round = 020000;
    if (flags & ~(shm_read_only | shm_round))
        return -SYSCALL_EINVAL;
    task_shm_segment_t *segment = find_shared_segment(id);
    if (!segment)
        return -SYSCALL_EINVAL;
    if (!current_task || current_task == idle_task)
        return -SYSCALL_EINVAL;
    if (segment->attachments == UINT64_MAX)
        return -SYSCALL_ENOSPC;

    uint32_t slot = TASK_MAX_ALLOCS;
    for (uint32_t i = 0; i < TASK_MAX_ALLOCS; i++)
        if (!current_task->allocations[i].address)
        {
            slot = i;
            break;
        }
    if (slot == TASK_MAX_ALLOCS)
        return -SYSCALL_ENOMEM;

    uint64_t address = 0;
    if (hint)
    {
        if (hint & (VMM_PAGE_SIZE - 1))
        {
            if (!(flags & shm_round))
                return -SYSCALL_EINVAL;
            hint &= ~(VMM_PAGE_SIZE - 1);
        }
        if (hint < USER_ALLOC_BASE || hint >= USER_ALLOC_LIMIT ||
            segment->page_count >
                (USER_ALLOC_LIMIT - hint) / VMM_PAGE_SIZE ||
            !user_range_unmapped(hint, segment->page_count))
            return -SYSCALL_EINVAL;
        address = hint;
    }
    if (!address &&
        !find_user_mapping_range(
            USER_ALLOC_BASE,
            segment->page_count,
            &address))
        return -SYSCALL_ENOMEM;

    uint64_t mapped = 0;
    for (; mapped < segment->page_count; mapped++)
    {
        uint64_t map_flags = VMM_PRESENT | VMM_USER | VMM_SHARED;
        if (!(flags & shm_read_only))
            map_flags |= VMM_WRITABLE;
        if (paging_nx_supported())
            map_flags |= VMM_NO_EXECUTE;
        if (!vmm_map_page_in(
                current_task->address_space,
                address + mapped * VMM_PAGE_SIZE,
                segment->physical_pages[mapped],
                map_flags))
            break;
    }
    if (mapped != segment->page_count)
    {
        while (mapped)
        {
            mapped--;
            vmm_unmap_page_in(
                current_task->address_space,
                address + mapped * VMM_PAGE_SIZE);
        }
        return -SYSCALL_ENOMEM;
    }

    current_task->allocations[slot] = (task_allocation_t){
        .address = address,
        .pages = segment->page_count,
        .shared_segment_id = id,
        .shared_read_only = (flags & shm_read_only) != 0
    };
    segment->attachments++;
    return (int64_t)address;
}

int64_t task_shm_detach(uint64_t address)
{
    if (!current_task || current_task == idle_task || !address)
        return -SYSCALL_EINVAL;
    for (uint32_t i = 0; i < TASK_MAX_ALLOCS; i++)
    {
        task_allocation_t *allocation = &current_task->allocations[i];
        if (allocation->address != address ||
            allocation->shared_segment_id <= 0)
            continue;
        for (uint64_t page = 0; page < allocation->pages; page++)
            if (!vmm_translate_in(
                    current_task->address_space,
                    address + page * VMM_PAGE_SIZE))
                return -SYSCALL_EINVAL;
        for (uint64_t page = 0; page < allocation->pages; page++)
            if (!vmm_unmap_page_in(
                    current_task->address_space,
                    address + page * VMM_PAGE_SIZE))
                return -SYSCALL_EINVAL;

        int32_t id = allocation->shared_segment_id;
        *allocation = (task_allocation_t){0};
        task_shm_segment_t *segment = find_shared_segment(id);
        if (!segment)
            return -SYSCALL_EINVAL;
        if (segment->attachments)
            segment->attachments--;
        if (segment->removed && !segment->attachments)
            destroy_shared_segment(segment);
        return 0;
    }
    return -SYSCALL_EINVAL;
}

int64_t task_shm_remove(int32_t id)
{
    task_shm_segment_t *segment = find_shared_segment(id);
    if (!segment)
        return -SYSCALL_EINVAL;
    if (segment->removed)
        return -SYSCALL_EIDRM;
    segment->removed = true;
    if (!segment->attachments)
        destroy_shared_segment(segment);
    return 0;
}

int64_t task_shm_stat(int32_t id, task_shm_info_t *info)
{
    if (!info)
        return -SYSCALL_EINVAL;
    task_shm_segment_t *segment = find_shared_segment(id);
    if (!segment)
        return -SYSCALL_EINVAL;
    *info = (task_shm_info_t){
        .size = segment->size,
        .attachments = segment->attachments,
        .key = segment->key,
        .mode = segment->mode,
        .removed = segment->removed
    };
    return 0;
}

static bool find_user_mapping_range(
    uint64_t start,
    uint64_t pages,
    uint64_t *address
)
{
    uint64_t bytes = pages * VMM_PAGE_SIZE;
    for (uint64_t candidate = start;
         candidate <= USER_ALLOC_LIMIT - bytes;)
    {
        uint64_t next_candidate = candidate;
        bool available = true;
        for (uint32_t i = 0; i < TASK_MAX_ALLOCS; i++)
        {
            const task_allocation_t *allocation =
                &current_task->allocations[i];
            if (!allocation->address)
                continue;
            uint64_t allocation_end =
                allocation->address +
                allocation->pages * VMM_PAGE_SIZE;
            if (candidate < allocation_end &&
                allocation->address < candidate + bytes)
            {
                available = false;
                if (allocation_end > next_candidate)
                    next_candidate = allocation_end;
            }
        }
        if (available)
        {
            *address = candidate;
            return true;
        }
        if (next_candidate <= candidate)
            return false;
        candidate = next_candidate;
    }
    return false;
}

int64_t task_map_user(
    uint64_t hint,
    uint64_t size,
    uint64_t protection
)
{
    if (!current_task || current_task == idle_task)
        return -SYSCALL_EINVAL;
    if (!size || size > UINT64_MAX - (VMM_PAGE_SIZE - 1) ||
        (protection & ~0x7ULL) || protection == 0)
        return -SYSCALL_EINVAL;

    uint64_t pages = (size + VMM_PAGE_SIZE - 1) / VMM_PAGE_SIZE;
    uint64_t bytes = pages * VMM_PAGE_SIZE;
    if (bytes > USER_ALLOC_LIMIT - USER_ALLOC_BASE)
        return -SYSCALL_ENOMEM;

    uint32_t slot = TASK_MAX_ALLOCS;
    for (uint32_t i = 0; i < TASK_MAX_ALLOCS; i++)
    {
        if (!current_task->allocations[i].address)
        {
            slot = i;
            break;
        }
    }
    if (slot == TASK_MAX_ALLOCS)
        return -SYSCALL_ENOMEM;

    uint64_t address = 0;
    if (hint >= USER_ALLOC_BASE && hint < USER_ALLOC_LIMIT)
    {
        uint64_t aligned_hint =
            (hint + VMM_PAGE_SIZE - 1) & ~(VMM_PAGE_SIZE - 1);
        if (aligned_hint >= hint && aligned_hint <= USER_ALLOC_LIMIT - bytes &&
            user_range_unmapped(aligned_hint, pages))
            address = aligned_hint;
    }
    if (!address &&
        !find_user_mapping_range(USER_ALLOC_BASE, pages, &address))
        return -SYSCALL_ENOMEM;

    uint64_t mapped = 0;
    for (; mapped < pages; mapped++)
    {
        if (!allocate_user_page(
                current_task->address_space,
                address + mapped * VMM_PAGE_SIZE,
                protection))
            break;
    }
    if (mapped != pages)
    {
        while (mapped)
        {
            mapped--;
            uint64_t va = address + mapped * VMM_PAGE_SIZE;
            uint64_t pa = vmm_translate_in(
                current_task->address_space, va);
            if (vmm_unmap_page_in(current_task->address_space, va) && pa)
                pmm_free_page(pa);
        }
        return -SYSCALL_ENOMEM;
    }

    current_task->allocations[slot].address = address;
    current_task->allocations[slot].pages = pages;
    return (int64_t)address;
}

int64_t task_unmap_user(uint64_t address, uint64_t size)
{
    if (!current_task || current_task == idle_task || !address ||
        !size || address % VMM_PAGE_SIZE ||
        size > UINT64_MAX - (VMM_PAGE_SIZE - 1))
        return -SYSCALL_EINVAL;

    uint64_t pages = (size + VMM_PAGE_SIZE - 1) / VMM_PAGE_SIZE;
    uint64_t bytes = pages * VMM_PAGE_SIZE;
    if (address > UINT64_MAX - bytes)
        return -SYSCALL_EINVAL;

    uint64_t end = address + bytes;
    uint32_t slot = TASK_MAX_ALLOCS;
    for (uint32_t i = 0; i < TASK_MAX_ALLOCS; i++)
    {
        const task_allocation_t *allocation =
            &current_task->allocations[i];
        uint64_t allocation_end = allocation->address +
            allocation->pages * VMM_PAGE_SIZE;
        if (allocation->address && address >= allocation->address &&
            end <= allocation_end)
        {
            slot = i;
            break;
        }
    }
    if (slot == TASK_MAX_ALLOCS)
        return -SYSCALL_EINVAL;

    task_allocation_t *allocation = &current_task->allocations[slot];
    uint64_t allocation_end =
        allocation->address + allocation->pages * VMM_PAGE_SIZE;
    if (allocation->shared_segment_id > 0)
    {
        if (address != allocation->address || end != allocation_end)
            return -SYSCALL_EINVAL;
        return task_shm_detach(address);
    }
    bool split = address > allocation->address && end < allocation_end;
    uint32_t split_slot = TASK_MAX_ALLOCS;
    if (split)
    {
        for (uint32_t i = 0; i < TASK_MAX_ALLOCS; i++)
        {
            if (!current_task->allocations[i].address)
            {
                split_slot = i;
                break;
            }
        }
        if (split_slot == TASK_MAX_ALLOCS)
            return -SYSCALL_ENOMEM;
    }

    for (uint64_t page = 0; page < pages; page++)
    {
        uint64_t va = address + page * VMM_PAGE_SIZE;
        if (!vmm_translate_in(current_task->address_space, va))
            return -SYSCALL_EINVAL;
    }
    for (uint64_t page = 0; page < pages; page++)
    {
        uint64_t va = address + page * VMM_PAGE_SIZE;
        uint64_t pa = vmm_translate_in(current_task->address_space, va);
        if (!vmm_unmap_page_in(current_task->address_space, va) ||
            !pmm_free_page(pa))
            return -SYSCALL_EINVAL;
    }

    if (address == allocation->address && end == allocation_end)
    {
        *allocation = (task_allocation_t){0};
    }
    else if (address == allocation->address)
    {
        allocation->address = end;
        allocation->pages -= pages;
    }
    else if (end == allocation_end)
    {
        allocation->pages -= pages;
    }
    else
    {
        uint64_t trailing_pages = (allocation_end - end) / VMM_PAGE_SIZE;
        current_task->allocations[split_slot] = (task_allocation_t){
            .address = end,
            .pages = trailing_pages
        };
        allocation->pages =
            (address - allocation->address) / VMM_PAGE_SIZE;
    }
    return 0;
}

int64_t task_protect_user(
    uint64_t address,
    uint64_t size,
    uint64_t protection
)
{
    if (!current_task || current_task == idle_task || !address ||
        !size || address % VMM_PAGE_SIZE ||
        size > UINT64_MAX - (VMM_PAGE_SIZE - 1) ||
        (protection & ~0x7ULL))
        return -SYSCALL_EINVAL;

    uint64_t pages = (size + VMM_PAGE_SIZE - 1) / VMM_PAGE_SIZE;
    uint64_t bytes = pages * VMM_PAGE_SIZE;
    if (address > UINT64_MAX - bytes)
        return -SYSCALL_EINVAL;
    uint64_t end = address + bytes;

    bool covered = false;
    for (uint32_t i = 0; i < TASK_MAX_ALLOCS; i++)
    {
        const task_allocation_t *allocation =
            &current_task->allocations[i];
        if (!allocation->address)
            continue;
        uint64_t allocation_end =
            allocation->address + allocation->pages * VMM_PAGE_SIZE;
        if (address >= allocation->address && end <= allocation_end)
        {
            if (allocation->shared_read_only && (protection & 0x2))
                return -SYSCALL_EACCES;
            covered = true;
            break;
        }
    }
    if (!covered)
        return -SYSCALL_EINVAL;

    for (uint64_t page = 0; page < pages; page++)
    {
        uint64_t virtual_address = address + page * VMM_PAGE_SIZE;
        if (!vmm_translate_in(
                current_task->address_space, virtual_address))
            return -SYSCALL_EINVAL;
    }

    uint64_t flags = 0;
    if (protection != 0)
        flags |= VMM_USER;
    if (protection & 0x2)
        flags |= VMM_WRITABLE;
    if (!(protection & 0x4) && paging_nx_supported())
        flags |= VMM_NO_EXECUTE;

    for (uint64_t page = 0; page < pages; page++)
    {
        uint64_t virtual_address = address + page * VMM_PAGE_SIZE;
        if (!vmm_protect_page_in(
                current_task->address_space,
                virtual_address,
                flags))
            return -SYSCALL_EINVAL;
    }
    return 0;
}

bool task_free_user(uint64_t address)
{
    if (!current_task || current_task == idle_task || !address)
        return false;

    for (uint32_t i = 0; i < TASK_MAX_ALLOCS; i++)
    {
        task_allocation_t *allocation =
            &current_task->allocations[i];

        if (allocation->address != address)
            continue;
        if (allocation->shared_segment_id > 0)
            return false;

        for (uint64_t page = 0; page < allocation->pages; page++)
        {
            uint64_t va = address + page * VMM_PAGE_SIZE;
            uint64_t pa = vmm_translate_in(
                current_task->address_space, va);

            if (!pa ||
                !vmm_unmap_page_in(current_task->address_space, va) ||
                !pmm_free_page(pa))
                return false;
        }

        allocation->address = 0;
        allocation->pages = 0;
        return true;
    }

    return false;
}

int64_t task_spawn_user(uint64_t entry)
{
    if (!current_task || current_task == idle_task ||
        !vmm_user_address_executable(
            current_task->address_space, entry))
        return -SYSCALL_EINVAL;

    task_t *task = allocate_task_slot();
    if (!task)
        return -SYSCALL_ENOMEM;

    task->address_space =
        vmm_clone_address_space(current_task->address_space);
    if (!task->address_space)
        goto fail;

    if (!allocate_kernel_stack(task) ||
        !kpti_map_address_space(
            task->address_space,
            (uint64_t)(uintptr_t)task->kernel_stack,
            TASK_KERNEL_STACK_SIZE) ||
        !map_user_stack(task->address_space, true))
        goto fail;

    task->pid = next_pid++;
    task->parent_pid = current_task->pid;
    task->real_uid = current_task->real_uid;
    task->effective_uid = current_task->effective_uid;
    task->saved_uid = current_task->saved_uid;
    task->real_gid = current_task->real_gid;
    task->effective_gid = current_task->effective_gid;
    task->saved_gid = current_task->saved_gid;
    task->supplementary_group_count =
        current_task->supplementary_group_count;
    bytes_copy(
        task->supplementary_groups,
        current_task->supplementary_groups,
        sizeof(task->supplementary_groups));
    bytes_copy(
        task->root_directory,
        current_task->root_directory,
        sizeof(task->root_directory));
    task->terminal_input_pid = current_task->terminal_input_pid;
    task->state = TASK_READY;

    if (!clone_task_shared_segments(current_task, task))
        goto fail;
    for (uint32_t i = 0; i < TASK_MAX_FILES; i++)
    {
        if (current_task->files[i].used &&
            !current_task->files[i].is_socket &&
            !current_task->files[i].is_eventfd &&
            !current_task->files[i].is_epoll)
        {
            task->files[i] = current_task->files[i];
            task->files[i].used = false;
            if (!vfs_clone_file(
                    &task->files[i].file,
                    &current_task->files[i].file))
                goto fail;
            task->files[i].used = true;
        }
    }

    task->frame = make_user_frame(task, entry, 0);
    return (int64_t)task->pid;

fail:
    release_task_shared_segments(task);
    for (uint32_t i = 0; i < TASK_MAX_FILES; i++)
    {
        if (task->files[i].used &&
            !task->files[i].is_socket &&
            !task->files[i].is_eventfd &&
            !task->files[i].is_epoll)
            vfs_close_file(&task->files[i].file);
        release_local_socket(&task->files[i]);
        release_unix_listener(&task->files[i]);
    }
    if (task->address_space)
        vmm_destroy_address_space(task->address_space);
    if (task->kernel_stack)
        kfree(task->kernel_stack);
    bytes_zero(task, sizeof(*task));
    return -SYSCALL_ENOMEM;
}

static bool clone_task_descriptors(task_t *child)
{
    for (uint32_t i = 0; i < TASK_MAX_FILES + 3; i++)
    {
        task_file_t *source = i < 3
            ? &current_task->standard_files[i]
            : &current_task->files[i - 3];
        task_file_t *destination = i < 3
            ? &child->standard_files[i]
            : &child->files[i - 3];
        if (!source->used)
            continue;

        *destination = *source;
        destination->used = false;
        if (source->is_socket)
        {
            if (!retain_unix_listener(source))
                return false;
            if (source->socket_connection < TASK_MAX_LOCAL_CONNECTIONS)
            {
                task_local_connection_t *connection =
                    &local_connections[source->socket_connection];
                uint8_t side = source->socket_side;
                if (!connection->used ||
                    connection->open_references[side] == UINT32_MAX)
                {
                    release_unix_listener(destination);
                    return false;
                }
                connection->open_references[side]++;
                connection->open_ends |= (uint8_t)(1U << side);
            }
        }
        else if (!source->is_eventfd &&
                 !source->is_epoll &&
                 !source->is_standard &&
                 !vfs_clone_file(
                     &destination->file,
                     &source->file))
            return false;
        destination->used = true;
    }
    for (uint32_t i = 0; i < 3; i++)
        child->standard_closed[i] = current_task->standard_closed[i];
    return true;
}

int64_t task_linux_clone(
    irq_frame_t *frame,
    uint64_t child_stack,
    uint64_t parent_tid,
    uint64_t child_tid,
    uint64_t tls,
    bool set_tls,
    bool parent_settid,
    bool child_settid,
    bool child_cleartid,
    bool vfork
)
{
    if (!current_task || current_task == idle_task || !frame)
        return -SYSCALL_EINVAL;
    if (set_tls && tls >= 0x0000800000000000ULL)
        return -SYSCALL_EINVAL;
    if (parent_settid &&
        !task_user_range_valid(parent_tid, sizeof(uint32_t), true))
        return -SYSCALL_EFAULT;
    if (child_stack &&
        (child_stack >= 0x0000800000000000ULL ||
         !task_user_range_valid(child_stack - 1, 1, true)))
        return -SYSCALL_EFAULT;

    task_t *child = allocate_task_slot();
    if (!child)
        return -SYSCALL_ENOMEM;
    int64_t failure = -SYSCALL_ENOMEM;
    child->address_space =
        vmm_clone_address_space(current_task->address_space);
    if (!child->address_space || !allocate_kernel_stack(child) ||
        !kpti_map_address_space(
            child->address_space,
            (uint64_t)(uintptr_t)child->kernel_stack,
            TASK_KERNEL_STACK_SIZE))
        goto failed;

    child->pid = next_pid++;
    child->parent_pid = current_task->pid;
    child->real_uid = current_task->real_uid;
    child->effective_uid = current_task->effective_uid;
    child->saved_uid = current_task->saved_uid;
    child->real_gid = current_task->real_gid;
    child->effective_gid = current_task->effective_gid;
    child->saved_gid = current_task->saved_gid;
    child->supplementary_group_count =
        current_task->supplementary_group_count;
    bytes_copy(
        child->supplementary_groups,
        current_task->supplementary_groups,
        sizeof(child->supplementary_groups));
    bytes_copy(
        child->root_directory,
        current_task->root_directory,
        sizeof(child->root_directory));
    child->terminal_input_pid = current_task->terminal_input_pid;
    child->linux_waitable = true;
    child->linux_exit_status = 0;
    child->linux_brk_initialized =
        current_task->linux_brk_initialized;
    child->linux_brk_current = current_task->linux_brk_current;
    child->linux_brk_mapped_end =
        current_task->linux_brk_mapped_end;
    child->linux_brk_allocation_slot =
        current_task->linux_brk_allocation_slot;
    child->user_fs_base = set_tls ? tls : current_task->user_fs_base;
    child->user_gs_base = current_task->user_gs_base;
    child->robust_list_head = current_task->robust_list_head;
    child->robust_list_length = current_task->robust_list_length;
    bytes_copy(
        child->signal_actions,
        current_task->signal_actions,
        sizeof(child->signal_actions));
    child->signal_mask = current_task->signal_mask;
    child->signal_altstack = current_task->signal_altstack;
    bytes_copy(
        child->signal_contexts,
        current_task->signal_contexts,
        sizeof(child->signal_contexts));
    child->signal_context_depth = current_task->signal_context_depth;
    bytes_copy(
        child->resource_limits,
        current_task->resource_limits,
        sizeof(child->resource_limits));
    if (!clone_task_shared_segments(current_task, child))
        goto failed;
    if (!clone_task_descriptors(child))
        goto failed;

    irq_frame_t *child_frame =
        (irq_frame_t *)(uintptr_t)(
            child->kernel_stack_top - sizeof(irq_frame_t));
    bytes_copy(child_frame, frame, sizeof(*child_frame));
    child_frame->rax = 0;
    if (child_stack)
        child_frame->user_rsp = child_stack;
    child->frame = child_frame;
    if ((child_settid || child_cleartid) &&
        !vmm_user_range_valid(
            child->address_space,
            child_tid,
            sizeof(uint32_t),
            true))
    {
        failure = -SYSCALL_EFAULT;
        goto failed;
    }
    if (child_settid &&
        !write_address_space(
            child->address_space,
            child_tid,
            &child->pid,
            sizeof(uint32_t)))
        goto failed;
    if (parent_settid &&
        !task_copy_to_user(parent_tid, &child->pid, sizeof(uint32_t)))
    {
        failure = -SYSCALL_EFAULT;
        goto failed;
    }
    if (child_cleartid)
        child->clear_tid_address = child_tid;

    child->vfork_child = vfork;
    child->vfork_parent_pid = vfork ? current_task->pid : 0;
    child->state = TASK_READY;
    if (vfork)
        current_task->state = TASK_VFORK_WAIT;
    return (int64_t)child->pid;

failed:
    release_task(child);
    return failure;
}

void task_linux_set_exit_status(int status)
{
    if (current_task && current_task != idle_task)
    {
        current_task->linux_terminated_by_signal = false;
        current_task->linux_term_signal = 0;
        current_task->linux_exit_status = status;
    }
}

int64_t task_linux_wait4(
    int64_t pid,
    uint64_t status_address,
    uint64_t usage_address,
    bool nohang,
    irq_frame_t *frame
)
{
    if (!current_task || current_task == idle_task || !frame)
        return -SYSCALL_EINVAL;
    if (pid != -1 && pid <= 0)
        return -SYSCALL_EINVAL;
    if ((status_address &&
         !task_user_range_valid(status_address, sizeof(int32_t), true)) ||
        (usage_address &&
         !task_user_range_valid(usage_address, 144, true)))
        return -SYSCALL_EFAULT;

    task_t *child = find_waitable_zombie(current_task, pid);
    if (child)
    {
        if (!write_wait_result(
                current_task,
                child,
                status_address,
                usage_address))
            return -SYSCALL_EFAULT;
        child->linux_waited = true;
        return (int64_t)child->pid;
    }
    if (!task_has_waitable_child(current_task, pid))
        return -SYSCALL_ECHILD;
    if (nohang)
        return 0;

    current_task->wait_blocked = true;
    current_task->wait_target = pid;
    current_task->wait_status_address = status_address;
    current_task->wait_usage_address = usage_address;
    current_task->frame = frame;
    current_task->state = TASK_WAITING;
    return -SYSCALL_EINPROGRESS;
}

int64_t task_linux_sleep_until(uint64_t deadline, irq_frame_t *frame)
{
    if (!current_task || current_task == idle_task || !frame)
        return -SYSCALL_EINVAL;
    if (deadline <= timer_get_milliseconds())
        return 0;
    current_task->sleep_deadline = deadline;
    current_task->frame = frame;
    current_task->state = TASK_SLEEPING;
    return -SYSCALL_EINPROGRESS;
}

static int64_t task_spawn_elf_internal(
    const char *path,
    const char *argument,
    bool capture_output,
    bool terminal_session
);

int64_t task_spawn_elf(const char *path)
{
    return task_spawn_elf_internal(path, NULL, false, false);
}

int64_t task_spawn_elf_command(const char *path, const char *argument)
{
    return task_spawn_elf_internal(path, argument, true, false);
}

int64_t task_spawn_terminal(const char *path)
{
    return task_spawn_elf_internal(path, NULL, true, true);
}

int64_t task_spawn_tty_command(const char *path, const char *argument)
{
    return task_spawn_elf_internal(path, argument, false, false);
}

static int64_t task_spawn_elf_internal(
    const char *path,
    const char *argument,
    bool capture_output,
    bool terminal_session
)
{
    if (!current_task || current_task == idle_task || !path)
        return -SYSCALL_EINVAL;

    int64_t exec_access = vfs_check_exec(path);
    if (exec_access < 0)
        return exec_access;

    task_t *task = allocate_task_slot();
    if (!task)
        return -SYSCALL_ENOMEM;

    task->address_space = vmm_create_address_space();
    if (!task->address_space)
        goto fail;

    if (!allocate_kernel_stack(task) ||
        !kpti_map_address_space(
            task->address_space,
            (uint64_t)(uintptr_t)task->kernel_stack,
            TASK_KERNEL_STACK_SIZE))
        goto fail;

    uint64_t entry;
    int64_t result = elf_load_executable(
        task->address_space,
        path,
        &entry
    );
    if (result < 0)
    {
        if (task->address_space)
            vmm_destroy_address_space(task->address_space);
        if (task->kernel_stack)
            kfree(task->kernel_stack);
        bytes_zero(task, sizeof(*task));
        return result;
    }

    if (!map_user_stack(task->address_space, false))
        goto fail;

    uint64_t user_stack_pointer;
    if (!prepare_command_stack(
            task,
            path,
            argument,
            &user_stack_pointer))
        goto fail;

    task->pid = next_pid++;
    task->parent_pid = current_task->pid;
    task->real_uid = current_task->real_uid;
    task->effective_uid = current_task->effective_uid;
    task->saved_uid = current_task->saved_uid;
    task->real_gid = current_task->real_gid;
    task->effective_gid = current_task->effective_gid;
    task->saved_gid = current_task->saved_gid;
    task->supplementary_group_count =
        current_task->supplementary_group_count;
    bytes_copy(
        task->supplementary_groups,
        current_task->supplementary_groups,
        sizeof(task->supplementary_groups));
    bytes_copy(
        task->root_directory,
        current_task->root_directory,
        sizeof(task->root_directory));
    task->terminal_input_pid = terminal_session
        ? task->pid
        : current_task->terminal_input_pid;
    task->terminal_session = terminal_session;
    ext2_stat_t executable_info;
    if (vfs_stat(path, &executable_info))
    {
        if (executable_info.mode & 04000U)
        {
            task->effective_uid = executable_info.uid;
            task->saved_uid = executable_info.uid;
        }
        if (executable_info.mode & 02000U)
        {
            task->effective_gid = executable_info.gid;
            task->saved_gid = executable_info.gid;
        }
    }
    task->state = TASK_READY;
    task->capture_output = capture_output;
    task->frame = make_user_frame(task, entry, 0);
    task->frame->user_rsp = user_stack_pointer;
    return (int64_t)task->pid;

fail:
    if (task->address_space)
        vmm_destroy_address_space(task->address_space);
    if (task->kernel_stack)
        kfree(task->kernel_stack);
    bytes_zero(task, sizeof(*task));
    return -SYSCALL_ENOMEM;
}

static int64_t task_read_terminal_input(uint64_t buffer, uint64_t size)
{
    if (!current_task->terminal_input_pid)
        return -SYSCALL_ENOTSUP;

    task_t *terminal = task_by_pid(current_task->terminal_input_pid);
    if (!terminal || terminal->state == TASK_ZOMBIE)
        return 0;

    uint64_t received = 0;
    while (received < size && terminal->terminal_input_used)
    {
        char character =
            terminal->terminal_input[terminal->terminal_input_read];
        if (!task_copy_to_user(buffer + received, &character, 1))
            return received ? (int64_t)received : -SYSCALL_EFAULT;
        terminal->terminal_input_read =
            (terminal->terminal_input_read + 1) %
                TASK_TERMINAL_INPUT_SIZE;
        terminal->terminal_input_used--;
        received++;
    }
    return received ? (int64_t)received : -SYSCALL_EAGAIN;
}

int64_t task_write_terminal_input(
    uint64_t pid,
    uint64_t user_buffer,
    uint64_t size
)
{
    if (!current_task || current_task == idle_task || !pid)
        return -SYSCALL_EINVAL;
    if (!size)
        return 0;
    if (!task_user_range_valid(user_buffer, size, false))
        return -SYSCALL_EFAULT;

    task_t *terminal = task_by_pid(pid);
    if (!terminal || terminal->parent_pid != current_task->pid ||
        terminal->terminal_input_pid != terminal->pid ||
        terminal->state == TASK_ZOMBIE)
        return -SYSCALL_ECHILD;

    uint64_t accepted = 0;
    while (accepted < size &&
           terminal->terminal_input_used < TASK_TERMINAL_INPUT_SIZE)
    {
        char character;
        if (!task_copy_from_user(
                &character,
                user_buffer + accepted,
                sizeof(character)))
            return accepted ? (int64_t)accepted : -SYSCALL_EFAULT;
        terminal->terminal_input[terminal->terminal_input_write] = character;
        terminal->terminal_input_write =
            (terminal->terminal_input_write + 1) %
                TASK_TERMINAL_INPUT_SIZE;
        terminal->terminal_input_used++;
        accepted++;
    }
    return accepted ? (int64_t)accepted : -SYSCALL_EAGAIN;
}

int64_t task_read_task_output(uint64_t pid, uint64_t buffer, uint64_t size)
{
    if (!current_task || current_task == idle_task || !pid)
        return -SYSCALL_EINVAL;
    if (size > TASK_CHILD_OUTPUT_SIZE)
        size = TASK_CHILD_OUTPUT_SIZE;
    if (!task_user_range_valid(buffer, size, true))
        return -SYSCALL_EFAULT;

    task_t *child = task_by_pid(pid);
    if (!child || child->parent_pid != current_task->pid ||
        !child->terminal_session)
        return -SYSCALL_ECHILD;

    uint64_t received = 0;
    while (received < size && child->own_output_used)
    {
        char character = child->own_output[child->own_output_read];
        if (!task_copy_to_user(buffer + received, &character, 1))
            return received ? (int64_t)received : -SYSCALL_EFAULT;
        child->own_output_read =
            (child->own_output_read + 1) % TASK_CHILD_OUTPUT_SIZE;
        child->own_output_used--;
        received++;
    }
    return (int64_t)received;
}

static void task_terminate_tree(task_t *task)
{
    if (!task || task->state == TASK_UNUSED || task->state == TASK_ZOMBIE)
        return;
    for (uint32_t i = 0; i < TASK_LIMIT; i++)
    {
        task_t *child = &tasks[i];
        if (child->parent_pid == task->pid &&
            child->state != TASK_UNUSED &&
            child->state != TASK_ZOMBIE)
            task_terminate_tree(child);
    }
    task->state = TASK_ZOMBIE;
}

int64_t task_terminate_child(uint64_t pid)
{
    if (!current_task || current_task == idle_task || !pid)
        return -SYSCALL_EINVAL;
    task_t *child = task_by_pid(pid);
    if (!child || child->parent_pid != current_task->pid ||
        child == current_task)
        return -SYSCALL_ECHILD;
    task_terminate_tree(child);
    return 0;
}

int64_t task_linux_execve(
    const char *path,
    const char *const *arguments,
    uint64_t argument_count,
    const char *const *environment,
    uint64_t environment_count
)
{
    if (!current_task || current_task == idle_task || !path ||
        argument_count > 32 || environment_count > 32 ||
        (argument_count && !arguments) ||
        (environment_count && !environment))
        return -SYSCALL_EINVAL;

    vmm_address_space_t address_space = vmm_create_address_space();
    if (!address_space)
        return -SYSCALL_ENOMEM;
    if (!kpti_map_address_space(
            address_space,
            (uint64_t)(uintptr_t)current_task->kernel_stack,
            TASK_KERNEL_STACK_SIZE))
    {
        vmm_destroy_address_space(address_space);
        return -SYSCALL_ENOMEM;
    }

    uint64_t entry;
    int64_t result = elf_load_executable(address_space, path, &entry);
    if (result < 0)
    {
        vmm_destroy_address_space(address_space);
        return result;
    }
    if (!map_user_stack(address_space, false))
    {
        vmm_destroy_address_space(address_space);
        return -SYSCALL_ENOMEM;
    }

    uint64_t stack_pointer;
    if (!prepare_linux_exec_stack(
            address_space,
            arguments,
            argument_count,
            environment,
            environment_count,
            entry,
            &stack_pointer))
    {
        vmm_destroy_address_space(address_space);
        return -SYSCALL_E2BIG;
    }

    vmm_address_space_t old_address_space = current_task->address_space;
    current_task->address_space = address_space;
    current_task->frame = make_user_frame(current_task, entry, 0);
    current_task->frame->user_rsp = stack_pointer;
    current_task->frame->rdi = argument_count;
    current_task->frame->rsi = stack_pointer + sizeof(uint64_t);
    current_task->frame->rdx =
        stack_pointer + (argument_count + 2) * sizeof(uint64_t);
    release_task_shared_segments(current_task);
    bytes_zero(current_task->allocations, sizeof(current_task->allocations));
    current_task->linux_brk_initialized = false;
    current_task->linux_brk_current = 0;
    current_task->linux_brk_mapped_end = 0;
    current_task->linux_brk_allocation_slot = TASK_MAX_ALLOCS;
    current_task->clear_tid_address = 0;
    current_task->robust_list_head = 0;
    current_task->robust_list_length = 0;
    current_task->user_fs_base = 0;
    current_task->user_gs_base = 0;
    for (uint32_t i = 0; i < TASK_LINUX_SIGNAL_COUNT; i++)
        if (current_task->signal_actions[i].handler != 1)
            current_task->signal_actions[i] =
                (task_linux_sigaction_t){0};
    current_task->signal_altstack = (task_linux_altstack_t){
        .flags = 2
    };
    bytes_zero(
        current_task->signal_contexts,
        sizeof(current_task->signal_contexts));
    current_task->signal_context_depth = 0;
    restore_user_segment_bases(current_task);

    for (uint32_t i = 0; i < TASK_MAX_FILES; i++)
        if (current_task->files[i].used &&
            current_task->files[i].close_on_exec)
            task_close_file((int64_t)i + 3);
    for (uint32_t i = 0; i < 3; i++)
        if (current_task->standard_files[i].used &&
            current_task->standard_files[i].close_on_exec)
            task_close_file(i);

    if (current_task->vfork_child)
    {
        wake_vfork_parent(current_task->vfork_parent_pid);
        current_task->vfork_child = false;
        current_task->vfork_parent_pid = 0;
    }
    if (old_address_space &&
        !vmm_destroy_address_space(old_address_space))
        serial_log(
            SERIAL_LOG_WARN,
            "execve replaced an address space that could not be reclaimed");
    return 0;
}

int64_t task_write_parent_output(const void *buffer, uint64_t size)
{
    if (!current_task || !current_task->capture_output ||
        !buffer || !size)
        return size ? -SYSCALL_EBADF : 0;

    if (current_task->terminal_session)
    {
        uint64_t written = 0;
        const char *source = buffer;
        while (written < size &&
               current_task->own_output_used < TASK_CHILD_OUTPUT_SIZE)
        {
            current_task->own_output[current_task->own_output_write] =
                source[written++];
            current_task->own_output_write =
                (current_task->own_output_write + 1) %
                    TASK_CHILD_OUTPUT_SIZE;
            current_task->own_output_used++;
        }
        return written ? (int64_t)written : -SYSCALL_EAGAIN;
    }

    task_t *parent = NULL;
    for (uint32_t i = 0; i < TASK_LIMIT; i++)
    {
        if (tasks[i].pid == current_task->parent_pid &&
            tasks[i].state != TASK_UNUSED &&
            tasks[i].state != TASK_ZOMBIE)
        {
            parent = &tasks[i];
            break;
        }
    }
    if (!parent)
        return -SYSCALL_EBADF;

    uint64_t written = 0;
    const char *source = buffer;
    while (written < size &&
           parent->child_output_used < TASK_CHILD_OUTPUT_SIZE)
    {
        parent->child_output[parent->child_output_write] =
            source[written++];
        parent->child_output_write =
            (parent->child_output_write + 1) % TASK_CHILD_OUTPUT_SIZE;
        parent->child_output_used++;
    }
    return written ? (int64_t)written : -SYSCALL_EAGAIN;
}

int64_t task_read_child_output(uint64_t buffer, uint64_t size)
{
    if (!current_task || current_task == idle_task)
        return -SYSCALL_EBADF;
    if (size > TASK_CHILD_OUTPUT_SIZE)
        size = TASK_CHILD_OUTPUT_SIZE;
    if (!task_user_range_valid(buffer, size, true))
        return -SYSCALL_EFAULT;
    uint64_t received = 0;
    while (received < size && current_task->child_output_used)
    {
        char character =
            current_task->child_output[current_task->child_output_read];
        if (!task_copy_to_user(buffer + received, &character, 1))
            return received ? (int64_t)received : -SYSCALL_EFAULT;
        current_task->child_output_read =
            (current_task->child_output_read + 1) % TASK_CHILD_OUTPUT_SIZE;
        current_task->child_output_used--;
        received++;
    }
    return (int64_t)received;
}

bool task_pid_is_active(uint64_t pid)
{
    if (pid == 0)
        return false;
    for (uint32_t i = 0; i < TASK_LIMIT; i++)
    {
        if (tasks[i].pid == pid &&
            (tasks[i].state == TASK_READY ||
             tasks[i].state == TASK_RUNNING ||
             tasks[i].state == TASK_SLEEPING ||
             tasks[i].state == TASK_WAITING ||
             tasks[i].state == TASK_VFORK_WAIT))
            return true;
    }
    return false;
}

int64_t task_open_file(const char *path, int flags)
{
    if (!current_task || current_task == idle_task || !path)
        return -SYSCALL_EINVAL;
    const int access_mode = flags & 3;
    const int allowed_flags =
        3 | 0x40 | 0x200 | TASK_O_APPEND | TASK_O_NONBLOCK |
        TASK_O_DIRECTORY | TASK_O_CLOEXEC;
    if (access_mode > 2 || (flags & ~allowed_flags) ||
        ((flags & 0x200) && access_mode == 0) ||
        ((flags & TASK_O_DIRECTORY) && (flags & 0x40)))
        return -SYSCALL_EINVAL;

    bool is_directory = vfs_is_directory(path);
    if (is_directory && (access_mode != 0 || (flags & (0x40 | 0x200))))
        return -SYSCALL_EISDIR;
    if (!is_directory && (flags & TASK_O_DIRECTORY))
    {
        vfs_file_t existing;
        int64_t result = vfs_open(path, &existing);
        if (result < 0)
            return result;
        vfs_close_file(&existing);
        return -SYSCALL_ENOTDIR;
    }

    for (uint32_t i = 0; i < TASK_MAX_FILES; i++)
    {
        if (!current_task->files[i].used)
        {
            task_file_t *task_file = &current_task->files[i];
            bytes_zero(task_file, sizeof(*task_file));
            vfs_file_t file;
            int64_t result;
            if (is_directory)
            {
                task_file->used = true;
                task_file->readable = true;
                task_file->is_directory = true;
                task_file->close_on_exec =
                    (flags & TASK_O_CLOEXEC) != 0;
                task_file->nonblocking =
                    (flags & TASK_O_NONBLOCK) != 0;
                task_file->append = (flags & TASK_O_APPEND) != 0;
                uint64_t path_length = 0;
                while (path[path_length] &&
                       path_length < sizeof(task_file->directory_path) - 1)
                    path_length++;
                if (path[path_length])
                {
                    bytes_zero(task_file, sizeof(*task_file));
                    return -SYSCALL_ENAMETOOLONG;
                }
                bytes_copy(
                    task_file->directory_path,
                    path,
                    path_length + 1);
                return (int64_t)i + 3;
            }

            if (access_mode == 0)
            {
                result = vfs_open(path, &file);
                if (result == -SYSCALL_ENOENT && (flags & 0x40))
                    result = vfs_open_write(path, true, false, &file);
            }
            else
                result = vfs_open_write(
                    path,
                    (flags & 0x40) != 0,
                    (flags & 0x200) != 0,
                    &file);
            if (result < 0)
                return result;

            task_file->used = true;
            task_file->readable = access_mode != 1;
            task_file->writable = access_mode != 0;
            task_file->append = (flags & TASK_O_APPEND) != 0;
            task_file->nonblocking = (flags & TASK_O_NONBLOCK) != 0;
            task_file->close_on_exec = (flags & TASK_O_CLOEXEC) != 0;
            task_file->file = file;
            if (task_file->append)
                task_file->file.offset = file.size;
            return (int64_t)i + 3;
        }
    }

    return -SYSCALL_ENOMEM;
}

int64_t task_read_file(
    int64_t descriptor,
    uint64_t buffer,
    uint64_t size
)
{
    if (!current_task || current_task == idle_task ||
        descriptor < 0 ||
        descriptor >= TASK_MAX_FILES + 3)
        return -SYSCALL_EBADF;

    if (!task_user_range_valid(buffer, size, true))
        return -SYSCALL_EFAULT;

    task_file_t *file = task_file_from_descriptor(descriptor);
    if (!file)
    {
        if (descriptor != 0 || current_task->standard_closed[0])
            return -SYSCALL_EBADF;
        if (current_task->terminal_input_pid)
            return task_read_terminal_input(buffer, size);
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
    if (!file->used)
        return -SYSCALL_EBADF;
    if (file->is_standard)
    {
        if (file->standard_descriptor != 0)
            return -SYSCALL_EBADF;
        if (current_task->terminal_input_pid)
            return task_read_terminal_input(buffer, size);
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
    if (file->is_directory)
        return -SYSCALL_EISDIR;
    if (!file->readable)
        return -SYSCALL_EBADF;
    if (size == 0)
        return 0;
    if (file->is_socket)
    {
        if (file->socket_connection >= TASK_MAX_LOCAL_CONNECTIONS)
            return -SYSCALL_ENOTCONN;
        return socket_read_file(file, buffer, size);
    }
    if (file->is_eventfd)
    {
        if (size != sizeof(uint64_t))
            return -SYSCALL_EINVAL;
        if (!file->eventfd_counter)
            return file->eventfd_nonblocking
                ? -SYSCALL_EAGAIN
                : -SYSCALL_ENOTSUP;

        uint64_t value = file->eventfd_semaphore
            ? 1
            : file->eventfd_counter;
        if (!task_copy_to_user(buffer, &value, sizeof(value)))
            return -SYSCALL_EFAULT;
        file->eventfd_counter -= value;
        return (int64_t)sizeof(value);
    }
    if (file->is_epoll)
        return -SYSCALL_EINVAL;

    uint8_t chunk[512];
    uint64_t total = 0;

    while (total < size)
    {
        uint32_t amount =
            (uint32_t)(size - total);
        if (amount > sizeof(chunk))
            amount = sizeof(chunk);

        int64_t received = vfs_read(
            &file->file,
            chunk,
            amount
        );
        if (received < 0)
            return total ? (int64_t)total : received;
        if (received == 0)
            break;

        if (!task_copy_to_user(
                buffer + total,
                chunk,
                (uint64_t)received))
            return total ? (int64_t)total : -SYSCALL_EFAULT;

        total += (uint64_t)received;
    }

    return (int64_t)total;
}

int64_t task_write_file(
    int64_t descriptor,
    const void *buffer,
    uint64_t size
)
{
    if (!current_task || current_task == idle_task ||
        descriptor < 0 ||
        descriptor >= TASK_MAX_FILES + 3)
        return -SYSCALL_EBADF;
    if (!buffer && size)
        return -SYSCALL_EFAULT;

    task_file_t *file = task_file_from_descriptor(descriptor);
    if (!file)
        return -SYSCALL_EBADF;
    if (!file->used)
        return -SYSCALL_EBADF;
    if (file->is_standard)
    {
        if (file->standard_descriptor == 0)
            return -SYSCALL_EBADF;
        int64_t result = task_write_parent_output(buffer, size);
        if (result == -SYSCALL_EBADF)
        {
            serial_console_write(buffer, size);
            return (int64_t)size;
        }
        return result;
    }
    if (file->is_directory)
        return -SYSCALL_EISDIR;
    if (!file->writable)
        return -SYSCALL_EBADF;
    if (file->is_socket)
    {
        if (file->socket_connection >= TASK_MAX_LOCAL_CONNECTIONS)
            return -SYSCALL_ENOTCONN;
        return socket_write_file(file, buffer, size);
    }
    if (file->is_eventfd)
    {
        if (size == 0)
            return 0;
        if (size != sizeof(uint64_t))
            return -SYSCALL_EINVAL;
        uint64_t value;
        bytes_copy(&value, buffer, sizeof(value));
        if (value == UINT64_MAX)
            return -SYSCALL_EINVAL;
        if (value > UINT64_MAX - 1 - file->eventfd_counter)
            return file->eventfd_nonblocking
                ? -SYSCALL_EAGAIN
                : -SYSCALL_ENOTSUP;
        file->eventfd_counter += value;
        return (int64_t)sizeof(value);
    }
    if (file->is_epoll)
        return -SYSCALL_EBADF;

    if (file->append)
        file->file.offset = file->file.size;
    return vfs_write(&file->file, buffer, size);
}

int64_t task_seek_file(int64_t descriptor, int64_t offset, int whence)
{
    if (!current_task || current_task == idle_task ||
        descriptor < 0 ||
        descriptor >= TASK_MAX_FILES + 3)
        return -SYSCALL_EBADF;

    task_file_t *file = task_file_from_descriptor(descriptor);
    if (!file)
        return -SYSCALL_EBADF;
    if (!file->used)
        return -SYSCALL_EBADF;
    if (file->is_directory)
    {
        int64_t base;
        if (whence == 0)
            base = 0;
        else if (whence == 1)
        {
            if (file->directory_offset > INT64_MAX)
                return -SYSCALL_EINVAL;
            base = (int64_t)file->directory_offset;
        }
        else
            return -SYSCALL_EINVAL;
        if ((offset > 0 && base > INT64_MAX - offset) ||
            (offset < 0 && base < INT64_MIN - offset) ||
            base + offset < 0)
            return -SYSCALL_EINVAL;
        file->directory_offset = (uint64_t)(base + offset);
        return (int64_t)file->directory_offset;
    }
    if (file->is_socket || file->is_eventfd ||
        file->is_epoll || file->is_standard)
        return -SYSCALL_ESPIPE;
    if (file->file.size == UINT64_MAX)
        return -SYSCALL_ESPIPE;

    int64_t base;
    switch (whence)
    {
        case 0:
            base = 0;
            break;
        case 1:
            if (file->file.offset > INT64_MAX)
                return -SYSCALL_EINVAL;
            base = (int64_t)file->file.offset;
            break;
        case 2:
            if (file->file.size > INT64_MAX)
                return -SYSCALL_EINVAL;
            base = (int64_t)file->file.size;
            break;
        default:
            return -SYSCALL_EINVAL;
    }

    if ((offset > 0 && base > INT64_MAX - offset) ||
        (offset < 0 && base < INT64_MIN - offset))
        return -SYSCALL_EINVAL;

    int64_t position = base + offset;
    if (position < 0)
        return -SYSCALL_EINVAL;

    file->file.offset = (uint64_t)position;
    return position;
}

int64_t task_close_file(int64_t descriptor)
{
    if (!current_task || current_task == idle_task ||
        descriptor < 0 ||
        descriptor >= TASK_MAX_FILES + 3)
        return -SYSCALL_EBADF;

    bool standard = descriptor < 3;
    task_file_t *file = standard
        ? &current_task->standard_files[descriptor]
        : &current_task->files[descriptor - 3];
    if (standard && current_task->standard_closed[descriptor])
        return -SYSCALL_EBADF;
    if (!file->used)
    {
        if (!standard)
            return -SYSCALL_EBADF;
        current_task->standard_closed[descriptor] = true;
        return 0;
    }

    for (uint32_t i = 0; i < TASK_MAX_FILES; i++)
    {
        task_file_t *epoll = &current_task->files[i];
        if (!epoll->used || !epoll->is_epoll)
            continue;
        for (uint32_t j = 0; j < TASK_MAX_EPOLL_EVENTS; j++)
            if (epoll->epoll_entries[j].used &&
                epoll->epoll_entries[j].descriptor == descriptor)
                bytes_zero(&epoll->epoll_entries[j],
                           sizeof(epoll->epoll_entries[j]));
    }

    release_local_socket(file);
    release_unix_listener(file);
    if (!file->is_socket && !file->is_eventfd && !file->is_epoll)
        vfs_close_file(&file->file);
    bytes_zero(file, sizeof(*file));
    if (standard)
        current_task->standard_closed[descriptor] = true;
    return 0;
}

static task_file_t *task_file_from_descriptor(int64_t descriptor)
{
    if (!current_task || current_task == idle_task ||
        descriptor < 0 || descriptor >= TASK_MAX_FILES + 3)
        return NULL;
    if (descriptor < 3)
    {
        task_file_t *file = &current_task->standard_files[descriptor];
        return file->used ? file : NULL;
    }
    task_file_t *file = &current_task->files[descriptor - 3];
    return file->used ? file : NULL;
}

bool task_standard_is_redirected(int descriptor)
{
    return current_task && current_task != idle_task &&
           descriptor >= 0 && descriptor < 3 &&
           current_task->standard_files[descriptor].used;
}

bool task_standard_is_closed(int descriptor)
{
    return !current_task || current_task == idle_task ||
           descriptor < 0 || descriptor >= 3 ||
           current_task->standard_closed[descriptor];
}

int64_t task_pread_file(
    int64_t descriptor,
    uint64_t buffer,
    uint64_t size,
    uint64_t offset
)
{
    task_file_t *file = task_file_from_descriptor(descriptor);
    if (!file)
        return -SYSCALL_EBADF;
    if (offset > INT64_MAX)
        return -SYSCALL_EINVAL;
    if (file->is_directory)
        return -SYSCALL_EISDIR;
    if (file->is_socket || file->is_eventfd ||
        file->is_epoll || file->is_standard)
        return -SYSCALL_ESPIPE;

    uint64_t previous_offset = file->file.offset;
    file->file.offset = offset;
    int64_t result = task_read_file(descriptor, buffer, size);
    file->file.offset = previous_offset;
    return result;
}

int64_t task_pwrite_file(
    int64_t descriptor,
    const void *buffer,
    uint64_t size,
    uint64_t offset
)
{
    task_file_t *file = task_file_from_descriptor(descriptor);
    if (!file)
        return -SYSCALL_EBADF;
    if (offset > INT64_MAX || size > (uint64_t)INT64_MAX - offset)
        return -SYSCALL_EINVAL;
    if (file->is_directory)
        return -SYSCALL_EISDIR;
    if (file->is_socket || file->is_eventfd ||
        file->is_epoll || file->is_standard)
        return -SYSCALL_ESPIPE;
    if (!file->writable)
        return -SYSCALL_EBADF;

    uint64_t previous_offset = file->file.offset;
    file->file.offset = file->append ? file->file.size : offset;
    int64_t result = vfs_write(&file->file, buffer, size);
    file->file.offset = previous_offset;
    return result;
}

int64_t task_duplicate_file(
    int64_t old_descriptor,
    int64_t new_descriptor,
    bool close_on_exec
)
{
    if (!current_task || current_task == idle_task ||
        old_descriptor < 0 ||
        old_descriptor >= TASK_MAX_FILES + 3 ||
        new_descriptor < 0 ||
        new_descriptor >= TASK_MAX_FILES + 3)
        return -SYSCALL_EBADF;
    task_file_t *source = task_file_from_descriptor(old_descriptor);
    if ((!source && old_descriptor >= 3) ||
        (!source && old_descriptor < 3 &&
         current_task->standard_closed[old_descriptor]))
        return -SYSCALL_EBADF;
    if (old_descriptor == new_descriptor)
        return close_on_exec ? -SYSCALL_EINVAL : new_descriptor;

    if (new_descriptor < 3)
    {
        if (!current_task->standard_closed[new_descriptor] &&
            task_close_file(new_descriptor) < 0)
            return -SYSCALL_EBADF;
    }
    else
    {
        task_file_t *old_destination =
            &current_task->files[new_descriptor - 3];
        if (old_destination->used)
            task_close_file(new_descriptor);
    }

    task_file_t *destination = new_descriptor < 3
        ? &current_task->standard_files[new_descriptor]
        : &current_task->files[new_descriptor - 3];
    bytes_zero(destination, sizeof(*destination));

    if (!source)
    {
        destination->used = true;
        destination->is_standard = true;
        destination->standard_descriptor = (uint8_t)old_descriptor;
        destination->readable = old_descriptor == 0;
        destination->writable = old_descriptor != 0;
        destination->close_on_exec = close_on_exec;
        if (new_descriptor < 3)
            current_task->standard_closed[new_descriptor] = false;
        return new_descriptor;
    }

    *destination = *source;
    destination->used = false;
    destination->close_on_exec = close_on_exec;
    if (source->is_socket)
    {
        if (!retain_unix_listener(source))
            return -SYSCALL_EMFILE;
        if (source->socket_connection < TASK_MAX_LOCAL_CONNECTIONS)
        {
            task_local_connection_t *connection =
                &local_connections[source->socket_connection];
            uint8_t side = source->socket_side;
            if (!connection->used ||
                connection->open_references[side] == UINT32_MAX)
            {
                release_unix_listener(destination);
                return -SYSCALL_EMFILE;
            }
            connection->open_references[side]++;
            connection->open_ends |= (uint8_t)(1U << side);
        }
    }
    else if (!source->is_eventfd &&
             !source->is_epoll &&
             !source->is_standard &&
             !vfs_clone_file(&destination->file, &source->file))
        return -SYSCALL_ENOMEM;
    destination->used = true;
    if (new_descriptor < 3)
        current_task->standard_closed[new_descriptor] = false;
    return new_descriptor;
}

int64_t task_get_file_metadata(
    int64_t descriptor,
    task_file_metadata_t *metadata
)
{
    task_file_t *file = task_file_from_descriptor(descriptor);
    if (!file)
        return -SYSCALL_EBADF;
    if (!metadata)
        return -SYSCALL_EINVAL;

    bytes_zero(metadata, sizeof(*metadata));
    metadata->is_directory = file->is_directory;
    metadata->is_special =
        file->is_eventfd || file->is_epoll || file->is_socket;
    metadata->is_character_device =
        file->file.backend == VFS_BACKEND_DEVFS;
    metadata->size = file->is_directory || metadata->is_special
        ? 0
        : file->file.size;
    if (file->file.backend == VFS_BACKEND_RAMFS)
        metadata->inode = (uint64_t)file->file.ram_file_index + 1;
    const char *path = file->is_directory
        ? file->directory_path
        : file->file.path;
    for (uint64_t i = 0; i < sizeof(metadata->path); i++)
    {
        metadata->path[i] = path[i];
        if (!path[i])
            break;
    }
    return 0;
}

int64_t task_get_file_path(
    int64_t descriptor,
    char *path,
    uint64_t capacity,
    bool require_directory
)
{
    task_file_t *file = task_file_from_descriptor(descriptor);
    if (!file)
        return -SYSCALL_EBADF;
    if (!path || !capacity)
        return -SYSCALL_EINVAL;
    if (require_directory && !file->is_directory)
        return -SYSCALL_ENOTDIR;

    const char *source = file->is_directory
        ? file->directory_path
        : file->file.path;
    uint64_t length = 0;
    while (length < sizeof(file->directory_path) && source[length])
        length++;
    if (!length || length == sizeof(file->directory_path))
        return -SYSCALL_ENOTDIR;
    if (length + 1 > capacity)
        return -SYSCALL_ENAMETOOLONG;
    bytes_copy(path, source, length + 1);
    return 0;
}

int64_t task_getdents64(
    int64_t descriptor,
    uint64_t user_buffer,
    uint64_t size
)
{
    task_file_t *file = task_file_from_descriptor(descriptor);
    if (!file)
        return -SYSCALL_EBADF;
    if (!file->is_directory)
        return -SYSCALL_ENOTDIR;
    if (!size)
        return 0;

    typedef struct __attribute__((packed))
    {
        uint64_t inode;
        int64_t offset;
        uint16_t record_length;
        uint8_t type;
        char name[256];
        uint8_t padding[5];
    } linux_dirent64_t;

    vfs_dirent_t entries[16];
    int64_t count = vfs_list(
        file->directory_path,
        file->directory_offset,
        entries,
        sizeof(entries) / sizeof(entries[0]));
    if (count < 0)
        return count;

    uint64_t written = 0;
    for (int64_t i = 0; i < count; i++)
    {
        uint64_t name_length = 0;
        while (name_length < sizeof(entries[i].name) &&
               entries[i].name[name_length])
            name_length++;
        if (name_length == sizeof(entries[i].name))
            return written ? (int64_t)written : -SYSCALL_EIO;

        uint64_t record_length =
            (offsetof(linux_dirent64_t, name) + name_length + 1 + 7) &
            ~7ULL;
        if (record_length > size - written)
            return written ? (int64_t)written : -SYSCALL_EINVAL;

        linux_dirent64_t record = {0};
        uint64_t inode = 1469598103934665603ULL;
        for (uint64_t j = 0; file->directory_path[j]; j++)
        {
            inode ^= (uint8_t)file->directory_path[j];
            inode *= 1099511628211ULL;
        }
        for (uint64_t j = 0; j < name_length; j++)
        {
            inode ^= (uint8_t)entries[i].name[j];
            inode *= 1099511628211ULL;
            record.name[j] = entries[i].name[j];
        }
        record.inode = inode ? inode : 1;
        record.offset = (int64_t)(file->directory_offset + 1);
        record.record_length = (uint16_t)record_length;
        record.type = entries[i].is_directory ? 4 : 8;
        record.name[name_length] = '\0';
        if (!task_copy_to_user(
                user_buffer + written,
                &record,
                record_length))
            return written ? (int64_t)written : -SYSCALL_EFAULT;

        written += record_length;
        file->directory_offset++;
    }
    return (int64_t)written;
}

int64_t task_get_available_bytes(
    int64_t descriptor,
    uint64_t *available
)
{
    task_file_t *file = task_file_from_descriptor(descriptor);
    if (!file)
        return -SYSCALL_EBADF;
    if (!available)
        return -SYSCALL_EINVAL;
    if (file->is_directory)
        return -SYSCALL_EISDIR;

    if (file->is_eventfd)
        *available = file->eventfd_counter ? sizeof(uint64_t) : 0;
    else if (file->is_socket)
    {
        if (file->socket_connection >= TASK_MAX_LOCAL_CONNECTIONS)
        {
            *available = 0;
            return 0;
        }
        task_local_connection_t *connection =
            &local_connections[file->socket_connection];
        if (!connection->used)
        {
            *available = 0;
            return 0;
        }
        uint8_t incoming = (uint8_t)(1U - file->socket_side);
        *available = connection->used_bytes[incoming];
    }
    else if (file->is_epoll)
        *available = 0;
    else if (file->is_standard)
        *available = file->standard_descriptor == 0 &&
                     keyboard_has_input()
            ? 1
            : 0;
    else
        *available = file->file.offset < file->file.size
            ? file->file.size - file->file.offset
            : 0;
    return 0;
}

int64_t task_fcntl(int64_t descriptor, int command, uint64_t argument)
{
    task_file_t *file = task_file_from_descriptor(descriptor);
    if (!file)
        return -SYSCALL_EBADF;
    switch (command)
    {
        case 1:
            return file->close_on_exec ? 1 : 0;
        case 2:
            if (argument & ~1ULL)
                return -SYSCALL_EINVAL;
            file->close_on_exec = (argument & 1) != 0;
            return 0;
        case 3:
        {
            int64_t flags = file->readable && file->writable
                ? 2
                : file->writable ? 1 : 0;
            if (file->append)
                flags |= TASK_O_APPEND;
            if (file->nonblocking)
                flags |= TASK_O_NONBLOCK;
            if (file->is_directory)
                flags |= TASK_O_DIRECTORY;
            return flags;
        }
        case 4:
            file->append = (argument & TASK_O_APPEND) != 0;
            file->nonblocking = (argument & TASK_O_NONBLOCK) != 0;
            if (file->is_eventfd)
                file->eventfd_nonblocking = file->nonblocking;
            return 0;
        case 0:
        case 1030:
            return -SYSCALL_ENOTSUP;
        default:
            return -SYSCALL_EINVAL;
    }
}

static int64_t task_allocate_special_descriptor(void)
{
    if (!current_task || current_task == idle_task)
        return -SYSCALL_EINVAL;
    for (uint32_t i = 0; i < TASK_MAX_FILES; i++)
    {
        if (!current_task->files[i].used)
        {
            bytes_zero(&current_task->files[i],
                       sizeof(current_task->files[i]));
            current_task->files[i].used = true;
            return (int64_t)i + 3;
        }
    }
    return -SYSCALL_ENOMEM;
}

int64_t task_eventfd_create(
    uint32_t initial_value,
    bool semaphore,
    bool nonblocking,
    bool close_on_exec
)
{
    int64_t descriptor = task_allocate_special_descriptor();
    if (descriptor < 0)
        return descriptor;
    task_file_t *file = task_file_from_descriptor(descriptor);
    file->readable = true;
    file->writable = true;
    file->is_eventfd = true;
    file->eventfd_semaphore = semaphore;
    file->eventfd_nonblocking = nonblocking;
    file->nonblocking = nonblocking;
    file->close_on_exec = close_on_exec;
    file->eventfd_counter = initial_value;
    return descriptor;
}

int64_t task_epoll_create(bool close_on_exec)
{
    int64_t descriptor = task_allocate_special_descriptor();
    if (descriptor < 0)
        return descriptor;
    task_file_t *file = task_file_from_descriptor(descriptor);
    file->is_epoll = true;
    file->close_on_exec = close_on_exec;
    return descriptor;
}

int64_t task_epoll_ctl(
    int64_t epoll_descriptor,
    int operation,
    int64_t descriptor,
    uint32_t events,
    uint64_t data
)
{
    task_file_t *epoll = task_file_from_descriptor(epoll_descriptor);
    if (!epoll || !epoll->is_epoll)
        return -SYSCALL_EBADF;
    task_file_t *target = task_file_from_descriptor(descriptor);
    if (!target)
        return -SYSCALL_EBADF;
    if (descriptor == epoll_descriptor || target->is_epoll)
        return -SYSCALL_EINVAL;

    task_epoll_entry_t *found = NULL;
    task_epoll_entry_t *free_entry = NULL;
    for (uint32_t i = 0; i < TASK_MAX_EPOLL_EVENTS; i++)
    {
        task_epoll_entry_t *entry = &epoll->epoll_entries[i];
        if (entry->used && entry->descriptor == descriptor)
            found = entry;
        else if (!entry->used && !free_entry)
            free_entry = entry;
    }

    switch (operation)
    {
        case TASK_EPOLL_CTL_ADD:
            if (found)
                return -SYSCALL_EEXIST;
            if (!free_entry)
                return -SYSCALL_ENOSPC;
            *free_entry = (task_epoll_entry_t){
                .used = true,
                .descriptor = (int32_t)descriptor,
                .events = events,
                .data = data
            };
            return 0;

        case TASK_EPOLL_CTL_MOD:
            if (!found)
                return -SYSCALL_ENOENT;
            found->events = events;
            found->data = data;
            found->last_ready = 0;
            found->oneshot_disabled = false;
            return 0;

        case TASK_EPOLL_CTL_DEL:
            if (!found)
                return -SYSCALL_ENOENT;
            bytes_zero(found, sizeof(*found));
            return 0;

        default:
            return -SYSCALL_EINVAL;
    }
}

int64_t task_epoll_wait(
    int64_t epoll_descriptor,
    task_epoll_event_t *events,
    uint32_t max_events
)
{
    task_file_t *epoll = task_file_from_descriptor(epoll_descriptor);
    if (!epoll || !epoll->is_epoll)
        return -SYSCALL_EBADF;
    if (!events || !max_events)
        return -SYSCALL_EINVAL;

    uint32_t ready_count = 0;
    for (uint32_t i = 0;
         i < TASK_MAX_EPOLL_EVENTS && ready_count < max_events;
         i++)
    {
        task_epoll_entry_t *entry = &epoll->epoll_entries[i];
        if (!entry->used || entry->oneshot_disabled)
            continue;

        short revents = 0;
        int64_t result = task_socket_readiness(
            entry->descriptor,
            (short)(entry->events & 0xFFFFU),
            &revents);
        if (result < 0)
            return result;

        uint32_t current_ready =
            (uint16_t)revents &
            (entry->events | TASK_POLLERR | TASK_POLLHUP);
        if ((entry->events & TASK_EPOLL_RDHUP) &&
            (revents & TASK_POLLHUP))
            current_ready |= TASK_EPOLL_RDHUP;

        uint32_t deliver = current_ready;
        if (entry->events & TASK_EPOLL_EDGE_TRIGGERED)
            deliver &= ~entry->last_ready;
        entry->last_ready = current_ready;
        if (!deliver)
            continue;

        events[ready_count++] = (task_epoll_event_t){
            .events = deliver,
            .data = entry->data
        };
        if (entry->events & TASK_EPOLL_ONESHOT)
            entry->oneshot_disabled = true;
    }
    return ready_count;
}

int64_t task_socketpair(
    int domain,
    int type,
    int protocol,
    bool nonblocking,
    bool close_on_exec,
    int descriptors[2]
)
{
    if (!current_task || current_task == idle_task || !descriptors)
        return -SYSCALL_EINVAL;
    if (domain != AF_UNIX)
        return -SYSCALL_EAFNOSUPPORT;
    if (type != SOCK_STREAM)
        return -SYSCALL_EPROTONOSUPPORT;
    if (protocol != 0)
        return -SYSCALL_EPROTONOSUPPORT;

    uint32_t connection_id = TASK_MAX_LOCAL_CONNECTIONS;
    for (uint32_t i = 0; i < TASK_MAX_LOCAL_CONNECTIONS; i++)
    {
        if (!local_connections[i].used)
        {
            connection_id = i;
            break;
        }
    }
    if (connection_id == TASK_MAX_LOCAL_CONNECTIONS)
        return -SYSCALL_ENOMEM;

    uint32_t slots[2] = {TASK_MAX_FILES, TASK_MAX_FILES};
    for (uint32_t i = 0; i < TASK_MAX_FILES && slots[1] == TASK_MAX_FILES; i++)
    {
        if (!current_task->files[i].used)
        {
            if (slots[0] == TASK_MAX_FILES)
                slots[0] = i;
            else
                slots[1] = i;
        }
    }
    if (slots[1] == TASK_MAX_FILES)
        return -SYSCALL_ENOMEM;

    task_local_connection_t *connection =
        &local_connections[connection_id];
    bytes_zero(connection, sizeof(*connection));
    connection->used = true;
    connection->open_ends = 0x3;
    connection->open_references[0] = 1;
    connection->open_references[1] = 1;

    for (uint32_t side = 0; side < 2; side++)
    {
        task_file_t *file = &current_task->files[slots[side]];
        bytes_zero(file, sizeof(*file));
        file->used = true;
        file->is_socket = true;
        file->socket_connection = (uint8_t)connection_id;
        file->socket_side = (uint8_t)side;
        file->socket_domain = AF_UNIX;
        file->socket_type = SOCK_STREAM;
        file->readable = true;
        file->writable = true;
        file->nonblocking = nonblocking;
        file->close_on_exec = close_on_exec;
        descriptors[side] = (int)slots[side] + 3;
    }
    return 0;
}

int64_t task_socket_create(
    int domain,
    int type,
    int protocol,
    bool nonblocking,
    bool close_on_exec
)
{
    if (domain != AF_UNIX)
        return -SYSCALL_EAFNOSUPPORT;
    if (type != SOCK_STREAM)
        return -SYSCALL_EPROTONOSUPPORT;
    if (protocol)
        return -SYSCALL_EPROTONOSUPPORT;

    int64_t descriptor = task_allocate_special_descriptor();
    if (descriptor < 0)
        return descriptor;
    task_file_t *file = task_file_from_descriptor(descriptor);
    file->is_socket = true;
    file->socket_domain = AF_UNIX;
    file->socket_type = SOCK_STREAM;
    file->socket_connection = TASK_MAX_LOCAL_CONNECTIONS;
    file->readable = true;
    file->writable = true;
    file->nonblocking = nonblocking;
    file->close_on_exec = close_on_exec;
    return descriptor;
}

int64_t task_socket_bind_unix(int64_t descriptor, const char *path)
{
    task_file_t *file = task_file_from_descriptor(descriptor);
    if (!file)
        return -SYSCALL_EBADF;
    if (!file->is_socket)
        return -SYSCALL_ENOTSOCK;
    if (file->socket_domain != AF_UNIX)
        return -SYSCALL_EAFNOSUPPORT;
    if (!path || !path[0])
        return -SYSCALL_EINVAL;
    if (file->socket_bound || file->socket_connection <
            TASK_MAX_LOCAL_CONNECTIONS)
        return -SYSCALL_EINVAL;

    uint64_t length = 0;
    while (length < sizeof(file->socket_local_path) && path[length])
        length++;
    if (!length || length == sizeof(file->socket_local_path))
        return -SYSCALL_ENAMETOOLONG;
    if (path[0] != '/')
        return -SYSCALL_EINVAL;

    task_unix_listener_t *free_listener = NULL;
    uint32_t free_index = TASK_UNIX_SOCKET_LIMIT;
    for (uint32_t i = 0; i < TASK_UNIX_SOCKET_LIMIT; i++)
    {
        task_unix_listener_t *listener = &unix_listeners[i];
        if (listener->used && task_string_equal(listener->path, path))
            return -SYSCALL_EADDRINUSE;
        if (!listener->used && !free_listener)
        {
            free_listener = listener;
            free_index = i;
        }
    }
    if (!free_listener)
        return -SYSCALL_ENOSPC;

    bytes_zero(free_listener, sizeof(*free_listener));
    free_listener->used = true;
    free_listener->references = 1;
    bytes_copy(free_listener->path, path, length);
    free_listener->path[length] = '\0';
    file->socket_listener = (uint8_t)(free_index + 1);
    file->socket_bound = true;
    bytes_copy(file->socket_local_path, path, length + 1);
    return 0;
}

int64_t task_socket_listen(int64_t descriptor, uint32_t backlog)
{
    task_file_t *file = task_file_from_descriptor(descriptor);
    if (!file)
        return -SYSCALL_EBADF;
    if (!file->is_socket)
        return -SYSCALL_ENOTSOCK;
    if (file->socket_domain != AF_UNIX)
        return -SYSCALL_EAFNOSUPPORT;
    if (!file->socket_bound || !file->socket_listener)
        return -SYSCALL_EINVAL;
    uint32_t index = file->socket_listener - 1;
    if (index >= TASK_UNIX_SOCKET_LIMIT ||
        !unix_listeners[index].used)
        return -SYSCALL_EINVAL;
    if (!backlog)
        backlog = 1;
    if (backlog > TASK_UNIX_PENDING_LIMIT)
        backlog = TASK_UNIX_PENDING_LIMIT;
    unix_listeners[index].backlog = (uint8_t)backlog;
    unix_listeners[index].listening = true;
    file->socket_listening = true;
    return 0;
}

int64_t task_socket_connect_unix(int64_t descriptor, const char *path)
{
    task_file_t *client = task_file_from_descriptor(descriptor);
    if (!client)
        return -SYSCALL_EBADF;
    if (!client->is_socket)
        return -SYSCALL_ENOTSOCK;
    if (client->socket_domain != AF_UNIX)
        return -SYSCALL_EAFNOSUPPORT;
    if (!path || !path[0])
        return -SYSCALL_EINVAL;
    if (client->socket_connection < TASK_MAX_LOCAL_CONNECTIONS)
        return -SYSCALL_EISCONN;
    if (client->socket_listening)
        return -SYSCALL_EINVAL;

    task_unix_listener_t *listener = NULL;
    for (uint32_t i = 0; i < TASK_UNIX_SOCKET_LIMIT; i++)
        if (unix_listeners[i].used &&
            task_string_equal(unix_listeners[i].path, path))
        {
            listener = &unix_listeners[i];
            break;
        }
    if (!listener || !listener->listening)
        return -SYSCALL_ECONNREFUSED;
    if (listener->pending_count >= listener->backlog)
        return -SYSCALL_EAGAIN;

    uint32_t connection_id = TASK_MAX_LOCAL_CONNECTIONS;
    for (uint32_t i = 0; i < TASK_MAX_LOCAL_CONNECTIONS; i++)
        if (!local_connections[i].used)
        {
            connection_id = i;
            break;
        }
    if (connection_id == TASK_MAX_LOCAL_CONNECTIONS)
        return -SYSCALL_ENOMEM;

    task_local_connection_t *connection =
        &local_connections[connection_id];
    bytes_zero(connection, sizeof(*connection));
    connection->used = true;
    connection->open_ends = 0x3;
    connection->open_references[0] = 1;
    connection->open_references[1] = 1;

    uint8_t pending_slot = (uint8_t)(
        (listener->pending_head + listener->pending_count) %
        TASK_UNIX_PENDING_LIMIT);
    listener->pending[pending_slot] = (uint8_t)connection_id;
    bytes_copy(
        listener->pending_peer_paths[pending_slot],
        client->socket_local_path,
        sizeof(client->socket_local_path));
    listener->pending_count++;
    client->socket_connection = (uint8_t)connection_id;
    client->socket_side = 0;
    bytes_copy(
        client->socket_peer_path,
        listener->path,
        sizeof(client->socket_peer_path));
    return 0;
}

int64_t task_socket_accept(
    int64_t descriptor,
    bool nonblocking,
    bool close_on_exec
)
{
    task_file_t *listener_file = task_file_from_descriptor(descriptor);
    if (!listener_file)
        return -SYSCALL_EBADF;
    if (!listener_file->is_socket)
        return -SYSCALL_ENOTSOCK;
    if (listener_file->socket_domain != AF_UNIX)
        return -SYSCALL_EAFNOSUPPORT;
    if (!listener_file->socket_listening ||
        !listener_file->socket_listener)
        return -SYSCALL_EINVAL;
    uint32_t listener_index = listener_file->socket_listener - 1;
    if (listener_index >= TASK_UNIX_SOCKET_LIMIT ||
        !unix_listeners[listener_index].used)
        return -SYSCALL_EINVAL;
    task_unix_listener_t *listener = &unix_listeners[listener_index];
    if (!listener->pending_count)
        return -SYSCALL_EAGAIN;

    uint8_t pending_slot = listener->pending_head;
    uint8_t connection_id = listener->pending[pending_slot];
    if (connection_id >= TASK_MAX_LOCAL_CONNECTIONS ||
        !local_connections[connection_id].used)
        return -SYSCALL_EIO;
    int64_t accepted_descriptor = task_allocate_special_descriptor();
    if (accepted_descriptor < 0)
        return accepted_descriptor;

    task_file_t *accepted = task_file_from_descriptor(accepted_descriptor);
    accepted->is_socket = true;
    accepted->socket_domain = AF_UNIX;
    accepted->socket_type = SOCK_STREAM;
    accepted->socket_connection = connection_id;
    accepted->socket_side = 1;
    accepted->readable = true;
    accepted->writable = true;
    accepted->nonblocking = nonblocking;
    accepted->close_on_exec = close_on_exec;
    bytes_copy(
        accepted->socket_local_path,
        listener->path,
        sizeof(accepted->socket_local_path));
    bytes_copy(
        accepted->socket_peer_path,
        listener->pending_peer_paths[pending_slot],
        sizeof(accepted->socket_peer_path));

    listener->pending[pending_slot] = 0;
    bytes_zero(listener->pending_peer_paths[pending_slot],
               sizeof(listener->pending_peer_paths[pending_slot]));
    listener->pending_head =
        (listener->pending_head + 1) % TASK_UNIX_PENDING_LIMIT;
    listener->pending_count--;
    return accepted_descriptor;
}

int64_t task_socket_get_path(
    int64_t descriptor,
    bool peer,
    char path[108]
)
{
    task_file_t *file = task_file_from_descriptor(descriptor);
    if (!file)
        return -SYSCALL_EBADF;
    if (!file->is_socket)
        return -SYSCALL_ENOTSOCK;
    if (peer && file->socket_connection >= TASK_MAX_LOCAL_CONNECTIONS)
        return -SYSCALL_ENOTCONN;
    if (!path)
        return -SYSCALL_EINVAL;
    const char *source = peer
        ? file->socket_peer_path
        : file->socket_local_path;
    uint64_t length = 0;
    while (length < 108 && source[length])
        length++;
    if (length == 108)
        return -SYSCALL_EINVAL;
    bytes_zero(path, 108);
    bytes_copy(path, source, length + 1);
    return 0;
}

int64_t task_socket_get_info(
    int64_t descriptor,
    int *domain,
    int *type,
    bool *listening
)
{
    task_file_t *file = task_file_from_descriptor(descriptor);
    if (!file)
        return -SYSCALL_EBADF;
    if (!file->is_socket)
        return -SYSCALL_ENOTSOCK;
    if (!domain || !type || !listening)
        return -SYSCALL_EINVAL;
    *domain = file->socket_domain;
    *type = file->socket_type;
    *listening = file->socket_listening;
    return 0;
}

int64_t task_socket_is_nonblocking(
    int64_t descriptor,
    bool *nonblocking
)
{
    task_file_t *file = task_file_from_descriptor(descriptor);
    if (!file)
        return -SYSCALL_EBADF;
    if (!file->is_socket)
        return -SYSCALL_ENOTSOCK;
    if (!nonblocking)
        return -SYSCALL_EINVAL;
    *nonblocking = file->nonblocking;
    return 0;
}

int64_t task_socket_shutdown(int64_t descriptor, int how)
{
    task_file_t *file = task_file_from_descriptor(descriptor);
    if (!file)
        return -SYSCALL_EBADF;
    if (!file->is_socket)
        return -SYSCALL_ENOTSOCK;
    if (file->socket_connection >= TASK_MAX_LOCAL_CONNECTIONS)
        return -SYSCALL_ENOTCONN;
    if (how < TASK_SHUT_RD || how > TASK_SHUT_RDWR)
        return -SYSCALL_EINVAL;
    task_local_connection_t *connection =
        &local_connections[file->socket_connection];
    if (!connection->used)
        return -SYSCALL_ENOTCONN;
    if (how != TASK_SHUT_WR)
        connection->shutdown_read[file->socket_side] = true;
    if (how != TASK_SHUT_RD)
        connection->shutdown_write[file->socket_side] = true;
    return 0;
}

int64_t task_pipe2(
    int descriptors[2],
    bool nonblocking,
    bool close_on_exec
)
{
    if (!current_task || current_task == idle_task || !descriptors)
        return -SYSCALL_EINVAL;

    uint32_t connection_id = TASK_MAX_LOCAL_CONNECTIONS;
    for (uint32_t i = 0; i < TASK_MAX_LOCAL_CONNECTIONS; i++)
        if (!local_connections[i].used)
        {
            connection_id = i;
            break;
        }
    if (connection_id == TASK_MAX_LOCAL_CONNECTIONS)
        return -SYSCALL_ENOMEM;

    uint32_t slots[2] = {TASK_MAX_FILES, TASK_MAX_FILES};
    for (uint32_t i = 0; i < TASK_MAX_FILES && slots[1] == TASK_MAX_FILES; i++)
        if (!current_task->files[i].used)
        {
            if (slots[0] == TASK_MAX_FILES)
                slots[0] = i;
            else
                slots[1] = i;
        }
    if (slots[1] == TASK_MAX_FILES)
        return -SYSCALL_ENOMEM;

    task_local_connection_t *connection =
        &local_connections[connection_id];
    bytes_zero(connection, sizeof(*connection));
    connection->used = true;
    connection->open_ends = 0x3;
    connection->open_references[0] = 1;
    connection->open_references[1] = 1;

    for (uint32_t side = 0; side < 2; side++)
    {
        task_file_t *file = &current_task->files[slots[side]];
        bytes_zero(file, sizeof(*file));
        file->used = true;
        file->is_socket = true;
        file->socket_connection = (uint8_t)connection_id;
        file->socket_side = (uint8_t)side;
        file->readable = side == 0;
        file->writable = side == 1;
        file->nonblocking = nonblocking;
        file->close_on_exec = close_on_exec;
        descriptors[side] = (int)slots[side] + 3;
    }
    return 0;
}

static bool task_epoll_has_ready_event(task_file_t *epoll)
{
    for (uint32_t i = 0; i < TASK_MAX_EPOLL_EVENTS; i++)
    {
        task_epoll_entry_t *entry = &epoll->epoll_entries[i];
        if (!entry->used || entry->oneshot_disabled)
            continue;
        short revents = 0;
        if (task_socket_readiness(
                entry->descriptor,
                (short)(entry->events & 0xFFFFU),
                &revents) < 0)
            continue;

        uint32_t current_ready =
            (uint16_t)revents &
            (entry->events | TASK_POLLERR | TASK_POLLHUP);
        if ((entry->events & TASK_EPOLL_RDHUP) &&
            (revents & TASK_POLLHUP))
            current_ready |= TASK_EPOLL_RDHUP;
        if (entry->events & TASK_EPOLL_EDGE_TRIGGERED)
            current_ready &= ~entry->last_ready;
        if (current_ready)
            return true;
    }
    return false;
}

int64_t task_socket_readiness(
    int64_t descriptor,
    short events,
    short *revents
)
{
    if (!current_task || current_task == idle_task || !revents)
        return -SYSCALL_EINVAL;
    if (descriptor < 0 || descriptor >= TASK_MAX_FILES + 3)
        return -SYSCALL_EBADF;
    task_file_t *file = task_file_from_descriptor(descriptor);
    if (!file)
    {
        if (descriptor >= 3 || current_task->standard_closed[descriptor])
            return -SYSCALL_EBADF;
        *revents = descriptor == 0
            ? ((events & TASK_POLLIN) && keyboard_has_input()
                ? TASK_POLLIN
                : 0)
            : ((events & TASK_POLLOUT) ? TASK_POLLOUT : 0);
        return 0;
    }
    if (!file->used)
        return -SYSCALL_EBADF;
    if (file->is_eventfd)
    {
        short ready = 0;
        if ((events & TASK_POLLIN) && file->eventfd_counter)
            ready |= TASK_POLLIN;
        if ((events & TASK_POLLOUT) &&
            file->eventfd_counter < UINT64_MAX - 1)
            ready |= TASK_POLLOUT;
        *revents = ready;
        return 0;
    }
    if (file->is_epoll)
    {
        *revents = (events & TASK_POLLIN) &&
                   task_epoll_has_ready_event(file)
            ? TASK_POLLIN
            : 0;
        return 0;
    }
    if (file->is_standard)
    {
        *revents =
            ((file->readable && file->standard_descriptor == 0 &&
              (events & TASK_POLLIN) && keyboard_has_input())
                 ? TASK_POLLIN
                 : 0) |
            ((file->writable && (events & TASK_POLLOUT))
                 ? TASK_POLLOUT
                 : 0);
        return 0;
    }
    if (!file->is_socket)
    {
        *revents = (short)(events &
            ((file->readable ? TASK_POLLIN : 0) |
             (file->writable ? TASK_POLLOUT : 0)));
        return 0;
    }

    if (file->socket_listening)
    {
        if (!file->socket_listener)
        {
            *revents = TASK_POLLERR;
            return 0;
        }
        uint32_t listener_index = file->socket_listener - 1;
        if (listener_index >= TASK_UNIX_SOCKET_LIMIT ||
            !unix_listeners[listener_index].used)
        {
            *revents = TASK_POLLERR | TASK_POLLHUP;
            return 0;
        }
        *revents = ((events & TASK_POLLIN) &&
                    unix_listeners[listener_index].pending_count)
            ? TASK_POLLIN
            : 0;
        return 0;
    }
    if (file->socket_connection >= TASK_MAX_LOCAL_CONNECTIONS)
    {
        *revents = 0;
        return 0;
    }
    task_local_connection_t *connection =
        &local_connections[file->socket_connection];
    if (!connection->used)
    {
        *revents = TASK_POLLERR | TASK_POLLHUP;
        return 0;
    }
    uint8_t incoming = (uint8_t)(1U - file->socket_side);
    uint8_t peer_mask = (uint8_t)(1U << incoming);
    short ready = 0;
    if (file->readable && (events & TASK_POLLIN) &&
        (connection->used_bytes[incoming] ||
         !(connection->open_ends & peer_mask) ||
         connection->shutdown_read[file->socket_side]))
        ready |= TASK_POLLIN;
    if (file->writable && (events & TASK_POLLOUT))
    {
        if (!(connection->open_ends & peer_mask))
            ready |= TASK_POLLERR;
        else if (connection->shutdown_write[file->socket_side])
            ready |= TASK_POLLERR;
        else if (connection->used_bytes[file->socket_side] <
                 TASK_SOCKET_BUFFER_SIZE)
            ready |= TASK_POLLOUT;
    }
    if (!(connection->open_ends & peer_mask))
        ready |= TASK_POLLHUP;
    *revents = ready;
    return 0;
}
