#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "hda.h"
#include "paging.h"
#include "pci.h"
#include "pmm.h"
#include "serial.h"
#include "spinlock.h"
#include "syscall.h"
#include "timer.h"

#define HDA_CLASS 0x04
#define HDA_SUBCLASS 0x03
#define HDA_REGISTER_MIN_SIZE 0x100
#define HDA_RING_FRAMES 16384U
#define HDA_RING_BYTES (HDA_RING_FRAMES * 2U * sizeof(int16_t))
#define HDA_PLAYBACK_LEAD_FRAMES 4096U
#define HDA_PAGE_SIZE 4096U
#define HDA_CODEC_TIMEOUT_POLLS 1000000U
#define HDA_MAX_PATH_DEPTH 16U

#define HDA_GCAP 0x00
#define HDA_GCTL 0x08
#define HDA_STATESTS 0x0E
#define HDA_CORBCTL 0x4C
#define HDA_RIRBCTL 0x5C
#define HDA_ICOI 0x60
#define HDA_ICII 0x64
#define HDA_ICIS 0x68
#define HDA_STREAM_BASE 0x80
#define HDA_STREAM_STRIDE 0x20

#define HDA_STREAM_CTL 0x00
#define HDA_STREAM_STS 0x03
#define HDA_STREAM_LPIB 0x04
#define HDA_STREAM_CBL 0x08
#define HDA_STREAM_LVI 0x0C
#define HDA_STREAM_FORMAT 0x12
#define HDA_STREAM_BDLPL 0x18
#define HDA_STREAM_BDLPU 0x1C

#define HDA_VERB_GET_PARAMETER 0xF00
#define HDA_VERB_GET_CONNECTION_LIST 0xF02
#define HDA_VERB_GET_CONFIG_DEFAULT 0xF1C
#define HDA_VERB_SET_CONNECTION 0x701
#define HDA_VERB_SET_PIN_CONTROL 0x707
#define HDA_VERB_SET_EAPD 0x70C
#define HDA_VERB_SET_POWER_STATE 0x705
#define HDA_VERB_SET_STREAM_CHANNEL 0x706

#define HDA_STREAM_FORMAT_48K_STEREO_16BIT 0x0011

typedef struct
{
    uint64_t address;
    uint32_t length;
    uint32_t flags;
} hda_buffer_descriptor_t;

typedef struct
{
    uint8_t node;
    uint8_t type;
    uint8_t connection_index;
} hda_path_entry_t;

static volatile uint8_t *registers;
static volatile uint8_t *stream_registers;
static hda_buffer_descriptor_t *buffer_descriptors;
static int16_t *playback_buffer;
static uint64_t bdl_physical;
static uint64_t playback_physical;
static uint64_t playback_read_frames;
static uint64_t playback_write_frames;
static uint32_t playback_read_position;
static bool playback_clock_started;
static uint8_t stream_index;
static bool ready;
static spinlock_t audio_lock;

static uint8_t read8(uint32_t offset)
{
    return *(volatile uint8_t *)(registers + offset);
}

static uint16_t read16(uint32_t offset)
{
    return *(volatile uint16_t *)(registers + offset);
}

static uint32_t read32(uint32_t offset)
{
    return *(volatile uint32_t *)(registers + offset);
}

static void write8(uint32_t offset, uint8_t value)
{
    *(volatile uint8_t *)(registers + offset) = value;
}

static void write16(uint32_t offset, uint16_t value)
{
    *(volatile uint16_t *)(registers + offset) = value;
}

static void write32(uint32_t offset, uint32_t value)
{
    *(volatile uint32_t *)(registers + offset) = value;
}

static bool wait_register_bit(uint32_t offset, uint32_t mask, bool set)
{
    for (uint32_t i = 0; i < HDA_CODEC_TIMEOUT_POLLS; i++)
    {
        bool value = (read32(offset) & mask) != 0;
        if (value == set)
            return true;
    }
    return false;
}

static uint64_t allocate_dma(uint64_t bytes, void **virtual_address)
{
    uint64_t pages = (bytes + HDA_PAGE_SIZE - 1) / HDA_PAGE_SIZE;
    uint64_t physical = pmm_alloc_contiguous_pages(pages);
    if (!physical)
        return 0;

    void *memory = paging_phys_to_virt(physical);
    if (!memory)
        return 0;
    memset(memory, 0, (size_t)(pages * HDA_PAGE_SIZE));
    *virtual_address = memory;
    return physical;
}

