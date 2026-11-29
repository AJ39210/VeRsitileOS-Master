#ifndef SYSTEM_COMMANDS_COMMON_H
#define SYSTEM_COMMANDS_COMMON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void put_text(const char *text);
void put_ipv4(const uint8_t address[4]);
void put_number(uint64_t value);
void put_size(uint64_t bytes);
bool read_input(const char *prompt, char *buffer, size_t capacity, bool allow_empty);

#endif
