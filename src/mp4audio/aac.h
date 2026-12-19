#ifndef MP4TOMP3_AAC_H
#define MP4TOMP3_AAC_H

#include <stdint.h>
#include <stdio.h>

typedef struct AacOutput AacOutput;

AacOutput *aac_open(FILE *input, uint64_t config_offset, uint64_t config_size,
                     FILE *output, int verbose);
int aac_sample(AacOutput *encoder, FILE *input, uint32_t size);
int aac_finish(AacOutput *encoder);
void aac_close(AacOutput *encoder);

#endif
