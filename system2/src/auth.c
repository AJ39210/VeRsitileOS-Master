#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifndef AUTH_CRYPTO_ONLY
#include <errno.h>
#include <stdio.h>
#include <unistd.h>

#include <os/gui.h>
#endif

#include "auth.h"

#define AUTH_ITERATIONS 120000U
#define AUTH_LINE_SIZE 512

typedef struct
{
    uint32_t state[8];
    uint64_t bit_count;
    uint8_t block[64];
    size_t block_size;
} sha256_context_t;

static const uint32_t sha256_constants[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5,
    0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
    0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
    0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
    0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

static uint32_t rotate_right(uint32_t value, uint32_t count)
{
    return (value >> count) | (value << (32 - count));
}

static uint32_t read_be32(const uint8_t *bytes)
{
    return ((uint32_t)bytes[0] << 24) |
        ((uint32_t)bytes[1] << 16) |
        ((uint32_t)bytes[2] << 8) |
        bytes[3];
}

static void write_be32(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)(value >> 24);
    bytes[1] = (uint8_t)(value >> 16);
    bytes[2] = (uint8_t)(value >> 8);
    bytes[3] = (uint8_t)value;
}

static void sha256_transform(sha256_context_t *context, const uint8_t block[64])
{
    uint32_t words[64];
    for (uint32_t i = 0; i < 16; i++)
        words[i] = read_be32(block + i * 4);
    for (uint32_t i = 16; i < 64; i++)
    {
        uint32_t s0 = rotate_right(words[i - 15], 7) ^
            rotate_right(words[i - 15], 18) ^ (words[i - 15] >> 3);
        uint32_t s1 = rotate_right(words[i - 2], 17) ^
            rotate_right(words[i - 2], 19) ^ (words[i - 2] >> 10);
        words[i] = words[i - 16] + s0 + words[i - 7] + s1;
    }

    uint32_t a = context->state[0];
    uint32_t b = context->state[1];
    uint32_t c = context->state[2];
    uint32_t d = context->state[3];
    uint32_t e = context->state[4];
    uint32_t f = context->state[5];
    uint32_t g = context->state[6];
    uint32_t h = context->state[7];
    for (uint32_t i = 0; i < 64; i++)
    {
        uint32_t upper_e = rotate_right(e, 6) ^
            rotate_right(e, 11) ^ rotate_right(e, 25);
        uint32_t choose = (e & f) ^ (~e & g);
        uint32_t first = h + upper_e + choose +
            sha256_constants[i] + words[i];
        uint32_t upper_a = rotate_right(a, 2) ^
            rotate_right(a, 13) ^ rotate_right(a, 22);
        uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        uint32_t second = upper_a + majority;
        h = g;
        g = f;
        f = e;
        e = d + first;
        d = c;
        c = b;
        b = a;
        a = first + second;
    }
    context->state[0] += a;
    context->state[1] += b;
    context->state[2] += c;
    context->state[3] += d;
    context->state[4] += e;
    context->state[5] += f;
    context->state[6] += g;
    context->state[7] += h;
}

static void sha256_init(sha256_context_t *context)
{
    *context = (sha256_context_t) {
        .state = {
            0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
            0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
        }
    };
}

static void sha256_update(
    sha256_context_t *context,
    const uint8_t *data,
    size_t size
)
{
    context->bit_count += (uint64_t)size * 8;
    while (size)
    {
        size_t amount = sizeof(context->block) - context->block_size;
        if (amount > size)
            amount = size;
        memcpy(context->block + context->block_size, data, amount);
        context->block_size += amount;
        data += amount;
        size -= amount;
        if (context->block_size == sizeof(context->block))
        {
            sha256_transform(context, context->block);
            context->block_size = 0;
        }
    }
}

static void sha256_final(sha256_context_t *context, uint8_t digest[32])
{
    uint64_t bit_count = context->bit_count;
    uint8_t marker = 0x80;
    sha256_update(context, &marker, 1);
    uint8_t zero = 0;
    while (context->block_size != 56)
        sha256_update(context, &zero, 1);
    uint8_t length[8];
    for (uint32_t i = 0; i < 8; i++)
        length[7 - i] = (uint8_t)(bit_count >> (i * 8));
    sha256_update(context, length, sizeof(length));
    for (uint32_t i = 0; i < 8; i++)
        write_be32(digest + i * 4, context->state[i]);
    memset(context, 0, sizeof(*context));
}

static void sha256(
    const uint8_t *data,
    size_t size,
    uint8_t digest[32]
)
{
    sha256_context_t context;
    sha256_init(&context);
    sha256_update(&context, data, size);
    sha256_final(&context, digest);
}

static void hmac_sha256(
    const uint8_t *key,
    size_t key_size,
    const uint8_t *data,
    size_t data_size,
    uint8_t digest[32]
)
{
    uint8_t key_block[64] = {0};
    if (key_size > sizeof(key_block))
        sha256(key, key_size, key_block);
    else
        memcpy(key_block, key, key_size);
    uint8_t inner_pad[64];
    uint8_t outer_pad[64];
    for (size_t i = 0; i < sizeof(key_block); i++)
    {
        inner_pad[i] = key_block[i] ^ 0x36;
        outer_pad[i] = key_block[i] ^ 0x5c;
    }
    uint8_t inner_digest[32];
    sha256_context_t context;
    sha256_init(&context);
    sha256_update(&context, inner_pad, sizeof(inner_pad));
    sha256_update(&context, data, data_size);
    sha256_final(&context, inner_digest);
    sha256_init(&context);
    sha256_update(&context, outer_pad, sizeof(outer_pad));
    sha256_update(&context, inner_digest, sizeof(inner_digest));
    sha256_final(&context, digest);
    memset(key_block, 0, sizeof(key_block));
    memset(inner_pad, 0, sizeof(inner_pad));
    memset(outer_pad, 0, sizeof(outer_pad));
    memset(inner_digest, 0, sizeof(inner_digest));
}

