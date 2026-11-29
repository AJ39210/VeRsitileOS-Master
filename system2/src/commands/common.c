#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <os/gui.h>
#include "common.h"

void put_text(const char *text)
{
    if (!text)
        return;
    size_t length = strlen(text);
    size_t written = 0;
    while (written < length)
    {
        ssize_t result = write(
            STDOUT_FILENO,
            text + written,
            length - written);
        if (result > 0)
            written += (size_t)result;
        else if (result < 0 && errno == EAGAIN)
            yield();
        else
            return;
    }
}

void put_ipv4(const uint8_t address[4])
{
    char digits[4];
    for (uint32_t octet = 0; octet < 4; octet++)
    {
        uint32_t value = address[octet];
        uint32_t count = 0;
        do
        {
            digits[count++] = (char)('0' + value % 10);
            value /= 10;
        } while (value);
        while (count)
            (void)write(STDOUT_FILENO, &digits[--count], 1);
        if (octet < 3)
            put_text(".");
    }
}

void put_number(uint64_t value)
{
    char digits[21];
    uint32_t count = 0;
    do
    {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value && count < sizeof(digits));
    while (count)
        (void)write(STDOUT_FILENO, &digits[--count], 1);
}

void put_size(uint64_t bytes)
{
    const uint64_t gibibyte = 1024ULL * 1024 * 1024;
    const uint64_t mebibyte = 1024ULL * 1024;
    if (bytes >= gibibyte)
    {
        put_number(bytes / gibibyte);
        put_text(".");
        put_number((bytes % gibibyte) * 10 / gibibyte);
        put_text("G");
    }
    else if (bytes >= mebibyte)
    {
        put_number(bytes / mebibyte);
        put_text("M");
    }
    else if (bytes >= 1024)
    {
        put_number(bytes / 1024);
        put_text("K");
    }
    else
    {
        put_number(bytes);
        put_text("B");
    }
}

bool read_input(
    const char *prompt,
    char *buffer,
    size_t capacity,
    bool allow_empty
)
{
    put_text(prompt);
    if (!buffer || capacity < 2)
        return false;

    size_t length = 0;
    size_t overflow_count = 0;
    for (;;)
    {
        char character;
        ssize_t result = read(STDIN_FILENO, &character, 1);
        if (result < 0)
        {
            if (errno == EAGAIN)
            {
                yield();
                continue;
            }
            return false;
        }
        if (!result)
            return false;
        if (character == '\n' || character == '\r')
        {
            put_text("\n");
            break;
        }
        if (character == '\b' || character == 127)
        {
            if (overflow_count)
                overflow_count--;
            else if (length)
            {
                buffer[--length] = '\0';
                put_text("\b \b");
                continue;
            }
            else
                continue;
            put_text("\b \b");
            continue;
        }
        if (character < 32 || character > 126)
            continue;

        if (!overflow_count && length + 1 < capacity)
        {
            buffer[length++] = character;
            buffer[length] = '\0';
        }
        else if (overflow_count != (size_t)-1)
            overflow_count++;
        put_text((char[]){ character, '\0' });
    }

    buffer[length] = '\0';
    if (overflow_count)
        return false;
    if (!length && !allow_empty)
        return false;
    return true;
}
