/* Shared MP4 parser and CLI for the MP3 and AAC output tools. */
#include "aac.h"
#include "mp4_boxes.h"
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <io.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <wchar.h>
#include <windows.h>

#ifdef MP4AUDIO
#include "m4a.h"
#define PROGRAM L"mp4audio.exe"
#define FORMAT_OPTION L" [--aac|--m4a]"
#define OUTPUT_EXT L".aac"
#define NO_TRACK L"no supported AAC audio track"
#define AAC_OPEN_ERROR L"AAC configuration cannot be written as ADTS"
#define AAC_FINISH_ERROR L"cannot finish AAC extraction"
static const int extract_aac = 1;
#else
#define PROGRAM L"mp4tomp3.exe"
#define FORMAT_OPTION L""
#define OUTPUT_EXT L".mp3"
#define NO_TRACK L"no supported MP3 or AAC audio track"
#define AAC_OPEN_ERROR L"cannot initialize AAC to MP3 conversion"
#define AAC_FINISH_ERROR L"cannot finish AAC to MP3 conversion"
static const int extract_aac = 0;
#endif

typedef struct {
    FILE *file;
    Box moov;
    Box *mdat;
    size_t mdat_count;
} Mp4;

typedef struct {
    unsigned char *data;
    size_t size;
} Table;

typedef enum { AUDIO_NONE, AUDIO_MP3, AUDIO_AAC } AudioCodec;

typedef struct {
    AudioCodec codec;
    Box config;  /* AAC AudioSpecificConfig, stored in the MP4 esds box. */
} AudioDesc;

typedef struct {
    Table chunks, runs, sizes;
    uint32_t chunk_count, run_count, sample_count, fixed_size;
    unsigned offset_width, size_bits;
    AudioDesc *descs;
    uint32_t desc_count;
    AudioCodec codec;
    Box config;
    Box trak;
} Track;

#ifdef DEBUG
static int verbose = 1;
#else
static int verbose = 0;
#endif

static void trace(const char *format, ...)
{
    if (!verbose)
        return;
    va_list args;
    va_start(args, format);
    fputs("[debug] ", stderr);
    vfprintf(stderr, format, args);
    fputc('\n', stderr);
    va_end(args);
}

static void tag_name(uint32_t type, char name[5])
{
    for (unsigned i = 0; i < 4; ++i) {
        unsigned c = (type >> (24 - i * 8)) & 255;
        name[i] = c >= 32 && c < 127 ? (char)c : '.';
    }
    name[4] = '\0';
}

static uint32_t be16(const unsigned char *p)
{
    return (uint32_t)p[0] << 8 | p[1];
}

static uint32_t be32(const unsigned char *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
           (uint32_t)p[2] << 8 | p[3];
}

static uint64_t be64(const unsigned char *p)
{
    return (uint64_t)be32(p) << 32 | be32(p + 4);
}

static int read_at(FILE *file, uint64_t pos, void *data, size_t size)
{
    return _fseeki64(file, (int64_t)pos, SEEK_SET) == 0 &&
           fread(data, 1, size, file) == size;
}

int read_box_data(FILE *file, Box box, uint64_t offset,
                         void *data, size_t size)
{
    return offset <= box.end - box.start &&
           size <= box.end - box.start - offset &&
           read_at(file, box.start + offset, data, size);
}

int next_box(FILE *file, uint64_t *pos, uint64_t end, Box *box)
{
    unsigned char h[16];
    uint64_t size, header = 8;

    if (end - *pos < 8 || !read_at(file, *pos, h, 8))
        return 0;
    size = be32(h);
    if (size == 1) {
        if (end - *pos < 16 || !read_at(file, *pos + 8, h + 8, 8))
            return 0;
        size = be64(h + 8);
        header = 16;
    } else if (size == 0) {
        size = end - *pos;
    }
    if (size < header || size > end - *pos)
        return 0;
    *box = (Box){ *pos + header, *pos + size, be32(h + 4) };
    *pos += size;
    return 1;
}

