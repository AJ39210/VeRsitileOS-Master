#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <fcntl.h>
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <os/gui.h>

#define DESKTOP_MAX_WINDOWS 4
#define DESKTOP_MAX_DIRTY_RECTS 16
#define DESKTOP_OUTPUT_SIZE 8192
#define DESKTOP_MAX_SCREEN_BYTES (64U * 1024U * 1024U)
#define DESKTOP_FONT_UNICODE_LIMIT 65536U
#define DESKTOP_MAX_CURSOR_DIMENSION 256U
#define DESKTOP_IDENTITY_CAPACITY 64
#ifndef DESKTOP_ASSET_ROOT
#define DESKTOP_ASSET_ROOT "assets"
#endif
#define DESKTOP_CONFIG_PATH DESKTOP_ASSET_ROOT "/desktop.conf"
#define DESKTOP_FONT_PATH DESKTOP_ASSET_ROOT "/terminus.psf"
#define DESKTOP_CURSOR_PATH DESKTOP_ASSET_ROOT "/normal_cursor.cur"
#define DESKTOP_TOPBAR_HEIGHT 32
#define DESKTOP_WINDOW_TOP 38
#define DESKTOP_WINDOW_GAP 6
#define DESKTOP_COLOR_BLACK 0x000000U
#define DESKTOP_COLOR_WHITE 0xFFFFFFU

typedef enum
{
    WINDOW_TERMINAL,
    WINDOW_FILES,
    WINDOW_DOOM
} window_kind_t;

typedef struct
{
    bool used;
    bool exited;
    window_kind_t kind;
    uint64_t pid;
    uint32_t scroll_lines;
    uint32_t visible_first_line;
    uint32_t visible_line_count;
    size_t output_length;
    char output[DESKTOP_OUTPUT_SIZE];
    char message[96];
} desktop_window_t;

typedef struct
{
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
} dirty_rect_t;

typedef struct
{
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
} window_rect_t;

typedef struct
{
    uint32_t magic;
    uint32_t version;
    uint32_t header_size;
    uint32_t flags;
    uint32_t glyph_count;
    uint32_t bytes_per_glyph;
    uint32_t height;
    uint32_t width;
} psf2_header_t;

static desktop_window_t windows[DESKTOP_MAX_WINDOWS];
static uint8_t window_order[DESKTOP_MAX_WINDOWS];
static uint32_t window_count;
static int32_t focused_window = -1;
static uint32_t screen_width;
static uint32_t screen_height;
static uint32_t cursor_x;
static uint32_t cursor_y;
static uint32_t cursor_width;
static uint32_t cursor_height;
static uint32_t cursor_hotspot_x;
static uint32_t cursor_hotspot_y;
static uint32_t *cursor_pixels;
static uint32_t previous_mouse_buttons;
static bool cursor_visible;
static bool apps_menu_open;
static uint64_t doom_process;
static uint32_t doom_frame[VOS_DOOM_FRAME_PIXEL_COUNT];
static uint32_t font_width;
static uint32_t font_height;
static uint32_t font_charsize;
static uint32_t font_length;
static uint32_t font_unicode_glyphs[DESKTOP_FONT_UNICODE_LIMIT];
static uint8_t *font_glyphs;
static bool font_has_unicode_map;
static char desktop_name[DESKTOP_IDENTITY_CAPACITY] = "NT Desktop";
static char window_manager_name[DESKTOP_IDENTITY_CAPACITY] =
    "NT Window manager";
static uint32_t *backbuffer;
static dirty_rect_t dirty_rects[DESKTOP_MAX_DIRTY_RECTS];
static uint32_t dirty_rect_count;
static dirty_rect_t drawing_clip;

static bool render_dirty(void);
static void discard_mouse_events(void);

static void report_error(const char *message)
{
    size_t remaining = strlen(message);
    while (remaining)
    {
        ssize_t written = write(STDERR_FILENO, message, remaining);
        if (written <= 0)
            return;
        message += written;
        remaining -= (size_t)written;
    }
}

static char *trim_identity_text(char *text)
{
    while (*text == ' ' || *text == '\t')
        text++;

    size_t length = strlen(text);
    while (length &&
           (text[length - 1] == '\r' || text[length - 1] == '\n' ||
            text[length - 1] == ' ' || text[length - 1] == '\t'))
        text[--length] = '\0';
    return text;
}

static bool copy_identity_value(
    char *destination,
    size_t capacity,
    const char *value
)
{
    size_t length = strlen(value);
    if (!length || length >= capacity)
        return false;
    memcpy(destination, value, length + 1);
    return true;
}

static void load_desktop_identity(void)
{
    int descriptor = open(DESKTOP_CONFIG_PATH, O_RDONLY);
    if (descriptor < 0)
    {
        report_error(
            "desktop: cannot read identity config; using built-in names\n");
        return;
    }

    char contents[256];
    size_t used = 0;
    bool read_failed = false;
    while (used < sizeof(contents) - 1)
    {
        ssize_t result = read(
            descriptor, contents + used, sizeof(contents) - 1 - used);
        if (result < 0)
        {
            read_failed = true;
            break;
        }
        if (!result)
            break;
        used += (size_t)result;
    }
    if (!read_failed && used == sizeof(contents) - 1)
    {
        char extra;
        ssize_t result = read(descriptor, &extra, 1);
        read_failed = result != 0;
    }
    (void)close(descriptor);
    if (read_failed)
    {
        report_error(
            "desktop: invalid or unreadable identity config; using built-in names\n");
        return;
    }
    contents[used] = '\0';

    bool found_name = false;
    bool found_window_manager = false;
    char *line = contents;
    while (*line)
    {
        char *next_line = strchr(line, '\n');
        if (next_line)
            *next_line = '\0';

        char *entry = trim_identity_text(line);
        if (*entry && *entry != '#')
        {
            char *separator = strchr(entry, '=');
            if (separator)
            {
                *separator = '\0';
                char *key = trim_identity_text(entry);
                char *value = trim_identity_text(separator + 1);
                if (strcmp(key, "Name") == 0)
                    found_name = copy_identity_value(
                        desktop_name, sizeof(desktop_name), value);
                else if (strcmp(key, "WM") == 0)
                    found_window_manager = copy_identity_value(
                        window_manager_name,
                        sizeof(window_manager_name),
                        value);
            }
        }

        if (!next_line)
            break;
        line = next_line + 1;
    }

    if (!found_name || !found_window_manager)
        report_error(
            "desktop: identity config needs Name and WM; using defaults for missing values\n");
}

static bool read_exact(int descriptor, void *buffer, size_t size)
{
    size_t received = 0;
    while (received < size)
    {
        ssize_t result = read(
            descriptor,
            (uint8_t *)buffer + received,
            size - received);
        if (result <= 0)
            return false;
        received += (size_t)result;
    }
    return true;
}

static uint16_t read_u16le(const uint8_t *data)
{
    return (uint16_t)data[0] | (uint16_t)data[1] << 8;
}

static uint32_t read_u32le(const uint8_t *data)
{
    return (uint32_t)data[0] |
        (uint32_t)data[1] << 8 |
        (uint32_t)data[2] << 16 |
        (uint32_t)data[3] << 24;
}

static bool read_utf8_codepoint(
    const uint8_t *data,
    size_t size,
    size_t *position,
    uint32_t *codepoint
)
{
    if (*position >= size)
        return false;
    uint8_t first = data[(*position)++];
    if (first < 0x80)
    {
        *codepoint = first;
        return true;
    }

    uint32_t value;
    uint32_t continuation_count;
    uint32_t minimum_value;
    if (first >= 0xC2 && first <= 0xDF)
    {
        value = first & 0x1F;
        continuation_count = 1;
        minimum_value = 0x80;
    }
    else if (first >= 0xE0 && first <= 0xEF)
    {
        value = first & 0x0F;
        continuation_count = 2;
        minimum_value = 0x800;
    }
    else if (first >= 0xF0 && first <= 0xF4)
    {
        value = first & 0x07;
        continuation_count = 3;
        minimum_value = 0x10000;
    }
    else
        return false;

    if (continuation_count > size - *position)
        return false;
    for (uint32_t i = 0; i < continuation_count; i++)
    {
        uint8_t next = data[(*position)++];
        if ((next & 0xC0) != 0x80)
            return false;
        value = (value << 6) | (next & 0x3F);
    }
    if (value < minimum_value || value > 0x10FFFF ||
        (value >= 0xD800 && value <= 0xDFFF))
        return false;
    *codepoint = value;
    return true;
}