static bool reset_controller(void)
{
    uint32_t control = read32(HDA_GCTL);
    write32(HDA_GCTL, control & ~1U);
    if (!wait_register_bit(HDA_GCTL, 1U, false))
        return false;
    for (volatile uint32_t delay = 0; delay < 100000; delay++)
        __asm__ volatile ("pause");
    write32(HDA_GCTL, read32(HDA_GCTL) | 1U);
    return wait_register_bit(HDA_GCTL, 1U, true);
}

static bool codec_command(uint32_t command, uint32_t *response)
{
    for (uint32_t i = 0; i < HDA_CODEC_TIMEOUT_POLLS; i++)
    {
        if (!(read16(HDA_ICIS) & 1U))
            break;
        if (i + 1 == HDA_CODEC_TIMEOUT_POLLS)
            return false;
    }

    write16(HDA_ICIS, 0x02U);
    write32(HDA_ICOI, command);
    write16(HDA_ICIS, 0x01U);
    for (uint32_t i = 0; i < HDA_CODEC_TIMEOUT_POLLS; i++)
    {
        uint16_t status = read16(HDA_ICIS);
        if (!(status & 1U) && (status & 2U))
        {
            *response = read32(HDA_ICII);
            write16(HDA_ICIS, 0x02U);
            return true;
        }
    }
    serial_log_begin(SERIAL_LOG_WARN);
    serial_write("Intel HD Audio immediate command timeout: ICIS=");
    serial_write_hex(read16(HDA_ICIS));
    serial_log_end();
    return false;
}

static bool setup_immediate_commands(void)
{
    write8(HDA_CORBCTL, 0);
    write8(HDA_RIRBCTL, 0);
    write16(HDA_ICIS, 0x02U);
    return read8(HDA_CORBCTL) == 0 && read8(HDA_RIRBCTL) == 0;
}

static bool codec_verb(
    uint8_t codec,
    uint8_t node,
    uint16_t verb,
    uint8_t parameter,
    uint32_t *response)
{
    uint32_t command = ((uint32_t)codec << 28) |
        ((uint32_t)node << 20) |
        ((uint32_t)verb << 8) | parameter;
    return codec_command(command, response);
}

static bool codec_verb16(
    uint8_t codec,
    uint8_t node,
    uint8_t verb,
    uint16_t parameter)
{
    uint32_t response;
    uint32_t command = ((uint32_t)codec << 28) |
        ((uint32_t)node << 20) |
        ((uint32_t)verb << 16) | parameter;
    return codec_command(command, &response);
}

static bool codec_parameter(
    uint8_t codec,
    uint8_t node,
    uint8_t parameter,
    uint32_t *value)
{
    return codec_verb(
        codec, node, HDA_VERB_GET_PARAMETER, parameter, value);
}

static bool codec_set_verb(
    uint8_t codec,
    uint8_t node,
    uint16_t verb,
    uint8_t parameter)
{
    uint32_t response;
    uint32_t command = ((uint32_t)codec << 28) |
        ((uint32_t)node << 20) |
        ((uint32_t)verb << 8) | parameter;
    return codec_command(command, &response);
}

static bool set_amp(
    uint8_t codec,
    uint8_t node,
    uint16_t parameter)
{
    return codec_verb16(codec, node, 0x3, parameter);
}

static bool set_amp_to_unity(
    uint8_t codec,
    uint8_t node,
    uint8_t capability_parameter,
    uint16_t amp_parameter)
{
    uint32_t capabilities;
    if (!codec_parameter(
            codec, node, capability_parameter, &capabilities))
        return false;
    if (!capabilities)
        return true;
    return set_amp(
        codec,
        node,
        (uint16_t)(amp_parameter | (capabilities & 0x7FU)));
}

