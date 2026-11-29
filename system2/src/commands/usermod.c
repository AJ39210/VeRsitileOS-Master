#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <os/gui.h>
#include "../auth.h"
#include "common.h"

static bool split_arguments(
    const char *input,
    char *option,
    size_t option_capacity,
    char *group,
    size_t group_capacity,
    char *user,
    size_t user_capacity
)
{
    char *outputs[] = {option, group, user};
    size_t capacities[] = {
        option_capacity, group_capacity, user_capacity
    };
    const char *cursor = input;
    for (size_t field = 0; field < 3; field++)
    {
        while (*cursor == ' ' || *cursor == '\t')
            cursor++;
        size_t length = 0;
        while (*cursor && *cursor != ' ' && *cursor != '\t')
        {
            if (length + 1 >= capacities[field])
                return false;
            outputs[field][length++] = *cursor++;
        }
        if (!length)
            return false;
        outputs[field][length] = '\0';
    }
    while (*cursor == ' ' || *cursor == '\t')
        cursor++;
    return *cursor == '\0';
}

int main(int argc, char **argv)
{
    if (os_geteuid() != 0)
    {
        put_text("usermod: must be run as root\n");
        return 1;
    }
    char option[32];
    char group[32];
    char username[32];
    uint32_t gid;
    bool add_member = false;
    bool remove_member = false;
    if (argc != 2 ||
        !split_arguments(
            argv[1], option, sizeof(option),
            group, sizeof(group), username, sizeof(username)) ||
        !((add_member = strcmp(option, "-aG") == 0) ||
          (remove_member = strcmp(option, "-rG") == 0)) ||
        !auth_find_user(username, &(auth_user_t){0}) ||
        !auth_group_id(group, &gid))
    {
        put_text("Usage: usermod -aG|-rG group username\n");
        return 2;
    }
    if ((add_member && !auth_add_group_member(group, gid, username)) ||
        (remove_member && !auth_remove_group_member(group, username)))
    {
        put_text("usermod: could not update group membership\n");
        return 1;
    }
    printf("%s %s %s group %s\n",
           add_member ? "Added" : "Removed",
           username,
           add_member ? "to" : "from",
           group);
    return 0;
}
