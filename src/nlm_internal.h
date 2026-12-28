#pragma once

#include "byte_reader.h"

#include <string.h>

#define NLM_HEADER_SIZE 130
#define NLM_SIGNATURE "NetWare Loadable Module\x1a"
#define NLM_MODULE_TYPE_OFFSET 122
#define NLM_FLAGS_OFFSET 126

static inline int nlm_version_supported(uint32_t version) {
    return version == 3 || version == 4;
}

static inline int nlm_ieq3(const uint8_t *p, const char tag[3]) {
    for (size_t i = 0; i < 3; ++i) {
        uint8_t c = p[i];
        if (c >= 'a' && c <= 'z')
            c = (uint8_t)(c - 'a' + 'A');
        if (c != (uint8_t)tag[i])
            return 0;
    }
    return 1;
}

/* Classify NetWare module subtype from fixed-header moduleType (offset 122 / 0x7A)
   with fallback to the counted moduleName extension (NLM/DSK/LAN/NAM/HAM/CDM/MSL). */
static inline const char *nlm_module_subtype(const uint8_t data[NLM_HEADER_SIZE]) {
    uint32_t module_type = read_le32(data + NLM_MODULE_TYPE_OFFSET);
    switch (module_type) {
        case 1: return "LAN";
        case 2: return "DSK";
        case 3: return "NAM";
        case 5:
        case 20: return "MSL";
        case 14: return "HAM";
        case 15: return "CDM";
        default: break;
    }
    size_t len = data[28];
    if (len >= 4 && len <= 12 && data[29 + len - 4] == '.') {
        const uint8_t *ext = data + 29 + len - 3;
        if (nlm_ieq3(ext, "DSK")) return "DSK";
        if (nlm_ieq3(ext, "LAN")) return "LAN";
        if (nlm_ieq3(ext, "NAM")) return "NAM";
        if (nlm_ieq3(ext, "HAM")) return "HAM";
        if (nlm_ieq3(ext, "CDM")) return "CDM";
        if (nlm_ieq3(ext, "MSL")) return "MSL";
        if (nlm_ieq3(ext, "NLM")) return "NLM";
    }
    return "NLM";
}

/* Call with the first bytes of the file after checking the i386 v3/v4 signature
   and version. The fixed module name is followed by three length-prefixed,
   NUL-terminated header strings. */
static inline int nlm_header_end(byteSource *file, const uint8_t data[NLM_HEADER_SIZE],
                                 size_t *end) {
    size_t size = file->size;
    if (size < NLM_HEADER_SIZE || !data[28] || data[28] > 12 ||
        data[29 + data[28]] || memchr(data + 29, 0, data[28])) return 0;
    size_t cursor = NLM_HEADER_SIZE;
    const size_t maximum[] = {127, 71, 17};
    for (size_t i = 0; i < sizeof(maximum) / sizeof(maximum[0]); ++i) {
        if (!byte_span(size, cursor, 1)) return 0;
        size_t length = source_byte(file, cursor++);
        if (length > maximum[i] || !byte_span(size, cursor, length + 1) ||
            source_byte(file, cursor + length)) return 0;
        cursor += length + 1;
        if (i == 0) { /* Stack size, reserved word and oldThreadName[6]. */
            if (!byte_span(size, cursor, 14)) return 0;
            cursor += 14;
        }
    }
    *end = cursor;
    return 1;
}
