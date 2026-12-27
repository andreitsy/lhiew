#pragma once

#include "lhiew/types.h"
#include "lhiew/byte_source.h"

typedef enum binaryDetectStatus {
    BINARY_RAW = 0,
    BINARY_DETECTED,
    BINARY_UNSUPPORTED,
    BINARY_MALFORMED,
    BINARY_ARCHIVE,
} binaryDetectStatus;

typedef enum binaryFormat {
    BINARY_FORMAT_RAW = 0,
    BINARY_FORMAT_ELF,
    BINARY_FORMAT_PE,
    BINARY_FORMAT_TE,
    BINARY_FORMAT_MACHO,
    BINARY_FORMAT_MACHO_FAT,
    BINARY_FORMAT_MZ,
    BINARY_FORMAT_NE,
    BINARY_FORMAT_LE,
    BINARY_FORMAT_LX,
    BINARY_FORMAT_NLM,
} binaryFormat;

typedef struct binaryRegion {
    size_t offset;
    size_t size;
    uint64_t address;
    int executable;
} binaryRegion;

typedef struct binaryInfo {
    architectureSpec architecture;
    binaryDetectStatus status;
    binaryFormat format;
    const char *archive;         /* Its archive_name for BINARY_ARCHIVE, else NULL. */
    int has_entry;
    size_t entry_offset;
    /* Validated container metadata; instruction byte order can differ. */
    int container_big_endian;
    int container_64;
    size_t table_offset;
    size_t table_count;
    size_t table_stride;
    size_t secondary_offset;
    size_t secondary_count;
    size_t secondary_stride;
    uint64_t image_base;
    uint32_t section_alignment;
    size_t stripped_size;
    size_t data_offset;
    size_t data_size;
} binaryInfo;

void binary_detect(byteSource *file, binaryInfo *info);
int binary_region_at(byteSource *file, const binaryInfo *info,
                     size_t offset, binaryRegion *region);
/* Visit mapped regions of info in table order. visit returns nonzero to continue,
   zero to stop early. Returns nonzero if any region was visited. */
int binary_enum_regions(byteSource *file, const binaryInfo *info,
                        int (*visit)(const binaryRegion *region, void *ctx),
                        void *ctx);
int binary_address_to_offset(byteSource *file, const binaryInfo *info,
                             uint64_t address, size_t *offset);
int binary_offset_for_address(byteSource *file, const binaryInfo *info,
                              uint64_t address, size_t *offset);
const char *binary_format_name(binaryFormat format);