Box find_box(FILE *file, Box parent, uint32_t type)
{
    uint64_t pos = parent.start;
    Box box;

    while (pos < parent.end && next_box(file, &pos, parent.end, &box)) {
        if (box.type == type)
            return box;
    }
    return (Box){0};
}

static const wchar_t *scan_file(Mp4 *mp4)
{
    FILE *file = mp4->file;
    int64_t length;
    uint64_t pos = 0;
    Box box;

    if (_fseeki64(file, 0, SEEK_END) || (length = _ftelli64(file)) < 0)
        return L"cannot determine input size";
    trace("Input size: %" PRId64 " bytes", length);
    while (pos < (uint64_t)length) {
        uint64_t start = pos;
        if (!next_box(file, &pos, (uint64_t)length, &box))
            return L"invalid MP4 box";
        char type[5];
        tag_name(box.type, type);
        trace("Box '%s': offset=%" PRIu64 ", size=%" PRIu64, type, start, pos - start);
        if (box.type == TAG('m', 'o', 'o', 'f'))
            return L"fragmented MP4 is unsupported";
        if (box.type == TAG('m', 'o', 'o', 'v')) {
            if (mp4->moov.end)
                return L"multiple moov boxes";
            mp4->moov = box;
        }
        if (box.type == TAG('m', 'd', 'a', 't')) {
            size_t count = mp4->mdat_count + 1;
            if (count > SIZE_MAX / sizeof(Box))
                return L"too many media boxes";
            Box *mdat = realloc(mp4->mdat, count * sizeof(*mdat));
            if (!mdat)
                return L"out of memory";
            mp4->mdat = mdat;
            mp4->mdat[mp4->mdat_count++] = box;
        }
    }
    if (!mp4->moov.end || !mp4->mdat_count)
        return L"missing moov or mdat box";
    if (find_box(file, mp4->moov, TAG('m', 'v', 'e', 'x')).end)
        return L"fragmented MP4 is unsupported";
    return NULL;
}

static int in_mdat(const Mp4 *mp4, uint64_t pos, uint64_t size)
{
    for (size_t i = 0; i < mp4->mdat_count; ++i) {
        Box box = mp4->mdat[i];
        if (pos >= box.start && pos <= box.end && size <= box.end - pos)
            return 1;
    }
    return 0;
}

/* MPEG-4 descriptors use a tag and a length encoded in up to four bytes. */
static int next_descriptor(FILE *file, uint64_t *pos, uint64_t end, Box *desc)
{
    unsigned char byte;
    uint32_t size = 0;

    if (*pos >= end || !read_at(file, (*pos)++, &byte, 1))
        return 0;
    desc->type = byte;
    for (int i = 0; i < 4; ++i) {
        if (*pos >= end || !read_at(file, (*pos)++, &byte, 1))
            return 0;
        size = (size << 7) | (byte & 127);
        if (!(byte & 128)) {
            if (size > end - *pos)
                return 0;
            desc->start = *pos;
            desc->end = *pos += size;
            return 1;
        }
    }
    return 0;
}

static int is_aac_config(FILE *file, Box config)
{
    unsigned char data[2];
    if (!read_box_data(file, config, 0, data, sizeof(data)))
        return 0;
    unsigned object = data[0] >> 3;
    if (object == 31)
        object = 32 + ((data[0] & 7) << 3) + (data[1] >> 5);
    return (object >= 1 && object <= 6) || object == 17 ||
           object == 19 || object == 20 || object == 22 || object == 23 ||
           object == 29 || object == 39 || object == 42;
}

