/* Reuse the selected track's timing and sample tables with new chunk offsets. */
#include "m4a.h"
#include <string.h>

enum { FTYP_SIZE = 24, MDAT_HEADER_SIZE = 16 };

static int write_uint(FILE *out, uint64_t value, unsigned width)
{
    unsigned char bytes[8];
    for (unsigned i = 0; i < width; ++i)
        bytes[width - 1 - i] = (unsigned char)(value >> (8 * i));
    return fwrite(bytes, 1, width, out) == width;
}

static int write_header(FILE *out, uint32_t type, uint64_t size)
{
    return size <= UINT32_MAX && write_uint(out, size, 4) && write_uint(out, type, 4);
}

static int patch_uint(FILE *out, int64_t position, uint64_t value, unsigned width)
{
    int64_t end = _ftelli64(out);
    return end >= 0 && !_fseeki64(out, position, SEEK_SET) &&
           write_uint(out, value, width) && !_fseeki64(out, end, SEEK_SET);
}

static int copy_box(FILE *in, FILE *out, Box box)
{
    return write_header(out, box.type, box.end - box.start + 8) &&
           !_fseeki64(in, (int64_t)box.start, SEEK_SET) && copy_bytes(in, out, box.end - box.start);
}

static int finish_box(FILE *out, int64_t start)
{
    int64_t end = _ftelli64(out);
    return end >= start && (uint64_t)(end - start) <= UINT32_MAX &&
           patch_uint(out, start, (uint64_t)(end - start), 4);
}

/* Copy tag metadata as a unit, including the keys, values and embedded covr data.
 * An item-location table may point into other parts of the input file. */
static int copy_meta(FILE *in, FILE *out, Box box)
{
    unsigned char prefix[4];
    if (!read_box_data(in, box, 0, prefix, sizeof(prefix)))
        return 0;
    uint64_t pos = box.start;
    if (!prefix[0] && !prefix[1] && !prefix[2] && !prefix[3])
        pos += sizeof(prefix); /* ISO FullBox header, absent in some QuickTime files. */
    while (pos < box.end) {
        Box child;
        if (!next_box(in, &pos, box.end, &child))
            return 0;
        if (child.type == TAG('i','l','o','c'))
            return 1;
    }
    return copy_box(in, out, box);
}

static int copy_tag_box(FILE *in, FILE *out, Box box)
{
    if (box.type == TAG('m','e','t','a'))
        return copy_meta(in, out, box);
    if (box.type == TAG('u','d','t','a')) {
        int64_t start = _ftelli64(out);
        if (start < 0 || !write_header(out, box.type, 0))
            return 0;
        uint64_t pos = box.start;
        while (pos < box.end) {
            Box child;
            if (box.end - pos == 4) {
                unsigned char end[4]; /* Optional QuickTime user-data terminator. */
                if (read_box_data(in, box, pos - box.start, end, sizeof(end)) &&
                    !end[0] && !end[1] && !end[2] && !end[3])
                    break;
            }
            if (!next_box(in, &pos, box.end, &child))
                return 0;
            if (!(child.type == TAG('m','e','t','a') ? copy_meta(in, out, child) :
                  copy_box(in, out, child)))
                return 0;
        }
        return finish_box(out, start);
    }
    if (box.type == TAG('u','u','i','d')) {
        static const unsigned char xmp[16] = {
            0xbe, 0x7a, 0xcf, 0xcb, 0x97, 0xa9, 0x42, 0xe8,
            0x9c, 0x71, 0x99, 0x94, 0x91, 0xe3, 0xaf, 0xac
        };
        unsigned char id[16];
        if (read_box_data(in, box, 0, id, sizeof(id)) && !memcmp(id, xmp, sizeof(xmp)))
            return copy_box(in, out, box);
    }
    return 1;
}

static int copy_tags(FILE *in, FILE *out, Box parent)
{
    uint64_t pos = parent.start;
    while (pos < parent.end) {
        Box child;
        if (!next_box(in, &pos, parent.end, &child) || !copy_tag_box(in, out, child))
            return 0;
    }
    return 1;
}

