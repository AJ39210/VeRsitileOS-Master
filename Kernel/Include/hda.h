#ifndef HDA_H
#define HDA_H

#include <stdbool.h>
#include <stdint.h>

bool hda_audio_probe(void);
bool hda_audio_is_ready(void);
int64_t hda_audio_write(const int16_t *samples, uint64_t frames);

#endif