static bool find_dac_path(
    uint8_t codec,
    uint8_t node,
    uint8_t depth,
    bool visited[256],
    hda_path_entry_t path[HDA_MAX_PATH_DEPTH],
    uint8_t *path_length,
    uint8_t *converter)
{
    if (depth >= HDA_MAX_PATH_DEPTH || visited[node])
        return false;
    visited[node] = true;

    uint32_t widget_caps;
    if (!codec_parameter(codec, node, 0x09, &widget_caps))
    {
        visited[node] = false;
        return false;
    }

    uint8_t widget_type = (uint8_t)((widget_caps >> 20) & 0x0FU);
    if (widget_type == 0)
    {
        *converter = node;
        path[(*path_length)++] = (hda_path_entry_t) {
            .node = node,
            .type = widget_type,
            .connection_index = 0
        };
        visited[node] = false;
        return true;
    }

    uint32_t list_caps;
    if (!codec_parameter(codec, node, 0x0E, &list_caps))
    {
        visited[node] = false;
        return false;
    }
    uint32_t connection_count = list_caps & 0x7FU;
    bool long_entries = (list_caps & 0x80U) != 0;
    uint32_t entries_per_response = long_entries ? 2 : 4;

    for (uint32_t base = 0; base < connection_count;
         base += entries_per_response)
    {
        uint32_t list_response;
        if (!codec_verb(
                codec,
                node,
                HDA_VERB_GET_CONNECTION_LIST,
                (uint8_t)base,
                &list_response))
            break;

        for (uint32_t entry = 0;
             entry < entries_per_response && base + entry < connection_count;
             entry++)
        {
            uint32_t shift = entry * (long_entries ? 16 : 8);
            uint32_t raw_entry = (list_response >> shift) &
                (long_entries ? 0xFFFFU : 0xFFU);
            uint32_t range_flag = long_entries ? 0x8000U : 0x80U;
            uint8_t target = (uint8_t)(raw_entry & 0x7FU);
            if ((raw_entry & range_flag) || !target)
                continue;
            if (!find_dac_path(
                    codec,
                    target,
                    (uint8_t)(depth + 1),
                    visited,
                    path,
                    path_length,
                    converter))
                continue;

            path[(*path_length)++] = (hda_path_entry_t) {
                .node = node,
                .type = widget_type,
                .connection_index = (uint8_t)(base + entry)
            };
            visited[node] = false;
            return true;
        }
    }

    visited[node] = false;
    return false;
}

static uint8_t pin_priority(uint32_t default_configuration)
{
    switch ((default_configuration >> 20) & 0x0FU)
    {
    case 0: return 0;
    case 1: return 1;
    case 2: return 2;
    default: return 3;
    }
}

