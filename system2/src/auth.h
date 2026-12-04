#ifndef SYSTEM2_AUTH_H
#define SYSTEM2_AUTH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AUTH_NAME_MAX 31
#define AUTH_HOME_MAX 127
#define AUTH_SHELL_MAX 127
#define AUTH_GROUP_LIMIT 16
#define AUTH_PASSWORD_MAX 63
#define AUTH_HASH_MAX 128

typedef struct
{
    char name[AUTH_NAME_MAX + 1];
    uint32_t uid;
    uint32_t gid;
    char home[AUTH_HOME_MAX + 1];
    char shell[AUTH_SHELL_MAX + 1];
} auth_user_t;

bool auth_valid_name(const char *name);
bool auth_read_secret(
    const char *prompt,
    char *password,
    size_t capacity
);
bool auth_derive_key(
    const char *password,
    const uint8_t salt[16],
    uint32_t iterations,
    uint8_t output[32]
);
bool auth_hash_password(const char *password, char hash[AUTH_HASH_MAX]);
bool auth_find_user(const char *name, auth_user_t *user);
bool auth_find_uid(uint32_t uid, auth_user_t *user);
bool auth_has_password(const char *name);
bool auth_verify_password(const char *name, const char *password);
bool auth_load_groups(
    const char *name,
    uint32_t groups[AUTH_GROUP_LIMIT],
    uint32_t *count
);
bool auth_is_group_member(const char *group, const char *name);
bool auth_group_id(const char *group, uint32_t *gid);
bool auth_add_group_member(
    const char *group,
    uint32_t gid,
    const char *name
);
bool auth_remove_group_member(const char *group, const char *name);
bool auth_add_group(const char *name, uint32_t gid);
bool auth_next_ids(uint32_t *uid, uint32_t *gid);
bool auth_add_user(
    const char *name,
    uint32_t uid,
    uint32_t gid,
    const char *home,
    const char *shell,
    const char *password
);
bool auth_set_password(const char *name, const char *password);
bool auth_ensure_root(const char *password);
bool auth_delete_user(const char *name);
bool auth_delete_group(const char *name);
bool auth_recover_databases(void);
bool auth_migrate_legacy_passwd(void);

#endif
