
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "serial.h"
#include "timer.h"
#include "task.h"
#include "vesa.h"

#define COM1 0x3F8
#define CONSOLE_HISTORY_SIZE (64 * 1024)
#define SYSTEMD_LOG_SIZE (32 * 1024)
#define INSTALL_PROGRESS_STATUS_SIZE 80
#define INSTALL_PROGRESS_PANEL_WIDTH 560
#define INSTALL_PROGRESS_PANEL_HEIGHT 160
#define CONSOLE_COLOR_DEFAULT 0x00E6EDF3
#define CONSOLE_COLOR_DEBUG 0x0066D9EF
#define CONSOLE_COLOR_INFO 0x00FFFF00
#define CONSOLE_COLOR_WARN 0x00FFAA00
#define CONSOLE_COLOR_ERROR 0x00FF4040
#define CONSOLE_COLOR_PASSED 0x0040FF40

#define SERIAL_DATA  (COM1 + 0)
#define SERIAL_IER   (COM1 + 1)
#define SERIAL_FIFO  (COM1 + 2)
#define SERIAL_LCR   (COM1 + 3)
#define SERIAL_MCR   (COM1 + 4)
#define SERIAL_LSR   (COM1 + 5)

static char console_history[CONSOLE_HISTORY_SIZE];
static uint32_t console_history_colors[CONSOLE_HISTORY_SIZE];
static uint32_t console_history_next;
static uint32_t console_history_count;
static uint32_t current_console_color = CONSOLE_COLOR_DEFAULT;
static volatile bool graphical_console = true;
static volatile bool console_redraw_pending;
static char systemd_log[SYSTEMD_LOG_SIZE];
static uint32_t systemd_log_next;
static uint32_t systemd_log_count;
static bool systemd_log_enabled;
static bool install_progress_active;
static uint32_t install_progress_percent;
static uint32_t install_progress_last_draw_percent;
static uint64_t install_progress_eta = SERIAL_INSTALL_ETA_UNKNOWN;
static uint64_t install_progress_last_draw_ms;
static uint64_t install_progress_last_overlay_draw_ms;
static char install_progress_status[INSTALL_PROGRESS_STATUS_SIZE];
static char install_progress_buffer[512];
static size_t install_progress_buffer_length;
static bool install_progress_buffering;
static bool install_progress_buffer_overflow;
static uint32_t install_progress_background[
    INSTALL_PROGRESS_PANEL_WIDTH * INSTALL_PROGRESS_PANEL_HEIGHT
];
static uint64_t install_progress_panel_x;
static uint64_t install_progress_panel_y;
static uint64_t install_progress_panel_width;
static uint64_t install_progress_panel_height;
static bool install_progress_background_saved;
static bool serial_initialized;