static bool setup_codec(uint8_t codec)
{
    uint32_t root_range;
    if (!codec_parameter(codec, 0, 0x04, &root_range))
    {
        serial_log(SERIAL_LOG_WARN, "Intel HD Audio codec root query failed");
        return false;
    }

    serial_log_begin(SERIAL_LOG_DEBUG);
    serial_write("Intel HD Audio codec root range: ");
    serial_write_hex(root_range);
    serial_log_end();

    uint8_t group_start = (uint8_t)(root_range & 0xFFU);
    uint8_t group_count = (uint8_t)((root_range >> 16) & 0xFFU);
    struct
    {
        uint8_t node;
        uint8_t group;
        uint8_t priority;
    } output_pins[256];
    uint16_t output_pin_count = 0;

    for (uint32_t group_offset = 0; group_offset < group_count; group_offset++)
    {
        uint8_t group = (uint8_t)(group_start + group_offset);
        uint32_t group_type;
        uint32_t widget_range;
        if (!codec_parameter(codec, group, 0x05, &group_type))
            continue;
        serial_log_begin(SERIAL_LOG_DEBUG);
        serial_write("Intel HD Audio function group type: ");
        serial_write_hex(group_type);
        serial_log_end();
        if ((group_type & 0xFFU) != 1 ||
            !codec_parameter(codec, group, 0x04, &widget_range))
            continue;

        uint8_t widget_start = (uint8_t)(widget_range & 0xFFU);
        uint8_t widget_count = (uint8_t)((widget_range >> 16) & 0xFFU);
        for (uint32_t widget_offset = 0;
             widget_offset < widget_count;
             widget_offset++)
        {
            uint8_t node = (uint8_t)(widget_start + widget_offset);
            uint32_t widget_caps;
            uint32_t pin_caps;
            uint32_t default_configuration;
            if (!codec_parameter(codec, node, 0x09, &widget_caps) ||
                ((widget_caps >> 20) & 0x0FU) != 4 ||
                !codec_parameter(codec, node, 0x0C, &pin_caps) ||
                !(pin_caps & (1U << 4)) ||
                !codec_verb(
                    codec,
                    node,
                    HDA_VERB_GET_CONFIG_DEFAULT,
                    0,
                    &default_configuration))
                continue;

            if (((default_configuration >> 30) & 3U) == 1U ||
                ((default_configuration >> 30) & 3U) == 3U ||
                output_pin_count == 256)
                continue;
            output_pins[output_pin_count++] = (typeof(output_pins[0])) {
                .node = node,
                .group = group,
                .priority = pin_priority(default_configuration)
            };
        }
    }

    if (!output_pin_count)
    {
        serial_log(SERIAL_LOG_WARN, "Intel HD Audio codec has no output pin widgets");
        return false;
    }

    for (uint8_t priority = 0; priority < 4; priority++)
    {
        for (uint16_t pin_index = 0; pin_index < output_pin_count; pin_index++)
        {
            if (output_pins[pin_index].priority != priority)
                continue;

            hda_path_entry_t path[HDA_MAX_PATH_DEPTH];
            uint8_t path_length = 0;
            uint8_t converter = 0;
            bool visited[256] = {false};
            if (!find_dac_path(
                    codec,
                    output_pins[pin_index].node,
                    0,
                    visited,
                    path,
                    &path_length,
                    &converter) ||
                !path_length)
                continue;

            uint32_t group_range;
            if (!codec_parameter(
                    codec, output_pins[pin_index].group, 0x04, &group_range))
                continue;
            uint8_t widget_start = (uint8_t)(group_range & 0xFFU);
            uint8_t widget_count = (uint8_t)((group_range >> 16) & 0xFFU);
            bool converter_in_group = converter >= widget_start &&
                (uint32_t)converter < (uint32_t)widget_start + widget_count;
            if (!converter_in_group ||
                !codec_set_verb(
                    codec,
                    output_pins[pin_index].group,
                    HDA_VERB_SET_POWER_STATE,
                    0))
                continue;

            bool path_powered = true;
            for (uint8_t path_index = 0;
                 path_index < path_length;
                 path_index++)
            {
                hda_path_entry_t *entry = &path[path_index];
                if (!codec_set_verb(
                        codec,
                        entry->node,
                        HDA_VERB_SET_POWER_STATE,
                        0))
                {
                    path_powered = false;
                    break;
                }
            }
            if (!path_powered)
                continue;

            bool path_configured = true;
            for (uint8_t path_index = 0;
                 path_index < path_length;
                 path_index++)
            {
                hda_path_entry_t *entry = &path[path_index];
                if (entry->type == 3 || entry->type == 4)
                    path_configured = codec_set_verb(
                        codec,
                        entry->node,
                        HDA_VERB_SET_CONNECTION,
                        entry->connection_index) && path_configured;

                if (entry->type == 0)
                {
                    path_configured = codec_verb16(
                            codec,
                            entry->node,
                            0x2,
                            HDA_STREAM_FORMAT_48K_STEREO_16BIT) &&
                        codec_set_verb(
                            codec,
                            entry->node,
                            HDA_VERB_SET_STREAM_CHANNEL,
                            0x10) &&
                        set_amp_to_unity(
                            codec, entry->node, 0x12, 0xB000U) &&
                        path_configured;
                }
                else if (entry->type == 2 || entry->type == 3)
                {
                    uint16_t input_amp = (uint16_t)(
                        0x7000U |
                        ((entry->connection_index & 0x0FU) << 8));
                    path_configured =
                        set_amp_to_unity(
                            codec, entry->node, 0x0D, input_amp) &&
                        path_configured;
                }
                else if (entry->type == 4)
                {
                    uint32_t pin_caps;
                    path_configured = codec_set_verb(
                        codec,
                        entry->node,
                        HDA_VERB_SET_PIN_CONTROL,
                        0x40) && path_configured;
                    if (codec_parameter(codec, entry->node, 0x0C, &pin_caps) &&
                        (pin_caps & (1U << 16)))
                        path_configured = codec_set_verb(
                            codec,
                            entry->node,
                            HDA_VERB_SET_EAPD,
                            0x02) && path_configured;
                    path_configured =
                        set_amp_to_unity(
                            codec, entry->node, 0x12, 0xB000U) &&
                        path_configured;
                }
            }
            if (path_configured)
                return true;
        }
    }
    return false;
}