static bool load_unicode_map(const uint8_t *data, size_t size)
{
    size_t position = 0;
    for (uint32_t glyph = 0; glyph < font_length; glyph++)
    {
        bool terminated = false;
        while (position < size)
        {
            if (data[position] == 0xFF)
            {
                position++;
                terminated = true;
                break;
            }
            if (data[position] == 0xFE)
            {
                position++;
                while (position < size &&
                       data[position] != 0xFE &&
                       data[position] != 0xFF)
                {
                    uint32_t ignored;
                    if (!read_utf8_codepoint(
                            data,
                            size,
                            &position,
                            &ignored))
                        return false;
                }
                continue;
            }

            uint32_t codepoint;
            if (!read_utf8_codepoint(
                    data,
                    size,
                    &position,
                    &codepoint))
                return false;
            if (codepoint < DESKTOP_FONT_UNICODE_LIMIT)
                font_unicode_glyphs[codepoint] = glyph;
        }
        if (!terminated)
            return false;
    }
    return true;
}

static bool load_font(void)
{
    psf2_header_t header;
    int descriptor = open(DESKTOP_FONT_PATH, O_RDONLY);
    if (descriptor < 0)
    {
        report_error("desktop: cannot open bundled Terminus font\n");
        return false;
    }

    size_t received = 0;
    while (received < sizeof(header))
    {
        ssize_t result = read(
            descriptor,
            (uint8_t *)&header + received,
            sizeof(header) - received);
        if (result <= 0)
        {
            (void)close(descriptor);
            report_error("desktop: cannot read the PSF font header\n");
            return false;
        }
        received += (size_t)result;
    }

    off_t file_size = lseek(descriptor, 0, SEEK_END);
    uint32_t glyph_count = header.glyph_count;
    uint32_t bytes_per_glyph = header.bytes_per_glyph;
    uint32_t glyph_height = header.height;
    uint32_t glyph_width = header.width;
    uint32_t bytes_per_row = (glyph_width + 7) / 8;
    if (file_size < 0 ||
        header.magic != 0x864AB572U ||
        header.version != 0 ||
        header.header_size < sizeof(header) ||
        (uint64_t)header.header_size > (uint64_t)file_size ||
        glyph_count < 128 || glyph_count > 65536 ||
        bytes_per_glyph == 0 || bytes_per_glyph > 1024 ||
        glyph_width == 0 || glyph_width > 16 ||
        glyph_height == 0 || glyph_height > 32 ||
        bytes_per_glyph < glyph_height * bytes_per_row ||
        glyph_count > SIZE_MAX / bytes_per_glyph)
    {
        (void)close(descriptor);
        report_error("desktop: unsupported PSF font format\n");
        return false;
    }

    font_length = glyph_count;
    font_charsize = bytes_per_glyph;
    font_width = glyph_width;
    font_height = glyph_height;
    font_has_unicode_map = (header.flags & 1U) != 0;
    for (uint32_t i = 0; i < DESKTOP_FONT_UNICODE_LIMIT; i++)
        font_unicode_glyphs[i] = UINT32_MAX;

    size_t glyph_bytes = (size_t)glyph_count * bytes_per_glyph;
    if (glyph_bytes > (uint64_t)file_size - header.header_size)
    {
        (void)close(descriptor);
        report_error("desktop: truncated PSF glyph data\n");
        return false;
    }
    font_glyphs = malloc(glyph_bytes);
    if (!font_glyphs)
    {
        (void)close(descriptor);
        report_error("desktop: cannot allocate font memory\n");
        return false;
    }

    if (lseek(descriptor, (off_t)header.header_size, SEEK_SET) < 0)
    {
        (void)close(descriptor);
        free(font_glyphs);
        font_glyphs = NULL;
        report_error("desktop: cannot seek to PSF glyph data\n");
        return false;
    }
    received = 0;
    while (received < glyph_bytes)
    {
        ssize_t result = read(
            descriptor,
            font_glyphs + received,
            glyph_bytes - received);
        if (result <= 0)
        {
            (void)close(descriptor);
            free(font_glyphs);
            font_glyphs = NULL;
            report_error("desktop: cannot read PSF glyph data\n");
            return false;
        }
        received += (size_t)result;
    }

    if (header.flags & 1U)
    {
        size_t map_size =
            (size_t)(
                (uint64_t)file_size - header.header_size - glyph_bytes);
        uint8_t *map = map_size ? malloc(map_size) : NULL;
        if (!map || lseek(
                descriptor,
                (off_t)(header.header_size + glyph_bytes),
                SEEK_SET) < 0)
        {
            (void)close(descriptor);
            free(map);
            free(font_glyphs);
            font_glyphs = NULL;
            report_error("desktop: cannot load PSF Unicode map\n");
            return false;
        }
        received = 0;
        while (received < map_size)
        {
            ssize_t result = read(
                descriptor,
                map + received,
                map_size - received);
            if (result <= 0)
            {
                (void)close(descriptor);
                free(map);
                free(font_glyphs);
                font_glyphs = NULL;
                report_error("desktop: truncated PSF Unicode map\n");
                return false;
            }
            received += (size_t)result;
        }
        bool map_valid = load_unicode_map(map, map_size);
        free(map);
        if (!map_valid)
        {
            (void)close(descriptor);
            free(font_glyphs);
            font_glyphs = NULL;
            report_error("desktop: malformed PSF Unicode map\n");
            return false;
        }
    }
    (void)close(descriptor);
    return true;
}