static AudioCodec mpeg_audio_esds(FILE *file, Box esds, Box *config)
{
    Box desc;
    unsigned char data[3];
    uint64_t pos = esds.start + 4;

    if (pos >= esds.end || !next_descriptor(file, &pos, esds.end, &desc))
        return 0;
    if (desc.type == 3) {  /* ES_Descriptor */
        if (!read_box_data(file, desc, 0, data, 3))
            return 0;
        pos = desc.start + 3;
        uint64_t end = desc.end;
        unsigned flags = data[2];
        if (flags & 0x80)
            pos += 2;
        if (flags & 0x40) {
            if (pos >= end || !read_at(file, pos, data, 1))
                return 0;
            pos += 1 + data[0];
        }
        if (flags & 0x20)
            pos += 2;
        if (pos >= end || !next_descriptor(file, &pos, end, &desc))
            return 0;
    }
    /* DecoderConfigDescriptor identifies the compressed audio format. */
    if (desc.type != 4 || desc.end - desc.start < 13 ||
        !read_box_data(file, desc, 0, data, 2))
        return 0;
    unsigned object_type = data[0];
    trace("ESDS object type: 0x%02x (stream type %u)", object_type, data[1] >> 2);
    if ((data[1] >> 2) != 5)
        return AUDIO_NONE;
    if (object_type == 0x69 || object_type == 0x6b) {
        if (extract_aac)
            return AUDIO_NONE;
        trace("MPEG audio; checking for Layer III frames");
        return AUDIO_MP3;
    }
    if (object_type == 0x40 || (object_type >= 0x66 && object_type <= 0x68)) {
        pos = desc.start + 13;
        uint64_t end = desc.end;
        while (pos < end && next_descriptor(file, &pos, end, &desc)) {
            if (desc.type == 5 && desc.end > desc.start) {
                if (extract_aac && !is_aac_config(file, desc))
                    return AUDIO_NONE;
                *config = desc;
                trace("AAC candidate: AudioSpecificConfig found");
                return AUDIO_AAC;
            }
        }
    }
    return AUDIO_NONE;
}

static AudioCodec audio_entry(FILE *file, Box entry, uint32_t *reference, Box *config)
{
    unsigned char h[28];

    if (!read_box_data(file, entry, 0, h, sizeof(h)))
        return 0;
    *reference = be16(h + 6);
    if (entry.type == TAG('.', 'm', 'p', '3') ||
        entry.type == TAG('m', 'p', '3', ' ') ||
        entry.type == TAG(0x55, 0, 's', 'm'))
        return extract_aac ? AUDIO_NONE : AUDIO_MP3;
    if (entry.type != TAG('m', 'p', '4', 'a'))
        return 0;
    uint64_t skip = sizeof(h);
    unsigned version = be16(h + 8);
    if (version == 1)
        skip += 16;
    else if (version == 2)
        skip += 36;
    else if (version != 0)
        return 0;
    if (skip > entry.end - entry.start)
        return 0;
    entry.start += skip;
    return mpeg_audio_esds(file, find_box(file, entry, TAG('e', 's', 'd', 's')), config);
}

static int local_reference(FILE *file, Box dref, uint32_t index)
{
    unsigned char h[8];
    Box entry;

    if (!index || !read_box_data(file, dref, 0, h, sizeof(h)) ||
        index > be32(h + 4))
        return 0;
    uint64_t pos = dref.start + 8;
    for (uint32_t i = 0; i < index; ++i) {
        if (pos >= dref.end || !next_box(file, &pos, dref.end, &entry))
            return 0;
    }
    return entry.type == TAG('u', 'r', 'l', ' ') &&
           read_box_data(file, entry, 0, h, 4) && (be32(h) & 1);
}

