#ifndef VOS_WINDOWS_DESKTOP_UNISTD_H
#define VOS_WINDOWS_DESKTOP_UNISTD_H

#include <io.h>
#include <fcntl.h>
#include <stdint.h>
#include <sys/types.h>

#define STDIN_FILENO 0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2
#define close _close

static inline int vos_windows_open(const char *path, int flags)
{
    return _open(path, flags | _O_BINARY);
}

static inline ssize_t vos_windows_read(int descriptor, void *buffer, size_t size)
{
    unsigned int request = size > UINT32_MAX ? UINT32_MAX : (unsigned int)size;
    return (ssize_t)_read(descriptor, buffer, request);
}

static inline ssize_t vos_windows_write(
    int descriptor,
    const void *buffer,
    size_t size)
{
    unsigned int request = size > UINT32_MAX ? UINT32_MAX : (unsigned int)size;
    return (ssize_t)_write(descriptor, buffer, request);
}

#define open vos_windows_open
#define read vos_windows_read
#define write vos_windows_write
#define lseek _lseeki64

#endif
