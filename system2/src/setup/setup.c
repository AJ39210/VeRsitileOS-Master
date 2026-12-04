#include <stdbool.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <os/gui.h>
#include "../auth.h"

#define USERNAME_SIZE 32
#define HOSTNAME_SIZE 64
#define DOMAIN_SIZE 128
#define DESKTOP_SIZE 256

static void write_text(const char *text)
{
    if (text)
        (void)write(STDOUT_FILENO, text, strlen(text));
}

static bool setup_error(const char *message)
{
    write_text("setup: ");
    write_text(message);
    write_text("\n");
    return false;
}

static bool read_value(
    const char *prompt,
    char *value,
    size_t capacity
)
{
    write_text(prompt);
    if (!value || capacity < 2)
        return false;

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
            return false;
        if (character == '\r' || character == '\n')
        {
            write_text("\n");
            break;
        }
        if (character == '\b' || character == 127)
        {
            if (overflow_count)
                overflow_count--;
            else if (length)
                value[--length] = '\0';
            else
                continue;
            write_text("\b \b");
            continue;
        }
        if (character < 32 || character > 126)
            continue;
        if (!overflow_count && length + 1 < capacity)
        {
            value[length++] = character;
            value[length] = '\0';
        }
        else
        {
            if (overflow_count != (size_t)-1)
                overflow_count++;
        }
        (void)write(STDOUT_FILENO, &character, 1);
    }

    value[length] = '\0';
    return !overflow_count && length > 0;
}

static bool read_secret(
    const char *prompt,
    char *value,
    size_t capacity
)
{
    write_text(prompt);
    if (!value || capacity < 2)
        return false;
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
            return false;
        if (character == '\r' || character == '\n')
        {
            write_text("\n");
            break;
        }
        if (character == '\b' || character == 127)
        {
            if (overflow_count)
                overflow_count--;
            else if (length)
                value[--length] = '\0';
            continue;
        }
        if (character < 32 || character > 126)
            continue;
        if (length + 1 >= capacity)
        {
            if (overflow_count != (size_t)-1)
                overflow_count++;
            continue;
        }
        value[length++] = character;
        value[length] = '\0';
    }
    value[length] = '\0';
    if (overflow_count || length < 8)
    {
        memset(value, 0, capacity);
        return false;
    }
    return true;
}

static bool confirm_password(char password[AUTH_PASSWORD_MAX + 1])
{
    char confirmation[AUTH_PASSWORD_MAX + 1] = {0};
    bool read_ok = read_secret(
        "Confirm password: ", confirmation, sizeof(confirmation));
    bool matches = read_ok && strcmp(password, confirmation) == 0;
    memset(confirmation, 0, sizeof(confirmation));
    if (!matches)
    {
        memset(password, 0, AUTH_PASSWORD_MAX + 1);
        write_text("setup: passwords did not match or were too short\n");
    }
    return matches;
}

static bool valid_username(const char *value)
{
    if (!*value || strcmp(value, "root") == 0)
        return false;
    for (size_t i = 0; value[i]; i++)
    {
        char character = value[i];
        if (!((character >= 'a' && character <= 'z') ||
              (character >= 'A' && character <= 'Z') ||
              (character >= '0' && character <= '9') ||
              character == '_' || character == '-'))
            return false;
    }
    return true;
}

static bool valid_hostname(const char *value)
{
    size_t length = strlen(value);
    if (!length || length > 63 ||
        value[0] == '-' || value[length - 1] == '-')
        return false;
    for (size_t i = 0; i < length; i++)
    {
        char character = value[i];
        if (!((character >= 'a' && character <= 'z') ||
              (character >= 'A' && character <= 'Z') ||
              (character >= '0' && character <= '9') ||
              character == '-'))
            return false;
    }
    return true;
}

static bool normalize_domain(char domain[DOMAIN_SIZE])
{
    size_t length = strlen(domain);
    if (!length)
        return false;
    if (length < 4 ||
        memcmp(domain + length - 4, ".dom", 4) != 0)
    {
        if (length + 4 >= DOMAIN_SIZE)
            return false;
        memcpy(domain + length, ".dom", 5);
        length += 4;
    }
    if (length > 120 || domain[0] == '.' || domain[0] == '-' ||
        domain[length - 5] == '.' || domain[length - 5] == '-')
        return false;
    for (size_t i = 0; i < length - 4; i++)
    {
        char character = domain[i];
        if (!((character >= 'a' && character <= 'z') ||
              (character >= 'A' && character <= 'Z') ||
              (character >= '0' && character <= '9') ||
              character == '-' || character == '.'))
            return false;
        if (character == '.' &&
            (i == 0 || domain[i - 1] == '.' || domain[i - 1] == '-'))
            return false;
    }
    return true;
}