static bool load_cursor(void)
{
    int descriptor = open(DESKTOP_CURSOR_PATH, O_RDONLY);
    if (descriptor < 0)
    {
        report_error("desktop: cannot open bundled cursor\n");
        return false;
    }

    uint8_t directory[22];
    uint8_t dib_header[40];
    uint8_t *bitmap_data = NULL;
    uint32_t *pixels = NULL;
    off_t file_size = lseek(descriptor, 0, SEEK_END);
    if (file_size < (off_t)sizeof(directory) ||
        lseek(descriptor, 0, SEEK_SET) < 0 ||
        !read_exact(descriptor, directory, sizeof(directory)))
        goto invalid_cursor;

    if (read_u16le(directory) != 0 ||
        read_u16le(directory + 2) != 2 ||
        read_u16le(directory + 4) == 0)
        goto invalid_cursor;

    uint32_t entry_width = directory[6] ? directory[6] : 256U;
    uint32_t entry_height = directory[7] ? directory[7] : 256U;
    uint32_t hotspot_x = read_u16le(directory + 10);
    uint32_t hotspot_y = read_u16le(directory + 12);
    uint32_t resource_size = read_u32le(directory + 14);
    uint32_t resource_offset = read_u32le(directory + 18);
    if (entry_width > DESKTOP_MAX_CURSOR_DIMENSION ||
        entry_height > DESKTOP_MAX_CURSOR_DIMENSION ||
        hotspot_x >= entry_width || hotspot_y >= entry_height ||
        resource_offset > (uint64_t)file_size ||
        resource_size > (uint64_t)file_size - resource_offset ||
        resource_size < sizeof(dib_header) ||
        lseek(descriptor, (off_t)resource_offset, SEEK_SET) < 0 ||
        !read_exact(descriptor, dib_header, sizeof(dib_header)))
        goto invalid_cursor;

    uint32_t dib_header_size = read_u32le(dib_header);
    int32_t dib_width = (int32_t)read_u32le(dib_header + 4);
    int32_t dib_height = (int32_t)read_u32le(dib_header + 8);
    if (dib_header_size < sizeof(dib_header) ||
        dib_header_size > resource_size ||
        dib_width <= 0 || dib_height <= 0 || (dib_height & 1) != 0 ||
        (uint32_t)dib_width != entry_width ||
        (uint32_t)(dib_height / 2) != entry_height ||
        read_u16le(dib_header + 12) != 1 ||
        read_u16le(dib_header + 14) != 32 ||
        read_u32le(dib_header + 16) != 0)
        goto invalid_cursor;

    uint32_t width = entry_width;
    uint32_t height = entry_height;
    size_t xor_stride = (size_t)width * 4;
    size_t xor_size = xor_stride * height;
    size_t mask_stride = ((size_t)width + 31) / 32 * 4;
    size_t mask_size = mask_stride * height;
    size_t bitmap_size = xor_size + mask_size;
    if ((uint64_t)dib_header_size + bitmap_size > resource_size)
        goto invalid_cursor;

    bitmap_data = malloc(bitmap_size);
    pixels = malloc((size_t)width * height * sizeof(*pixels));
    if (!bitmap_data || !pixels)
    {
        free(bitmap_data);
        free(pixels);
        (void)close(descriptor);
        report_error("desktop: cannot allocate cursor image memory\n");
        return false;
    }

    off_t bitmap_offset =
        (off_t)((uint64_t)resource_offset + dib_header_size);
    if (lseek(descriptor, bitmap_offset, SEEK_SET) < 0 ||
        !read_exact(descriptor, bitmap_data, bitmap_size))
        goto invalid_cursor;

    bool has_alpha = false;
    for (size_t i = 3; i < xor_size; i += 4)
    {
        if (bitmap_data[i] != 0)
        {
            has_alpha = true;
            break;
        }
    }

    for (uint32_t y = 0; y < height; y++)
    {
        size_t source_row = (size_t)(height - 1 - y) * xor_stride;
        size_t mask_row = xor_size + (size_t)(height - 1 - y) * mask_stride;
        for (uint32_t x = 0; x < width; x++)
        {
            size_t source = source_row + (size_t)x * 4;
            bool masked =
                (bitmap_data[mask_row + x / 8] & (0x80U >> (x % 8))) != 0;
            uint8_t alpha = has_alpha
                ? bitmap_data[source + 3]
                : (masked ? 0 : 255);
            uint32_t red = bitmap_data[source + 2];
            uint32_t green = bitmap_data[source + 1];
            uint32_t blue = bitmap_data[source];
            pixels[(size_t)y * width + x] =
                (uint32_t)alpha << 24 | red << 16 | green << 8 | blue;
        }
    }

    free(bitmap_data);
    (void)close(descriptor);
    cursor_width = width;
    cursor_height = height;
    cursor_hotspot_x = hotspot_x;
    cursor_hotspot_y = hotspot_y;
    cursor_pixels = pixels;
    return true;

invalid_cursor:
    free(bitmap_data);
    free(pixels);
    (void)close(descriptor);
    report_error("desktop: invalid or unreadable cursor file\n");
    return false;
}

static void mark_dirty(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    if (!width || !height || x >= screen_width || y >= screen_height)
        return;
    if (width > screen_width - x)
        width = screen_width - x;
    if (height > screen_height - y)
        height = screen_height - y;

    dirty_rect_t merged = {x, y, width, height};
    for (uint32_t i = 0; i < dirty_rect_count;)
    {
        dirty_rect_t *rect = &dirty_rects[i];
        uint32_t right = merged.x + merged.width;
        uint32_t bottom = merged.y + merged.height;
        uint32_t other_right = rect->x + rect->width;
        uint32_t other_bottom = rect->y + rect->height;
        if (right < rect->x || other_right < merged.x ||
            bottom < rect->y || other_bottom < merged.y)
        {
            i++;
            continue;
        }

        uint32_t left = merged.x < rect->x ? merged.x : rect->x;
        uint32_t top = merged.y < rect->y ? merged.y : rect->y;
        uint32_t union_right = right > other_right ? right : other_right;
        uint32_t union_bottom =
            bottom > other_bottom ? bottom : other_bottom;
        merged = (dirty_rect_t){
            left,
            top,
            union_right - left,
            union_bottom - top
        };
        dirty_rects[i] = dirty_rects[--dirty_rect_count];
        i = 0;
    }

    if (dirty_rect_count == DESKTOP_MAX_DIRTY_RECTS)
    {
        dirty_rect_count = 1;
        dirty_rects[0] = (dirty_rect_t){
            0, 0, screen_width, screen_height
        };
        return;
    }
    dirty_rects[dirty_rect_count++] = merged;
}

static void mark_cursor_dirty(uint32_t x, uint32_t y)
{
    uint32_t left = x > cursor_hotspot_x ? x - cursor_hotspot_x : 0;
    uint32_t top = y > cursor_hotspot_y ? y - cursor_hotspot_y : 0;
    mark_dirty(left, top, cursor_width, cursor_height);
}

static bool point_in_clip(uint32_t x, uint32_t y)
{
    return x >= drawing_clip.x && y >= drawing_clip.y &&
        x - drawing_clip.x < drawing_clip.width &&
        y - drawing_clip.y < drawing_clip.height;
}

static void fill_rect(uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                      uint32_t color)
{
    if (!width || !height || x >= screen_width || y >= screen_height)
        return;
    if (width > screen_width - x)
        width = screen_width - x;
    if (height > screen_height - y)
        height = screen_height - y;

    uint32_t left = x > drawing_clip.x ? x : drawing_clip.x;
    uint32_t top = y > drawing_clip.y ? y : drawing_clip.y;
    uint32_t clip_right = drawing_clip.x + drawing_clip.width;
    uint32_t clip_bottom = drawing_clip.y + drawing_clip.height;
    uint32_t right = x + width < clip_right ? x + width : clip_right;
    uint32_t bottom =
        y + height < clip_bottom ? y + height : clip_bottom;
    if (left >= right || top >= bottom)
        return;
    for (uint32_t row = top; row < bottom; row++)
    {
        uint32_t *pixels = backbuffer + (size_t)row * screen_width + left;
        for (uint32_t column = left; column < right; column++)
            *pixels++ = color;
    }
}

/* Black and white checkerboard (the classic Windows 1.0 dithered look). */
static void fill_checker(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    if (!width || !height || x >= screen_width || y >= screen_height)
        return;
    if (width > screen_width - x)
        width = screen_width - x;
    if (height > screen_height - y)
        height = screen_height - y;

    uint32_t left = x > drawing_clip.x ? x : drawing_clip.x;
    uint32_t top = y > drawing_clip.y ? y : drawing_clip.y;
    uint32_t clip_right = drawing_clip.x + drawing_clip.width;
    uint32_t clip_bottom = drawing_clip.y + drawing_clip.height;
    uint32_t right = x + width < clip_right ? x + width : clip_right;
    uint32_t bottom = y + height < clip_bottom ? y + height : clip_bottom;
    if (left >= right || top >= bottom)
        return;
    for (uint32_t row = top; row < bottom; row++)
    {
        uint32_t *pixels = backbuffer + (size_t)row * screen_width + left;
        for (uint32_t column = left; column < right; column++)
            *pixels++ = ((column + row) & 1U) ? DESKTOP_COLOR_BLACK
                                              : DESKTOP_COLOR_WHITE;
    }
}

/* Small 9px wide, 5px tall triangle used for scrollbar and window arrows. */
static void draw_triangle(uint32_t cx, uint32_t y, bool up, uint32_t color)
{
    for (uint32_t i = 0; i < 5; i++)
    {
        uint32_t row = up ? y + i : y + 4 - i;
        fill_rect(cx - i, row, 2 * i + 1, 1, color);
    }
}

