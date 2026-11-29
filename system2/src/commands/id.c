#include <stdint.h>
#include <stdio.h>

#include <os/gui.h>
#include "../auth.h"

int main(void)
{
    auth_user_t user;
    uint32_t groups[AUTH_GROUP_LIMIT];
    if (!auth_find_uid(os_getuid(), &user))
    {
        puts("id: could not read current credentials");
        return 1;
    }
    int64_t result = os_getgroups(groups, AUTH_GROUP_LIMIT);
    if (result < 0 || (uint64_t)result > AUTH_GROUP_LIMIT)
    {
        puts("id: could not read supplementary groups");
        return 1;
    }
    uint32_t count = (uint32_t)result;
    printf("uid=%u(%s) gid=%u groups=%u",
           user.uid, user.name, os_getgid(), os_getegid());
    for (uint32_t i = 0; i < count; i++)
        printf(",%u", groups[i]);
    putchar('\n');
    return 0;
}