static inline void outb(uint16_t port, uint8_t value)
{
    __asm__ volatile ("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint8_t inb(uint16_t port)
{
    uint8_t value;

    __asm__ volatile ("inb %1, %0" : "=a"(value) : "Nd"(port));

    return value;
}

static void console_history_append(char c)
{
    console_history[console_history_next] = c;
    console_history_colors[console_history_next] = current_console_color;
    console_history_next =
        (console_history_next + 1) % CONSOLE_HISTORY_SIZE;
    if (console_history_count < CONSOLE_HISTORY_SIZE)
        console_history_count++;
}

bool serial_init(void)
{
    outb(SERIAL_IER, 0x00);

    /* Enable divisor latch */
    outb(SERIAL_LCR, 0x80);

    /* 115200 baud */
    outb(SERIAL_DATA, 0x01);
    outb(SERIAL_IER, 0x00);

    /* 8 data bits, no parity, 1 stop bit */
    outb(SERIAL_LCR, 0x03);

    /* Enable FIFO */
    outb(SERIAL_FIFO, 0xC7);

    /* Enable DTR, RTS and OUT2 */
    outb(SERIAL_MCR, 0x0B);

    serial_initialized = true;
    return true;
}

static bool serial_transmit_char(char c)
{
    for (uint32_t i = 0; i < 100000; i++)
    {
        if (inb(SERIAL_LSR) & 0x20)
        {
            outb(SERIAL_DATA, (uint8_t)c);
            return true;
        }
    }

    return false;
}

void serial_putc_uart(char c)
{
    if (!serial_initialized)
        return;

    if (c == '\n')
        (void)serial_transmit_char('\r');
    (void)serial_transmit_char(c);
}

void serial_putc(char c)
{
    if (c == '\n')
        serial_putc('\r');

    if (!serial_transmit_char(c))
        return;

    console_history_append(c);

    if (install_progress_active)
        return;
    if (!graphical_console && !console_redraw_pending)
    {
        vesa_console_set_color(current_console_color);
        vesa_console_putc(c);
    }
}

void serial_console_replay(void)
{
    if (install_progress_active || graphical_console)
        return;
    vesa_console_batch_begin();
    uint32_t first =
        (console_history_next + CONSOLE_HISTORY_SIZE -
         console_history_count) % CONSOLE_HISTORY_SIZE;
    uint32_t replay_count = console_history_count;
    uint64_t height = vesa_get_height();
    uint64_t visible_rows = height > 8 ? (height - 8) / 16 : 0;
    if (visible_rows > 1)
    {
        uint64_t line_breaks = 0;
        for (uint32_t i = 0; i < console_history_count; i++)
        {
            uint32_t index = (first + i) % CONSOLE_HISTORY_SIZE;
            if (console_history[index] == '\n')
                line_breaks++;
        }

        uint64_t skipped_lines =
            line_breaks > visible_rows - 1
                ? line_breaks - (visible_rows - 1)
                : 0;
        if (skipped_lines)
        {
            for (uint32_t i = 0; i < console_history_count; i++)
            {
                uint32_t index = (first + i) % CONSOLE_HISTORY_SIZE;
                if (console_history[index] != '\n')
                    continue;
                if (--skipped_lines == 0)
                {
                    uint32_t skipped = i + 1;
                    first = (first + skipped) % CONSOLE_HISTORY_SIZE;
                    replay_count -= skipped;
                    break;
                }
            }
        }
    }

    vesa_console_clear();
    for (uint32_t i = 0; i < replay_count; i++)
    {
        uint32_t index = (first + i) % CONSOLE_HISTORY_SIZE;
        vesa_console_set_color(console_history_colors[index]);
        vesa_console_putc(console_history[index]);
    }
    vesa_console_set_color(CONSOLE_COLOR_DEFAULT);
    current_console_color = CONSOLE_COLOR_DEFAULT;
    vesa_console_batch_end();
}

bool serial_console_is_graphical(void)
{
    return graphical_console;
}

void serial_console_set_graphical(bool enabled)
{
    if (graphical_console == enabled)
        return;
    graphical_console = enabled;
    console_redraw_pending = !enabled;
}

void serial_console_sync_display(void)
{
    if (console_redraw_pending && !graphical_console)
    {
        console_redraw_pending = false;
        serial_console_replay();
    }
}

void serial_console_reset_cursor(void)
{
    vesa_console_reset();
}

void serial_console_set_color(uint32_t color)
{
    current_console_color = color & 0x00FFFFFF;
    vesa_console_set_color(current_console_color);
}

void serial_systemd_log_control(bool enabled)
{
    if (enabled && !systemd_log_enabled)
    {
        systemd_log_next = 0;
        systemd_log_count = 0;
    }
    systemd_log_enabled = enabled;
}

void serial_systemd_log_write(const char *buffer, uint64_t size)
{
    if (!systemd_log_enabled || (!buffer && size))
        return;

    for (uint64_t i = 0; i < size; i++)
    {
        systemd_log[systemd_log_next] = buffer[i];
        systemd_log_next = (systemd_log_next + 1) % SYSTEMD_LOG_SIZE;
        if (systemd_log_count < SYSTEMD_LOG_SIZE)
            systemd_log_count++;
    }
}

uint64_t serial_systemd_log_size(void)
{
    return systemd_log_count;
}

uint64_t serial_systemd_log_read(
    uint64_t offset,
    void *buffer,
    uint64_t size
)
{
    if (!buffer && size)
        return 0;
    if (offset >= systemd_log_count)
        return 0;
    if (size > systemd_log_count - offset)
        size = systemd_log_count - offset;

    uint32_t first =
        (systemd_log_next + SYSTEMD_LOG_SIZE - systemd_log_count) %
        SYSTEMD_LOG_SIZE;
    for (uint64_t i = 0; i < size; i++)
    {
        uint64_t index = (first + offset + i) % SYSTEMD_LOG_SIZE;
        ((char *)buffer)[i] = systemd_log[index];
    }
    return size;
}

void serial_console_write(const char *buffer, uint64_t size)
{
    if (!buffer && size)
        return;
    if (install_progress_active)
    {
        for (uint64_t i = 0; i < size; i++)
            console_history_append(buffer[i]);
        return;
    }
    bool visible = !graphical_console && !console_redraw_pending;
    if (visible)
    {
        vesa_console_batch_begin();
        vesa_console_set_color(current_console_color);
    }
    for (uint64_t i = 0; i < size; i++)
    {
        console_history_append(buffer[i]);
        if (visible)
            vesa_console_putc(buffer[i]);
    }
    if (visible)
        vesa_console_batch_end();
}

static void install_progress_write(const char *text)
{
    while (*text)
    {
        if (install_progress_buffering)
        {
            if (install_progress_buffer_length <
                sizeof(install_progress_buffer))
                install_progress_buffer[install_progress_buffer_length++] =
                    *text;
            else
                install_progress_buffer_overflow = true;
        }
        else
            vesa_console_putc(*text);
        text++;
    }
}

static void install_progress_putc(char character)
{
    if (install_progress_buffering)
    {
        if (install_progress_buffer_length <
            sizeof(install_progress_buffer))
            install_progress_buffer[install_progress_buffer_length++] =
                character;
        else
            install_progress_buffer_overflow = true;
    }
    else
        vesa_console_putc(character);
}

static void install_progress_write_percent(uint32_t percent)
{
    char digits[3];
    uint32_t count = 0;
    do
    {
        digits[count++] = (char)('0' + percent % 10);
        percent /= 10;
    } while (percent && count < sizeof(digits));

    while (count)
        install_progress_putc(digits[--count]);
}

static void install_progress_write_uint64(uint64_t value)
{
    char digits[20];
    uint32_t count = 0;
    do
    {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value && count < sizeof(digits));

    while (count)
        install_progress_putc(digits[--count]);
}

static size_t install_progress_format_uint64(
    char *buffer,
    size_t capacity,
    uint64_t value
)
{
    char digits[20];
    size_t count = 0;
    do
    {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value && count < sizeof(digits));

    size_t length = 0;
    while (count && length + 1 < capacity)
        buffer[length++] = digits[--count];
    if (capacity)
        buffer[length] = '\0';
    return length;
}

static void install_progress_overlay_draw(void)
{
    uint64_t screen_width = vesa_get_width();
    uint64_t screen_height = vesa_get_height();
    uint64_t panel_width = screen_width < INSTALL_PROGRESS_PANEL_WIDTH
        ? screen_width : INSTALL_PROGRESS_PANEL_WIDTH;
    uint64_t panel_height = screen_height < INSTALL_PROGRESS_PANEL_HEIGHT
        ? screen_height : INSTALL_PROGRESS_PANEL_HEIGHT;
    if (panel_width < 320 || panel_height < 112)
        return;

    if (!install_progress_background_saved)
    {
        install_progress_panel_width = panel_width;
        install_progress_panel_height = panel_height;
        install_progress_panel_x = (screen_width - panel_width) / 2;
        install_progress_panel_y = (screen_height - panel_height) / 2;
        if (!vesa_read_rgb(
                install_progress_panel_x,
                install_progress_panel_y,
                panel_width,
                panel_height,
                install_progress_background,
                INSTALL_PROGRESS_PANEL_WIDTH))
            return;
        install_progress_background_saved = true;
    }

    char percent[24] = "Progress: ";
    size_t percent_length = sizeof("Progress: ") - 1;
    percent_length += install_progress_format_uint64(
        percent + percent_length,
        sizeof(percent) - percent_length,
        install_progress_percent);
    if (percent_length + 1 < sizeof(percent))
    {
        percent[percent_length++] = '%';
        percent[percent_length] = '\0';
    }

    char eta[80] = "Estimated time remaining: ";
    size_t eta_length = sizeof("Estimated time remaining: ") - 1;
    if (install_progress_eta == SERIAL_INSTALL_ETA_UNKNOWN)
    {
        static const char calculating[] = "calculating...";
        size_t length = sizeof(calculating) - 1;
        for (size_t i = 0; i < length && eta_length + 1 < sizeof(eta); i++)
            eta[eta_length++] = calculating[i];
    }
    else if (!install_progress_eta)
    {
        static const char soon[] = "less than 1 second";
        size_t length = sizeof(soon) - 1;
        for (size_t i = 0; i < length && eta_length + 1 < sizeof(eta); i++)
            eta[eta_length++] = soon[i];
    }
    else
    {
        static const char about[] = "about ";
        for (size_t i = 0; i < sizeof(about) - 1 &&
             eta_length + 1 < sizeof(eta); i++)
            eta[eta_length++] = about[i];
        eta_length += install_progress_format_uint64(
            eta + eta_length,
            sizeof(eta) - eta_length,
            install_progress_eta);
        static const char seconds[] = " seconds";
        for (size_t i = 0; i < sizeof(seconds) - 1 &&
             eta_length + 1 < sizeof(eta); i++)
            eta[eta_length++] = seconds[i];
    }
    eta[eta_length] = '\0';

    uint64_t x = install_progress_panel_x;
    uint64_t y = install_progress_panel_y;
    uint64_t width = install_progress_panel_width;
    uint64_t height = install_progress_panel_height;
    uint64_t content_width = width - 32;
    uint64_t maximum_status_length = content_width / 8;
    size_t status_length = 0;
    while (status_length < maximum_status_length &&
           install_progress_status[status_length])
        status_length++;

    vesa_draw_batch_begin();
    if (!vesa_blit_rgb(
            x,
            y,
            width,
            height,
            install_progress_background,
            INSTALL_PROGRESS_PANEL_WIDTH))
    {
        vesa_draw_batch_end();
        return;
    }
    vesa_fill_rect(x, y, width, height, 0x00000000);
    vesa_fill_rect(x, y, width, 2, 0x00D0D7DE);
    vesa_fill_rect(x, y + height - 2, width, 2, 0x00D0D7DE);
    vesa_fill_rect(x, y, 2, height, 0x00D0D7DE);
    vesa_fill_rect(x + width - 2, y, 2, height, 0x00D0D7DE);
    vesa_draw_text(x + 16, y + 16, 0x00FFFFFF,
                   "Installing VeRsitileOS",
                   sizeof("Installing VeRsitileOS") - 1);
    vesa_draw_text(x + 16, y + 40, 0x00D0D7DE, eta, eta_length);
    vesa_draw_text(
        x + 16,
        y + 64,
        0x00FFFFFF,
        install_progress_status,
        status_length);

    uint64_t bar_x = x + 16;
    uint64_t bar_y = y + 92;
    uint64_t bar_width = width - 32;
    uint64_t bar_height = 12;
    vesa_fill_rect(bar_x, bar_y, bar_width, bar_height, 0x00424B57);
    uint64_t filled_width = bar_width * install_progress_percent / 100;
    if (filled_width)
        vesa_fill_rect(
            bar_x, bar_y, filled_width, bar_height, 0x00F2F2F7);
    vesa_draw_text(
        x + 16,
        y + 116,
        0x00FFFFFF,
        percent,
        percent_length);
    vesa_draw_batch_end();
    install_progress_last_overlay_draw_ms = timer_get_milliseconds();
}

static void install_progress_overlay_restore(void)
{
    if (!install_progress_background_saved)
        return;

    vesa_draw_batch_begin();
    if (!vesa_blit_rgb(
            install_progress_panel_x,
            install_progress_panel_y,
            install_progress_panel_width,
            install_progress_panel_height,
            install_progress_background,
            INSTALL_PROGRESS_PANEL_WIDTH))
        serial_log(
            SERIAL_LOG_ERROR,
            "Installer progress overlay could not restore the display");
    vesa_draw_batch_end();
    install_progress_background_saved = false;
}

static void install_progress_draw(const char *error)
{
    static const uint32_t half_width = 24;
    uint32_t filled = install_progress_percent / 2;
    uint32_t left_filled = filled < half_width ? filled : half_width;
    uint32_t right_filled = filled > half_width ? filled - half_width : 0;
    if (right_filled > half_width)
        right_filled = half_width;

    install_progress_buffering = serial_console_is_graphical();
    install_progress_buffer_length = 0;
    install_progress_buffer_overflow = false;
    if (install_progress_buffering)
        install_progress_write("\f");
    else
    {
        vesa_console_batch_begin();
        vesa_console_clear();
        vesa_console_set_color(CONSOLE_COLOR_DEFAULT);
    }
    install_progress_write("Installing please wait\n[");
    for (uint32_t i = 0; i < half_width; i++)
        install_progress_putc(i < left_filled ? '#' : '_');
    install_progress_write_percent(install_progress_percent);
    install_progress_write("%");
    for (uint32_t i = 0; i < half_width; i++)
        install_progress_putc(i < right_filled ? '#' : '_');
    install_progress_write("]\n");
    install_progress_write("Estimated time remaining: ");
    if (install_progress_eta == SERIAL_INSTALL_ETA_UNKNOWN)
    {
        install_progress_write("calculating...\n");
    }
    else if (!install_progress_eta)
    {
        install_progress_write("less than 1 second\n");
    }
    else if (install_progress_eta < 60)
    {
        install_progress_write("about ");
        install_progress_write_uint64(install_progress_eta);
        install_progress_write(" seconds\n");
    }
    else
    {
        install_progress_write("about ");
        install_progress_write_uint64(install_progress_eta / 60);
        install_progress_write(" min ");
        install_progress_write_uint64(install_progress_eta % 60);
        install_progress_write(" sec\n");
    }
    install_progress_write(install_progress_status);
    install_progress_putc('\n');
    if (error)
    {
        install_progress_write("Error: ");
        install_progress_write(error);
        install_progress_putc('\n');
    }
    if (install_progress_buffering)
    {
        int64_t written = task_write_parent_output(
            install_progress_buffer,
            install_progress_buffer_length);
        if (written != (int64_t)install_progress_buffer_length ||
            install_progress_buffer_overflow)
            serial_log(
                SERIAL_LOG_ERROR,
                "Installer progress could not be relayed to the graphical terminal");
        install_progress_overlay_draw();
        install_progress_buffering = false;
    }
    else
        vesa_console_batch_end();
    install_progress_last_draw_ms = timer_get_milliseconds();
    install_progress_last_draw_percent = install_progress_percent;
}

void serial_install_progress_begin(void)
{
    install_progress_active = true;
    install_progress_percent = 0;
    install_progress_last_draw_percent = 0;
    install_progress_eta = SERIAL_INSTALL_ETA_UNKNOWN;
    install_progress_background_saved = false;
    install_progress_last_overlay_draw_ms = 0;
    const char initial_status[] = "Preparing installation...";
    for (size_t i = 0; i < sizeof(initial_status); i++)
        install_progress_status[i] = initial_status[i];
    install_progress_draw(NULL);
}

void serial_install_progress_update(
    uint32_t percent,
    uint64_t estimated_seconds
)
{
    if (!install_progress_active)
        return;
    if (percent > 100)
        percent = 100;
    uint32_t previous_percent = install_progress_percent;
    if (percent > install_progress_percent)
        install_progress_percent = percent;
    install_progress_eta = estimated_seconds;

    uint64_t now = timer_get_milliseconds();
    if (install_progress_percent == previous_percent &&
        now - install_progress_last_draw_ms < 1000)
        return;
    if (serial_console_is_graphical() &&
        install_progress_percent < 100 &&
        install_progress_percent - install_progress_last_draw_percent < 5 &&
        now - install_progress_last_draw_ms < 5000)
        return;
    install_progress_draw(NULL);
}

void serial_install_progress_status(const char *status)
{
    if (!install_progress_active || !status)
        return;
    size_t i = 0;
    while (i + 1 < sizeof(install_progress_status) && status[i])
    {
        install_progress_status[i] = status[i];
        i++;
    }
    install_progress_status[i] = '\0';
    if (serial_console_is_graphical())
    {
        uint64_t now = timer_get_milliseconds();
        if (!install_progress_background_saved ||
            now - install_progress_last_overlay_draw_ms >= 250)
            install_progress_overlay_draw();
    }
    else
    {
        install_progress_draw(NULL);
    }
}

void serial_install_progress_error(const char *message)
{
    if (!install_progress_active)
        return;
    install_progress_draw(message);
    install_progress_overlay_restore();
    install_progress_active = false;
}

void serial_install_progress_complete(void)
{
    if (!install_progress_active)
        return;
    serial_install_progress_status("Installation complete.");
    serial_install_progress_update(100, 0);
    install_progress_overlay_restore();
    install_progress_active = false;
}

uint64_t serial_boot_log_size(void)
{
    return console_history_count;
}

uint64_t serial_boot_log_read(
    uint64_t offset,
    void *buffer,
    uint64_t size
)
{
    if (!buffer && size)
        return 0;
    if (offset >= console_history_count)
        return 0;
    if (size > console_history_count - offset)
        size = console_history_count - offset;

    uint32_t first =
        (console_history_next + CONSOLE_HISTORY_SIZE -
         console_history_count) % CONSOLE_HISTORY_SIZE;
    uint64_t copied = 0;
    while (copied < size)
    {
        uint64_t index =
            (first + offset + copied) % CONSOLE_HISTORY_SIZE;
        uint64_t amount = size - copied;
        uint64_t contiguous = CONSOLE_HISTORY_SIZE - index;
        if (amount > contiguous)
            amount = contiguous;
        for (uint64_t i = 0; i < amount; i++)
            ((char *)buffer)[copied + i] = console_history[index + i];
        copied += amount;
    }
    return copied;
}

void serial_boot_log_write(const char *buffer, uint64_t size)
{
    if (!buffer && size)
        return;
    for (uint64_t i = 0; i < size; i++)
        console_history_append(buffer[i]);
}

void serial_write(const char *str)
{
    if (!str)
        return;

    while (*str)
        serial_putc(*str++);
}

void serial_write_dec(uint64_t value)
{
    char buffer[21];
    uint32_t i = 0;

    if (value == 0)
    {
        serial_putc('0');
        return;
    }

    while (value > 0)
    {
        buffer[i++] = '0' + (value % 10);
        value /= 10;
    }

    while (i > 0)
        serial_putc(buffer[--i]);
}

void serial_write_hex(uint64_t value)
{
    static const char digits[] = "0123456789ABCDEF";

    serial_write("0x");

    bool started = false;

    for (int i = 15; i >= 0; i--)
    {
        uint8_t digit = (value >> (i * 4)) & 0xF;

        if (digit || started || i == 0)
        {
            serial_putc(digits[digit]);
            started = true;
        }
    }
}

static const char *log_level_name(serial_log_level_t level)
{
    switch (level)
    {
        case SERIAL_LOG_DEBUG: return "DEBUG";
        case SERIAL_LOG_INFO:  return "INFO ";
        case SERIAL_LOG_WARN:  return "WARN ";
        case SERIAL_LOG_ERROR: return "ERROR";
        default:               return "?????";
    }
}

static uint32_t log_level_color(serial_log_level_t level)
{
    switch (level)
    {
        case SERIAL_LOG_DEBUG: return CONSOLE_COLOR_DEBUG;
        case SERIAL_LOG_INFO:  return CONSOLE_COLOR_INFO;
        case SERIAL_LOG_WARN:  return CONSOLE_COLOR_WARN;
        case SERIAL_LOG_ERROR: return CONSOLE_COLOR_ERROR;
        default:               return CONSOLE_COLOR_DEFAULT;
    }
}

static bool message_is_passed(const char *message)
{
    if (!message)
        return false;
    static const char *success_words[] = {
        "PASSED", "passed", "succeeded", "successfully"
    };
    for (uint32_t word = 0;
         word < sizeof(success_words) / sizeof(success_words[0]);
         word++)
    {
        const char *start = message;
        while (*start)
        {
            uint32_t index = 0;
            while (success_words[word][index] &&
                   start[index] == success_words[word][index])
                index++;
            if (!success_words[word][index])
                return true;
            start++;
        }
    }
    return false;
}

static void serial_log_begin_with_color(
    serial_log_level_t level,
    uint32_t color
)
{
    vesa_console_batch_begin();
    current_console_color = color;
    vesa_console_set_color(color);
    uint64_t milliseconds = timer_get_milliseconds();

    serial_putc('[');
    serial_write_dec(milliseconds);
    serial_write(" ms] [");

    serial_write(log_level_name(level));

    serial_write("] ");
}

void serial_log_begin(serial_log_level_t level)
{
    serial_log_begin_with_color(level, log_level_color(level));
}

void serial_log_end(void)
{
    serial_putc('\n');
    current_console_color = CONSOLE_COLOR_DEFAULT;
    vesa_console_set_color(CONSOLE_COLOR_DEFAULT);
    vesa_console_batch_end();
}

void serial_log(serial_log_level_t level, const char *message)
{
    uint32_t color = message_is_passed(message)
        ? CONSOLE_COLOR_PASSED
        : log_level_color(level);
    serial_log_begin_with_color(level, color);
    serial_write(message);
    serial_log_end();
}
