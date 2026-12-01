#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <os/gui.h>

#include "doomgeneric.h"
#include "doomkeys.h"
#ifdef FEATURE_SOUND
#include "i_sound.h"
#include "w_wad.h"
#include "z_zone.h"
#endif

#define DOOM_KEY_QUEUE_SIZE 256
#define DOOM_WINDOW_BORDER 3U
#define DOOM_WINDOW_TITLE_HEIGHT 26U
#define DOOM_WINDOW_CURSOR_WIDTH 12U
#define DOOM_WINDOW_CURSOR_HEIGHT 16U
#define DOOM_BACKGROUND_MAX_BYTES (64U * 1024U * 1024U)

static const uint8_t window_cursor_row_start[DOOM_WINDOW_CURSOR_HEIGHT] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 4, 4
};
static const uint8_t window_cursor_row_width[DOOM_WINDOW_CURSOR_HEIGHT] = {
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 8, 6, 4, 3, 4, 5
};

static os_screen_info_t screen_info;
static uint32_t *background_pixels;
static uint32_t doom_frame_pixels[DOOMGENERIC_RESX * DOOMGENERIC_RESY];
static unsigned short key_queue[DOOM_KEY_QUEUE_SIZE];
static unsigned char key_states[256];
static uint32_t key_queue_read;
static uint32_t key_queue_write;
static uint32_t display_width;
static uint32_t display_height;
static uint32_t window_x;
static uint32_t window_y;
static uint32_t window_width;
static uint32_t window_height;
static uint32_t client_width;
static uint32_t client_height;
static uint32_t mouse_x;
static uint32_t mouse_y;
static uint32_t previous_mouse_buttons;
static uint32_t source_x;
static uint32_t source_y;
static uint32_t cursor_under_pixels[
    DOOM_WINDOW_CURSOR_WIDTH * DOOM_WINDOW_CURSOR_HEIGHT];
static uint32_t cursor_composed_pixels[
    DOOM_WINDOW_CURSOR_WIDTH * DOOM_WINDOW_CURSOR_HEIGHT];
static uint32_t cursor_saved_x;
static uint32_t cursor_saved_y;
static uint32_t cursor_saved_width;
static uint32_t cursor_saved_height;
static bool window_dragging;
static bool window_drawn;
static bool initial_mouse_position;
static bool cursor_saved;

static void fail(const char *message)
{
    const char *cursor = message;
    while (*cursor)
        cursor++;
    (void)write(STDERR_FILENO, message, (size_t)(cursor - message));
    exit(1);
}