static void draw_codepoint(uint32_t x, uint32_t y, uint32_t codepoint,
                           uint32_t color)
{
    if (!font_glyphs || x >= screen_width || y >= screen_height)
        return;
    uint32_t glyph = codepoint < DESKTOP_FONT_UNICODE_LIMIT
        ? font_unicode_glyphs[codepoint]
        : UINT32_MAX;
    if (glyph == UINT32_MAX && !font_has_unicode_map &&
        codepoint < font_length)
        glyph = codepoint;
    if (glyph == UINT32_MAX || glyph >= font_length)
    {
        glyph = font_unicode_glyphs[(uint8_t)'?'];
        if (glyph == UINT32_MAX || glyph >= font_length)
            glyph = font_length > (uint32_t)'?' ? (uint32_t)'?' : 0;
    }
    const uint8_t *bitmap =
        font_glyphs + (size_t)glyph * font_charsize;
    uint32_t bytes_per_row = (font_width + 7) / 8;
    for (uint32_t row = 0; row < font_height; row++)
    {
        if (y + row >= screen_height)
            break;
        for (uint32_t column = 0; column < font_width; column++)
        {
            uint32_t byte_index = row * bytes_per_row + column / 8;
            if (byte_index >= font_charsize)
                continue;
            if (bitmap[byte_index] & (0x80U >> (column % 8)))
            {
                uint32_t pixel_x = x + column;
                uint32_t pixel_y = y + row;
                if (pixel_x < screen_width &&
                    point_in_clip(pixel_x, pixel_y))
                    backbuffer[(size_t)pixel_y * screen_width + pixel_x] =
                        color;
            }
        }
    }
}

static void draw_text_n(uint32_t x, uint32_t y, const char *text, size_t length,
                        uint32_t color)
{
    uint32_t origin_x = x;
    size_t position = 0;
    while (position < length)
    {
        uint32_t codepoint;
        uint8_t first = (uint8_t)text[position];
        if (first < 0x80)
        {
            codepoint = first;
            position++;
        }
        else
        {
            size_t next_position = position;
            if (read_utf8_codepoint(
                    (const uint8_t *)text,
                    length,
                    &next_position,
                    &codepoint))
                position = next_position;
            else
            {
                codepoint = '?';
                position++;
            }
        }
        if (codepoint == '\n')
        {
            y += font_height;
            x = origin_x;
            continue;
        }
        if (codepoint == '\r')
        {
            x = origin_x;
            continue;
        }
        draw_codepoint(x, y, codepoint, color);
        x += font_width;
    }
}

static void draw_text(uint32_t x, uint32_t y, const char *text,
                      uint32_t color)
{
    draw_text_n(x, y, text, strlen(text), color);
}

static window_rect_t window_rect_at(uint32_t position)
{
    uint32_t columns = window_count > 1 ? 2 : 1;
    uint32_t rows = (window_count + columns - 1) / columns;
    uint32_t available_width =
        screen_width - DESKTOP_WINDOW_GAP * (columns + 1);
    uint32_t available_height = screen_height - DESKTOP_WINDOW_TOP -
        DESKTOP_WINDOW_GAP * (rows + 1);
    uint32_t cell_width = available_width / columns;
    uint32_t cell_height = available_height / rows;
    uint32_t column = position % columns;
    uint32_t row = position / columns;
    return (window_rect_t){
        DESKTOP_WINDOW_GAP + column * (cell_width + DESKTOP_WINDOW_GAP),
        DESKTOP_WINDOW_TOP + row * (cell_height + DESKTOP_WINDOW_GAP),
        cell_width,
        cell_height
    };
}

static int32_t find_window(uint32_t position, window_rect_t *rect_out)
{
    if (position >= window_count)
        return -1;
    if (rect_out)
        *rect_out = window_rect_at(position);
    return window_order[position];
}

static int32_t window_position_for_id(uint32_t id)
{
    for (uint32_t i = 0; i < window_count; i++)
        if (window_order[i] == id)
            return (int32_t)i;
    return -1;
}

static void focus_window(uint32_t id)
{
    int32_t position = window_position_for_id(id);
    if (position < 0 || focused_window == (int32_t)id)
        return;
    focused_window = (int32_t)id;
    mark_dirty(0, DESKTOP_TOPBAR_HEIGHT, screen_width,
               screen_height - DESKTOP_TOPBAR_HEIGHT);
}

static void focus_hovered_window(void)
{
    for (uint32_t position = 0; position < window_count; position++)
    {
        window_rect_t rect;
        int32_t id = find_window(position, &rect);
        if (id >= 0 &&
            cursor_x >= rect.x && cursor_y >= rect.y &&
            cursor_x - rect.x < rect.width &&
            cursor_y - rect.y < rect.height)
        {
            focus_window((uint32_t)id);
            return;
        }
    }
}

static int32_t allocate_window(void)
{
    if (window_count >= DESKTOP_MAX_WINDOWS)
        return -1;
    for (uint32_t i = 0; i < DESKTOP_MAX_WINDOWS; i++)
    {
        if (!windows[i].used)
        {
            memset(&windows[i], 0, sizeof(windows[i]));
            windows[i].used = true;
            window_order[window_count++] = (uint8_t)i;
            focused_window = (int32_t)i;
            return (int32_t)i;
        }
    }
    return -1;
}

static void remove_window(uint32_t id)
{
    int32_t position = window_position_for_id(id);
    if (position < 0)
        return;
    window_rect_t old_rect = window_rect_at((uint32_t)position);
    for (uint32_t i = (uint32_t)position; i + 1 < window_count; i++)
        window_order[i] = window_order[i + 1];
    window_count--;
    windows[id].used = false;
    focused_window = window_count ? window_order[window_count - 1] : -1;
    mark_dirty(old_rect.x, old_rect.y, old_rect.width, old_rect.height);
    mark_dirty(0, DESKTOP_TOPBAR_HEIGHT, screen_width,
               screen_height - DESKTOP_TOPBAR_HEIGHT);
}

static void open_app(window_kind_t kind, const char *path)
{
    if (kind == WINDOW_FILES)
    {
        for (uint32_t i = 0; i < DESKTOP_MAX_WINDOWS; i++)
        {
            if (windows[i].used && windows[i].kind == kind)
            {
                focus_window(i);
                return;
            }
        }
    }

    int32_t id = allocate_window();
    if (id < 0)
    {
        report_error("desktop: close a window before opening an app\n");
        return;
    }

    int64_t pid = os_spawn_terminal(path);
    if (pid < 0)
    {
        windows[id].used = false;
        window_count--;
        focused_window = window_count ? window_order[window_count - 1] : -1;
        report_error("desktop: could not start app process\n");
        mark_dirty(0, DESKTOP_TOPBAR_HEIGHT, screen_width,
                   screen_height - DESKTOP_TOPBAR_HEIGHT);
        return;
    }

    windows[id].kind = kind;
    windows[id].pid = (uint64_t)pid;
    mark_dirty(0, DESKTOP_TOPBAR_HEIGHT, screen_width,
               screen_height - DESKTOP_TOPBAR_HEIGHT);
}

static void open_files(void)
{
    open_app(WINDOW_FILES, "/bin/files");
}

static void open_terminal(void)
{
    open_app(WINDOW_TERMINAL, "/bin/terminal");
}

