#define _GNU_SOURCE
#define _DEFAULT_SOURCE

#include <dirent.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <os/gui.h>

int64_t os_readdir(
    os_directory_request_t *request,
    os_directory_entry_t *entries)
{
    if (!request || !entries || !request->capacity ||
        request->capacity > SIZE_MAX / sizeof(*entries))
        return -EINVAL;

    DIR *directory = opendir(request->path);
    if (!directory)
        return -errno;

    uint64_t skipped = 0;
    uint64_t written = 0;
    struct dirent *entry;
    errno = 0;
    while ((entry = readdir(directory)) != NULL && written < request->capacity)
    {
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0)
            continue;
        if (entry->d_name[0] == '.')
            continue;
        if (skipped++ < request->offset)
            continue;

        os_directory_entry_t *output = &entries[written];
        memset(output, 0, sizeof(*output));
        snprintf(output->name, sizeof(output->name), "%s", entry->d_name);

        char path[sizeof(request->path) + sizeof(output->name) + 1];
        int length = snprintf(
            path,
            sizeof(path),
            "%s%s%s",
            request->path,
            request->path[0] &&
                    request->path[strlen(request->path) - 1] == '/'
                ? "" : "/",
            entry->d_name);
        if (length < 0 || (size_t)length >= sizeof(path))
        {
            closedir(directory);
            return -ENAMETOOLONG;
        }

        struct stat info;
        if (stat(path, &info) == 0)
        {
            output->size = info.st_size < 0 ? 0 : (uint64_t)info.st_size;
            output->is_directory = S_ISDIR(info.st_mode);
        }
        written++;
        errno = 0;
    }

    int read_error = errno;
    if (closedir(directory) != 0 && !read_error)
        read_error = errno;
    if (read_error)
        return -read_error;
    return (int64_t)written;
}

int64_t os_isdir(const char *path)
{
    struct stat info;
    if (!path)
        return -EINVAL;
    if (stat(path, &info) != 0)
        return -errno;
    return S_ISDIR(info.st_mode) ? 1 : 0;
}

static bool is_versitile_elf(const char *path)
{
    int descriptor = open(path, O_RDONLY | O_CLOEXEC);
    if (descriptor < 0)
        return false;

    Elf64_Ehdr header;
    struct stat file_info;
    ssize_t received = read(descriptor, &header, sizeof(header));
    if (received != (ssize_t)sizeof(header) ||
        fstat(descriptor, &file_info) != 0 ||
        memcmp(header.e_ident, ELFMAG, SELFMAG) != 0 ||
        header.e_ident[EI_CLASS] != ELFCLASS64 ||
        header.e_ident[EI_DATA] != ELFDATA2LSB ||
        header.e_ident[EI_VERSION] != EV_CURRENT ||
        header.e_machine != EM_X86_64 ||
        (header.e_type != ET_EXEC && header.e_type != ET_DYN) ||
        header.e_phentsize != sizeof(Elf64_Phdr) ||
        !header.e_phnum || header.e_phnum > 128 ||
        header.e_phoff > (uint64_t)file_info.st_size ||
        header.e_phnum >
            ((uint64_t)file_info.st_size - header.e_phoff) /
                sizeof(Elf64_Phdr))
    {
        close(descriptor);
        return false;
    }

    bool has_load_segment = false;
    bool has_interpreter = false;
    for (uint16_t i = 0; i < header.e_phnum; i++)
    {
        Elf64_Phdr program;
        off_t offset = (off_t)header.e_phoff +
            (off_t)i * (off_t)header.e_phentsize;
        if (pread(descriptor, &program, sizeof(program), offset) !=
            (ssize_t)sizeof(program))
        {
            close(descriptor);
            return false;
        }
        has_load_segment |= program.p_type == PT_LOAD;
        has_interpreter |= program.p_type == PT_INTERP;
    }
    close(descriptor);
    return has_load_segment && !has_interpreter;
}

