#pragma once

#include "lhiew/types.h"
#include "lhiew/byte_source.h"

#define BINARY_FAT_MAX_SLICES 64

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

typedef enum binaryHybridPe {
    BINARY_HYBRID_PE_NONE = 0,
    BINARY_HYBRID_PE_ARM64EC = 1,
    BINARY_HYBRID_PE_ARM64X = 2,
} binaryHybridPe;

typedef struct binaryFatSlice {
    uint32_t cpu_type;
    uint32_t cpu_subtype;
    size_t offset;
    size_t size;
    architectureSpec arch;
    char name[32];
} binaryFatSlice;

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
    const char *subtype;         /* Static format subtype (e.g. NLM/DSK/LAN), or NULL. */
    int has_entry;
    size_t entry_offset;
    int is_dual_header;          /* Nonzero for MZ + PE/NE/LE/LX dual-header files. */
    int is_object;               /* Nonzero for relocatable object files (ET_REL, MH_OBJECT or raw COFF). */
    /* Validated container metadata; instruction byte order can differ. */
    int container_big_endian;
    int container_64;
    size_t header_offset;
    size_t table_offset;
    size_t table_count;
    size_t table_stride;
    size_t secondary_offset;
    size_t secondary_count;
    size_t secondary_stride;
    uint64_t image_base;
    uint32_t section_alignment;
    uint32_t page_size;
    uint32_t page_shift;
    uint32_t last_page_size;
    size_t stripped_size;
    size_t data_offset;
    size_t data_size;
    /* Universal Mach-O slice state and Hybrid PE metadata. */
    size_t slice_offset;
    size_t slice_size;
    size_t slice_index;
    size_t slice_count;
    int has_slice;
    binaryHybridPe hybrid_pe;
} binaryInfo;

void binary_detect(byteSource *file, binaryInfo *info);
/* Whether this is a COFF object file. That has no signature, so every header field that is
   bounded must fit. It stays a raw file, whose relocated operands are placeholders. */
int binary_is_coff_object(byteSource *file);
int binary_macho_fat_slices(byteSource *file, binaryFatSlice *slices,
                            size_t max_slices, size_t *out_count);
int binary_detect_slice(byteSource *file, size_t slice_index, binaryInfo *info);
void binary_detect_with_options(byteSource *file, int prefer_mz, binaryInfo *info);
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
const char *binary_info_format_label(const binaryInfo *info);
