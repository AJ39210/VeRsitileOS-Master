#include <errno.h>
#include <elf.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <os/gui.h>

static char fixture_root[PATH_MAX];
static char fixture_hidden[PATH_MAX];
static char fixture_source[PATH_MAX];
static char fixture_linux_app[PATH_MAX];
static char fixture_linux_marker[PATH_MAX];
static char fixture_vos_app[PATH_MAX];

static void cleanup_fixture(void)
{
    if (fixture_hidden[0])
        unlink(fixture_hidden);
    if (fixture_source[0])
        unlink(fixture_source);
    if (fixture_linux_app[0])
        unlink(fixture_linux_app);
    if (fixture_linux_marker[0])
        unlink(fixture_linux_marker);
    if (fixture_vos_app[0])
        unlink(fixture_vos_app);
    if (fixture_root[0])
        rmdir(fixture_root);
}

static bool create_fixture(const char *path, const void *data, size_t size,
                          mode_t mode)
{
    int descriptor = open(path, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, mode);
    if (descriptor < 0)
        return false;
    const char *bytes = data;
    size_t written = 0;
    while (written < size)
    {
        ssize_t result = write(descriptor, bytes + written, size - written);
        if (result <= 0)
        {
            close(descriptor);
            return false;
        }
        written += (size_t)result;
    }
    return close(descriptor) == 0;
}

static bool find_entry_index(
    const char *output,
    const char *name,
    uint32_t *index)
{
    const char *line = output;
    while (*line)
    {
        char *end = NULL;
        unsigned long parsed = strtoul(line, &end, 10);
        if (end != line && strncmp(end, " [F] ", 5) == 0 &&
            strncmp(end + 5, name, strlen(name)) == 0 &&
            (end[5 + strlen(name)] == '\n' ||
             end[5 + strlen(name)] == '\0'))
        {
            *index = (uint32_t)parsed;
            return true;
        }
        const char *next = strchr(line, '\n');
        if (!next)
            break;
        line = next + 1;
    }
    return false;
}

static bool collect_files_output(
    uint64_t pid,
    char *output,
    size_t capacity,
    size_t *length,
    bool wait_for_exit)
{
    struct timespec pause = {.tv_sec = 0, .tv_nsec = 10000000};
    for (int attempt = 0; attempt < 400; attempt++)
    {
        char buffer[1024];
        int64_t count = os_read_task_output(pid, buffer, sizeof(buffer));
        if (count > 0)
        {
            size_t available = capacity - *length - 1;
            size_t copied = (size_t)count < available
                ? (size_t)count : available;
            memcpy(output + *length, buffer, copied);
            *length += copied;
            output[*length] = '\0';
        }
        else if (count < 0 && count != -EAGAIN && count != -EIO)
            return false;

        int64_t active = os_task_active(pid);
        if (active < 0)
            return false;
        if (wait_for_exit && active == 0 && count <= 0)
            return true;
        if (!wait_for_exit)
        {
            uint32_t ignored;
            if (find_entry_index(output, "notes.c", &ignored) &&
                find_entry_index(output, "linux-app", &ignored) &&
                find_entry_index(output, "doom.elf", &ignored))
                return true;
        }
        nanosleep(&pause, NULL);
    }
    return false;
}

