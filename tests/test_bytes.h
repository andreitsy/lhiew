#pragma once

#include "lhiew/types.h"
#include "lhiew/file_buffer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The array behind memory_source, which serves one at a time. */
static const uint8_t *source_bytes;

static inline int read_source_bytes(size_t offset, void *bytes, size_t length) {
    if (length)
        memcpy(bytes, source_bytes + offset, length);
    return 1;
}

/* A source for parsers and searches that holds data. */
static inline byteSource *memory_source(const uint8_t *data, size_t size) {
    static byteSource source;
    source_bytes = data;
    source = (byteSource){.size = size, .read = read_source_bytes};
    return &source;
}

/* View a temporary file that holds data. It lasts until the next call. */
static inline void view_bytes(const void *data, size_t length) {
    static FILE *viewed;
    if (viewed)
        fclose(viewed);
    viewed = tmpfile();
    if (!viewed || fwrite(data, 1, length, viewed) != length || fflush(viewed) != 0) {
        perror("view_bytes");
        exit(EXIT_FAILURE);
    }
    global_cfg.fp = viewed;
    if (!reload_file_in_editor()) {
        perror("view_bytes");
        exit(EXIT_FAILURE);
    }
}

/* Whether the view starts with these bytes, pending edits included. */
static inline int view_holds(const void *expected, size_t length) {
    uint8_t *bytes = malloc(length + 1);
    int same = bytes && file_read(0, bytes, length) && !memcmp(bytes, expected, length);
    free(bytes);
    return same;
}

/* The row on screen that starts at offset. The rows below it follow in the array. */
static inline const disassemblerRow *row_at(size_t offset) {
    for (size_t i = 0; i < global_cfg.screenrows; ++i) {
        const disassemblerRow *row = &global_cfg.disassembler_buffer[i];
        if (row->start_byte == offset && row->end_byte > offset)
            return row;
    }
    fprintf(stderr, "  No row on screen starts at 0x%zx\n", offset);
    exit(EXIT_FAILURE);
}