static unsigned char translate_key(const os_keyboard_event_t *event)
{
    if (event->extended)
    {
        switch (event->scancode)
        {
        case 0x1C: return KEY_ENTER;
        case 0x1D: return KEY_FIRE;
        case 0x35: return '/';
        case 0x38: return KEY_LALT;
        case 0x47: return KEY_HOME;
        case 0x48: return KEY_UPARROW;
        case 0x49: return KEY_PGUP;
        case 0x4B: return KEY_LEFTARROW;
        case 0x4D: return KEY_RIGHTARROW;
        case 0x4F: return KEY_END;
        case 0x50: return KEY_DOWNARROW;
        case 0x51: return KEY_PGDN;
        case 0x52: return KEY_INS;
        case 0x53: return KEY_DEL;
        default: return 0;
        }
    }

    switch (event->scancode)
    {
    case 0x01: return KEY_ESCAPE;
    case 0x02: return '1';
    case 0x03: return '2';
    case 0x04: return '3';
    case 0x05: return '4';
    case 0x06: return '5';
    case 0x07: return '6';
    case 0x08: return '7';
    case 0x09: return '8';
    case 0x0A: return '9';
    case 0x0B: return '0';
    case 0x0C: return KEY_MINUS;
    case 0x0D: return KEY_EQUALS;
    case 0x0E: return KEY_BACKSPACE;
    case 0x0F: return KEY_TAB;
    case 0x10: return 'q';
    case 0x11: return 'w';
    case 0x12: return 'e';
    case 0x13: return 'r';
    case 0x14: return 't';
    case 0x15: return 'y';
    case 0x16: return 'u';
    case 0x17: return 'i';
    case 0x18: return 'o';
    case 0x19: return 'p';
    case 0x1A: return '[';
    case 0x1B: return ']';
    case 0x1C: return KEY_ENTER;
    case 0x1D: return KEY_FIRE;
    case 0x1E: return 'a';
    case 0x1F: return 's';
    case 0x20: return 'd';
    case 0x21: return 'f';
    case 0x22: return 'g';
    case 0x23: return 'h';
    case 0x24: return 'j';
    case 0x25: return 'k';
    case 0x26: return 'l';
    case 0x27: return ';';
    case 0x28: return '\'';
    case 0x29: return '`';
    case 0x2A:
    case 0x36: return KEY_RSHIFT;
    case 0x2B: return '\\';
    case 0x2C: return 'z';
    case 0x2D: return 'x';
    case 0x2E: return 'c';
    case 0x2F: return 'v';
    case 0x30: return 'b';
    case 0x31: return 'n';
    case 0x32: return 'm';
    case 0x33: return ',';
    case 0x34: return '.';
    case 0x35: return '/';
    case 0x37: return '*';
    case 0x38: return KEY_LALT;
    case 0x39: return KEY_USE;
    case 0x3A: return KEY_CAPSLOCK;
    case 0x3B: return KEY_F1;
    case 0x3C: return KEY_F2;
    case 0x3D: return KEY_F3;
    case 0x3E: return KEY_F4;
    case 0x3F: return KEY_F5;
    case 0x40: return KEY_F6;
    case 0x41: return KEY_F7;
    case 0x42: return KEY_F8;
    case 0x43: return KEY_F9;
    case 0x44: return KEY_F10;
    case 0x45: return KEY_NUMLOCK;
    case 0x47: return KEY_HOME;
    case 0x48: return KEY_UPARROW;
    case 0x49: return KEY_PGUP;
    case 0x4B: return KEY_LEFTARROW;
    case 0x4D: return KEY_RIGHTARROW;
    case 0x4F: return KEY_END;
    case 0x50: return KEY_DOWNARROW;
    case 0x51: return KEY_PGDN;
    case 0x52: return KEY_INS;
    case 0x53: return KEY_DEL;
    case 0x57: return KEY_F11;
    case 0x58: return KEY_F12;
    default: return 0;
    }
}

static void queue_key_event(const os_keyboard_event_t *event)
{
    unsigned char key = translate_key(event);
    if (!key || key_states[key] == event->pressed)
        return;

    uint32_t next = (key_queue_write + 1) % DOOM_KEY_QUEUE_SIZE;
    if (next == key_queue_read)
        return;

    key_states[key] = event->pressed;
    key_queue[key_queue_write] =
        ((unsigned short)event->pressed << 8) | key;
    key_queue_write = next;
}

static void poll_keyboard(void)
{
    os_keyboard_event_t events[16];
    int64_t bytes = os_keyboard_read(events, sizeof(events));
    if (bytes == -EAGAIN)
        return;
    if (bytes < 0)
        fail("Doom: keyboard input failed\n");

    uint64_t count = (uint64_t)bytes / sizeof(events[0]);
    if ((uint64_t)bytes % sizeof(events[0]))
        fail("Doom: invalid mouse event data\n");
    for (uint64_t i = 0; i < count; i++)
        queue_key_event(&events[i]);
}

static uint32_t clamp_position(int64_t value, uint32_t maximum)
{
    if (value < 0)
        return 0;
    if ((uint64_t)value > maximum)
        return maximum;
    return (uint32_t)value;
}

static void restore_background(
    uint32_t x,
    uint32_t y,
    uint32_t width,
    uint32_t height)
{
    if (!width || !height)
        return;

    os_screen_region_t region = {
        .x = x,
        .y = y,
        .width = width,
        .height = height,
        .stride = display_width,
        .pixels = background_pixels + (size_t)y * display_width + x
    };
    if (os_screen_blit(&region) < 0)
        fail("Doom: could not restore the desktop background\n");
}