static bool setup_codec_routes(uint16_t codec_mask)
{
    for (uint8_t codec = 0; codec < 15; codec++)
    {
        if (!(codec_mask & (1U << codec)))
            continue;
        if (setup_codec(codec))
            return true;
    }
    return false;
}

static bool wait_stream_control_bit(
    volatile uint32_t *control_register,
    uint32_t mask,
    bool set)
{
    for (uint32_t i = 0; i < HDA_CODEC_TIMEOUT_POLLS; i++)
    {
        bool value = (*control_register & mask) != 0;
        if (value == set)
            return true;
    }
    return false;
}

static bool setup_playback_stream(
    uint32_t gcap,
    bool supports_64_bit_dma)
{
    uint8_t input_streams = (uint8_t)((gcap >> 8) & 0x0FU);
    uint8_t output_streams = (uint8_t)((gcap >> 12) & 0x0FU);
    if (!output_streams)
        return false;

    stream_index = input_streams;
    uint32_t stream_offset =
        HDA_STREAM_BASE + (uint32_t)stream_index * HDA_STREAM_STRIDE;
    stream_registers = registers + stream_offset;

    void *bdl_memory = NULL;
    void *playback_memory = NULL;
    bdl_physical = allocate_dma(HDA_PAGE_SIZE, &bdl_memory);
    playback_physical = allocate_dma(HDA_RING_BYTES, &playback_memory);
    if (!bdl_physical || !playback_physical)
        return false;
    if (!supports_64_bit_dma &&
        (bdl_physical > UINT32_MAX || playback_physical > UINT32_MAX))
        return false;

    buffer_descriptors = bdl_memory;
    playback_buffer = playback_memory;
    buffer_descriptors[0] = (hda_buffer_descriptor_t) {
        .address = playback_physical,
        .length = HDA_RING_BYTES,
        .flags = 1
    };

    volatile uint32_t *control_register = (volatile uint32_t *)(
        stream_registers + HDA_STREAM_CTL);
    *control_register = 1U;
    if (!wait_stream_control_bit(control_register, 1U, true))
        return false;
    *control_register = 0;
    if (!wait_stream_control_bit(control_register, 1U, false))
        return false;

    *(volatile uint8_t *)(stream_registers + HDA_STREAM_STS) = 0x1CU;
    *(volatile uint32_t *)(stream_registers + HDA_STREAM_CBL) =
        HDA_RING_BYTES;
    *(volatile uint16_t *)(stream_registers + HDA_STREAM_LVI) = 0;
    *(volatile uint16_t *)(stream_registers + HDA_STREAM_FORMAT) =
        HDA_STREAM_FORMAT_48K_STEREO_16BIT;
    *(volatile uint32_t *)(stream_registers + HDA_STREAM_BDLPL) =
        (uint32_t)bdl_physical;
    *(volatile uint32_t *)(stream_registers + HDA_STREAM_BDLPU) =
        (uint32_t)(bdl_physical >> 32);

    playback_read_frames = 0;
    playback_write_frames = 0;
    playback_read_position = 0;
    playback_clock_started = false;
    *control_register = (1U << 20) | (1U << 1);
    return true;
}

static void clear_playback_frames(uint64_t start_frame, uint64_t frame_count)
{
    uint64_t frame = start_frame % HDA_RING_FRAMES;
    while (frame_count)
    {
        uint64_t contiguous = HDA_RING_FRAMES - frame;
        if (contiguous > frame_count)
            contiguous = frame_count;
        memset(
            playback_buffer + frame * 2,
            0,
            (size_t)(contiguous * 2 * sizeof(int16_t)));
        frame_count -= contiguous;
        frame = 0;
    }
}