static bool pbkdf2(
    const char *password,
    const uint8_t salt[16],
    uint32_t iterations,
    uint8_t output[32]
)
{
    if (!password || !*password || !iterations)
        return false;
    uint8_t input[20];
    memcpy(input, salt, 16);
    input[16] = 0;
    input[17] = 0;
    input[18] = 0;
    input[19] = 1;
    uint8_t current[32];
    uint8_t accumulated[32];
    hmac_sha256(
        (const uint8_t *)password,
        strlen(password),
        input,
        sizeof(input),
        current);
    memcpy(accumulated, current, sizeof(accumulated));
    for (uint32_t round = 1; round < iterations; round++)
    {
        hmac_sha256(
            (const uint8_t *)password,
            strlen(password),
            current,
            sizeof(current),
            current);
        for (size_t i = 0; i < sizeof(accumulated); i++)
            accumulated[i] ^= current[i];
    }
    memcpy(output, accumulated, sizeof(accumulated));
    memset(current, 0, sizeof(current));
    memset(accumulated, 0, sizeof(accumulated));
    return true;
}

bool auth_derive_key(
    const char *password,
    const uint8_t salt[16],
    uint32_t iterations,
    uint8_t output[32]
)
{
    return password && salt && output &&
        pbkdf2(password, salt, iterations, output);
}

#ifndef AUTH_CRYPTO_ONLY
static char hex_digit(uint8_t value)
{
    return value < 10 ? (char)('0' + value) : (char)('a' + value - 10);
}

static bool parse_hex(const char *text, uint8_t *bytes, size_t count)
{
    for (size_t i = 0; i < count; i++)
    {
        char high = text[i * 2];
        char low = text[i * 2 + 1];
        int high_value = high >= '0' && high <= '9' ? high - '0' :
            high >= 'a' && high <= 'f' ? high - 'a' + 10 : -1;
        int low_value = low >= '0' && low <= '9' ? low - '0' :
            low >= 'a' && low <= 'f' ? low - 'a' + 10 : -1;
        if (high_value < 0 || low_value < 0)
            return false;
        bytes[i] = (uint8_t)((high_value << 4) | low_value);
    }
    return true;
}

static void append_hex(char *output, const uint8_t *bytes, size_t count)
{
    for (size_t i = 0; i < count; i++)
    {
        output[i * 2] = hex_digit(bytes[i] >> 4);
        output[i * 2 + 1] = hex_digit(bytes[i] & 15);
    }
}

bool auth_valid_name(const char *name)
{
    if (!name || !*name || strlen(name) > AUTH_NAME_MAX ||
        name[0] == '-')
        return false;
    for (size_t i = 0; name[i]; i++)
    {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return false;
    }
    return true;
}
#endif

#ifndef AUTH_CRYPTO_ONLY
bool auth_read_secret(
    const char *prompt,
    char *password,
    size_t capacity
)
{
    if (!prompt || !password || capacity < 2)
        return false;
    size_t prompt_length = strlen(prompt);
    size_t written = 0;
    while (written < prompt_length)
    {
        ssize_t amount = write(
            STDOUT_FILENO, prompt + written, prompt_length - written);
        if (amount <= 0)
            return false;
        written += (size_t)amount;
    }
    size_t length = 0;
    size_t overflow_count = 0;
    for (;;)
    {
        char character;
        ssize_t result = read(STDIN_FILENO, &character, 1);
        if (result < 0 && errno == EAGAIN)
        {
            yield();
            continue;
        }
        if (result <= 0)
        {
            memset(password, 0, capacity);
            return false;
        }
        if (character == '\r' || character == '\n')
        {
            static const char newline[] = "\n";
            if (write(STDOUT_FILENO, newline, 1) != 1)
                return false;
            break;
        }
        if (character == '\b' || character == 127)
        {
            if (overflow_count)
                overflow_count--;
            else if (length)
                password[--length] = '\0';
            continue;
        }
        if (character < 32 || character > 126)
            continue;
        if (length + 1 >= capacity)
        {
            if (overflow_count != SIZE_MAX)
                overflow_count++;
            continue;
        }
        password[length++] = character;
        password[length] = '\0';
    }
    password[length] = '\0';
    if (overflow_count || length < 8 || length > AUTH_PASSWORD_MAX)
    {
        memset(password, 0, capacity);
        return false;
    }
    return true;
}
#endif

#ifndef AUTH_CRYPTO_ONLY
bool auth_hash_password(const char *password, char hash[AUTH_HASH_MAX])
{
    if (!password || strlen(password) < 8 ||
        strlen(password) > AUTH_PASSWORD_MAX || !hash)
        return false;
    uint8_t salt[16];
    uint8_t derived[32];
    if (os_random_bytes(salt, sizeof(salt)) != sizeof(salt) ||
        !pbkdf2(password, salt, AUTH_ITERATIONS, derived))
        return false;
    int prefix = snprintf(
        hash,
        AUTH_HASH_MAX,
        "$pbkdf2-sha256$%u$",
        AUTH_ITERATIONS);
    if (prefix < 0 || (size_t)prefix + 16 * 2 + 1 + 32 * 2 + 1 >
            AUTH_HASH_MAX)
        return false;
    append_hex(hash + prefix, salt, sizeof(salt));
    hash[prefix + 32] = '$';
    append_hex(hash + prefix + 33, derived, sizeof(derived));
    hash[prefix + 97] = '\0';
    memset(salt, 0, sizeof(salt));
    memset(derived, 0, sizeof(derived));
    return true;
}

