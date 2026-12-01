#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>

#include <os/gui.h>

#include "doomgeneric_compat.h"

int remove(const char *path)
{
    int64_t result = os_unlink(path);
    if (result < 0)
    {
        errno = (int)-result;
        return -1;
    }
    return 0;
}

int rename(const char *old_path, const char *new_path)
{
    int64_t result = os_rename(old_path, new_path, false);
    if (result < 0)
    {
        errno = (int)-result;
        return -1;
    }
    return 0;
}

int system(const char *command)
{
    (void)command;
    errno = ENOSYS;
    return -1;
}

int mkdir(const char *path, unsigned int mode)
{
    (void)mode;
    int64_t result = os_mkdir(path);
    if (result < 0)
    {
        errno = (int)-result;
        return -1;
    }
    return 0;
}

int sscanf(const char *input, const char *format, ...)
{
    int assigned = 0;
    va_list arguments;
    va_start(arguments, format);

    while (*format)
    {
        if (isspace((unsigned char)*format))
        {
            while (isspace((unsigned char)*format))
                format++;
            while (isspace((unsigned char)*input))
                input++;
            continue;
        }

        if (*format != '%')
        {
            if (*input != *format)
                break;
            input++;
            format++;
            continue;
        }

        format++;
        int base;
        if (*format == 'd')
            base = 10;
        else if (*format == 'i')
            base = 0;
        else if (*format == 'x')
            base = 16;
        else if (*format == 'o')
            base = 8;
        else
            break;

        char *end;
        long value = strtol(input, &end, base);
        if (end == input)
            break;
        *va_arg(arguments, int *) = (int)value;
        input = end;
        format++;
        assigned++;
    }

    va_end(arguments);
    return assigned;
}
