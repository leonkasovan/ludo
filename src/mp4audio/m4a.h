#ifndef MP4AUDIO_M4A_H
#define MP4AUDIO_M4A_H

#include "mp4_boxes.h"

int m4a_start(FILE *output);
int m4a_finish(FILE *input, FILE *output, Box moov, Box trak,
               const uint64_t *offsets, uint32_t count);

#endif