static void draw_window_chrome(void)
{
    os_draw_command_t commands[5] = {
        {
            .type = OS_DRAW_RECTANGLE,
            .x = window_x,
            .y = window_y,
            .width = window_width,
            .height = window_height,
            .color = 0xFF202020
        },
        {
            .type = OS_DRAW_RECTANGLE,
            .x = window_x + DOOM_WINDOW_BORDER,
            .y = window_y + DOOM_WINDOW_BORDER,
            .width = window_width - 2 * DOOM_WINDOW_BORDER,
            .height = DOOM_WINDOW_TITLE_HEIGHT - DOOM_WINDOW_BORDER,
            .color = 0xFF202020
        },
        {
            .type = OS_DRAW_RECTANGLE,
            .x = window_x + window_width - 24,
            .y = window_y + 7,
            .width = 14,
            .height = 14,
            .color = 0xFFF0F0F0
        },
        {
            .type = OS_DRAW_TEXT,
            .x = window_x + 10,
            .y = window_y + 7,
            .color = 0xFFFFFFFF,
            .text_length = 4,
            .text = "Doom"
        },
        {
            .type = OS_DRAW_TEXT,
            .x = window_x + window_width - 22,
            .y = window_y + 7,
            .color = 0xFF202020,
            .text_length = 1,
            .text = "X"
        }
    };
    if (os_draw_batch(commands, sizeof(commands) / sizeof(commands[0])) < 0)
        fail("Doom: could not draw the window frame\n");
    window_drawn = true;
}

static void restore_window_cursor(void)
{
    if (!cursor_saved)
        return;

    os_screen_region_t region = {
        .x = cursor_saved_x,
        .y = cursor_saved_y,
        .width = cursor_saved_width,
        .height = cursor_saved_height,
        .stride = cursor_saved_width,
        .pixels = cursor_under_pixels
    };
    if (os_screen_blit(&region) < 0)
        fail("Doom: could not restore the window cursor\n");
    cursor_saved = false;
}

static void draw_window_cursor(void)
{
    uint32_t width = display_width - mouse_x;
    uint32_t height = display_height - mouse_y;
    if (width > DOOM_WINDOW_CURSOR_WIDTH)
        width = DOOM_WINDOW_CURSOR_WIDTH;
    if (height > DOOM_WINDOW_CURSOR_HEIGHT)
        height = DOOM_WINDOW_CURSOR_HEIGHT;
    if (!width || !height)
        return;

    os_screen_region_t region = {
        .x = mouse_x,
        .y = mouse_y,
        .width = width,
        .height = height,
        .stride = width,
        .pixels = cursor_under_pixels
    };
    if (os_screen_read(&region) < 0)
        fail("Doom: could not capture the window cursor background\n");

    size_t pixel_count = (size_t)width * height;
    memcpy(
        cursor_composed_pixels,
        cursor_under_pixels,
        pixel_count * sizeof(cursor_composed_pixels[0]));
    for (uint32_t row = 0; row < height; row++)
    {
        uint32_t start = window_cursor_row_start[row];
        uint32_t row_pixels = window_cursor_row_width[row];
        if (start >= width)
            continue;
        if (row_pixels > width - start)
            row_pixels = width - start;
        for (uint32_t column = start; column < start + row_pixels; column++)
        {
            bool outline = column == start ||
                column + 1 == start + row_pixels || row == 0;
            cursor_composed_pixels[(size_t)row * width + column] =
                outline ? 0xFF000000 : 0xFFFFFFFF;
        }
    }
    region.pixels = cursor_composed_pixels;
    if (os_screen_blit(&region) < 0)
        fail("Doom: could not draw the window cursor\n");

    cursor_saved_x = mouse_x;
    cursor_saved_y = mouse_y;
    cursor_saved_width = width;
    cursor_saved_height = height;
    cursor_saved = true;
}