/* Returns 1 for a supported audio candidate, 0 for another codec, -1 for an error. */
static int read_descriptions(FILE *file, Box stsd, Box dref, Track *track)
{
    unsigned char h[8];
    Box entry;
    int found = 0;

    if (!read_box_data(file, stsd, 0, h, sizeof(h)))
        return -1;
    track->desc_count = be32(h + 4);
    trace("Audio sample descriptions: %" PRIu32, track->desc_count);
    if (!track->desc_count || track->desc_count > (stsd.end - stsd.start - 8) / 8)
        return -1;
    track->descs = calloc(track->desc_count, sizeof(*track->descs));
    if (!track->descs)
        return -1;
    uint64_t pos = stsd.start + 8;
    for (uint32_t i = 0; i < track->desc_count; ++i) {
        uint32_t reference;
        if (pos >= stsd.end || !next_box(file, &pos, stsd.end, &entry))
            return -1;
        char type[5];
        tag_name(entry.type, type);
        trace("Audio sample entry %" PRIu32 ": '%s'", i + 1, type);
        AudioDesc *desc = &track->descs[i];
        AudioCodec codec = audio_entry(file, entry, &reference, &desc->config);
        if (codec && local_reference(file, dref, reference)) {
            desc->codec = codec;
            found = 1;
        }
    }
    return found;
}

static int load_table(FILE *file, Box box, Table *table, size_t header)
{
    uint64_t size = box.end - box.start;

    if (size < header || size > SIZE_MAX)
        return 0;
    table->size = (size_t)size;
    table->data = malloc(table->size);
    return table->data && read_at(file, box.start, table->data, table->size);
}

static void free_track(Track *track)
{
    free(track->chunks.data);
    free(track->runs.data);
    free(track->sizes.data);
    free(track->descs);
}

static int read_track(FILE *file, Box trak, Track *track)
{
    unsigned char h[12];
    Box mdia = find_box(file, trak, TAG('m', 'd', 'i', 'a'));
    Box hdlr = find_box(file, mdia, TAG('h', 'd', 'l', 'r'));
    if (!read_box_data(file, hdlr, 0, h, sizeof(h)))
        return -1;
    char handler[5];
    tag_name(be32(h + 8), handler);
    trace("Track handler: '%s'", handler);
    if (be32(h + 8) != TAG('s', 'o', 'u', 'n'))
        return 0;

    Box minf = find_box(file, mdia, TAG('m', 'i', 'n', 'f'));
    Box stbl = find_box(file, minf, TAG('s', 't', 'b', 'l'));
    Box dinf = find_box(file, minf, TAG('d', 'i', 'n', 'f'));
    Box dref = find_box(file, dinf, TAG('d', 'r', 'e', 'f'));
    Box stsd = find_box(file, stbl, TAG('s', 't', 's', 'd'));
    int result = read_descriptions(file, stsd, dref, track);
    if (result != 1)
        return result;

    Box offsets = find_box(file, stbl, TAG('s', 't', 'c', 'o'));
    if (!offsets.end)
        offsets = find_box(file, stbl, TAG('c', 'o', '6', '4'));
    Box runs = find_box(file, stbl, TAG('s', 't', 's', 'c'));
    Box sizes = find_box(file, stbl, TAG('s', 't', 's', 'z'));
    if (!sizes.end)
        sizes = find_box(file, stbl, TAG('s', 't', 'z', '2'));
    if (!load_table(file, offsets, &track->chunks, 8) ||
        !load_table(file, runs, &track->runs, 8) ||
        !load_table(file, sizes, &track->sizes, 12))
        return -1;

    track->offset_width = offsets.type == TAG('c', 'o', '6', '4') ? 8 : 4;
    track->chunk_count = be32(track->chunks.data + 4);
    track->run_count = be32(track->runs.data + 4);
    track->sample_count = be32(track->sizes.data + 8);
    trace("Sample tables: %" PRIu32 " chunks, %" PRIu32 " chunk runs, %" PRIu32
          " samples, %u-bit offsets", track->chunk_count, track->run_count,
          track->sample_count, track->offset_width * 8);
    if (!track->chunk_count || !track->run_count || !track->sample_count ||
        track->chunk_count > (track->chunks.size - 8) / track->offset_width ||
        track->run_count > (track->runs.size - 8) / 12)
        return -1;

    if (sizes.type == TAG('s', 't', 's', 'z')) {
        track->fixed_size = be32(track->sizes.data + 4);
        track->size_bits = 32;
    } else {
        track->size_bits = track->sizes.data[7];
        if (track->size_bits != 4 && track->size_bits != 8 && track->size_bits != 16)
            return -1;
    }
    if (!track->fixed_size && ((uint64_t)track->sample_count * track->size_bits + 7) / 8 >
                              track->sizes.size - 12)
        return -1;
    trace("Sample sizes: %u-bit entries, fixed size=%" PRIu32,
          track->size_bits, track->fixed_size);

    /* Each stsc entry defines a run of chunks sharing a sample description. */
    uint32_t previous = 0;
    for (uint32_t i = 0; i < track->run_count; ++i) {
        const unsigned char *run = track->runs.data + 8 + (size_t)i * 12;
        uint32_t first = be32(run), count = be32(run + 4), desc = be32(run + 8);
        if ((!i && first != 1) || first <= previous || first > track->chunk_count ||
            !count || !desc || desc > track->desc_count)
            return -1;
        AudioDesc audio = track->descs[desc - 1];
        if (!audio.codec)
            return 0;
        if (!i) {
            track->codec = audio.codec;
            track->config = audio.config;
        } else if (track->codec != audio.codec ||
                   (audio.codec == AUDIO_AAC && track->config.start != audio.config.start)) {
            trace("Audio sample description changes are unsupported");
            return 0;
        }
        previous = first;
    }
    track->trak = trak;
    return 1;
}