static void close_descriptors_except(int keep)
{
    long maximum = sysconf(_SC_OPEN_MAX);
    if (maximum < 0 || maximum > 65536)
        maximum = 4096;
    for (int descriptor = STDERR_FILENO + 1;
         descriptor < maximum;
         descriptor++)
        if (descriptor != keep)
            close(descriptor);
}

static void report_linux_launch_error(int descriptor, int error)
{
    ssize_t written = write(descriptor, &error, sizeof(error));
    if (written != (ssize_t)sizeof(error))
        _exit(127);
}

static int64_t launch_linux_app(const char *path)
{
    int error_pipe[2];
    if (pipe2(error_pipe, O_CLOEXEC) != 0)
        return -errno;

    pid_t intermediate = fork();
    if (intermediate < 0)
    {
        int error = errno;
        close(error_pipe[0]);
        close(error_pipe[1]);
        return -error;
    }
    if (intermediate == 0)
    {
        close(error_pipe[0]);
        pid_t application = fork();
        if (application < 0)
        {
            int error = errno;
            report_linux_launch_error(error_pipe[1], error);
            _exit(127);
        }
        if (application > 0)
            _exit(0);

        (void)setsid();
        int null_descriptor = open("/dev/null", O_RDWR);
        if (null_descriptor < 0)
        {
            int error = errno;
            report_linux_launch_error(error_pipe[1], error);
            _exit(127);
        }
        for (int target = STDIN_FILENO; target <= STDERR_FILENO; target++)
            if (dup2(null_descriptor, target) < 0)
            {
                int error = errno;
                report_linux_launch_error(error_pipe[1], error);
                _exit(127);
            }
        if (null_descriptor > STDERR_FILENO)
            close(null_descriptor);
        close_descriptors_except(error_pipe[1]);

        char *const arguments[] = {(char *)path, NULL};
        execv(path, arguments);
        int error = errno;
        report_linux_launch_error(error_pipe[1], error);
        _exit(127);
    }

    close(error_pipe[1]);
    while (waitpid(intermediate, NULL, 0) < 0)
    {
        if (errno == EINTR)
            continue;
        int error = errno;
        close(error_pipe[0]);
        return -error;
    }

    int application_error = 0;
    ssize_t received;
    do
        received = read(error_pipe[0], &application_error,
                        sizeof(application_error));
    while (received < 0 && errno == EINTR);
    int read_error = errno;
    close(error_pipe[0]);
    if (received < 0)
        return -read_error;
    return received == 0 ? 0 : -application_error;
}

int64_t os_launch_file(const char *path)
{
    if (!path || !path[0])
        return -EINVAL;

    struct stat info;
    if (stat(path, &info) != 0)
        return -errno;
    if (!S_ISREG(info.st_mode) ||
        !(info.st_mode & (S_IXUSR | S_IXGRP | S_IXOTH)))
        return -EACCES;

    if (!is_versitile_elf(path))
        return launch_linux_app(path);

    const char *descriptor_text = getenv("VOS_DESKTOP_LAUNCH_FD");
    if (!descriptor_text || !descriptor_text[0])
        return -ENOTCONN;
    char *end = NULL;
    long descriptor = strtol(descriptor_text, &end, 10);
    if (!end || *end || descriptor < 0 || descriptor > INT_MAX)
        return -EINVAL;

    os_file_launch_request_t request = {0};
    int length = snprintf(request.path, sizeof(request.path), "%s", path);
    if (length < 0 || (size_t)length >= sizeof(request.path))
        return -ENAMETOOLONG;

    ssize_t written = write((int)descriptor, &request, sizeof(request));
    if (written == (ssize_t)sizeof(request))
        return 0;
    return written < 0 ? -errno : -EIO;
}

int64_t os_read(int descriptor, void *buffer, uint64_t size)
{
    if (size > SIZE_MAX)
        return -EINVAL;
    ssize_t result = read(descriptor, buffer, (size_t)size);
    return result < 0 ? -errno : result;
}

void yield(void)
{
    struct timespec delay = {.tv_sec = 0, .tv_nsec = 1000000};
    nanosleep(&delay, NULL);
}
