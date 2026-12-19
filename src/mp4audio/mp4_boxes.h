#ifndef MP4_BOXES_H
#define MP4_BOXES_H

#include <stdint.h>
#include <stdio.h>

#define TAG(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | \
                         (uint32_t)(c) << 8 | (uint32_t)(d))

typedef struct {
    uint64_t start, end;  /* Payload bounds, excluding the box header. */
    uint32_t type;
} Box;

int next_box(FILE *file, uint64_t *pos, uint64_t end, Box *box);
Box find_box(FILE *file, Box parent, uint32_t type);
int read_box_data(FILE *file, Box box, uint64_t offset, void *data, size_t size);
int copy_bytes(FILE *input, FILE *output, uint64_t size);

#endif