static bool cursor_fits_game_client(void)
{
    uint32_t client_x = window_x + DOOM_WINDOW_BORDER;
    uint32_t client_y = window_y + DOOM_WINDOW_TITLE_HEIGHT;
    uint64_t cursor_right =
        (uint64_t)mouse_x + DOOM_WINDOW_CURSOR_WIDTH;
    uint64_t cursor_bottom =
        (uint64_t)mouse_y + DOOM_WINDOW_CURSOR_HEIGHT;
    return mouse_x >= client_x && mouse_y >= client_y &&
        cursor_right <= client_x + client_width &&
        cursor_bottom <= client_y + client_height;
}

static bool cursor_touches_game_client(void)
{
    uint32_t client_x = window_x + DOOM_WINDOW_BORDER;
    uint32_t client_y = window_y + DOOM_WINDOW_TITLE_HEIGHT;
    uint64_t cursor_right =
        (uint64_t)mouse_x + DOOM_WINDOW_CURSOR_WIDTH;
    uint64_t cursor_bottom =
        (uint64_t)mouse_y + DOOM_WINDOW_CURSOR_HEIGHT;
    return mouse_x < client_x + client_width &&
        cursor_right > client_x &&
        mouse_y < client_y + client_height &&
        cursor_bottom > client_y;
}

static void compose_cursor_into_game_frame(void)
{
    uint32_t client_x = window_x + DOOM_WINDOW_BORDER;
    uint32_t client_y = window_y + DOOM_WINDOW_TITLE_HEIGHT;
    for (uint32_t row = 0; row < DOOM_WINDOW_CURSOR_HEIGHT; row++)
    {
        uint32_t start = window_cursor_row_start[row];
        uint32_t row_pixels = window_cursor_row_width[row];
        for (uint32_t column = start; column < start + row_pixels; column++)
        {
            bool outline = column == start ||
                column + 1 == start + row_pixels || row == 0;
            uint32_t target_x =
                source_x + mouse_x - client_x + column;
            uint32_t target_y =
                source_y + mouse_y - client_y + row;
            doom_frame_pixels[
                (size_t)target_y * DOOMGENERIC_RESX + target_x] =
                outline ? 0xFF000000 : 0xFFFFFFFF;
        }
    }
}

static bool in_window_title(uint32_t x, uint32_t y)
{
    return x >= window_x && x < window_x + window_width &&
        y >= window_y && y < window_y + DOOM_WINDOW_TITLE_HEIGHT;
}

static bool in_window_close_button(uint32_t x, uint32_t y)
{
    return x >= window_x + window_width - 24 &&
        x < window_x + window_width - 10 &&
        y >= window_y + 7 && y < window_y + 21;
}

static void poll_mouse(void)
{
    os_mouse_event_t events[16];
    int64_t bytes = os_mouse_read(events, sizeof(events));
    if (bytes == -EAGAIN)
        return;
    if (bytes < 0)
        fail("Doom: mouse input failed\n");

    uint64_t count = (uint64_t)bytes / sizeof(events[0]);
    for (uint64_t i = 0; i < count; i++)
    {
        int64_t next_x = (int64_t)mouse_x + events[i].dx;
        int64_t next_y = (int64_t)mouse_y + events[i].dy;
        mouse_x = clamp_position(next_x, display_width - 1);
        mouse_y = clamp_position(next_y, display_height - 1);

        bool left_pressed = (events[i].buttons & 1U) != 0;
        bool left_was_pressed = (previous_mouse_buttons & 1U) != 0;
        if (left_pressed && !left_was_pressed)
        {
            if (in_window_close_button(mouse_x, mouse_y))
                exit(0);
            window_dragging = in_window_title(mouse_x, mouse_y);
        }
        else if (!left_pressed)
        {
            window_dragging = false;
        }

        if (window_dragging)
        {
            uint32_t max_x = display_width - window_width;
            uint32_t max_y = display_height - window_height;
            window_x = clamp_position((int64_t)window_x + events[i].dx, max_x);
            window_y = clamp_position((int64_t)window_y + events[i].dy, max_y);
        }
        previous_mouse_buttons = events[i].buttons;
    }
}