static bool decode_password_hash(
    const char *encoded,
    uint32_t *iterations,
    uint8_t salt[16],
    uint8_t expected[32]
)
{
    static const char prefix[] = "$pbkdf2-sha256$";
    if (strncmp(encoded, prefix, sizeof(prefix) - 1) != 0)
        return false;
    const char *cursor = encoded + sizeof(prefix) - 1;
    uint32_t count = 0;
    if (*cursor < '0' || *cursor > '9')
        return false;
    while (*cursor >= '0' && *cursor <= '9')
    {
        if (count > (UINT32_MAX - 9) / 10)
            return false;
        count = count * 10 + (uint32_t)(*cursor++ - '0');
    }
    if (*cursor++ != '$' || count < 100000 || count > 1000000 ||
        strlen(cursor) != 32 + 1 + 64 || cursor[32] != '$' ||
        !parse_hex(cursor, salt, 16) ||
        !parse_hex(cursor + 33, expected, 32))
        return false;
    *iterations = count;
    return true;
}

static bool constant_time_equal(const uint8_t *left, const uint8_t *right, size_t size)
{
    uint8_t difference = 0;
    for (size_t i = 0; i < size; i++)
        difference |= left[i] ^ right[i];
    return difference == 0;
}

static bool verify_encoded(const char *password, const char *encoded)
{
    uint32_t iterations;
    uint8_t salt[16];
    uint8_t expected[32];
    uint8_t actual[32];
    bool valid = decode_password_hash(
        encoded, &iterations, salt, expected) &&
        pbkdf2(password, salt, iterations, actual) &&
        constant_time_equal(expected, actual, sizeof(actual));
    memset(salt, 0, sizeof(salt));
    memset(expected, 0, sizeof(expected));
    memset(actual, 0, sizeof(actual));
    return valid;
}

static size_t split_fields(char *line, char **fields, size_t capacity)
{
    size_t count = 1;
    fields[0] = line;
    for (char *cursor = line; *cursor; cursor++)
    {
        if (*cursor == '\n' || *cursor == '\r')
        {
            *cursor = '\0';
            break;
        }
        if (*cursor == ':')
        {
            *cursor = '\0';
            if (count == capacity)
                return 0;
            fields[count++] = cursor + 1;
        }
    }
    return count;
}

static bool parse_u32(const char *text, uint32_t *value)
{
    if (!text || !*text || !value)
        return false;
    uint32_t result = 0;
    for (const char *p = text; *p; p++)
    {
        if (*p < '0' || *p > '9' ||
            result > (UINT32_MAX - (uint32_t)(*p - '0')) / 10)
            return false;
        result = result * 10 + (uint32_t)(*p - '0');
    }
    *value = result;
    return true;
}

bool auth_has_password(const char *name)
{
    if (!auth_valid_name(name))
        return false;
    FILE *file = fopen("/etc/shadow", "rb");
    if (!file)
        file = fopen("/etc/shadow.old", "rb");
    if (!file)
        return false;
    char line[AUTH_LINE_SIZE];
    bool found = false;
    while (fgets(line, sizeof(line), file))
    {
        char *fields[2];
        uint32_t iterations;
        uint8_t salt[16];
        uint8_t digest[32];
        if (split_fields(line, fields, 2) == 2 &&
            strcmp(fields[0], name) == 0 &&
            decode_password_hash(fields[1], &iterations, salt, digest))
            found = true;
        memset(salt, 0, sizeof(salt));
        memset(digest, 0, sizeof(digest));
    }
    bool read_error = ferror(file);
    bool close_error = fclose(file) != 0;
    return found && !read_error && !close_error;
}

static bool append_line(const char *path, const char *line);

bool auth_find_user(const char *name, auth_user_t *user)
{
    if (!auth_valid_name(name) || !user)
        return false;
    FILE *file = fopen("/etc/passwd", "rb");
    if (!file)
        return false;
    char line[AUTH_LINE_SIZE];
    bool found = false;
    while (fgets(line, sizeof(line), file))
    {
        char *fields[5];
        if (split_fields(line, fields, 5) != 5 ||
            strcmp(fields[0], name) != 0)
            continue;
        auth_user_t candidate = {0};
        if (!parse_u32(fields[1], &candidate.uid) ||
            !parse_u32(fields[2], &candidate.gid) ||
            strlen(fields[0]) > AUTH_NAME_MAX ||
            strlen(fields[3]) > AUTH_HOME_MAX ||
            strlen(fields[4]) > AUTH_SHELL_MAX)
            break;
        strcpy(candidate.name, fields[0]);
        strcpy(candidate.home, fields[3]);
        strcpy(candidate.shell, fields[4]);
        *user = candidate;
        found = true;
        break;
    }
    bool read_error = ferror(file);
    bool close_error = fclose(file) != 0;
    return found && !read_error && !close_error;
}

bool auth_find_uid(uint32_t uid, auth_user_t *user)
{
    if (!user)
        return false;
    FILE *file = fopen("/etc/passwd", "rb");
    if (!file)
        return false;
    char line[AUTH_LINE_SIZE];
    bool found = false;
    while (fgets(line, sizeof(line), file))
    {
        char *fields[5];
        auth_user_t candidate = {0};
        if (split_fields(line, fields, 5) != 5 ||
            !auth_valid_name(fields[0]) ||
            !parse_u32(fields[1], &candidate.uid) ||
            !parse_u32(fields[2], &candidate.gid) ||
            candidate.uid != uid ||
            strlen(fields[3]) > AUTH_HOME_MAX ||
            strlen(fields[4]) > AUTH_SHELL_MAX)
            continue;
        strcpy(candidate.name, fields[0]);
        strcpy(candidate.home, fields[3]);
        strcpy(candidate.shell, fields[4]);
        *user = candidate;
        found = true;
        break;
    }
    bool read_error = ferror(file);
    bool close_error = fclose(file) != 0;
    return found && !read_error && !close_error;
}

