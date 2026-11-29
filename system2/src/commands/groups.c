#include <stdint.h>
#include <stdio.h>

#include <os/gui.h>
#include "../auth.h"

int main(void)
{
    uint32_t groups[AUTH_GROUP_LIMIT];
    int64_t count = os_getgroups(groups, AUTH_GROUP_LIMIT);
    if (count < 0 || count > AUTH_GROUP_LIMIT)
    {
        puts("groups: could not read supplementary groups");
        return 1;
    }
    printf("%u", os_getegid());
    for (int64_t i = 0; i < count; i++)
        printf(" %u", groups[i]);
    putchar('\n');
    return 0;
}