static uint32_t sample_size(const Track *track, uint32_t i)
{
    const unsigned char *p = track->sizes.data + 12;
    if (track->fixed_size)
        return track->fixed_size;
    switch (track->size_bits) {
    case 4:  return (p[i / 2] >> ((i & 1) ? 0 : 4)) & 15;
    case 8:  return p[i];
    case 16: return be16(p + (size_t)i * 2);
    default: return be32(p + (size_t)i * 4);
    }
}

static uint64_t chunk_offset(const Track *track, uint32_t i)
{
    const unsigned char *p = track->chunks.data + 8 + (size_t)i * track->offset_width;
    return track->offset_width == 8 ? be64(p) : be32(p);
}

/* Returns the frame length, 0 for free format, or -1 for a non-MP3 header. */
static int mp3_frame_size(const unsigned char h[4])
{
    static const int rates[] = {44100, 48000, 32000};
    static const int mpeg1[] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320};
    static const int mpeg2[] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160};
    uint32_t header = be32(h);
    unsigned version = (header >> 19) & 3, layer = (header >> 17) & 3;
    unsigned rate = (header >> 10) & 3, bitrate = (header >> 12) & 15;

    if ((header >> 21) != 0x7ff || version == 1 || layer != 1 || rate == 3 || bitrate == 15)
        return -1;
    if (!bitrate)
        return 0;
    int hz = rates[rate] >> (version == 3 ? 0 : version == 2 ? 1 : 2);
    int length = version == 3 ? 144000 * mpeg1[bitrate] / hz : 72000 * mpeg2[bitrate] / hz;
    return length + ((header >> 9) & 1);
}

int copy_bytes(FILE *input, FILE *output, uint64_t size)
{
    unsigned char buffer[4096];
    while (size) {
        size_t n = size < sizeof(buffer) ? (size_t)size : sizeof(buffer);
        if (fread(buffer, 1, n, input) != n || fwrite(buffer, 1, n, output) != n)
            return 0;
        size -= n;
    }
    return 1;
}

static int copy_sample(FILE *input, FILE *output, uint32_t size)
{
    unsigned char buffer[4];
    while (size) {
        if (size < 4 || fread(buffer, 1, 4, input) != 4)
            return 0;
        int length = mp3_frame_size(buffer);
        if (length < 0 || (length && (length < 4 || (uint32_t)length > size)))
            return 0;
        uint32_t frame = length ? (uint32_t)length : size;
        if (fwrite(buffer, 1, 4, output) != 4)
            return 0;
        size -= frame;
        if (!copy_bytes(input, output, frame - 4))
            return 0;
    }
    return 1;
}