static void open_doom(void)
{
    if (doom_process)
    {
        for (uint32_t i = 0; i < window_count; i++)
            if (windows[window_order[i]].pid == doom_process)
            {
                focus_window(window_order[i]);
                return;
            }
    }

    int32_t id = allocate_window();
    if (id < 0)
    {
        report_error("desktop: close a window before opening an app\n");
        return;
    }

    apps_menu_open = false;
    int64_t pid = os_spawn_elf_command("/bin/doom", "");
    if (pid < 0)
    {
        remove_window((uint32_t)id);
        report_error("desktop: could not start Doom\n");
        return;
    }
    windows[id].kind = WINDOW_DOOM;
    windows[id].pid = (uint64_t)pid;
    doom_process = (uint64_t)pid;
    mark_dirty(0, DESKTOP_TOPBAR_HEIGHT, screen_width,
               screen_height - DESKTOP_TOPBAR_HEIGHT);
}

static bool doom_is_running(void)
{
    if (!doom_process)
        return false;
    int64_t active = os_task_active(doom_process);
    if (active > 0)
        return true;
    if (active < 0)
    {
        report_error("desktop: could not check Doom process state\n");
        return true;
    }
    for (uint32_t i = 0; i < window_count; i++)
    {
        desktop_window_t *window = &windows[window_order[i]];
        if (window->pid == doom_process && window->kind == WINDOW_DOOM)
        {
            window->exited = true;
            window_rect_t rect = window_rect_at(i);
            mark_dirty(rect.x, rect.y, rect.width, rect.height);
            break;
        }
    }
    doom_process = 0;
    return false;
}

static const char *application_basename(const char *path)
{
    const char *name = strrchr(path, '/');
    return name ? name + 1 : path;
}

static void handle_file_launch_request(uint32_t id)
{
    os_file_launch_request_t request;
    int64_t result = os_read_file_launch_request(windows[id].pid, &request);
    if (result == -EAGAIN)
        return;
    if (result < 0)
    {
        if (result != -EPIPE && !windows[id].message[0])
        {
            strcpy(windows[id].message, "Could not read app request");
            report_error("desktop: could not read Files launch request\n");
        }
        return;
    }

    request.path[sizeof(request.path) - 1] = '\0';
    const char *name = application_basename(request.path);
    size_t name_length = strlen(name);
    if (name_length > 4 && strcmp(name + name_length - 4, ".elf") == 0)
    {
        static char executable_name[256];
        size_t executable_length = name_length - 4;
        memcpy(executable_name, name, executable_length);
        executable_name[executable_length] = '\0';
        name = executable_name;
    }

    if (strcmp(name, "doom") == 0)
        open_doom();
    else if (strcmp(name, "files") == 0)
        open_files();
    else if (strcmp(name, "terminal") == 0)
        open_terminal();
    else
    {
        strcpy(windows[id].message, "VOS app is not ported for Linux");
        int32_t position = window_position_for_id(id);
        if (position >= 0)
        {
            window_rect_t rect = window_rect_at((uint32_t)position);
            mark_dirty(rect.x, rect.y, rect.width, rect.height);
        }
    }
}

static void draw_scrollbar(window_rect_t rect, uint32_t y, uint32_t height)
{
    if (rect.width < 18 || height < 48)
        return;
    uint32_t x = rect.x + rect.width - 18;

    /* dithered track with left border */
    fill_checker(x, y, 16, height);
    fill_rect(x, y, 1, height, DESKTOP_COLOR_BLACK);

    /* top arrow box */
    fill_rect(x + 1, y, 15, 16, DESKTOP_COLOR_BLACK);
    fill_rect(x + 2, y + 1, 13, 14, DESKTOP_COLOR_WHITE);
    draw_triangle(x + 8, y + 5, true, DESKTOP_COLOR_BLACK);

    /* bottom arrow box */
    fill_rect(x + 1, y + height - 16, 15, 16, DESKTOP_COLOR_BLACK);
    fill_rect(x + 2, y + height - 15, 13, 14, DESKTOP_COLOR_WHITE);
    draw_triangle(x + 8, y + height - 11, false, DESKTOP_COLOR_BLACK);

    /* thumb */
    fill_rect(x + 1, y + 18, 15, 14, DESKTOP_COLOR_BLACK);
    fill_rect(x + 2, y + 19, 13, 12, DESKTOP_COLOR_WHITE);
}

typedef struct
{
    size_t offset;
    size_t length;
} text_line_t;

static void draw_terminal_window(desktop_window_t *window, window_rect_t rect)
{
    uint32_t content_x = rect.x + 8;
    uint32_t content_y = rect.y + 31;
    uint32_t content_width = rect.width > 30 ? rect.width - 30 : 0;
    uint32_t content_height = rect.height > 39 ? rect.height - 39 : 0;
    if (!content_width || !content_height)
        return;

    draw_scrollbar(rect, content_y, content_height);
    uint32_t columns = content_width / font_width;
    uint32_t rows = content_height / font_height;
    if (!columns || !rows)
        return;
    text_line_t lines[512];
    uint32_t line_count = 0;
    size_t start = 0;
    size_t column = 0;
    for (size_t position = 0; position < window->output_length;)
    {
        uint8_t first = (uint8_t)window->output[position];
        size_t character_end = position + 1;
        if (first >= 0x80)
        {
            uint32_t ignored;
            size_t decoded_end = position;
            if (read_utf8_codepoint(
                    (const uint8_t *)window->output,
                    window->output_length,
                    &decoded_end,
                    &ignored))
                character_end = decoded_end;
        }
        if (first == '\n' || column >= columns)
        {
            if (line_count < sizeof(lines) / sizeof(lines[0]))
                lines[line_count++] =
                    (text_line_t){start, position - start};
            start = position + (first == '\n' ? 1U : 0U);
            column = 0;
            if (first == '\n')
            {
                position = character_end;
                continue;
            }
        }
        if (first == '\r')
            column = 0;
        else
            column++;
        position = character_end;
    }
    if (start < window->output_length &&
        line_count < sizeof(lines) / sizeof(lines[0]))
        lines[line_count++] = (text_line_t){
            start,
            window->output_length - start
        };

    uint32_t maximum_scroll =
        line_count > rows ? line_count - rows : 0;
    if (window->scroll_lines > maximum_scroll)
        window->scroll_lines = maximum_scroll;
    uint32_t end = line_count > window->scroll_lines ?
        line_count - window->scroll_lines : 0;
    uint32_t first = end > rows ? end - rows : 0;
    window->visible_first_line = first;
    window->visible_line_count = end - first;
    uint32_t y = content_y;
    for (uint32_t i = first; i < end; i++)
    {
        size_t length = lines[i].length;
        draw_text_n(
            content_x,
            y,
            window->output + lines[i].offset,
            length,
            DESKTOP_COLOR_BLACK);
        y += font_height;
    }
    if (window->exited)
    {
        static const char exited[] = "[process exited]";
        draw_text(
            content_x,
            rect.y + rect.height - font_height - 4,
            exited,
            DESKTOP_COLOR_BLACK);
    }
    if (window->message[0])
        draw_text(
            content_x,
            rect.y + rect.height - font_height - 4,
            window->message,
            DESKTOP_COLOR_BLACK);
}

static void draw_doom_window(desktop_window_t *window, window_rect_t rect)
{
    uint32_t content_x = rect.x + 4;
    uint32_t content_y = rect.y + 31;
    uint32_t content_width = rect.width > 8 ? rect.width - 8 : 0;
    uint32_t content_height = rect.height > 35 ? rect.height - 35 : 0;
    if (!content_width || !content_height)
        return;

    fill_rect(
        content_x,
        content_y,
        content_width,
        content_height,
        DESKTOP_COLOR_BLACK);
    if (window->exited)
    {
        draw_text(content_x + 8, content_y + 8, "Doom has exited",
                  DESKTOP_COLOR_WHITE);
        return;
    }

    uint32_t frame_width = VOS_DOOM_FRAME_WIDTH;
    uint32_t frame_height = VOS_DOOM_FRAME_HEIGHT;
    uint32_t draw_width = content_width;
    uint32_t draw_height =
        (uint32_t)((uint64_t)draw_width * frame_height / frame_width);
    if (draw_height > content_height)
    {
        draw_height = content_height;
        draw_width =
            (uint32_t)((uint64_t)draw_height * frame_width / frame_height);
    }
    if (!draw_width || !draw_height)
        return;

    uint32_t left = content_x + (content_width - draw_width) / 2;
    uint32_t top = content_y + (content_height - draw_height) / 2;
    for (uint32_t y = 0; y < draw_height; y++)
    {
        uint32_t source_y =
            (uint32_t)((uint64_t)y * frame_height / draw_height);
        for (uint32_t x = 0; x < draw_width; x++)
        {
            uint32_t pixel_x = left + x;
            uint32_t pixel_y = top + y;
            if (!point_in_clip(pixel_x, pixel_y))
                continue;
            uint32_t source_x =
                (uint32_t)((uint64_t)x * frame_width / draw_width);
            backbuffer[(size_t)pixel_y * screen_width + pixel_x] =
                doom_frame[(size_t)source_y * frame_width + source_x] &
                0xFFFFFFU;
        }
    }
}