static bool create_fixture_files(void)
{
    char template[] = "/tmp/vos-files-smoke-XXXXXX";
    char *root = mkdtemp(template);
    if (!root)
        return false;
    int root_length =
        snprintf(fixture_root, sizeof(fixture_root), "%s", root);
    if (root_length < 0 || (size_t)root_length >= sizeof(fixture_root))
        return false;
    atexit(cleanup_fixture);

    int hidden_length = snprintf(
        fixture_hidden, sizeof(fixture_hidden), "%s/.private", fixture_root);
    int source_length = snprintf(
        fixture_source, sizeof(fixture_source), "%s/notes.c", fixture_root);
    int linux_app_length = snprintf(
        fixture_linux_app, sizeof(fixture_linux_app), "%s/linux-app",
        fixture_root);
    int marker_length = snprintf(
        fixture_linux_marker, sizeof(fixture_linux_marker), "%s/launched",
        fixture_root);
    int vos_app_length = snprintf(
        fixture_vos_app, sizeof(fixture_vos_app), "%s/doom.elf", fixture_root);
    if (hidden_length < 0 ||
        (size_t)hidden_length >= sizeof(fixture_hidden) ||
        source_length < 0 ||
        (size_t)source_length >= sizeof(fixture_source) ||
        linux_app_length < 0 ||
        (size_t)linux_app_length >= sizeof(fixture_linux_app) ||
        marker_length < 0 ||
        (size_t)marker_length >= sizeof(fixture_linux_marker) ||
        vos_app_length < 0 ||
        (size_t)vos_app_length >= sizeof(fixture_vos_app))
        return false;

    static const char hidden_contents[] = "hidden\n";
    static const char source_contents[] = "int main(void) { return 0; }\n";
    char script[PATH_MAX + 32];
    int script_length = snprintf(
        script,
        sizeof(script),
        "#!/bin/sh\n: > '%s'\n",
        fixture_linux_marker);
    if (script_length < 0 || (size_t)script_length >= sizeof(script))
        return false;

    Elf64_Ehdr header = {0};
    memcpy(header.e_ident, ELFMAG, SELFMAG);
    header.e_ident[EI_CLASS] = ELFCLASS64;
    header.e_ident[EI_DATA] = ELFDATA2LSB;
    header.e_ident[EI_VERSION] = EV_CURRENT;
    header.e_type = ET_EXEC;
    header.e_machine = EM_X86_64;
    header.e_version = EV_CURRENT;
    header.e_phoff = sizeof(header);
    header.e_ehsize = sizeof(header);
    header.e_phentsize = sizeof(Elf64_Phdr);
    header.e_phnum = 1;
    Elf64_Phdr program = {.p_type = PT_LOAD};
    char vos_image[sizeof(header) + sizeof(program)];
    memcpy(vos_image, &header, sizeof(header));
    memcpy(vos_image + sizeof(header), &program, sizeof(program));

    return create_fixture(
            fixture_hidden,
            hidden_contents,
            sizeof(hidden_contents) - 1,
            0644) &&
        create_fixture(
            fixture_source,
            source_contents,
            sizeof(source_contents) - 1,
            0644) &&
        create_fixture(
            fixture_linux_app,
            script,
            (size_t)script_length,
            0755) &&
        create_fixture(
            fixture_vos_app,
            vos_image,
            sizeof(vos_image),
            0755);
}