bool auth_verify_password(const char *name, const char *password)
{
    if (!auth_valid_name(name) || !password ||
        strlen(password) > AUTH_PASSWORD_MAX)
        return false;
    FILE *file = fopen("/etc/shadow", "rb");
    if (!file)
        file = fopen("/etc/shadow.old", "rb");
    if (!file)
        return false;
    char line[AUTH_LINE_SIZE];
    char encoded[AUTH_HASH_MAX] = {0};
    while (fgets(line, sizeof(line), file))
    {
        char *fields[2];
        if (split_fields(line, fields, 2) == 2 &&
            strcmp(fields[0], name) == 0 &&
            strlen(fields[1]) < sizeof(encoded))
            strcpy(encoded, fields[1]);
    }
    bool read_error = ferror(file);
    bool close_error = fclose(file) != 0;
    return encoded[0] && !read_error && !close_error &&
        verify_encoded(password, encoded);
}

bool auth_load_groups(
    const char *name,
    uint32_t groups[AUTH_GROUP_LIMIT],
    uint32_t *count
)
{
    if (!auth_valid_name(name) || !groups || !count)
        return false;
    FILE *file = fopen("/etc/group", "rb");
    if (!file)
        return false;
    uint32_t group_count = 0;
    char line[AUTH_LINE_SIZE];
    bool success = true;
    while (fgets(line, sizeof(line), file))
    {
        char *fields[3];
        if (split_fields(line, fields, 3) != 3)
            continue;
        uint32_t gid;
        if (!parse_u32(fields[1], &gid))
        {
            success = false;
            break;
        }
        char *member = fields[2];
        while (*member)
        {
            char *end = strchr(member, ',');
            size_t length = end ? (size_t)(end - member) : strlen(member);
            if (strlen(name) == length &&
                memcmp(member, name, length) == 0)
            {
                bool duplicate = false;
                for (uint32_t i = 0; i < group_count; i++)
                    duplicate |= groups[i] == gid;
                if (!duplicate)
                {
                    if (group_count == AUTH_GROUP_LIMIT)
                    {
                        success = false;
                        break;
                    }
                    groups[group_count++] = gid;
                }
            }
            if (!end)
                break;
            member = end + 1;
        }
        if (!success)
            break;
    }
    bool read_error = ferror(file);
    bool close_error = fclose(file) != 0;
    *count = group_count;
    return success && !read_error && !close_error;
}

bool auth_is_group_member(const char *group, const char *name)
{
    if (!auth_valid_name(group) || !auth_valid_name(name))
        return false;
    FILE *file = fopen("/etc/group", "rb");
    if (!file)
        return false;
    char line[AUTH_LINE_SIZE];
    bool found = false;
    while (fgets(line, sizeof(line), file))
    {
        char *fields[3];
        if (split_fields(line, fields, 3) != 3 ||
            strcmp(fields[0], group) != 0)
            continue;
        char *member = fields[2];
        while (*member)
        {
            char *end = strchr(member, ',');
            size_t length = end ? (size_t)(end - member) : strlen(member);
            if (strlen(name) == length &&
                memcmp(member, name, length) == 0)
                found = true;
            if (!end)
                break;
            member = end + 1;
        }
    }
    bool read_error = ferror(file);
    bool close_error = fclose(file) != 0;
    return found && !read_error && !close_error;
}

bool auth_group_id(const char *group, uint32_t *gid)
{
    if (!auth_valid_name(group) || !gid)
        return false;
    FILE *file = fopen("/etc/group", "rb");
    if (!file)
        return false;
    char line[AUTH_LINE_SIZE];
    bool found = false;
    while (fgets(line, sizeof(line), file))
    {
        char *fields[3];
        uint32_t value;
        if (split_fields(line, fields, 3) == 3 &&
            strcmp(fields[0], group) == 0 &&
            parse_u32(fields[1], &value))
        {
            *gid = value;
            found = true;
            break;
        }
    }
    bool read_error = ferror(file);
    bool close_error = fclose(file) != 0;
    return found && !read_error && !close_error;
}

static bool commit_account_file(
    const char *path,
    const char *temporary_path,
    const char *backup_path,
    uint32_t mode
)
{
    if (os_chmod(temporary_path, mode) != 0)
    {
        (void)os_unlink(temporary_path);
        return false;
    }

    FILE *existing = fopen(path, "rb");
    bool has_existing = existing != NULL;
    if (existing && fclose(existing) != 0)
        return false;
    FILE *backup = fopen(backup_path, "rb");
    if (backup)
    {
        (void)fclose(backup);
        (void)os_unlink(temporary_path);
        return false;
    }
    if (has_existing && os_rename(path, backup_path, true) < 0)
    {
        (void)os_unlink(temporary_path);
        return false;
    }
    if (os_rename(temporary_path, path, true) < 0)
    {
        if (has_existing)
            (void)os_rename(backup_path, path, true);
        (void)os_unlink(temporary_path);
        return false;
    }
    if (has_existing && os_unlink(backup_path) < 0)
        return false;
    return true;
}

static bool account_file_exists(const char *path, bool *exists)
{
    FILE *file = fopen(path, "rb");
    if (!file)
    {
        *exists = false;
        return true;
    }
    *exists = true;
    return fclose(file) == 0;
}

