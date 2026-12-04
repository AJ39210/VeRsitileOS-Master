#ifndef TASK_H
#define TASK_H

#include <stdbool.h>
#include <stdint.h>

#include "irq.h"

typedef struct
{
    uint64_t pid;
    uint64_t parent_pid;
    char state[12];
} task_info_t;

typedef struct
{
    uint32_t events;
    uint64_t data;
} task_epoll_event_t;

typedef struct
{
    char path[256];
    uint64_t inode;
    uint64_t size;
    bool is_directory;
    bool is_special;
    bool is_character_device;
} task_file_metadata_t;

typedef struct
{
    uint64_t size;
    uint64_t attachments;
    int32_t key;
    uint32_t mode;
    bool removed;
} task_shm_info_t;

typedef struct
{
    uint64_t handler;
    uint64_t flags;
    uint64_t restorer;
    uint64_t mask;
} task_linux_sigaction_t;

typedef struct
{
    uint64_t stack_pointer;
    int32_t flags;
    uint32_t padding;
    uint64_t size;
} task_linux_altstack_t;

typedef struct
{
    uint64_t current;
    uint64_t maximum;
} task_linux_rlimit_t;

bool tasking_init(void);
void tasking_start(void) __attribute__((noreturn));

irq_frame_t *task_schedule_from_interrupt(irq_frame_t *frame);
irq_frame_t *task_schedule_from_syscall(
    irq_frame_t *frame,
    bool terminate
);