static int copy_movie_header(FILE *in, FILE *out, Box moov, Box trak)
{
    Box mvhd = find_box(in, moov, TAG('m','v','h','d'));
    Box tkhd = find_box(in, trak, TAG('t','k','h','d'));
    unsigned char movie_version, track_version, bytes[8];
    if (!read_box_data(in, mvhd, 0, &movie_version, 1) || movie_version > 1 ||
        !read_box_data(in, tkhd, 0, &track_version, 1) || track_version > 1)
        return 0;
    unsigned track_width = track_version ? 8 : 4;
    unsigned movie_width = movie_version ? 8 : 4;
    unsigned movie_offset = movie_version ? 24 : 16;
    if (mvhd.end - mvhd.start < movie_offset + movie_width ||
        !read_box_data(in, tkhd, track_version ? 28 : 20, bytes, track_width))
        return 0;
    uint64_t duration = 0;
    for (unsigned i = 0; i < track_width; ++i)
        duration = (duration << 8) | bytes[i];
    if (!movie_version && duration > UINT32_MAX)
        return 0;
    int64_t start = _ftelli64(out);
    return start >= 0 && copy_box(in, out, mvhd) &&
           patch_uint(out, start + 8 + movie_offset, duration, movie_width);
}

static int write_offsets(FILE *out, const uint64_t *offsets, uint32_t count)
{
    unsigned width = offsets[count - 1] > UINT32_MAX ? 8 : 4;
    uint32_t type = width == 8 ? TAG('c','o','6','4') : TAG('s','t','c','o');
    if (!write_header(out, type, 16 + (uint64_t)count * width) ||
        !write_uint(out, 0, 4) || !write_uint(out, count, 4))
        return 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (!write_uint(out, offsets[i], width))
            return 0;
    }
    return 1;
}

/* Each level copies only boxes that are still meaningful in an audio-only file. */
static int write_track_tree(FILE *in, FILE *out, const Box *path, unsigned level,
                            const uint64_t *offsets, uint32_t count)
{
    static const char *const keep[] = {
        "tkhdedts", "mdhdhdlr", "smhddinf", "stsdsttscttsstscstszstz2stsssdtpsbgpsgpd"
    };
    Box parent = path[level], child;
    int64_t start = _ftelli64(out);
    if (start < 0 || !write_header(out, parent.type, 0))
        return 0;
    uint64_t pos = parent.start;
    while (pos < parent.end) {
        if (!next_box(in, &pos, parent.end, &child))
            return 0;
        if (level == 0 && !copy_tag_box(in, out, child))
            return 0;
        for (const char *tag = keep[level]; *tag; tag += 4) {
            if (child.type == TAG(tag[0], tag[1], tag[2], tag[3])) {
                if (!copy_box(in, out, child))
                    return 0;
                break;
            }
        }
    }
    if (level == 3 ? !write_offsets(out, offsets, count) :
        !write_track_tree(in, out, path, level + 1, offsets, count))
        return 0;
    return finish_box(out, start);
}

int m4a_start(FILE *output)
{
    return write_header(output, TAG('f','t','y','p'), FTYP_SIZE) &&
           fwrite("M4A \0\0\0\0isommp42", 1, 16, output) == 16 &&
           write_header(output, TAG('m','d','a','t'), 1) && write_uint(output, 0, 8);
}

int m4a_finish(FILE *input, FILE *output, Box moov, Box trak,
               const uint64_t *offsets, uint32_t count)
{
    int64_t start = _ftelli64(output);
    if (start < FTYP_SIZE + MDAT_HEADER_SIZE || !count ||
        !patch_uint(output, FTYP_SIZE + 8, (uint64_t)start - FTYP_SIZE, 8))
        return 0;

    Box path[4] = {trak};
    path[1] = find_box(input, path[0], TAG('m','d','i','a'));
    path[2] = find_box(input, path[1], TAG('m','i','n','f'));
    path[3] = find_box(input, path[2], TAG('s','t','b','l'));
    if (!find_box(input, path[3], TAG('s','t','t','s')).end ||
        !find_box(input, path[1], TAG('m','d','h','d')).end ||
        !write_header(output, TAG('m','o','o','v'), 0) ||
        !copy_movie_header(input, output, moov, trak) ||
        !write_track_tree(input, output, path, 0, offsets, count) ||
        !copy_tags(input, output, moov) || !finish_box(output, start))
        return 0;
    if (_fseeki64(input, 0, SEEK_END))
        return 0;
    int64_t size = _ftelli64(input);
    return size >= 0 && copy_tags(input, output, (Box){0, (uint64_t)size, 0});
}