static bool detect_desktop(char desktop[DESKTOP_SIZE])
{
    os_directory_entry_t entries[8];
    os_directory_request_t request = {
        .capacity = sizeof(entries) / sizeof(entries[0])
    };
    memcpy(request.path, "/etc/xsession", sizeof("/etc/xsession"));
    for (;;)
    {
        int64_t count = os_readdir(&request, entries);
        if (count < 0)
            break;
        for (int64_t i = 0; i < count; i++)
        {
            if (entries[i].is_directory)
                continue;
            char path[DESKTOP_SIZE];
            int written = snprintf(
                path,
                sizeof(path),
                "/etc/xsession/%s",
                entries[i].name);
            if (written <= 0 || (size_t)written >= sizeof(path))
                continue;
            FILE *candidate = fopen(path, "rb");
            if (!candidate)
                continue;
            unsigned char magic[4];
            bool is_elf = fread(magic, 1, sizeof(magic), candidate) ==
                    sizeof(magic) &&
                magic[0] == 0x7f && magic[1] == 'E' &&
                magic[2] == 'L' && magic[3] == 'F';
            if (fclose(candidate) != 0)
                return false;
            if (is_elf)
            {
                memcpy(desktop, path, (size_t)written + 1);
                return true;
            }
        }
        request.offset += (uint64_t)count;
        if (count < (int64_t)(sizeof(entries) / sizeof(entries[0])))
            break;
    }
    memcpy(desktop, "Unknown / terminal",
        sizeof("Unknown / terminal"));
    return true;
}

static bool ensure_directory(const char *path)
{
    int64_t result = os_isdir(path);
    if (result == 1)
        return true;
    return os_mkdir(path) == 0;
}

static bool write_config(const char *path, const char *contents)
{
    FILE *file = fopen(path, "wb");
    if (!file)
        return false;
    size_t length = strlen(contents);
    bool success = fwrite(contents, 1, length, file) == length;
    if (fclose(file) != 0)
        success = false;
    return success;
}

static bool write_settings(
    const char *hostname,
    const char *username,
    const char *domain,
    const char *desktop,
    const char *user_password,
    const char *root_password,
    bool automatic_login
)
{
    char user_path[DESKTOP_SIZE];
    char user_contents[160];
    char home_path[DESKTOP_SIZE];
    int user_path_length = snprintf(
        user_path,
        sizeof(user_path),
        "/etc/system/users/%s",
        username);
    int home_path_length = snprintf(
        home_path,
        sizeof(home_path),
        "/home/%s",
        username);
    int user_contents_length = snprintf(
        user_contents,
        sizeof(user_contents),
        "instance_user=(%s) root?= n\nhome=%s\n",
        username,
        home_path);
    if (user_path_length <= 0 ||
        (size_t)user_path_length >= sizeof(user_path) ||
        home_path_length <= 0 ||
        (size_t)home_path_length >= sizeof(home_path) ||
        user_contents_length <= 0 ||
        (size_t)user_contents_length >= sizeof(user_contents))
        return setup_error("could not prepare account settings paths");
    if (!ensure_directory("/etc") ||
        !ensure_directory("/etc/system") ||
        !ensure_directory("/etc/system/users") ||
        !ensure_directory("/home") ||
        !ensure_directory(home_path))
        return setup_error("could not create required settings directories");

    char line[DESKTOP_SIZE + 96];
    int line_length = snprintf(line, sizeof(line), "%s\n", hostname);
    if (line_length <= 0 || (size_t)line_length >= sizeof(line))
        return setup_error("hostname setting is too long");
    if (!write_config("/etc/system/host", line))
        return setup_error("could not write /etc/system/host");
    line_length = snprintf(
        line,
        sizeof(line),
        "Name=NT Desktop\nWM=NT Window manager\nEnvironment=%s\n",
        desktop);
    if (line_length <= 0 || (size_t)line_length >= sizeof(line))
        return setup_error("desktop identity settings are too long");
    if (!write_config("/etc/system/desktop", line))
        return setup_error("could not write /etc/system/desktop");
    if (!auth_ensure_root(root_password))
        return setup_error("could not create the root account or password");
    if (os_chmod("/root", 0700) < 0 ||
        os_chown(home_path, 1000, 1000) < 0 ||
        os_chmod(home_path, 0700) < 0)
        return setup_error("could not secure the account home directories");
    auth_user_t existing_user;
    if (auth_find_user(username, &existing_user))
    {
        if (existing_user.uid != 1000 || existing_user.gid != 1000 ||
            strcmp(existing_user.home, home_path) != 0 ||
            !auth_set_password(username, user_password))
            return setup_error("could not update the regular account");
    }
    else if (!auth_add_user(
                 username, 1000, 1000, home_path, "/bin/sh", user_password))
        return setup_error("could not create the regular account");
    if (!auth_add_group_member("sudo", 27, username))
        return setup_error("could not add the account to the sudo group");
    if (os_chmod("/sbin/sudo", 04755) < 0 ||
        os_chmod("/sbin/su", 04755) < 0 ||
        os_chmod("/sbin/passwd", 04755) < 0)
        return setup_error("could not enable the privileged account tools");
    if (!write_config(user_path, user_contents))
        return setup_error("could not write the user settings file");
    line_length = snprintf(
        line,
        sizeof(line),
        "%s\n",
        automatic_login ? username : "disabled");
    if (line_length <= 0 || (size_t)line_length >= sizeof(line) ||
        !write_config("/etc/system/autologin", line))
        return setup_error("could not write the automatic-login setting");
    line_length = snprintf(line, sizeof(line), "%s\n", domain);
    if (line_length <= 0 || (size_t)line_length >= sizeof(line) ||
        !write_config("/etc/system/domain", line))
        return setup_error("could not write /etc/system/domain");
    return true;
}