void DG_Init(void)
{
    if (os_display_is_graphical() <= 0 ||
        os_screen_info(&screen_info) < 0 ||
        screen_info.width == 0 || screen_info.height == 0 ||
        screen_info.width > UINT32_MAX || screen_info.height > UINT32_MAX)
        fail("Doom: graphical framebuffer is unavailable\n");

    display_width = (uint32_t)screen_info.width;
    display_height = (uint32_t)screen_info.height;
    if (display_width < 64 ||
        display_height <= DOOM_WINDOW_TITLE_HEIGHT + DOOM_WINDOW_BORDER)
        fail("Doom: display is too small for a window\n");

    uint64_t pixel_count = (uint64_t)display_width * display_height;
    if (pixel_count / display_width != display_height ||
        pixel_count > DOOM_BACKGROUND_MAX_BYTES / sizeof(uint32_t))
        fail("Doom: display is too large to preserve the desktop\n");
    background_pixels = malloc((size_t)pixel_count * sizeof(uint32_t));
    if (!background_pixels)
        fail("Doom: could not allocate the desktop background\n");

    os_screen_region_t snapshot = {
        .width = display_width,
        .height = display_height,
        .stride = display_width,
        .pixels = background_pixels
    };
    if (os_screen_read(&snapshot) < 0)
        fail("Doom: could not capture the desktop background\n");

    uint32_t max_client_width = display_width - 2 * DOOM_WINDOW_BORDER;
    uint32_t max_client_height =
        display_height - DOOM_WINDOW_TITLE_HEIGHT - DOOM_WINDOW_BORDER;
    client_width = max_client_width < DOOMGENERIC_RESX
        ? max_client_width
        : DOOMGENERIC_RESX;
    client_height = max_client_height < DOOMGENERIC_RESY
        ? max_client_height
        : DOOMGENERIC_RESY;
    window_width = client_width + 2 * DOOM_WINDOW_BORDER;
    window_height = client_height + DOOM_WINDOW_TITLE_HEIGHT +
        DOOM_WINDOW_BORDER;
    window_x = (display_width - window_width) / 2;
    window_y = (display_height - window_height) / 2;
    source_x = (DOOMGENERIC_RESX - client_width) / 2;
    source_y = (DOOMGENERIC_RESY - client_height) / 2;
    if (!initial_mouse_position)
    {
        mouse_x = display_width / 2;
        mouse_y = display_height / 2;
    }
    mouse_x = clamp_position(mouse_x, display_width - 1);
    mouse_y = clamp_position(mouse_y, display_height - 1);

    draw_window_chrome();
}

void DG_DrawFrame(void)
{
    if (!DG_ScreenBuffer)
        fail("Doom: framebuffer is not allocated\n");

    uint32_t old_window_x = window_x;
    uint32_t old_window_y = window_y;
    uint32_t old_mouse_x = mouse_x;
    uint32_t old_mouse_y = mouse_y;
    poll_mouse();
    bool window_moved =
        old_window_x != window_x || old_window_y != window_y;
    bool cursor_moved = old_mouse_x != mouse_x || old_mouse_y != mouse_y;
    bool cursor_touches_game = cursor_touches_game_client();
    if (cursor_moved || window_moved || cursor_touches_game)
        restore_window_cursor();

    if (window_drawn && window_moved)
        restore_background(
            old_window_x,
            old_window_y,
            window_width,
            window_height);

    if (window_moved)
        draw_window_chrome();

    memcpy(doom_frame_pixels, DG_ScreenBuffer, sizeof(doom_frame_pixels));
    bool cursor_in_game = cursor_fits_game_client();
    if (cursor_in_game)
        compose_cursor_into_game_frame();

    os_screen_region_t region = {
        .x = window_x + DOOM_WINDOW_BORDER,
        .y = window_y + DOOM_WINDOW_TITLE_HEIGHT,
        .width = client_width,
        .height = client_height,
        .stride = DOOMGENERIC_RESX,
        .pixels = doom_frame_pixels +
            (size_t)source_y * DOOMGENERIC_RESX + source_x
    };
    if (os_screen_blit(&region) < 0)
        fail("Doom: framebuffer blit failed\n");
    if (!cursor_in_game &&
        (cursor_moved || window_moved || cursor_touches_game || !cursor_saved))
        draw_window_cursor();
}