static bool recover_account_file(
    const char *path,
    const char *temporary_path,
    const char *backup_path
)
{
    bool current_exists;
    bool temporary_exists;
    bool backup_exists;
    if (!account_file_exists(path, &current_exists) ||
        !account_file_exists(temporary_path, &temporary_exists) ||
        !account_file_exists(backup_path, &backup_exists))
        return false;

    if (backup_exists)
    {
        if (current_exists)
        {
            if (os_unlink(backup_path) < 0)
                return false;
        }
        else
        {
            if (os_rename(backup_path, path, true) < 0)
                return false;
            current_exists = true;
        }
    }
    if (temporary_exists)
    {
        if (current_exists)
        {
            if (os_unlink(temporary_path) < 0)
                return false;
        }
        else if (os_unlink(temporary_path) < 0)
            return false;
    }
    return true;
}

static bool passwd_entry_already_written(
    const char *path,
    const char *name,
    uint32_t uid,
    uint32_t gid,
    const char *home,
    const char *shell,
    bool *duplicate
)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return false;
    *duplicate = false;
    char line[AUTH_LINE_SIZE];
    bool valid = true;
    while (fgets(line, sizeof(line), file))
    {
        char *fields[5];
        uint32_t existing_uid;
        uint32_t existing_gid;
        if (split_fields(line, fields, 5) != 5 ||
            !parse_u32(fields[1], &existing_uid) ||
            !parse_u32(fields[2], &existing_gid))
        {
            valid = false;
            break;
        }
        if (strcmp(fields[0], name) == 0 ||
            existing_uid == uid)
        {
            if (strcmp(fields[0], name) != 0 ||
                existing_uid != uid || existing_gid != gid ||
                strcmp(fields[3], home) != 0 ||
                strcmp(fields[4], shell) != 0)
            {
                valid = false;
                break;
            }
            *duplicate = true;
        }
    }
    if (ferror(file))
        valid = false;
    if (fclose(file) != 0)
        valid = false;
    return valid;
}

static bool migrate_legacy_passwd(void)
{
    static const char path[] = "/etc/passwd";
    static const char temporary_path[] = "/etc/passwd.new";
    static const char backup_path[] = "/etc/passwd.old";
    FILE *source = fopen(path, "rb");
    if (!source)
        return errno == ENOENT;
    FILE *temporary = fopen(temporary_path, "wb");
    if (!temporary)
    {
        (void)fclose(source);
        return false;
    }

    char line[AUTH_LINE_SIZE];
    bool success = true;
    bool migrated = false;
    while (fgets(line, sizeof(line), source))
    {
        if (!line[0])
        {
            int byte;
            while ((byte = fgetc(source)) != EOF)
            {
                if (byte)
                    success = false;
            }
            if (ferror(source))
                success = false;
            break;
        }
        size_t length = strlen(line);
        if (length == sizeof(line) - 1 &&
            line[length - 1] != '\n' && !feof(source))
        {
            success = false;
            break;
        }

        char parsed[AUTH_LINE_SIZE];
        memcpy(parsed, line, length + 1);
        char *fields[5];
        size_t field_count = split_fields(parsed, fields, 5);
        if (field_count == 5)
        {
            if (fwrite(line, 1, length, temporary) != length)
                success = false;
            if (success && (!length || line[length - 1] != '\n') &&
                fwrite("\n", 1, 1, temporary) != 1)
                success = false;
        }
        else if (field_count == 3)
        {
            uint32_t uid;
            uint32_t gid;
            char home[AUTH_HOME_MAX + 1];
            int home_length;
            if (!auth_valid_name(fields[0]) ||
                !parse_u32(fields[1], &uid) ||
                (!parse_u32(fields[2], &gid) &&
                 !auth_group_id(fields[2], &gid)))
            {
                success = false;
                break;
            }
            if (uid == 0)
                home_length = snprintf(home, sizeof(home), "/root");
            else
                home_length = snprintf(
                    home, sizeof(home), "/home/%s", fields[0]);
            if (home_length <= 0 ||
                (size_t)home_length >= sizeof(home))
            {
                success = false;
                break;
            }
            bool duplicate;
            if (fflush(temporary) != 0 ||
                !passwd_entry_already_written(
                    temporary_path,
                    fields[0],
                    uid,
                    gid,
                    home,
                    "/bin/sh",
                    &duplicate))
            {
                success = false;
                break;
            }
            if (duplicate)
                continue;
            if (fprintf(
                    temporary,
                    "%s:%u:%u:%s:/bin/sh\n",
                    fields[0],
                    uid,
                    gid,
                    home) < 0)
                success = false;
            migrated = true;
        }
        else
            success = false;

        if (!success)
            break;
    }
    if (ferror(source))
        success = false;
    if (fclose(source) != 0)
        success = false;
    if (fclose(temporary) != 0)
        success = false;
    if (!success || !migrated)
    {
        (void)os_unlink(temporary_path);
        return success;
    }
    return commit_account_file(
        path, temporary_path, backup_path, 0644);
}

bool auth_recover_databases(void)
{
    if (os_geteuid() != 0)
        return false;
    return recover_account_file(
               "/etc/passwd", "/etc/passwd.new", "/etc/passwd.old") &&
        recover_account_file(
            "/etc/shadow", "/etc/shadow.new", "/etc/shadow.old") &&
        recover_account_file(
            "/etc/group", "/etc/group.new", "/etc/group.old");
}

bool auth_migrate_legacy_passwd(void)
{
    return os_geteuid() == 0 && migrate_legacy_passwd();
}