static int copy_track(const Mp4 *mp4, const Track *track, FILE *output, AacOutput *aac,
                      uint64_t *output_offsets)
{
    uint32_t sample = 0, run = 0;
    uint64_t total = 0;
    const unsigned char *runs = track->runs.data + 8;

    for (uint32_t chunk = 0; chunk < track->chunk_count; ++chunk) {
        if (run + 1 < track->run_count && be32(runs + (size_t)(run + 1) * 12) == chunk + 1)
            ++run;
        uint32_t count = be32(runs + (size_t)run * 12 + 4);
        uint64_t pos = chunk_offset(track, chunk), size = 0;
        if (count > track->sample_count - sample)
            return 0;
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t n = sample_size(track, sample + i);
            if (n < (aac || output_offsets ? 1u : 4u))
                return 0;
            size += n;
        }
        if (!in_mdat(mp4, pos, size) || _fseeki64(mp4->file, (int64_t)pos, SEEK_SET))
            return 0;
        if (output_offsets) {
            int64_t offset = _ftelli64(output);
            if (offset < 0 || !copy_bytes(mp4->file, output, size))
                return 0;
            output_offsets[chunk] = (uint64_t)offset;
            sample += count;
        } else {
            for (uint32_t i = 0; i < count; ++i) {
                uint32_t n = sample_size(track, sample);
                int ok = aac ? aac_sample(aac, mp4->file, n) : copy_sample(mp4->file, output, n);
                if (!ok) {
                    trace("Failed to process sample %" PRIu32 " in chunk %" PRIu32,
                          sample + 1, chunk + 1);
                    return 0;
                }
                ++sample;
            }
        }
        total += size;
        if (chunk == 0 || (chunk + 1) % 1024 == 0 || chunk + 1 == track->chunk_count)
            trace("Processed chunk %" PRIu32 "/%" PRIu32 ": %" PRIu32 "/%" PRIu32
                  " samples, %" PRIu64 " input bytes", chunk + 1, track->chunk_count,
                  sample, track->sample_count, total);
    }
    return sample == track->sample_count;
}

static int select_track(const Mp4 *mp4, Track *track)
{
    uint64_t pos = mp4->moov.start;
    Box box;
    int invalid = 0;
    unsigned number = 0;
    Track fallback = {0};
    unsigned fallback_number = 0;

    while (pos < mp4->moov.end) {
        if (!next_box(mp4->file, &pos, mp4->moov.end, &box)) {
            free_track(&fallback);
            return -1;
        }
        if (box.type != TAG('t', 'r', 'a', 'k'))
            continue;
        trace("Inspecting track %u", ++number);
        int result = read_track(mp4->file, box, track);
        if (result == 1 && track->codec == AUDIO_MP3) {
            unsigned char h[4];
            uint64_t offset = chunk_offset(track, 0);
            if (sample_size(track, 0) >= 4 && in_mdat(mp4, offset, 4) &&
                read_at(mp4->file, offset, h, sizeof(h)) && mp3_frame_size(h) >= 0) {
                trace("Selected track %u: first MP3 sample at offset %" PRIu64, number, offset);
                free_track(&fallback);
                return 1;
            }
            trace("Track %u: first sample is not a valid Layer III frame", number);
        } else if (result == 1 && track->codec == AUDIO_AAC) {
            if (extract_aac) {
                trace("Selected track %u: AAC stream copy", number);
                return 1;
            }
            if (!fallback.codec) {
                fallback = *track;
                *track = (Track){0};
                fallback_number = number;
            }
            trace("Track %u: AAC available for transcoding", number);
        } else {
            trace("Track %u: %s", number, result < 0 ? "invalid sample tables" : "skipped (unsupported codec)");
        }
        if (result < 0)
            invalid = 1;
        free_track(track);
        *track = (Track){0};
    }
    if (fallback.codec) {
        *track = fallback;
        trace("Selected track %u: AAC to MP3", fallback_number);
        return 1;
    }
    return invalid ? -1 : 0;
}