void DG_SleepMs(uint32_t ms)
{
    int64_t start = os_time_ms();
    if (start < 0)
        return;
    while ((uint64_t)(os_time_ms() - start) < ms)
        yield();
}

uint32_t DG_GetTicksMs(void)
{
    int64_t ticks = os_time_ms();
    return ticks < 0 ? 0 : (uint32_t)ticks;
}

int DG_GetKey(int *pressed, unsigned char *doom_key)
{
    poll_keyboard();
    if (key_queue_read == key_queue_write)
        return 0;

    unsigned short key = key_queue[key_queue_read];
    key_queue_read = (key_queue_read + 1) % DOOM_KEY_QUEUE_SIZE;
    *pressed = key >> 8;
    *doom_key = key & 0xFF;
    return 1;
}

void DG_SetWindowTitle(const char *title)
{
    (void)title;
}

#ifdef FEATURE_SOUND
#define DOOM_AUDIO_CHANNELS 16
#define DOOM_AUDIO_RATE 48000U
#define DOOM_AUDIO_BLOCK_FRAMES 1024U

typedef struct
{
    const uint8_t *samples;
    uint32_t sample_count;
    uint64_t position;
    uint32_t step;
    uint8_t left_gain;
    uint8_t right_gain;
    bool playing;
} doom_audio_channel_t;

int use_libsamplerate;
float libsamplerate_scale = 0.65f;

static doom_audio_channel_t audio_channels[DOOM_AUDIO_CHANNELS];
static uint32_t audio_frame_remainder;
static bool audio_ready;
static snddevice_t doom_sound_devices[] = {SNDDEVICE_SB};
static snddevice_t doom_music_devices[] = {SNDDEVICE_NONE};

static uint16_t read_little_endian_16(const uint8_t *data)
{
    return (uint16_t)data[0] | (uint16_t)data[1] << 8;
}

static uint32_t read_little_endian_32(const uint8_t *data)
{
    return (uint32_t)data[0] |
        (uint32_t)data[1] << 8 |
        (uint32_t)data[2] << 16 |
        (uint32_t)data[3] << 24;
}

static void set_channel_gains(
    doom_audio_channel_t *channel,
    int volume,
    int separation)
{
    if (volume < 0)
        volume = 0;
    if (volume > 127)
        volume = 127;
    if (separation < 0)
        separation = 0;
    if (separation > 254)
        separation = 254;

    int left = volume * (254 - separation) / 127;
    int right = volume * separation / 127;
    if (left > 127)
        left = 127;
    if (right > 127)
        right = 127;
    channel->left_gain = (uint8_t)left;
    channel->right_gain = (uint8_t)right;
}

static boolean doom_audio_init(boolean use_sfx_prefix)
{
    (void)use_sfx_prefix;
    int16_t silence[2] = {0, 0};
    audio_ready = os_audio_write(silence, 1) == 1;
    return audio_ready;
}

static void doom_audio_shutdown(void)
{
    memset(audio_channels, 0, sizeof(audio_channels));
    audio_ready = false;
}

static int doom_audio_get_lump(sfxinfo_t *sound)
{
    return sound ? sound->lumpnum : -1;
}