static bool rewrite_account_database(
    const char *path,
    const char *temporary_path,
    const char *backup_path,
    uint32_t mode,
    const char *name,
    size_t field_count,
    bool remove_records,
    bool remove_group_member,
    const char *group_filter
)
{
    FILE *source = fopen(path, "rb");
    if (!source)
        return false;
    FILE *temporary = fopen(temporary_path, "wb");
    if (!temporary)
    {
        (void)fclose(source);
        return false;
    }

    char line[AUTH_LINE_SIZE];
    bool found_record = false;
    bool success = true;
    while (fgets(line, sizeof(line), source))
    {
        size_t length = strlen(line);
        if (length == sizeof(line) - 1 &&
            line[length - 1] != '\n' && !feof(source))
        {
            success = false;
            break;
        }
        char parsed[AUTH_LINE_SIZE];
        memcpy(parsed, line, length + 1);
        char *fields[5];
        if (split_fields(parsed, fields, field_count) != field_count)
        {
            success = false;
            break;
        }

        if (remove_records && strcmp(fields[0], name) == 0)
        {
            found_record = true;
            continue;
        }
        if (remove_group_member)
        {
            bool member_removed = false;
            bool generated_line = false;
            if (group_filter && strcmp(fields[0], group_filter) != 0)
            {
                if (fwrite(line, 1, length, temporary) != length)
                    success = false;
            }
            else
            {
                generated_line = true;
                const char *member = fields[2];
                if (fprintf(
                        temporary, "%s:%s:", fields[0], fields[1]) < 0)
                    success = false;
                bool first_member = true;
                while (*member)
                {
                    const char *end = strchr(member, ',');
                    size_t member_length =
                        end ? (size_t)(end - member) : strlen(member);
                    bool is_target = strlen(name) == member_length &&
                        memcmp(member, name, member_length) == 0;
                    if (is_target)
                        member_removed = true;
                    else
                    {
                        if (!first_member &&
                            fwrite(",", 1, 1, temporary) != 1)
                            success = false;
                        if (fwrite(member, 1, member_length, temporary) !=
                            member_length)
                            success = false;
                        first_member = false;
                    }
                    if (!end)
                        break;
                    member = end + 1;
                }
                if (fwrite("\n", 1, 1, temporary) != 1)
                    success = false;
            }
            found_record |= member_removed;
            if (!generated_line && (!length || line[length - 1] != '\n') &&
                fwrite("\n", 1, 1, temporary) != 1)
                success = false;
        }
        else if (fwrite(line, 1, length, temporary) != length)
            success = false;

        if (!success)
            break;
        if (!remove_group_member &&
            (!length || line[length - 1] != '\n'))
        {
            if (fwrite("\n", 1, 1, temporary) != 1)
            {
                success = false;
                break;
            }
        }
    }
    if (ferror(source))
        success = false;
    if (fclose(source) != 0)
        success = false;
    if (fclose(temporary) != 0)
        success = false;
    if (!success || (remove_records && !found_record))
    {
        (void)os_unlink(temporary_path);
        return false;
    }
    return commit_account_file(
        path, temporary_path, backup_path, mode);
}

bool auth_add_group_member(
    const char *group,
    uint32_t gid,
    const char *name
)
{
    if (os_geteuid() != 0 || !auth_valid_name(group) ||
        !auth_valid_name(name))
        return false;
    if (auth_is_group_member(group, name))
        return true;
    static const char path[] = "/etc/group";
    static const char temporary_path[] = "/etc/group.new";
    static const char backup_path[] = "/etc/group.old";
    FILE *source = fopen(path, "rb");
    if (!source)
        return false;
    FILE *temporary = fopen(temporary_path, "wb");
    if (!temporary)
    {
        (void)fclose(source);
        return false;
    }

    char line[AUTH_LINE_SIZE];
    bool found = false;
    bool success = true;
    while (fgets(line, sizeof(line), source))
    {
        size_t length = strlen(line);
        if (length == sizeof(line) - 1 &&
            line[length - 1] != '\n' && !feof(source))
        {
            success = false;
            break;
        }
        char parsed[AUTH_LINE_SIZE];
        memcpy(parsed, line, length + 1);
        char *fields[3];
        size_t field_count = split_fields(parsed, fields, 3);
        if (field_count != 3)
        {
            success = false;
            break;
        }
        bool wrote_replacement = false;
        if (strcmp(fields[0], group) == 0)
        {
            uint32_t stored_gid;
            if (found || !parse_u32(fields[1], &stored_gid) ||
                stored_gid != gid)
            {
                success = false;
                break;
            }
            found = true;
            bool member_found = false;
            const char *member = fields[2];
            while (*member)
            {
                const char *end = strchr(member, ',');
                size_t member_length =
                    end ? (size_t)(end - member) : strlen(member);
                if (strlen(name) == member_length &&
                    memcmp(member, name, member_length) == 0)
                    member_found = true;
                if (!end)
                    break;
                member = end + 1;
            }
            if (member_found)
            {
                if (fwrite(line, 1, length, temporary) != length)
                    success = false;
            }
            else if (fprintf(
                         temporary,
                         "%s:%s:%s%s%s\n",
                         fields[0],
                         fields[1],
                         fields[2],
                         *fields[2] ? "," : "",
                         name) < 0)
                success = false;
            else
                wrote_replacement = true;
        }
        else
        {
            if (fwrite(line, 1, length, temporary) != length)
                success = false;
        }
        if (!success)
            break;
        if (!wrote_replacement &&
            (!length || line[length - 1] != '\n'))
        {
            if (fwrite("\n", 1, 1, temporary) != 1)
            {
                success = false;
                break;
            }
        }
    }
    if (ferror(source))
        success = false;
    if (fclose(source) != 0)
        success = false;
    if (success && !found &&
        fprintf(temporary, "%s:%u:%s\n", group, gid, name) < 0)
        success = false;
    if (fclose(temporary) != 0)
        success = false;
    if (!success)
    {
        (void)os_unlink(temporary_path);
        return false;
    }
    return commit_account_file(
        path, temporary_path, backup_path, 0644);
}