int main(void)
{
    if (!create_fixture_files() || setenv("HOME", fixture_root, 1) != 0)
    {
        fprintf(stderr, "Could not create Files smoke-test fixture\n");
        return 1;
    }

    int64_t pid = os_spawn_terminal("/bin/files");
    if (pid < 0)
    {
        fprintf(stderr, "Could not start Files app: %lld\n", (long long)pid);
        return 1;
    }

    char output[32768] = {0};
    size_t output_length = 0;
    if (!collect_files_output(
            (uint64_t)pid,
            output,
            sizeof(output),
            &output_length,
            false))
    {
        fprintf(stderr, "Files app did not list the home directory\n");
        os_terminate_child((uint64_t)pid);
        return 1;
    }

    uint32_t source_index;
    uint32_t linux_app_index;
    uint32_t vos_app_index;
    if (!strstr(output, fixture_root) || strstr(output, ".private") ||
        !strstr(output, "notes.c") ||
        !find_entry_index(output, "notes.c", &source_index) ||
        !find_entry_index(output, "linux-app", &linux_app_index) ||
        !find_entry_index(output, "doom.elf", &vos_app_index))
    {
        fprintf(stderr, "Files did not show the expected home entries\n");
        os_terminate_child((uint64_t)pid);
        return 1;
    }

    char commands[128];
    int commands_length = snprintf(
        commands,
        sizeof(commands),
        "open %u\nopen %u\nopen %u\nhelp\nexit\n",
        source_index,
        linux_app_index,
        vos_app_index);
    if (commands_length < 0 || (size_t)commands_length >= sizeof(commands) ||
        os_write_terminal_input(
            (uint64_t)pid,
            commands,
            (uint64_t)commands_length) != commands_length ||
        !collect_files_output(
            (uint64_t)pid,
            output,
            sizeof(output),
            &output_length,
            true))
    {
        fprintf(stderr, "Files app did not complete its open requests\n");
        os_terminate_child((uint64_t)pid);
        return 1;
    }

    os_file_launch_request_t request;
    if (os_read_file_launch_request((uint64_t)pid, &request) != 0 ||
        strcmp(request.path, fixture_vos_app) != 0 ||
        !strstr(output, "Cannot open this file (not an executable)") ||
        !strstr(output, "Commands: ls, cd PATH, open INDEX") ||
        strstr(output, ".private"))
    {
        fprintf(stderr, "Files did not enforce launch rules or hide dotfiles\n");
        os_release_child((uint64_t)pid);
        return 1;
    }
    os_release_child((uint64_t)pid);

    struct timespec marker_pause = {.tv_sec = 0, .tv_nsec = 10000000};
    bool linux_app_started = false;
    for (int attempt = 0; attempt < 100; attempt++)
    {
        if (access(fixture_linux_marker, F_OK) == 0)
        {
            linux_app_started = true;
            break;
        }
        nanosleep(&marker_pause, NULL);
    }
    if (!linux_app_started)
    {
        fprintf(stderr, "Linux app did not launch through the host\n");
        return 1;
    }

    FILE *doom_log = tmpfile();
    int saved_stdout = dup(STDOUT_FILENO);
    int saved_stderr = dup(STDERR_FILENO);
    if (!doom_log || saved_stdout < 0 || saved_stderr < 0)
    {
        fprintf(stderr, "Could not capture Doom startup output\n");
        if (doom_log)
            fclose(doom_log);
        if (saved_stdout >= 0)
            close(saved_stdout);
        if (saved_stderr >= 0)
            close(saved_stderr);
        return 1;
    }
    fflush(NULL);
    if (dup2(fileno(doom_log), STDOUT_FILENO) < 0 ||
        dup2(fileno(doom_log), STDERR_FILENO) < 0)
    {
        dup2(saved_stdout, STDOUT_FILENO);
        dup2(saved_stderr, STDERR_FILENO);
        close(saved_stdout);
        close(saved_stderr);
        fclose(doom_log);
        fprintf(stderr, "Could not redirect Doom startup output\n");
        return 1;
    }

    int64_t doom_pid = os_spawn_elf_command("/bin/doom", "");
    if (doom_pid < 0)
    {
        dup2(saved_stdout, STDOUT_FILENO);
        dup2(saved_stderr, STDERR_FILENO);
        close(saved_stdout);
        close(saved_stderr);
        fclose(doom_log);
        fprintf(stderr, "Could not start Doom app: %lld\n",
                (long long)doom_pid);
        return 1;
    }
    struct timespec startup_pause = {.tv_sec = 0, .tv_nsec = 100000000};
    int64_t active = 0;
    bool frame_received = false;
    uint32_t frame[VOS_DOOM_FRAME_PIXEL_COUNT];
    for (int attempt = 0; attempt < 20; attempt++)
    {
        nanosleep(&startup_pause, NULL);
        active = os_task_active((uint64_t)doom_pid);
        if (os_doom_frame_read(frame, VOS_DOOM_FRAME_PIXEL_COUNT) == 1)
            frame_received = true;
        if (active <= 0)
            break;
    }
    if (active != 1)
    {
        os_terminate_child((uint64_t)doom_pid);
        dup2(saved_stdout, STDOUT_FILENO);
        dup2(saved_stderr, STDERR_FILENO);
        close(saved_stdout);
        close(saved_stderr);
        fclose(doom_log);
        fprintf(stderr, "Doom did not remain active after startup\n");
        return 1;
    }
    if (!frame_received)
    {
        os_terminate_child((uint64_t)doom_pid);
        fprintf(stderr, "Doom did not publish an embedded framebuffer\n");
        return 1;
    }
    os_keyboard_event_t key_event = {
        .scancode = 4,
        .pressed = 1
    };
    if (os_doom_key_event(&key_event) != 0)
    {
        os_terminate_child((uint64_t)doom_pid);
        fprintf(stderr, "Could not deliver keyboard input to Doom\n");
        return 1;
    }
    if (os_terminate_child((uint64_t)doom_pid) != 0)
    {
        dup2(saved_stdout, STDOUT_FILENO);
        dup2(saved_stderr, STDERR_FILENO);
        close(saved_stdout);
        close(saved_stderr);
        fclose(doom_log);
        fprintf(stderr, "Could not stop the Doom test process\n");
        return 1;
    }

    fflush(NULL);
    dup2(saved_stdout, STDOUT_FILENO);
    dup2(saved_stderr, STDERR_FILENO);
    close(saved_stdout);
    close(saved_stderr);

    char doom_output[65536];
    rewind(doom_log);
    size_t doom_output_length =
        fread(doom_output, 1, sizeof(doom_output) - 1, doom_log);
    doom_output[doom_output_length] = '\0';
    fclose(doom_log);
    if (!strstr(doom_output, "Freedoom: Phase 1") ||
        !strstr(doom_output, "P_Init: Init Playloop state.") ||
        strstr(doom_output, "No IWAD file was found"))
    {
        fprintf(stderr, "Doom did not load Freedoom and initialize gameplay\n");
        fputs(doom_output, stderr);
        return 1;
    }

    puts("Files home, hidden-file, and app-launch smoke test passed.");
    puts("Embedded Doom IWAD, framebuffer, and input smoke test passed.");
    return 0;
}