uint64_t task_current_pid(void);
uint32_t task_current_uid(void);
uint32_t task_current_euid(void);
uint32_t task_current_gid(void);
uint32_t task_current_egid(void);
int64_t task_resolve_path(const char *path, char output[256]);
int64_t task_change_root(const char *path);
bool task_current_in_group(uint32_t gid);
int64_t task_set_uid(uint32_t uid);
int64_t task_set_gid(uint32_t gid);
int64_t task_get_groups(uint64_t user_groups, uint32_t capacity);
int64_t task_set_groups(uint64_t user_groups, uint32_t count);
uint64_t task_user_address_space(void);
uint64_t task_linux_brk(uint64_t requested);
int64_t task_linux_set_tid_address(uint64_t address);
bool task_linux_clear_tid_address(void);
int64_t task_linux_set_robust_list(uint64_t head, uint64_t length);
int64_t task_linux_rt_sigaction(
    int signal_number,
    const task_linux_sigaction_t *new_action,
    task_linux_sigaction_t *old_action
);
int64_t task_linux_rt_sigprocmask(
    int how,
    const uint64_t *new_mask,
    uint64_t *old_mask
);
int64_t task_linux_sigaltstack(
    const task_linux_altstack_t *new_stack,
    task_linux_altstack_t *old_stack
);
int64_t task_linux_kill(int64_t pid, int signal_number);
int64_t task_linux_tgkill(
    uint64_t thread_group,
    uint64_t tid,
    int signal_number
);
int64_t task_linux_prlimit64(
    uint64_t pid,
    uint32_t resource,
    const task_linux_rlimit_t *new_limit,
    task_linux_rlimit_t *old_limit
);
bool task_linux_signal_pending(void);
int task_linux_deliver_pending(irq_frame_t *frame);
bool task_linux_sigreturn(irq_frame_t *frame);
int64_t task_set_user_segment_base(bool gs, uint64_t base);
uint64_t task_get_user_segment_base(bool gs);
uint32_t task_count(void);
bool task_get_info(uint32_t index, task_info_t *info);
bool task_user_range_valid(
    uint64_t address,
    uint64_t size,
    bool writable
);
bool task_copy_from_user(void *destination, uint64_t source, uint64_t size);
bool task_copy_to_user(uint64_t destination, const void *source, uint64_t size);
uint64_t task_allocate_user(uint64_t size);
bool task_free_user(uint64_t address);
int64_t task_map_user(
    uint64_t hint,
    uint64_t size,
    uint64_t protection
);
int64_t task_unmap_user(uint64_t address, uint64_t size);
int64_t task_protect_user(
    uint64_t address,
    uint64_t size,
    uint64_t protection
);
int64_t task_open_file(const char *path, int flags);
int64_t task_read_file(int64_t descriptor, uint64_t buffer, uint64_t size);
int64_t task_write_file(
    int64_t descriptor,
    const void *buffer,
    uint64_t size
);
int64_t task_seek_file(int64_t descriptor, int64_t offset, int whence);
int64_t task_close_file(int64_t descriptor);
bool task_standard_is_redirected(int descriptor);
bool task_standard_is_closed(int descriptor);
int64_t task_get_file_metadata(
    int64_t descriptor,
    task_file_metadata_t *metadata
);
int64_t task_get_file_path(
    int64_t descriptor,
    char *path,
    uint64_t capacity,
    bool require_directory
);
int64_t task_getdents64(
    int64_t descriptor,
    uint64_t user_buffer,
    uint64_t size
);
int64_t task_get_available_bytes(
    int64_t descriptor,
    uint64_t *available
);
int64_t task_fcntl(int64_t descriptor, int command, uint64_t argument);
int64_t task_eventfd_create(
    uint32_t initial_value,
    bool semaphore,
    bool nonblocking,
    bool close_on_exec
);
int64_t task_epoll_create(bool close_on_exec);
int64_t task_epoll_ctl(
    int64_t epoll_descriptor,
    int operation,
    int64_t descriptor,
    uint32_t events,
    uint64_t data
);
int64_t task_epoll_wait(
    int64_t epoll_descriptor,
    task_epoll_event_t *events,
    uint32_t max_events
);
int64_t task_socketpair(
    int domain,
    int type,
    int protocol,
    bool nonblocking,
    bool close_on_exec,
    int descriptors[2]
);
int64_t task_socket_create(
    int domain,
    int type,
    int protocol,
    bool nonblocking,
    bool close_on_exec
);
int64_t task_socket_bind_unix(int64_t descriptor, const char *path);
int64_t task_socket_listen(int64_t descriptor, uint32_t backlog);
int64_t task_socket_connect_unix(int64_t descriptor, const char *path);
int64_t task_socket_accept(
    int64_t descriptor,
    bool nonblocking,
    bool close_on_exec
);
int64_t task_socket_get_path(
    int64_t descriptor,
    bool peer,
    char path[108]
);
int64_t task_socket_get_info(
    int64_t descriptor,
    int *domain,
    int *type,
    bool *listening
);
int64_t task_socket_is_nonblocking(int64_t descriptor, bool *nonblocking);
int64_t task_socket_shutdown(int64_t descriptor, int how);
int64_t task_socket_readiness(int64_t descriptor, short events, short *revents);
int64_t task_shm_get(int32_t key, uint64_t size, uint32_t flags);
int64_t task_shm_attach(int32_t id, uint64_t hint, uint32_t flags);
int64_t task_shm_detach(uint64_t address);
int64_t task_shm_remove(int32_t id);
int64_t task_shm_stat(int32_t id, task_shm_info_t *info);
int64_t task_spawn_user(uint64_t entry);
int64_t task_spawn_elf(const char *path);
int64_t task_spawn_elf_command(const char *path, const char *argument);
int64_t task_spawn_terminal(const char *path);
int64_t task_spawn_tty_command(const char *path, const char *argument);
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
);
int64_t task_linux_execve(
    const char *path,
    const char *const *arguments,
    uint64_t argument_count,
    const char *const *environment,
    uint64_t environment_count
);
int64_t task_linux_wait4(
    int64_t pid,
    uint64_t status_address,
    uint64_t usage_address,
    bool nohang,
    irq_frame_t *frame
);
void task_linux_set_exit_status(int status);
int64_t task_linux_sleep_until(uint64_t deadline, irq_frame_t *frame);
int64_t task_pipe2(
    int descriptors[2],
    bool nonblocking,
    bool close_on_exec
);
int64_t task_duplicate_file(
    int64_t old_descriptor,
    int64_t new_descriptor,
    bool close_on_exec
);
int64_t task_pread_file(
    int64_t descriptor,
    uint64_t buffer,
    uint64_t size,
    uint64_t offset
);
int64_t task_pwrite_file(
    int64_t descriptor,
    const void *buffer,
    uint64_t size,
    uint64_t offset
);
int64_t task_write_parent_output(const void *buffer, uint64_t size);
int64_t task_read_child_output(uint64_t buffer, uint64_t size);
int64_t task_read_task_output(uint64_t pid, uint64_t buffer, uint64_t size);
int64_t task_write_terminal_input(
    uint64_t pid,
    uint64_t buffer,
    uint64_t size
);
int64_t task_terminate_child(uint64_t pid);
bool task_pid_is_active(uint64_t pid);

#endif