static void draw_window(uint32_t id, window_rect_t rect)
{
    desktop_window_t *window = &windows[id];
    if (!window->used || rect.width < 80 || rect.height < 50)
        return;

    uint32_t title_bg = DESKTOP_COLOR_BLACK;
    uint32_t title_fg = DESKTOP_COLOR_WHITE;

    /* no drop shadow, just a heavy border like Windows 1.0 */
    fill_rect(rect.x, rect.y, rect.width, rect.height, DESKTOP_COLOR_BLACK);
    fill_rect(rect.x + 2, rect.y + 2, rect.width - 4, rect.height - 4,
              DESKTOP_COLOR_WHITE);

    /* title bar */
    fill_rect(rect.x + 2, rect.y + 2, rect.width - 4, 24, title_bg);
    fill_rect(rect.x + 2, rect.y + 26, rect.width - 4, 1, DESKTOP_COLOR_BLACK);

    const char *title;
    if (window->kind == WINDOW_FILES)
        title = "Files";
    else if (window->kind == WINDOW_DOOM)
        title = window->exited ? "Doom (exited)" : "Doom";
    else
        title = window->exited ? "Terminal (exited)" : "Terminal";
    uint32_t title_width = (uint32_t)strlen(title) * font_width;
    uint32_t title_x = rect.width > title_width ?
        rect.x + (rect.width - title_width) / 2 : rect.x + 28;
    draw_text(title_x, rect.y + 5, title, title_fg);

    /* system box (top-left): click to close */
    fill_rect(rect.x + 2, rect.y + 2, 24, 24, DESKTOP_COLOR_BLACK);
    fill_rect(rect.x + 3, rect.y + 3, 22, 22, DESKTOP_COLOR_WHITE);
    fill_rect(rect.x + 8, rect.y + 13, 12, 3, DESKTOP_COLOR_BLACK);

    /* maximize box (top-right, decorative) */
    fill_rect(rect.x + rect.width - 26, rect.y + 2, 24, 24,
              DESKTOP_COLOR_BLACK);
    fill_rect(rect.x + rect.width - 25, rect.y + 3, 22, 22,
              DESKTOP_COLOR_WHITE);
    draw_triangle(rect.x + rect.width - 14, rect.y + 7, true,
                  DESKTOP_COLOR_BLACK);
    draw_triangle(rect.x + rect.width - 14, rect.y + 14, false,
                  DESKTOP_COLOR_BLACK);

    if (window->kind == WINDOW_DOOM)
        draw_doom_window(window, rect);
    else
        draw_terminal_window(window, rect);
}

static void draw_cursor(void)
{
    if (!cursor_visible)
        return;

    int32_t left = (int32_t)cursor_x - (int32_t)cursor_hotspot_x;
    int32_t top = (int32_t)cursor_y - (int32_t)cursor_hotspot_y;
    for (uint32_t row = 0; row < cursor_height; row++)
    {
        int32_t pixel_y = top + (int32_t)row;
        if (pixel_y < 0 || (uint32_t)pixel_y >= screen_height)
            continue;
        for (uint32_t column = 0; column < cursor_width; column++)
        {
            int32_t pixel_x = left + (int32_t)column;
            if (pixel_x < 0 || (uint32_t)pixel_x >= screen_width ||
                !point_in_clip((uint32_t)pixel_x, (uint32_t)pixel_y))
                continue;
            uint32_t source =
                cursor_pixels[(size_t)row * cursor_width + column];
            uint32_t alpha = source >> 24;
            if (!alpha)
                continue;
            size_t destination_index =
                (size_t)(uint32_t)pixel_y * screen_width +
                (uint32_t)pixel_x;
            uint32_t destination = backbuffer[destination_index];
            if (alpha == 255)
                backbuffer[destination_index] = source & 0xFFFFFFU;
            else
            {
                uint32_t inverse_alpha = 255 - alpha;
                uint32_t red =
                    (((source >> 16) & 0xFFU) * alpha +
                     ((destination >> 16) & 0xFFU) * inverse_alpha + 127) /
                    255;
                uint32_t green =
                    (((source >> 8) & 0xFFU) * alpha +
                     ((destination >> 8) & 0xFFU) * inverse_alpha + 127) /
                    255;
                uint32_t blue =
                    ((source & 0xFFU) * alpha +
                     (destination & 0xFFU) * inverse_alpha + 127) / 255;
                backbuffer[destination_index] =
                    red << 16 | green << 8 | blue;
            }
        }
    }
}

static void draw_scene(dirty_rect_t clip)
{
    drawing_clip = clip;

    /* dithered desktop */
    fill_checker(clip.x, clip.y, clip.width, clip.height);

    /* white menu bar */
    fill_rect(0, 0, screen_width, DESKTOP_TOPBAR_HEIGHT, DESKTOP_COLOR_WHITE);
    fill_rect(0, DESKTOP_TOPBAR_HEIGHT - 2, screen_width, 2,
              DESKTOP_COLOR_BLACK);
    draw_text(12, 7, "Files", DESKTOP_COLOR_BLACK);
    draw_text(76, 7, "Apps", DESKTOP_COLOR_BLACK);
    size_t desktop_name_width =
        strlen(desktop_name) * (size_t)font_width;
    draw_text(
        desktop_name_width < screen_width
            ? (screen_width - (uint32_t)desktop_name_width) / 2 : 0,
        7,
        desktop_name,
        DESKTOP_COLOR_BLACK);
    size_t window_manager_width =
        strlen(window_manager_name) * (size_t)font_width;
    uint32_t window_manager_x = 12;
    if (window_manager_width + 12 < screen_width)
        window_manager_x =
            screen_width - (uint32_t)window_manager_width - 12;
    draw_text(
        window_manager_x,
        7,
        window_manager_name,
        DESKTOP_COLOR_BLACK);

    for (uint32_t position = 0; position < window_count; position++)
    {
        window_rect_t rect;
        int32_t id = find_window(position, &rect);
        if (id >= 0)
            draw_window((uint32_t)id, rect);
    }

    if (apps_menu_open)
    {
        uint32_t row_height = font_height + 8;
        uint32_t menu_height = 30 + row_height * 2;
        fill_rect(64, DESKTOP_TOPBAR_HEIGHT, 176, menu_height,
                  DESKTOP_COLOR_BLACK);
        fill_rect(66, DESKTOP_TOPBAR_HEIGHT + 2, 172, menu_height - 4,
                  DESKTOP_COLOR_WHITE);
        /* highlighted (inverted) menu item */
        fill_rect(66, DESKTOP_TOPBAR_HEIGHT + 4, 172, font_height + 8,
                  DESKTOP_COLOR_BLACK);
        draw_text(76, DESKTOP_TOPBAR_HEIGHT + 8, "Terminal",
                  DESKTOP_COLOR_WHITE);
        draw_text(76, DESKTOP_TOPBAR_HEIGHT + 8 + row_height, "Doom",
                  DESKTOP_COLOR_BLACK);
    }

    draw_cursor();
}

