#ifndef VOS_WINDOWS_DESKTOP_DOOM_FRAME_H
#define VOS_WINDOWS_DESKTOP_DOOM_FRAME_H

#include <stdint.h>

#define VOS_DOOM_FRAME_WIDTH 640U
#define VOS_DOOM_FRAME_HEIGHT 400U
#define VOS_DOOM_FRAME_PIXEL_COUNT \
    (VOS_DOOM_FRAME_WIDTH * VOS_DOOM_FRAME_HEIGHT)

typedef struct
{
    volatile uint32_t sequence;
    uint32_t pixels[VOS_DOOM_FRAME_PIXEL_COUNT];
} vos_doom_shared_frame_t;

typedef struct
{
    uint32_t keycode;
    uint8_t pressed;
    uint8_t reserved[3];
} vos_doom_key_event_t;

#endif
