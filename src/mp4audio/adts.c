/* Wrap each original MP4 AAC access unit in a seven-byte ADTS header. */
#include "aac.h"

#include <stdlib.h>

struct AacOutput {
    FILE *file;
    unsigned profile, frequency, channels;
};

typedef struct {
    unsigned char data[12];
    unsigned length, position;
} ConfigBits;

static int read_bits(ConfigBits *bits, unsigned count)
{
    if (count > bits->length - bits->position)
        return -1;
    unsigned value = 0;
    while (count--) {
        unsigned pos = bits->position++;
        value = (value << 1) | ((bits->data[pos / 8] >> (7 - pos % 8)) & 1);
    }
    return (int)value;
}

AacOutput *aac_open(FILE *input, uint64_t config_offset, uint64_t config_size,
                    FILE *output, int verbose)
{
    ConfigBits bits = {0};
    size_t size = config_size < sizeof(bits.data) ? (size_t)config_size : sizeof(bits.data);
    if (_fseeki64(input, (int64_t)config_offset, SEEK_SET) ||
        fread(bits.data, 1, size, input) != size)
        return NULL;
    bits.length = (unsigned)size * 8;

    int object = read_bits(&bits, 5);
    int frequency = read_bits(&bits, 4);
    int channels = read_bits(&bits, 4);
    if (frequency < 0 || frequency > 12 || channels < 1 || channels > 7)
        return NULL;

    /* Like FFmpeg's ADTS muxer, use the core configuration for SBR/PS. */
    if (object == 5 || object == 29) {
        int extension_frequency = read_bits(&bits, 4);
        if (extension_frequency < 0 || (extension_frequency > 12 && extension_frequency != 15) ||
            (extension_frequency == 15 && read_bits(&bits, 24) < 0))
            return NULL;
        object = read_bits(&bits, 5);
    }
    /* ADTS supports the four core profiles and the normal GASpecificConfig. */
    if (object < 1 || object > 4 || read_bits(&bits, 3) != 0)
        return NULL;

    AacOutput *aac = malloc(sizeof(*aac));
    if (aac) {
        *aac = (AacOutput){output, (unsigned)object - 1, (unsigned)frequency, (unsigned)channels};
        if (verbose)
            fprintf(stderr, "[debug] ADTS: audio object type %d, frequency index %d, channel config %d\n",
                    object, frequency, channels);
    }
    return aac;
}

int aac_sample(AacOutput *aac, FILE *input, uint32_t size)
{
    unsigned char frame[8191];
    const unsigned header_size = 7;
    if (!size || size > sizeof(frame) - header_size)
        return 0;
    unsigned length = size + header_size;
    frame[0] = 0xff;
    frame[1] = 0xf1;
    frame[2] = (aac->profile << 6) | (aac->frequency << 2) | (aac->channels >> 2);
    frame[3] = ((aac->channels & 3) << 6) | (length >> 11);
    frame[4] = (unsigned char)(length >> 3);
    frame[5] = ((length & 7) << 5) | 0x1f;
    frame[6] = 0xfc;
    return fread(frame + header_size, 1, size, input) == size &&
           fwrite(frame, 1, length, aac->file) == length;
}

int aac_finish(AacOutput *aac)
{
    (void)aac;
    return 1;
}

void aac_close(AacOutput *aac)
{
    free(aac);
}