static bool setup_is_complete(void)
{
    FILE *file = fopen("/etc/system/domain", "rb");
    if (!file)
        return false;
    if (fclose(file) != 0)
        return false;
    auth_user_t root;
    return auth_find_user("root", &root) &&
        auth_has_password("root");
}

static int add_user_again(void)
{
    char username[USERNAME_SIZE] = {0};
    char password[AUTH_PASSWORD_MAX + 1] = {0};
    uint32_t uid;
    uint32_t gid;
    char home_path[DESKTOP_SIZE];
    write_text("Installed account setup\n");
    if (!auth_next_ids(&uid, &gid))
    {
        write_text("setup: could not allocate a new user and group ID\n");
        return 1;
    }
    if (!read_value("Username: ", username, sizeof(username)) ||
        !valid_username(username) ||
        auth_find_user(username, &(auth_user_t){0}))
    {
        write_text("setup: invalid or already existing username\n");
        return 1;
    }
    if (!read_secret("Password (at least 8 characters): ",
                     password, sizeof(password)) ||
        !confirm_password(password))
        return 1;
    int length = snprintf(home_path, sizeof(home_path), "/home/%s", username);
    if (length <= 0 || (size_t)length >= sizeof(home_path) ||
        !ensure_directory(home_path) ||
        os_chown(home_path, uid, gid) < 0 ||
        os_chmod(home_path, 0700) < 0 ||
        !auth_add_user(
            username, uid, gid, home_path, "/bin/sh", password))
    {
        memset(password, 0, sizeof(password));
        write_text("setup: failed to create the account or home directory\n");
        return 1;
    }
    memset(password, 0, sizeof(password));
    write_text("setup: account added successfully\n");
    return 0;
}

int main(void)
{
    if (!auth_recover_databases() || !auth_migrate_legacy_passwd())
    {
        write_text("setup: could not recover or migrate account databases\n");
        return 1;
    }
    if (setup_is_complete())
        return add_user_again();

    char hostname[HOSTNAME_SIZE] = {0};
    char username[USERNAME_SIZE] = {0};
    char domain[DOMAIN_SIZE] = {0};
    char desktop[DESKTOP_SIZE] = {0};
    char auto_login_choice[8] = {0};
    char user_password[AUTH_PASSWORD_MAX + 1] = {0};
    char root_password[AUTH_PASSWORD_MAX + 1] = {0};
    bool automatic_login;

    write_text("VeRsitileOS first-time setup\n");
    if (!read_value("Computer name: ", hostname, sizeof(hostname)) ||
        !valid_hostname(hostname))
    {
        write_text("setup: invalid hostname; use letters, numbers, and hyphens\n");
        return 1;
    }
    if (!read_value("Username: ", username, sizeof(username)) ||
        !valid_username(username))
    {
        write_text("setup: invalid username; use letters, numbers, _ or -\n");
        return 1;
    }
    if (!read_secret("User password (at least 8 characters): ",
                     user_password, sizeof(user_password)) ||
        !confirm_password(user_password))
        return 1;
    if (!read_secret("Root password (at least 8 characters): ",
                     root_password, sizeof(root_password)) ||
        !confirm_password(root_password))
        return 1;
    if (!read_value("Local domain (.dom will be added if omitted): ",
                    domain, sizeof(domain)) ||
        !normalize_domain(domain))
    {
        write_text("setup: invalid domain name\n");
        return 1;
    }
    if (!read_value(
            "Enable automatic login? [y/n]: ",
            auto_login_choice,
            sizeof(auto_login_choice)) ||
        (strcmp(auto_login_choice, "y") != 0 &&
         strcmp(auto_login_choice, "Y") != 0 &&
         strcmp(auto_login_choice, "n") != 0 &&
         strcmp(auto_login_choice, "N") != 0))
    {
        write_text("setup: answer y or n for automatic login\n");
        return 1;
    }
    automatic_login = auto_login_choice[0] == 'y' ||
        auto_login_choice[0] == 'Y';
    if (!detect_desktop(desktop))
    {
        write_text("setup: could not detect the desktop environment\n");
        return 1;
    }

    write_text("Please wait while we write everything to your operating system...\n");
    if (!write_settings(
            hostname,
            username,
            domain,
            desktop,
            user_password,
            root_password,
            automatic_login))
    {
        memset(user_password, 0, sizeof(user_password));
        memset(root_password, 0, sizeof(root_password));
        write_text("setup: settings are incomplete; fix the reported error and rerun setup\n");
        return 1;
    }
    memset(user_password, 0, sizeof(user_password));
    memset(root_password, 0, sizeof(root_password));

    write_text("Setup finished. Desktop: ");
    write_text(desktop);
    write_text("\nSetup complete. Run setup again as root to add another user.\n");
    return 0;
}