/* Keep Windows paths readable both in the console and when output is redirected. */
static void print_text(FILE *stream, const wchar_t *text)
{
    HANDLE handle = (HANDLE)_get_osfhandle(_fileno(stream));
    DWORD written;
    if (WriteConsoleW(handle, text, (DWORD)wcslen(text), &written, NULL))
        return;

    int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL);
    if (!size)
        return;
    char *utf8 = malloc((size_t)size);
    if (utf8) {
        if (WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, size, NULL, NULL))
            fputs(utf8, stream);
        free(utf8);
    }
}

static void report(FILE *stream, const wchar_t *path, const wchar_t *separator,
                   const wchar_t *message)
{
    print_text(stream, path);
    print_text(stream, separator);
    print_text(stream, message);
    print_text(stream, L"\n");
}

static const wchar_t *write_elementary(const Mp4 *mp4, const Track *track, FILE *out)
{
    AacOutput *aac = NULL;
    if (track->codec == AUDIO_AAC) {
        aac = aac_open(mp4->file, track->config.start, track->config.end - track->config.start, out, verbose);
        if (!aac)
            return AAC_OPEN_ERROR;
    }
    const wchar_t *error = NULL;
    if (!copy_track(mp4, track, out, aac, NULL))
        error = L"invalid audio samples or read/write error";
    else if (aac && !aac_finish(aac))
        error = AAC_FINISH_ERROR;
    aac_close(aac);
    return error;
}

#ifdef MP4AUDIO
static int write_m4a(const Mp4 *mp4, const Track *track, FILE *output)
{
    uint64_t *offsets = calloc(track->chunk_count, sizeof(*offsets));
    int ok = offsets && m4a_start(output) && copy_track(mp4, track, output, NULL, offsets) &&
             m4a_finish(mp4->file, output, mp4->moov, track->trak, offsets, track->chunk_count);
    free(offsets);
    return ok;
}
#endif

static const wchar_t *extract(const wchar_t *input, const wchar_t *output, int m4a)
{
    Mp4 mp4 = {0};
    Track track = {0};
    const wchar_t *error;
#ifndef MP4AUDIO
    (void)m4a;
#endif

    if (verbose)
        report(stderr, L"[debug] Input", L": ", input);
    mp4.file = _wfopen(input, L"rb");
    if (!mp4.file)
        return L"cannot open input";
    error = scan_file(&mp4);
    if (error)
        goto done;
    int result = select_track(&mp4, &track);
    if (result != 1) {
        error = result < 0 ? L"invalid or unsupported MP4 sample tables" : NO_TRACK;
        goto done;
    }

    /* Exclusive creation protects existing files, including during a batch. */
    if (verbose)
        report(stderr, L"[debug] Output", L": ", output);
    int fd = _wopen(output, _O_CREAT | _O_EXCL | _O_WRONLY | _O_BINARY, _S_IREAD | _S_IWRITE);
    if (fd < 0) {
        error = errno == EEXIST ? L"output already exists" : L"cannot create output";
        goto done;
    }
    FILE *out = _fdopen(fd, "wb");
    if (!out) {
        _close(fd);
        error = L"cannot open output";
    } else {
#ifdef MP4AUDIO
        if (m4a) {
            if (!write_m4a(&mp4, &track, out))
                error = L"cannot write M4A output (invalid MP4 or read/write error)";
        } else
#endif
            error = write_elementary(&mp4, &track, out);
        if (fclose(out) && !error)
            error = L"cannot finish writing output";
    }
    if (error && _wremove(output))
        report(stderr, output, L": ", L"cannot remove incomplete output");

done:
    free_track(&track);
    free(mp4.mdat);
    fclose(mp4.file);
    return error;
}