static void doom_audio_update(void)
{
    if (!audio_ready)
        return;

    uint32_t frames =
        (DOOM_AUDIO_RATE + audio_frame_remainder) / 35U;
    audio_frame_remainder =
        (DOOM_AUDIO_RATE + audio_frame_remainder) % 35U;

    int16_t output[DOOM_AUDIO_BLOCK_FRAMES * 2];
    uint32_t completed = 0;
    while (completed < frames)
    {
        uint32_t block_frames = frames - completed;
        if (block_frames > DOOM_AUDIO_BLOCK_FRAMES)
            block_frames = DOOM_AUDIO_BLOCK_FRAMES;

        for (uint32_t frame = 0; frame < block_frames; frame++)
        {
            int32_t left = 0;
            int32_t right = 0;
            for (uint32_t index = 0; index < DOOM_AUDIO_CHANNELS; index++)
            {
                doom_audio_channel_t *channel = &audio_channels[index];
                if (!channel->playing)
                    continue;

                uint32_t source_index = (uint32_t)(channel->position >> 16);
                if (source_index >= channel->sample_count)
                {
                    channel->playing = false;
                    continue;
                }

                int32_t sample =
                    ((int32_t)channel->samples[source_index] - 128) * 256;
                left += sample * channel->left_gain / 127;
                right += sample * channel->right_gain / 127;
                channel->position += channel->step;
            }

            if (left > INT16_MAX)
                left = INT16_MAX;
            else if (left < INT16_MIN)
                left = INT16_MIN;
            if (right > INT16_MAX)
                right = INT16_MAX;
            else if (right < INT16_MIN)
                right = INT16_MIN;
            output[frame * 2] = (int16_t)left;
            output[frame * 2 + 1] = (int16_t)right;
        }

        int64_t written = os_audio_write(output, block_frames);
        if (written <= 0)
            break;
        completed += (uint32_t)written;
        if ((uint64_t)written < block_frames)
            break;
    }
}

static void doom_audio_update_params(int index, int volume, int separation)
{
    if (index >= 0 && index < DOOM_AUDIO_CHANNELS)
        set_channel_gains(&audio_channels[index], volume, separation);
}

static int doom_audio_start(
    sfxinfo_t *sound,
    int index,
    int volume,
    int separation)
{
    if (!audio_ready || !sound || index < 0 ||
        index >= DOOM_AUDIO_CHANNELS)
        return -1;

    int lump = sound->lumpnum;
    int pitch = sound->pitch ? sound->pitch : 128;
    int adjusted_volume = volume;
    sfxinfo_t *linked = sound->link;
    for (uint32_t depth = 0; linked && depth < 8; depth++)
    {
        if (linked->pitch)
            pitch += linked->pitch - 128;
        if (linked->volume > 0)
            adjusted_volume = adjusted_volume * linked->volume / 127;
        lump = linked->lumpnum;
        linked = linked->link;
    }

    if (lump < 0 || (uint32_t)lump >= numlumps)
        return -1;
    int lump_length = W_LumpLength((unsigned int)lump);
    if (lump_length < 8)
        return -1;
    const uint8_t *data = W_CacheLumpNum(lump, PU_STATIC);
    if (!data || read_little_endian_16(data) != 3)
        return -1;

    uint32_t sample_rate = read_little_endian_16(data + 2);
    uint32_t sample_count = read_little_endian_32(data + 4);
    if (!sample_rate || sample_count > (uint32_t)lump_length - 8)
        return -1;

    if (pitch < 32)
        pitch = 32;
    if (pitch > 224)
        pitch = 224;
    uint32_t pitch_scale = (uint32_t)(256 + (pitch - 128) * 2);
    uint64_t step = (uint64_t)sample_rate * pitch_scale * 65536U;
    step /= DOOM_AUDIO_RATE * 256U;
    if (!step || step > UINT32_MAX)
        return -1;

    doom_audio_channel_t *channel = &audio_channels[index];
    *channel = (doom_audio_channel_t) {
        .samples = data + 8,
        .sample_count = sample_count,
        .position = 0,
        .step = (uint32_t)step,
        .playing = sample_count != 0
    };
    set_channel_gains(channel, adjusted_volume, separation);
    return channel->playing ? index : -1;
}

static void doom_audio_stop(int index)
{
    if (index >= 0 && index < DOOM_AUDIO_CHANNELS)
        audio_channels[index].playing = false;
}

static boolean doom_audio_is_playing(int index)
{
    return index >= 0 && index < DOOM_AUDIO_CHANNELS &&
        audio_channels[index].playing;
}

