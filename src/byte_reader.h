#pragma once

#include "lhiew/byte_source.h"

#include <stddef.h>
#include <stdint.h>

/* Validate before reading. Subtraction keeps untrusted extents from wrapping. */
static inline int byte_span(size_t size, uint64_t offset, uint64_t length) {
    return offset <= size && length <= size - (size_t)offset;
}

static inline int byte_overlap(uint64_t a, uint64_t a_length,
                                uint64_t b, uint64_t b_length) {
    return a_length && b_length &&
           (a <= b ? b - a < a_length : a - b < b_length);
}

/* Serialized integers need neither aligned pointers nor host byte order. */
static inline uint16_t read_u16(const uint8_t *p, int be) {
    return be ? (uint16_t)((uint16_t)p[0] << 8 | p[1])
              : (uint16_t)((uint16_t)p[1] << 8 | p[0]);
}

static inline uint32_t read_u32(const uint8_t *p, int be) {
    return be ? (uint32_t)read_u16(p, be) << 16 | read_u16(p + 2, be)
              : (uint32_t)read_u16(p + 2, be) << 16 | read_u16(p, be);
}

static inline uint64_t read_u64(const uint8_t *p, int be) {
    return be ? (uint64_t)read_u32(p, be) << 32 | read_u32(p + 4, be)
              : (uint64_t)read_u32(p + 4, be) << 32 | read_u32(p, be);
}

static inline uint16_t read_le16(const uint8_t *p) { return read_u16(p, 0); }
static inline uint32_t read_le32(const uint8_t *p) { return read_u32(p, 0); }
static inline uint64_t read_le64(const uint8_t *p) { return read_u64(p, 0); }

/* Single integers of a source. Like source_read, zero outside it. */
static inline uint8_t source_byte(byteSource *source, size_t offset) {
    uint8_t byte;
    source_read(source, offset, &byte, sizeof(byte));
    return byte;
}

static inline uint16_t source_le16(byteSource *source, size_t offset) {
    uint8_t bytes[2];
    source_read(source, offset, bytes, sizeof(bytes));
    return read_le16(bytes);
}

static inline uint32_t source_le32(byteSource *source, size_t offset) {
    uint8_t bytes[4];
    source_read(source, offset, bytes, sizeof(bytes));
    return read_le32(bytes);
}

static inline uint64_t source_le64(byteSource *source, size_t offset) {
    uint8_t bytes[8];
    source_read(source, offset, bytes, sizeof(bytes));
    return read_le64(bytes);
}