static bool render_dirty(void)
{
    if (!dirty_rect_count)
        return true;
    os_screen_region_t regions[DESKTOP_MAX_DIRTY_RECTS];
    uint32_t count = dirty_rect_count;
    for (uint32_t i = 0; i < count; i++)
    {
        dirty_rect_t rect = dirty_rects[i];
        draw_scene(rect);
        regions[i] = (os_screen_region_t){
            .x = rect.x,
            .y = rect.y,
            .width = rect.width,
            .height = rect.height,
            .stride = screen_width,
            .pixels = backbuffer + (size_t)rect.y * screen_width + rect.x
        };
    }
    dirty_rect_count = 0;
    if (os_screen_blit_batch(regions, count) < 0)
    {
        report_error("desktop: failed to present dirty screen regions\n");
        return false;
    }
    return true;
}

static void append_output_bytes(desktop_window_t *window,
                                const char *buffer,
                                size_t length)
{
    if (!length)
        return;
    if (length >= sizeof(window->output))
    {
        buffer += length - sizeof(window->output);
        length = sizeof(window->output);
        memcpy(window->output, buffer, length);
        window->output_length = length;
        return;
    }
    if (window->output_length + length > sizeof(window->output))
    {
        size_t discard =
            window->output_length + length - sizeof(window->output);
        memmove(
            window->output,
            window->output + discard,
            window->output_length - discard);
        window->output_length -= discard;
    }
    memcpy(window->output + window->output_length, buffer, length);
    window->output_length += length;
}

static void erase_output_character(desktop_window_t *window)
{
    if (!window->output_length ||
        window->output[window->output_length - 1] == '\n')
        return;

    size_t position = window->output_length - 1;
    while (position &&
           ((uint8_t)window->output[position] & 0xC0) == 0x80)
        position--;
    window->output_length = position;
}

static void append_output(desktop_window_t *window,
                          const char *buffer,
                          size_t length)
{
    size_t segment_start = 0;
    for (size_t i = 0; i < length; i++)
    {
        if (buffer[i] != '\f' && buffer[i] != '\b')
            continue;
        append_output_bytes(
            window,
            buffer + segment_start,
            i - segment_start);
        if (buffer[i] == '\b')
            erase_output_character(window);
        else
        {
            window->output_length = 0;
            window->scroll_lines = 0;
            window->visible_first_line = 0;
            window->visible_line_count = 0;
        }
        segment_start = i + 1;
    }
    append_output_bytes(
        window,
        buffer + segment_start,
        length - segment_start);
}

static void poll_app_output(void)
{
    char buffer[512];
    for (uint32_t i = 0; i < window_count; i++)
    {
        uint32_t id = window_order[i];
        desktop_window_t *window = &windows[id];
        if (window->kind == WINDOW_FILES)
            handle_file_launch_request(id);
        if (window->exited)
            continue;
        int64_t count = os_read_task_output(
            window->pid,
            buffer,
            sizeof(buffer));
        if (count > 0)
        {
            append_output(window, buffer, (size_t)count);
            window_rect_t rect = window_rect_at(i);
            mark_dirty(rect.x, rect.y, rect.width, rect.height);
        }
        else if (count < 0)
        {
            int64_t active = os_task_active(window->pid);
            if (active == 0)
            {
                window->exited = true;
                window_rect_t rect = window_rect_at(i);
                mark_dirty(rect.x, rect.y, rect.width, rect.height);
            }
            else if (!window->message[0])
            {
                strcpy(window->message, "App output read failed");
                report_error("desktop: could not read app output\n");
                window_rect_t rect = window_rect_at(i);
                mark_dirty(rect.x, rect.y, rect.width, rect.height);
            }
        }

        int64_t active = os_task_active(window->pid);
        if (active == 0 && !window->exited)
        {
            window->exited = true;
            window_rect_t rect = window_rect_at(i);
            mark_dirty(rect.x, rect.y, rect.width, rect.height);
        }
        else if (active < 0 && !window->exited && !window->message[0])
        {
            strcpy(window->message, "Cannot check app process state");
            report_error("desktop: could not check app process state\n");
        }
    }
}

static void update_doom_frame(void)
{
    int64_t updated = os_doom_frame_read(
        doom_frame,
        VOS_DOOM_FRAME_PIXEL_COUNT);
    if (updated <= 0)
        return;
    for (uint32_t position = 0; position < window_count; position++)
    {
        int32_t id = find_window(position, NULL);
        if (id >= 0 && windows[id].kind == WINDOW_DOOM)
        {
            window_rect_t rect = window_rect_at(position);
            mark_dirty(rect.x, rect.y, rect.width, rect.height);
            return;
        }
    }
}

static void close_window(uint32_t id)
{
    if (!windows[id].used)
        return;
    int64_t active = os_task_active(windows[id].pid);
    if (active < 0)
    {
        report_error("desktop: could not check app before closing\n");
        return;
    }
    if (active > 0 && os_terminate_child(windows[id].pid) < 0)
    {
        report_error("desktop: could not stop app process tree\n");
        return;
    }
    char discarded[512];
    for (;;)
    {
        int64_t count = os_read_task_output(
            windows[id].pid,
            discarded,
            sizeof(discarded));
        if (count <= 0)
            break;
    }
    os_release_child(windows[id].pid);
    if (windows[id].kind == WINDOW_DOOM)
        doom_process = 0;
    remove_window(id);
}

static void handle_file_click(uint32_t id, window_rect_t rect, uint32_t y)
{
    desktop_window_t *window = &windows[id];
    uint32_t content_y = rect.y + 31;
    if (y < content_y || !font_height)
        return;
    uint32_t row = (y - content_y) / font_height;
    if (row >= window->visible_line_count)
        return;

    uint32_t line = window->visible_first_line + row;
    if (line < 2)
        return;
    uint32_t index = line - 2;
    char input[16] = "open ";
    char digits[10];
    size_t digit_count = 0;
    do
    {
        digits[digit_count++] = (char)('0' + index % 10);
        index /= 10;
    } while (index && digit_count < sizeof(digits));
    size_t number_length = digit_count;
    for (size_t i = 0; i < number_length; i++)
        input[5 + i] = digits[number_length - i - 1];
    size_t length = 5 + number_length;
    input[length++] = '\n';
    int64_t result = os_write_terminal_input(
        window->pid,
        input,
        length);
    if (result != (int64_t)length)
    {
        strcpy(window->message, "Could not open selected entry");
        report_error("desktop: could not send selection to Files\n");
        mark_dirty(rect.x, rect.y, rect.width, rect.height);
    }
}

static void handle_window_click(
    uint32_t id,
    window_rect_t rect,
    uint32_t x,
    uint32_t y
)
{
    /* system box (top-left) closes the window */
    if (x < rect.x + 26 && y < rect.y + 26)
    {
        close_window(id);
        return;
    }

    if (x >= rect.x + rect.width - 20 && y >= rect.y + 31)
    {
        uint32_t middle = rect.y + rect.height / 2;
        if (y < middle)
        {
            if (windows[id].scroll_lines)
                windows[id].scroll_lines--;
        }
        else
            windows[id].scroll_lines++;
        focus_window(id);
        mark_dirty(rect.x, rect.y, rect.width, rect.height);
        return;
    }

    if (windows[id].kind == WINDOW_FILES)
        handle_file_click(id, rect, y);
    focus_window(id);
}

