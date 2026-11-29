#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../src/auth.h"

int main(void)
{
    static const uint8_t expected[32] = {
        0x32, 0x67, 0xa0, 0x66, 0x14, 0xb9, 0xd0, 0x90,
        0xbc, 0x3e, 0x68, 0x4e, 0xeb, 0xdb, 0x6a, 0xf8,
        0xee, 0x75, 0x3c, 0xf8, 0x0b, 0x7f, 0x7f, 0x7c,
        0xf5, 0xe6, 0x76, 0xc6, 0x54, 0x22, 0xd0, 0x54
    };
    static const uint8_t expected_two_rounds[32] = {
        0x8d, 0xb3, 0x27, 0x7e, 0xd0, 0x85, 0xe8, 0xab,
        0x63, 0xe4, 0xfd, 0xd5, 0xc1, 0x1e, 0x6c, 0x60,
        0xbd, 0x37, 0x88, 0xab, 0x41, 0x64, 0xf2, 0x5d,
        0x63, 0x49, 0x78, 0x6f, 0xa6, 0x26, 0x20, 0x23
    };
    const uint8_t salt[16] = {
        's', 'a', 'l', 't', 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0
    };
    uint8_t derived[32];
    if (!auth_derive_key("password", salt, 1, derived) ||
        memcmp(derived, expected, sizeof(expected)) != 0 ||
        !auth_derive_key("password", salt, 2, derived) ||
        memcmp(derived, expected_two_rounds,
               sizeof(expected_two_rounds)) != 0 ||
        auth_derive_key("", salt, 1, derived) ||
        auth_derive_key("password", salt, 0, derived))
    {
        fprintf(stderr, "auth crypto test failed\n");
        return 1;
    }
    puts("PBKDF2-HMAC-SHA256 known-answer test passed");
    return 0;
}