static bool initialize_controller(const pci_device_t *device)
{
    pci_bar_info_t bar = {0};
    bool found_bar = false;
    for (uint8_t index = 0; index < device->bar_count; index++)
    {
        if (pci_get_bar_info(device, index, &bar) &&
            !bar.is_io && bar.size >= HDA_REGISTER_MIN_SIZE)
        {
            found_bar = true;
            break;
        }
    }
    if (!found_bar)
    {
        serial_log(SERIAL_LOG_WARN, "Intel HD Audio has no usable MMIO BAR");
        return false;
    }
    if (!pci_enable_device(device, true, true))
    {
        serial_log(SERIAL_LOG_WARN, "Intel HD Audio PCI bus mastering failed");
        return false;
    }

    registers = ioremap(bar.base, bar.size);
    if (!registers)
    {
        serial_log(SERIAL_LOG_WARN, "Intel HD Audio MMIO mapping failed");
        return false;
    }
    if (!reset_controller())
    {
        serial_log(SERIAL_LOG_WARN, "Intel HD Audio controller reset failed");
        return false;
    }

    uint32_t gcap = read32(HDA_GCAP);
    bool supports_64_bit_dma = (gcap & 1U) != 0;
    uint16_t codecs = read16(HDA_STATESTS);
    if (!codecs)
    {
        serial_log(SERIAL_LOG_WARN, "Intel HD Audio has no responding codec");
        return false;
    }
    write16(HDA_STATESTS, codecs);

    if (!setup_immediate_commands())
        return false;
    if (!setup_codec_routes(codecs))
    {
        serial_log(SERIAL_LOG_WARN, "Intel HD Audio codec has no usable output path");
        return false;
    }
    if (!setup_playback_stream(gcap, supports_64_bit_dma))
    {
        serial_log(SERIAL_LOG_WARN, "Intel HD Audio playback stream setup failed");
        return false;
    }

    ready = true;
    return true;
}

bool hda_audio_probe(void)
{
    if (!pci_is_initialized())
        return false;

    spinlock_init(&audio_lock);
    ready = false;
    for (uint32_t index = 0; index < pci_device_count(); index++)
    {
        const pci_device_t *device = pci_device_get(index);
        if (!device || device->class_code != HDA_CLASS ||
            device->subclass != HDA_SUBCLASS)
            continue;
        if (initialize_controller(device))
        {
            serial_log(
                SERIAL_LOG_INFO,
                "Intel HD Audio playback initialized (48 kHz stereo)");
            return true;
        }
        serial_log(
            SERIAL_LOG_WARN,
            "Intel HD Audio controller was found but could not be initialized");
    }
    if (!ready)
        serial_log(SERIAL_LOG_INFO, "No usable Intel HD Audio controller found");
    return true;
}

bool hda_audio_is_ready(void)
{
    return ready;
}

int64_t hda_audio_write(const int16_t *samples, uint64_t frames)
{
    if (!ready)
        return -SYSCALL_ENODEV;
    if (!samples || !frames || frames > 1024)
        return -SYSCALL_EINVAL;

    uint64_t flags = spinlock_lock_irqsave(&audio_lock);
    uint32_t position = *(volatile uint32_t *)(
        stream_registers + HDA_STREAM_LPIB) % HDA_RING_BYTES;
    if (!playback_clock_started)
    {
        playback_read_position = position;
        playback_read_frames = position / (2U * sizeof(int16_t));
        playback_write_frames =
            playback_read_frames + HDA_PLAYBACK_LEAD_FRAMES;
        playback_clock_started = true;
    }
    else
    {
        uint32_t delta_bytes =
            (position + HDA_RING_BYTES - playback_read_position) %
                HDA_RING_BYTES;
        playback_read_frames +=
            delta_bytes / (2U * sizeof(int16_t));
        playback_read_position = position;
    }

    if (playback_read_frames >= playback_write_frames)
    {
        uint64_t next_write_frame =
            playback_read_frames + HDA_PLAYBACK_LEAD_FRAMES;
        clear_playback_frames(
            playback_write_frames,
            next_write_frame - playback_write_frames);
        playback_write_frames = next_write_frame;
    }

    uint64_t queued = playback_write_frames - playback_read_frames;
    if (queued >= HDA_RING_FRAMES)
    {
        spinlock_unlock_irqrestore(&audio_lock, flags);
        return -SYSCALL_EAGAIN;
    }

    uint64_t available = HDA_RING_FRAMES - queued;
    if (frames > available)
        frames = available;
    uint64_t write_frame = playback_write_frames % HDA_RING_FRAMES;
    uint64_t first_frames = HDA_RING_FRAMES - write_frame;
    if (first_frames > frames)
        first_frames = frames;
    memcpy(
        playback_buffer + write_frame * 2,
        samples,
        (size_t)(first_frames * 2 * sizeof(int16_t)));
    if (frames > first_frames)
        memcpy(
            playback_buffer,
            samples + first_frames * 2,
            (size_t)((frames - first_frames) * 2 * sizeof(int16_t)));
    playback_write_frames += frames;
    spinlock_unlock_irqrestore(&audio_lock, flags);
    return (int64_t)frames;
}