static void doom_audio_cache_sounds(sfxinfo_t *sounds, int count)
{
    (void)sounds;
    (void)count;
}

sound_module_t DG_sound_module = {
    .sound_devices = doom_sound_devices,
    .num_sound_devices = sizeof(doom_sound_devices) / sizeof(doom_sound_devices[0]),
    .Init = doom_audio_init,
    .Shutdown = doom_audio_shutdown,
    .GetSfxLumpNum = doom_audio_get_lump,
    .Update = doom_audio_update,
    .UpdateSoundParams = doom_audio_update_params,
    .StartSound = doom_audio_start,
    .StopSound = doom_audio_stop,
    .SoundIsPlaying = doom_audio_is_playing,
    .CacheSounds = doom_audio_cache_sounds
};

static boolean doom_music_init(void)
{
    return false;
}

static void doom_music_shutdown(void) {}
static void doom_music_set_volume(int volume) { (void)volume; }
static void doom_music_pause(void) {}
static void doom_music_resume(void) {}
static void *doom_music_register(void *data, int length)
{
    (void)data;
    (void)length;
    return NULL;
}
static void doom_music_unregister(void *handle) { (void)handle; }
static void doom_music_play(void *handle, boolean looping)
{
    (void)handle;
    (void)looping;
}
static void doom_music_stop(void) {}
static boolean doom_music_is_playing(void) { return false; }
static void doom_music_poll(void) {}

music_module_t DG_music_module = {
    .sound_devices = doom_music_devices,
    .num_sound_devices = sizeof(doom_music_devices) / sizeof(doom_music_devices[0]),
    .Init = doom_music_init,
    .Shutdown = doom_music_shutdown,
    .SetMusicVolume = doom_music_set_volume,
    .PauseMusic = doom_music_pause,
    .ResumeMusic = doom_music_resume,
    .RegisterSong = doom_music_register,
    .UnRegisterSong = doom_music_unregister,
    .PlaySong = doom_music_play,
    .StopSong = doom_music_stop,
    .MusicIsPlaying = doom_music_is_playing,
    .Poll = doom_music_poll
};
#endif

int main(int argc, char **argv)
{
    char *game_argv[argc + 3]; // Doom retains myargv after Create returns.
    int has_iwad_argument = 0;
    int game_argc = 1;
    game_argv[0] = argv[0];
    for (int i = 1; i < argc; i++)
    {
        if (strncmp(argv[i], "--mouse=", 8) == 0)
        {
            const char *position = argv[i] + 8;
            uint32_t parsed[2] = {0, 0};
            for (size_t coordinate = 0; coordinate < 2; coordinate++)
            {
                if (*position < '0' || *position > '9')
                    fail("Doom: invalid initial window position\n");
                do
                {
                    uint32_t digit = (uint32_t)(*position - '0');
                    if (parsed[coordinate] > (UINT32_MAX - digit) / 10)
                        fail("Doom: invalid initial window position\n");
                    parsed[coordinate] = parsed[coordinate] * 10 + digit;
                    position++;
                } while (*position >= '0' && *position <= '9');
                if (coordinate == 0)
                {
                    if (*position != ',')
                        fail("Doom: invalid initial window position\n");
                    position++;
                }
                else if (*position)
                    fail("Doom: invalid initial window position\n");
            }
            if (*position)
                fail("Doom: invalid initial window position\n");
            mouse_x = parsed[0];
            mouse_y = parsed[1];
            initial_mouse_position = true;
            continue;
        }
        if (strcmp(argv[i], "-iwad") == 0)
            has_iwad_argument = 1;
        game_argv[game_argc++] = argv[i];
    }
    if (!has_iwad_argument)
    {
        game_argv[game_argc++] = "-iwad";
        game_argv[game_argc++] = "/usr/share/doom/freedoom1.wad";
    }
    game_argv[game_argc] = NULL;
    doomgeneric_Create(game_argc, game_argv);

    for (;;)
        doomgeneric_Tick();
}