static void handle_click(uint32_t x, uint32_t y)
{
    if (y < DESKTOP_TOPBAR_HEIGHT)
    {
        if (x < 64)
        {
            apps_menu_open = false;
            open_files();
        }
        else if (x < 144)
        {
            apps_menu_open = !apps_menu_open;
            mark_dirty(60, 0, 190, 120);
        }
        else
            apps_menu_open = false;
        return;
    }
    if (apps_menu_open)
    {
        uint32_t row_height = font_height + 8;
        uint32_t menu_height = 30 + row_height * 2;
        if (x >= 64 && x < 240 &&
            y >= DESKTOP_TOPBAR_HEIGHT + 4 &&
            y < DESKTOP_TOPBAR_HEIGHT + 4 + row_height * 2)
        {
            uint32_t row =
                (y - DESKTOP_TOPBAR_HEIGHT - 4) / row_height;
            if (row == 0)
                open_terminal();
            else if (row == 1)
                open_doom();
        }
        apps_menu_open = false;
        mark_dirty(60, 0, 190, menu_height + DESKTOP_TOPBAR_HEIGHT);
        return;
    }

    for (uint32_t position = window_count; position > 0; position--)
    {
        window_rect_t rect;
        int32_t id = find_window(position - 1, &rect);
        if (id < 0 || x < rect.x || y < rect.y ||
            x - rect.x >= rect.width || y - rect.y >= rect.height)
            continue;
        handle_window_click((uint32_t)id, rect, x, y);
        return;
    }
    focused_window = -1;
}

static void handle_keyboard(void)
{
    os_keyboard_event_t events[16];
    int64_t bytes = os_keyboard_read(events, sizeof(events));
    if (bytes == -EAGAIN)
        return;
    if (bytes < 0)
    {
        if (focused_window >= 0 && windows[focused_window].used)
        {
            strcpy(
                windows[focused_window].message,
                "Keyboard event read failed");
            mark_dirty(
                0,
                DESKTOP_TOPBAR_HEIGHT,
                screen_width,
                screen_height - DESKTOP_TOPBAR_HEIGHT);
        }
        report_error("desktop: could not read keyboard events\n");
        return;
    }
    uint64_t count = (uint64_t)bytes / sizeof(events[0]);
    for (uint64_t i = 0; i < count; i++)
    {
        os_keyboard_event_t *event = &events[i];
        bool doom_focused = focused_window >= 0 &&
            windows[focused_window].used &&
            windows[focused_window].kind == WINDOW_DOOM &&
            !windows[focused_window].exited;
        if (event->pressed && event->character == 27 &&
            (apps_menu_open || !doom_focused))
        {
            apps_menu_open = false;
            mark_dirty(60, 0, 190, 96);
            continue;
        }
        if (event->pressed && apps_menu_open &&
            (event->character == '\n' || event->character == '\r'))
        {
            apps_menu_open = false;
            open_terminal();
            continue;
        }
        if (doom_focused)
        {
            if (os_doom_key_event(event) < 0)
            {
                strcpy(
                    windows[focused_window].message,
                    "Keyboard input delivery failed");
                report_error("desktop: could not send input to Doom\n");
                mark_dirty(
                    0,
                    DESKTOP_TOPBAR_HEIGHT,
                    screen_width,
                    screen_height - DESKTOP_TOPBAR_HEIGHT);
            }
            continue;
        }
        if (!event->pressed)
            continue;
        if (focused_window < 0 ||
            !windows[focused_window].used)
            continue;

        desktop_window_t *window = &windows[focused_window];
        if (!event->character)
            continue;
        char character = (char)event->character;
        int64_t result = os_write_terminal_input(
            window->pid,
            &character,
            sizeof(character));
        if (result != 1)
        {
            strcpy(window->message, "Keyboard input delivery failed");
            report_error("desktop: could not send input to app\n");
            mark_dirty(
                0,
                DESKTOP_TOPBAR_HEIGHT,
                screen_width,
                screen_height - DESKTOP_TOPBAR_HEIGHT);
        }
    }
}

static void handle_mouse(void)
{
    os_mouse_event_t events[16];
    int64_t bytes = os_mouse_read(events, sizeof(events));
    if (bytes <= 0)
        return;
    uint64_t count = (uint64_t)bytes / sizeof(events[0]);
    for (uint64_t i = 0; i < count; i++)
    {
        uint32_t old_x = cursor_x;
        uint32_t old_y = cursor_y;
        int32_t next_x = (int32_t)cursor_x + events[i].dx;
        int32_t next_y = (int32_t)cursor_y + events[i].dy;
        if (next_x < 0)
            next_x = 0;
        if (next_y < 0)
            next_y = 0;
        if ((uint32_t)next_x >= screen_width)
            next_x = (int32_t)screen_width - 1;
        if ((uint32_t)next_y >= screen_height)
            next_y = (int32_t)screen_height - 1;
        cursor_x = (uint32_t)next_x;
        cursor_y = (uint32_t)next_y;
        if (old_x != cursor_x || old_y != cursor_y)
        {
            mark_cursor_dirty(old_x, old_y);
            mark_cursor_dirty(cursor_x, cursor_y);
        }
        if ((events[i].buttons & 1U) &&
            !(previous_mouse_buttons & 1U))
        {
            handle_click(cursor_x, cursor_y);
        }
        previous_mouse_buttons = events[i].buttons;
    }
}

static void discard_mouse_events(void)
{
    os_mouse_event_t events[16];
    for (uint32_t batch = 0; batch < 16; batch++)
    {
        int64_t bytes = os_mouse_read(events, sizeof(events));
        if (bytes <= 0)
            break;
        uint64_t count = (uint64_t)bytes / sizeof(events[0]);
        if (count)
            previous_mouse_buttons = events[count - 1].buttons;
    }
}

int desktop_main(void)
{
    load_desktop_identity();

    os_screen_info_t screen;
    if (os_screen_info(&screen) < 0 ||
        screen.width < 640 || screen.height < 480 ||
        screen.width > UINT32_MAX || screen.height > UINT32_MAX)
    {
        report_error("desktop: a supported graphics mode is unavailable\n");
        return 1;
    }

    screen_width = (uint32_t)screen.width;
    screen_height = (uint32_t)screen.height;
    if ((size_t)screen_width > SIZE_MAX / screen_height)
    {
        report_error("desktop: screen dimensions overflow the address space\n");
        return 1;
    }
    size_t pixel_count = (size_t)screen_width * screen_height;
    if (pixel_count > DESKTOP_MAX_SCREEN_BYTES / sizeof(uint32_t))
    {
        report_error("desktop: screen buffer exceeds supported size\n");
        return 1;
    }
    backbuffer = malloc(pixel_count * sizeof(uint32_t));
    if (!backbuffer)
    {
        report_error("desktop: cannot allocate screen backbuffer\n");
        return 1;
    }
    if (!load_font())
    {
        free(backbuffer);
        return 1;
    }
    if (!load_cursor())
    {
        free(font_glyphs);
        free(backbuffer);
        return 1;
    }

    cursor_x = screen_width / 2;
    cursor_y = screen_height / 2;
    cursor_visible = true;
    mark_dirty(0, 0, screen_width, screen_height);
    if (!render_dirty())
        return 1;

    bool display_visible = true;
    for (;;)
    {
        if (os_window_should_close())
            break;
        int64_t graphical = os_display_is_graphical();
        if (graphical < 0)
        {
            report_error("desktop: cannot read the active display mode\n");
            return 1;
        }
        if (!graphical)
        {
            if (doom_process)
            {
                int64_t active = os_task_active(doom_process);
                if (active > 0 &&
                    os_terminate_child(doom_process) < 0)
                    report_error("desktop: could not stop Doom for TTY switch\n");
                else
                {
                    doom_process = 0;
                }
            }
            display_visible = false;
            poll_app_output();
            yield();
            continue;
        }
        if (!display_visible)
        {
            discard_mouse_events();
            display_visible = true;
            mark_dirty(0, 0, screen_width, screen_height);
        }

        handle_mouse();
        (void)doom_is_running();
        focus_hovered_window();
        handle_keyboard();
        poll_app_output();
        update_doom_frame();
        if (!render_dirty())
            return 1;
        yield();
    }
    free(cursor_pixels);
    free(font_glyphs);
    free(backbuffer);
    return 0;
}