bool auth_remove_group_member(const char *group, const char *name)
{
    uint32_t gid;
    if (os_geteuid() != 0 || !auth_valid_name(group) ||
        !auth_valid_name(name) ||
        !auth_find_user(name, &(auth_user_t){0}) ||
        !auth_group_id(group, &gid))
        return false;
    if (!auth_is_group_member(group, name))
        return true;
    return rewrite_account_database(
        "/etc/group",
        "/etc/group.new",
        "/etc/group.old",
        0644,
        name,
        3,
        false,
        true,
        group);
}

bool auth_add_group(const char *name, uint32_t gid)
{
    if (os_geteuid() != 0 || !auth_valid_name(name))
        return false;
    FILE *file = fopen("/etc/group", "rb");
    if (file)
    {
        char line[AUTH_LINE_SIZE];
        bool duplicate = false;
        while (fgets(line, sizeof(line), file))
        {
            char *fields[3];
            uint32_t existing_gid;
            if (split_fields(line, fields, 3) == 3 &&
                ((strcmp(fields[0], name) == 0) ||
                 (parse_u32(fields[1], &existing_gid) &&
                  existing_gid == gid)))
                duplicate = true;
        }
        bool read_error = ferror(file);
        bool close_error = fclose(file) != 0;
        if (read_error || close_error || duplicate)
            return false;
    }
    char line[AUTH_LINE_SIZE];
    int length = snprintf(line, sizeof(line), "%s:%u:", name, gid);
    return length > 0 && (size_t)length < sizeof(line) &&
        append_line("/etc/group", line) &&
        os_chmod("/etc/group", 0644) == 0;
}

bool auth_next_ids(uint32_t *uid, uint32_t *gid)
{
    if (os_geteuid() != 0 || !uid || !gid)
        return false;
    FILE *file = fopen("/etc/passwd", "rb");
    if (!file)
        return false;
    uint32_t max_uid = 999;
    uint32_t max_gid = 999;
    char line[AUTH_LINE_SIZE];
    bool success = true;
    while (fgets(line, sizeof(line), file))
    {
        char *fields[5];
        uint32_t current_uid;
        uint32_t current_gid;
        if (split_fields(line, fields, 5) != 5 ||
            !parse_u32(fields[1], &current_uid) ||
            !parse_u32(fields[2], &current_gid))
        {
            success = false;
            break;
        }
        if (current_uid > max_uid)
            max_uid = current_uid;
        if (current_gid > max_gid)
            max_gid = current_gid;
    }
    bool read_error = ferror(file);
    bool close_error = fclose(file) != 0;
    if (!success || read_error || close_error ||
        max_uid == UINT32_MAX)
        return false;
    file = fopen("/etc/group", "rb");
    if (!file)
        return false;
    while (fgets(line, sizeof(line), file))
    {
        char *fields[3];
        uint32_t current_gid;
        if (split_fields(line, fields, 3) != 3 ||
            !parse_u32(fields[1], &current_gid))
        {
            success = false;
            break;
        }
        if (current_gid > max_gid)
            max_gid = current_gid;
    }
    read_error = ferror(file);
    close_error = fclose(file) != 0;
    if (!success || read_error || close_error ||
        max_gid == UINT32_MAX)
        return false;
    *uid = max_uid + 1;
    *gid = max_gid + 1;
    if (*uid < 1000)
        *uid = 1000;
    if (*gid < 1000)
        *gid = 1000;
    return true;
}

static bool append_line(const char *path, const char *line)
{
    FILE *file = fopen(path, "ab");
    if (!file)
        return false;
    size_t length = strlen(line);
    bool success = fwrite(line, 1, length, file) == length &&
        fwrite("\n", 1, 1, file) == 1;
    if (fclose(file) != 0)
        success = false;
    return success;
}

static bool replace_shadow_record(const char *name, const char *hash)
{
    static const char current_path[] = "/etc/shadow";
    static const char temporary_path[] = "/etc/shadow.new";
    static const char backup_path[] = "/etc/shadow.old";
    FILE *source = fopen(current_path, "rb");
    FILE *temporary = fopen(temporary_path, "wb");
    if (!temporary)
    {
        if (source)
            fclose(source);
        return false;
    }

    char line[AUTH_LINE_SIZE];
    bool success = true;
    if (source)
    {
        while (fgets(line, sizeof(line), source))
        {
            size_t length = strlen(line);
            if (length == sizeof(line) - 1 &&
                line[length - 1] != '\n' && !feof(source))
            {
                success = false;
                break;
            }
            char *separator = strchr(line, ':');
            if (separator && (size_t)(separator - line) == strlen(name) &&
                memcmp(line, name, strlen(name)) == 0)
                continue;
            if (fwrite(line, 1, length, temporary) != length)
            {
                success = false;
                break;
            }
            if (!length || line[length - 1] != '\n')
            {
                if (fwrite("\n", 1, 1, temporary) != 1)
                {
                    success = false;
                    break;
                }
            }
        }
        if (ferror(source))
            success = false;
        if (fclose(source) != 0)
            success = false;
    }
    if (success)
    {
        int written = fprintf(temporary, "%s:%s\n", name, hash);
        if (written <= 0)
            success = false;
    }
    if (fclose(temporary) != 0)
        success = false;
    if (!success || os_chmod(temporary_path, 0600) != 0)
    {
        (void)os_unlink(temporary_path);
        return false;
    }

    FILE *existing = fopen(current_path, "rb");
    bool has_existing = existing != NULL;
    if (existing && fclose(existing) != 0)
        return false;
    FILE *backup = fopen(backup_path, "rb");
    if (backup)
    {
        fclose(backup);
        (void)os_unlink(temporary_path);
        return false;
    }
    if (has_existing &&
        os_rename(current_path, backup_path, true) < 0)
    {
        (void)os_unlink(temporary_path);
        return false;
    }
    if (os_rename(temporary_path, current_path, true) < 0)
    {
        if (has_existing)
            (void)os_rename(backup_path, current_path, true);
        (void)os_unlink(temporary_path);
        return false;
    }
    if (has_existing && os_unlink(backup_path) < 0)
        return false;
    return true;
}