static int is_mp4_path(const wchar_t *path, size_t len)
{
    return len >= 4 && !_wcsicmp(path + len - 4, L".mp4");
}

static int process_file(const wchar_t *path, int m4a)
{
    size_t len = wcslen(path);
    if (!is_mp4_path(path, len)) {
        report(stderr, path, L": ", L"expected an .mp4 file");
        return 1;
    }
    wchar_t *output = malloc((len + 1) * sizeof(*output));
    if (!output) {
        report(stderr, path, L": ", L"out of memory");
        return 1;
    }
    wcscpy(output, path);
    wcscpy(output + len - 4, m4a ? L".m4a" : OUTPUT_EXT);
    const wchar_t *error = extract(path, output, m4a);
    if (error)
        report(stderr, path, L": ", error);
    else
        report(stdout, path, L" -> ", output);
    free(output);
    return error != NULL;
}

#ifdef MP4AUDIO
static int process_argument(const wchar_t *argument, int m4a)
{
    size_t prefix = argument[0] && argument[1] == L':' ? 2 : 0;
    for (size_t i = prefix; argument[i]; ++i) {
        if (argument[i] == L'\\' || argument[i] == L'/')
            prefix = i + 1;
    }
    if (!wcspbrk(argument + prefix, L"*?"))
        return process_file(argument, m4a);

    WIN32_FIND_DATAW entry;
    HANDLE search = FindFirstFileW(argument, &entry);
    if (search == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        report(stderr, argument, L": ", error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ?
               L"no matching .mp4 files" : L"cannot expand wildcard");
        return 1;
    }

    wchar_t *path = malloc(prefix * sizeof(*path) + sizeof(entry.cFileName));
    if (!path) {
        FindClose(search);
        report(stderr, argument, L": ", L"out of memory");
        return 1;
    }
    wmemcpy(path, argument, prefix);
    int matched = 0, failed = 0;
    do {
        if (!(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            is_mp4_path(entry.cFileName, wcslen(entry.cFileName))) {
            matched = 1;
            wcscpy(path + prefix, entry.cFileName);
            failed |= process_file(path, m4a);
        }
    } while (FindNextFileW(search, &entry));
    DWORD error = GetLastError();
    FindClose(search);
    free(path);

    if (error != ERROR_NO_MORE_FILES || !matched) {
        report(stderr, argument, L": ", error != ERROR_NO_MORE_FILES ?
               L"cannot finish expanding wildcard" : L"no matching .mp4 files");
        return 1;
    }
    return failed;
}
#endif

int wmain(int argc, wchar_t **argv)
{
    int first = 1, m4a = extract_aac;
    for (; first < argc; ++first) {
        if (!wcscmp(argv[first], L"-v") || !wcscmp(argv[first], L"--verbose"))
            verbose = 1;
#ifdef MP4AUDIO
        else if (!wcscmp(argv[first], L"--aac"))
            m4a = 0;
        else if (!wcscmp(argv[first], L"--m4a"))
            m4a = 1;
#endif
        else
            break;
    }
    int help = argc > first && (!wcscmp(argv[first], L"-h") || !wcscmp(argv[first], L"--help"));
    if (argc == first || help) {
        print_text(help ? stdout : stderr, L"Usage: " PROGRAM L" [-v|--verbose]" FORMAT_OPTION
                   L" file.mp4 [file2.mp4 ...]\n");
#ifdef MP4AUDIO
        print_text(help ? stdout : stderr, L"Writes .m4a by default. Use --aac for ADTS .aac output.\n");
        print_text(help ? stdout : stderr, L"Filename wildcards (* and ?) are supported.\n");
#endif
        return !help;
    }

    int failed = 0;
    for (int i = first; i < argc; ++i) {
#ifdef MP4AUDIO
        failed |= process_argument(argv[i], m4a);
#else
        failed |= process_file(argv[i], m4a);
#endif
    }
    return failed;
}