bool auth_set_password(const char *name, const char *password)
{
    if (os_geteuid() != 0 || !auth_find_user(name, &(auth_user_t){0}))
        return false;
    char hash[AUTH_HASH_MAX];
    char line[AUTH_NAME_MAX + AUTH_HASH_MAX + 2];
    if (!auth_hash_password(password, hash))
        return false;
    int length = snprintf(line, sizeof(line), "%s:%s", name, hash);
    memset(hash, 0, sizeof(hash));
    return length > 0 && (size_t)length < sizeof(line) &&
        replace_shadow_record(name, line + strlen(name) + 1);
}

bool auth_delete_user(const char *name)
{
    auth_user_t user;
    if (os_geteuid() != 0 || !auth_valid_name(name) ||
        strcmp(name, "root") == 0 ||
        !auth_find_user(name, &user) || user.uid == 0)
        return false;
    if (!rewrite_account_database(
            "/etc/passwd",
            "/etc/passwd.new",
            "/etc/passwd.old",
            0644,
            name,
            5,
            true,
            false,
            NULL))
        return false;
    if (!rewrite_account_database(
            "/etc/shadow",
            "/etc/shadow.new",
            "/etc/shadow.old",
            0600,
            name,
            2,
            true,
            false,
            NULL))
        return false;
    return rewrite_account_database(
        "/etc/group",
        "/etc/group.new",
        "/etc/group.old",
        0644,
        name,
        3,
        false,
        true,
        NULL);
}

bool auth_delete_group(const char *name)
{
    if (os_geteuid() != 0 || !auth_valid_name(name) ||
        strcmp(name, "root") == 0)
        return false;
    uint32_t gid;
    if (!auth_group_id(name, &gid))
        return false;

    FILE *accounts = fopen("/etc/passwd", "rb");
    if (!accounts)
        return false;
    bool in_use = false;
    bool success = true;
    char line[AUTH_LINE_SIZE];
    while (fgets(line, sizeof(line), accounts))
    {
        char *fields[5];
        uint32_t primary_gid;
        if (split_fields(line, fields, 5) != 5 ||
            !parse_u32(fields[2], &primary_gid))
        {
            success = false;
            break;
        }
        if (primary_gid == gid)
            in_use = true;
    }
    if (ferror(accounts))
        success = false;
    if (fclose(accounts) != 0)
        success = false;
    if (!success || in_use)
        return false;

    return rewrite_account_database(
        "/etc/group",
        "/etc/group.new",
        "/etc/group.old",
        0644,
        name,
        3,
        true,
        false,
        NULL);
}

bool auth_add_user(
    const char *name,
    uint32_t uid,
    uint32_t gid,
    const char *home,
    const char *shell,
    const char *password
)
{
    auth_user_t existing_uid;
    if (os_geteuid() != 0 || !auth_valid_name(name) ||
        !home || home[0] != '/' || !shell || shell[0] != '/' ||
        auth_find_user(name, &(auth_user_t){0}) ||
        auth_find_uid(uid, &existing_uid))
        return false;
    char hash[AUTH_HASH_MAX];
    if (!auth_hash_password(password, hash))
        return false;
    char passwd_line[AUTH_LINE_SIZE];
    char group_line[AUTH_LINE_SIZE];
    char shadow_line[AUTH_LINE_SIZE];
    int passwd_length = snprintf(
        passwd_line,
        sizeof(passwd_line),
        "%s:%u:%u:%s:%s",
        name,
        uid,
        gid,
        home,
        shell);
    int group_length = snprintf(
        group_line,
        sizeof(group_line),
        "%s:%u:%s",
        name,
        gid,
        name);
    int shadow_length = snprintf(
        shadow_line,
        sizeof(shadow_line),
        "%s:%s",
        name,
        hash);
    memset(hash, 0, sizeof(hash));
    if (passwd_length <= 0 ||
        (size_t)passwd_length >= sizeof(passwd_line) ||
        group_length <= 0 ||
        (size_t)group_length >= sizeof(group_line) ||
        shadow_length <= 0 ||
        (size_t)shadow_length >= sizeof(shadow_line))
        return false;
    if (!append_line("/etc/group", group_line) ||
        !append_line("/etc/shadow", shadow_line) ||
        !append_line("/etc/passwd", passwd_line))
        return false;
    return os_chmod("/etc/passwd", 0644) == 0 &&
        os_chmod("/etc/group", 0644) == 0 &&
        os_chmod("/etc/shadow", 0600) == 0;
}

bool auth_ensure_root(const char *password)
{
    auth_user_t root;
    if (auth_find_user("root", &root))
    {
        if (os_isdir("/root") != 1 && os_mkdir("/root") < 0)
            return false;
        return auth_set_password("root", password);
    }
    if (os_isdir("/root") != 1 && os_mkdir("/root") < 0)
        return false;
    return auth_add_user(
        "root", 0, 0, "/root", "/bin/sh", password);
}
#endif
