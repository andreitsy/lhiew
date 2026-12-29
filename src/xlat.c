#include "lhiew/types.h"
#include "lhiew/xlat.h"
#include "lhiew/render.h"
#include "byte_reader.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#define XLAT_SLOTS_MAX (XLAT_MAX_TABLES + 1)

typedef struct xlatTable {
    char     title[XLAT_TITLE_SIZE + 1];
    uint8_t  table_out[256];
    uint8_t  table_in[256];
    uint8_t  table_upper[256];
    int      has_unicode;
    uint16_t unicode_map[256];
} xlatTable;

static xlatTable xlat_tables[XLAT_SLOTS_MAX];
static size_t xlat_table_count = 0;
static int xlat_initialized = 0;

/* Standard CP437 0x80..0xFF -> Unicode codepoints. */
static const uint16_t CP437_HIGH[128] = {
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7,
    0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,
    0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9,
    0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192,
    0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA,
    0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556,
    0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,
    0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F,
    0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,
    0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B,
    0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
    0x03B1, 0x00DF, 0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4,
    0x03A6, 0x0398, 0x03A9, 0x03B4, 0x221E, 0x03C6, 0x03B5, 0x2229,
    0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248,
    0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0,
};

/* Standard CP866 0x80..0xFF -> Unicode codepoints. */
static const uint16_t CP866_HIGH[128] = {
    0x0410, 0x0411, 0x0412, 0x0413, 0x0414, 0x0415, 0x0416, 0x0417,
    0x0418, 0x0419, 0x041A, 0x041B, 0x041C, 0x041D, 0x041E, 0x041F,
    0x0420, 0x0421, 0x0422, 0x0423, 0x0424, 0x0425, 0x0426, 0x0427,
    0x0428, 0x0429, 0x042A, 0x042B, 0x042C, 0x042D, 0x042E, 0x042F,
    0x0430, 0x0431, 0x0432, 0x0433, 0x0434, 0x0435, 0x0436, 0x0437,
    0x0438, 0x0439, 0x043A, 0x043B, 0x043C, 0x043D, 0x043E, 0x043F,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556,
    0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,
    0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F,
    0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,
    0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B,
    0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
    0x0440, 0x0441, 0x0442, 0x0443, 0x0444, 0x0445, 0x0446, 0x0447,
    0x0448, 0x0449, 0x044A, 0x044B, 0x044C, 0x044D, 0x044E, 0x044F,
    0x0401, 0x0451, 0x0404, 0x0454, 0x0407, 0x0457, 0x040E, 0x045E,
    0x00B0, 0x2219, 0x00B7, 0x221A, 0x2116, 0x00A4, 0x25A0, 0x00A0,
};

/* Standard Windows-1251 0x80..0xFF -> Unicode codepoints. */
static const uint16_t CP1251_HIGH[128] = {
    0x0402, 0x0403, 0x201A, 0x0453, 0x201E, 0x2026, 0x2020, 0x2021,
    0x20AC, 0x2030, 0x0409, 0x2039, 0x040A, 0x040C, 0x040B, 0x040F,
    0x0452, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0x0000, 0x2122, 0x0459, 0x203A, 0x045A, 0x045C, 0x045B, 0x045F,
    0x00A0, 0x040E, 0x045E, 0x0408, 0x00A4, 0x0490, 0x00A6, 0x00A7,
    0x0401, 0x00A9, 0x0404, 0x00AB, 0x00AC, 0x00AD, 0x00AE, 0x0407,
    0x00B0, 0x00B1, 0x0406, 0x0456, 0x0491, 0x00B5, 0x00B6, 0x00B7,
    0x0451, 0x2116, 0x0454, 0x00BB, 0x0458, 0x0405, 0x0455, 0x0457,
    0x0410, 0x0411, 0x0412, 0x0413, 0x0414, 0x0415, 0x0416, 0x0417,
    0x0418, 0x0419, 0x041A, 0x041B, 0x041C, 0x041D, 0x041E, 0x041F,
    0x0420, 0x0421, 0x0422, 0x0423, 0x0424, 0x0425, 0x0426, 0x0427,
    0x0428, 0x0429, 0x042A, 0x042B, 0x042C, 0x042D, 0x042E, 0x042F,
    0x0430, 0x0431, 0x0432, 0x0433, 0x0434, 0x0435, 0x0436, 0x0437,
    0x0438, 0x0439, 0x043A, 0x043B, 0x043C, 0x043D, 0x043E, 0x043F,
    0x0440, 0x0441, 0x0442, 0x0443, 0x0444, 0x0445, 0x0446, 0x0447,
    0x0448, 0x0449, 0x044A, 0x044B, 0x044C, 0x044D, 0x044E, 0x044F,
};

/* Standard RFC 1489 KOI8-R 0x80..0xFF -> Unicode codepoints. */
static const uint16_t KOI8R_HIGH[128] = {
    0x2500, 0x2502, 0x250C, 0x2510, 0x2514, 0x2518, 0x251C, 0x2524,
    0x252C, 0x2534, 0x253C, 0x2580, 0x2584, 0x2588, 0x258C, 0x2590,
    0x2591, 0x2592, 0x2593, 0x2320, 0x25A0, 0x2219, 0x221A, 0x2248,
    0x2264, 0x2265, 0x00A0, 0x2321, 0x00B0, 0x00B2, 0x00B7, 0x00F7,
    0x2550, 0x2551, 0x2552, 0x0451, 0x2553, 0x2554, 0x2555, 0x2556,
    0x2557, 0x2558, 0x2559, 0x255A, 0x255B, 0x255C, 0x255D, 0x255E,
    0x255F, 0x2560, 0x2561, 0x0401, 0x2562, 0x2563, 0x2564, 0x2565,
    0x2566, 0x2567, 0x2568, 0x2569, 0x256A, 0x256B, 0x256C, 0x00A9,
    0x044E, 0x0430, 0x0431, 0x0446, 0x0434, 0x0435, 0x0444, 0x0433,
    0x0445, 0x0438, 0x0439, 0x043A, 0x043B, 0x043C, 0x043D, 0x043E,
    0x043F, 0x044F, 0x0440, 0x0441, 0x0442, 0x0443, 0x0436, 0x0432,
    0x044C, 0x044B, 0x0437, 0x0448, 0x044D, 0x0449, 0x0447, 0x044A,
    0x042E, 0x0410, 0x0411, 0x0426, 0x0414, 0x0415, 0x0424, 0x0413,
    0x0425, 0x0418, 0x0419, 0x041A, 0x041B, 0x041C, 0x041D, 0x041E,
    0x041F, 0x042F, 0x0420, 0x0421, 0x0422, 0x0423, 0x0416, 0x0412,
    0x042C, 0x042B, 0x0417, 0x0428, 0x042D, 0x0429, 0x0427, 0x042A,
};

/* IBM CP037 (EBCDIC) -> ASCII/Latin-1 byte mapping (0x00..0xFF). */
static const uint8_t EBCDIC_TO_LATIN1[256] = {
    0x00, 0x01, 0x02, 0x03, 0x9C, 0x09, 0x86, 0x7F,
    0x97, 0x8D, 0x8E, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F,
    0x10, 0x11, 0x12, 0x13, 0x9D, 0x85, 0x08, 0x87,
    0x18, 0x19, 0x92, 0x8F, 0x1C, 0x1D, 0x1E, 0x1F,
    0x80, 0x81, 0x82, 0x83, 0x84, 0x0A, 0x17, 0x1B,
    0x88, 0x89, 0x8A, 0x8B, 0x8C, 0x05, 0x06, 0x07,
    0x90, 0x91, 0x16, 0x93, 0x94, 0x95, 0x96, 0x04,
    0x98, 0x99, 0x9A, 0x9B, 0x14, 0x15, 0x9E, 0x1A,
    0x20, 0xA0, 0xE2, 0xE4, 0xE0, 0xE1, 0xE3, 0xE5,
    0xE7, 0xF1, 0xA2, 0x2E, 0x3C, 0x28, 0x2B, 0x7C,
    0x26, 0xE9, 0xEA, 0xEB, 0xE8, 0xED, 0xEE, 0xEF,
    0xEC, 0xDF, 0x21, 0x24, 0x2A, 0x29, 0x3B, 0xAC,
    0x2D, 0x2F, 0xC2, 0xC4, 0xC0, 0xC1, 0xC3, 0xC5,
    0xC7, 0xD1, 0xA6, 0x2C, 0x25, 0x5F, 0x3E, 0x3F,
    0xF8, 0xC9, 0xCA, 0xCB, 0xC8, 0xCD, 0xCE, 0xCF,
    0xCC, 0x60, 0x3A, 0x23, 0x40, 0x27, 0x3D, 0x22,
    0xD8, 0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0x67,
    0x68, 0x69, 0xAB, 0xBB, 0xF0, 0xFD, 0xFE, 0xB1,
    0xB0, 0x6A, 0x6B, 0x6C, 0x6D, 0x6E, 0x6F, 0x70,
    0x71, 0x72, 0xAA, 0xBA, 0xE6, 0xB8, 0xC6, 0xA4,
    0xB5, 0x7E, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78,
    0x79, 0x7A, 0xA1, 0xBF, 0xD0, 0xDD, 0xDE, 0xAE,
    0x5E, 0xA3, 0xA5, 0xB7, 0xA9, 0xA7, 0xB6, 0xBC,
    0xBD, 0xBE, 0x5B, 0x5D, 0xAF, 0xA8, 0xB4, 0xD7,
    0x7B, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47,
    0x48, 0x49, 0xAD, 0xF4, 0xF6, 0xF2, 0xF3, 0xF5,
    0x7D, 0x4A, 0x4B, 0x4C, 0x4D, 0x4E, 0x4F, 0x50,
    0x51, 0x52, 0xB9, 0xFB, 0xFC, 0xF9, 0xFA, 0xFF,
    0x5C, 0xF7, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
    0x59, 0x5A, 0xB2, 0xD4, 0xD6, 0xD2, 0xD3, 0xD5,
    0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37,
    0x38, 0x39, 0xB3, 0xDB, 0xDC, 0xD9, 0xDA, 0x9F,
};

static void init_identity_table(xlatTable *table, const char *title) {
    memset(table, 0, sizeof(*table));
    snprintf(table->title, sizeof(table->title), "%s", title);
    for (size_t i = 0; i < 256; ++i) {
        table->table_out[i] = (uint8_t)i;
        table->table_in[i] = (uint8_t)i;
        table->table_upper[i] = (i >= 'a' && i <= 'z') ? (uint8_t)(i - 32) : (uint8_t)i;
        table->unicode_map[i] = i < 0x80 ? (uint16_t)i : 0;
    }
}

static void init_high_unicode(xlatTable *table, const uint16_t high[128]) {
    table->has_unicode = 1;
    for (size_t i = 0; i < 128; ++i) {
        table->unicode_map[i] = (uint16_t)i;
        table->unicode_map[128 + i] = high[i];
    }
}

static void init_builtins(void) {
    /* 0: As Is / ASCII */
    init_identity_table(&xlat_tables[XLAT_AS_IS], "As Is");

    /* 1: Latin-1 (ISO-8859-1) */
    xlatTable *latin1 = &xlat_tables[XLAT_LATIN1];
    init_identity_table(latin1, "Latin-1");
    latin1->has_unicode = 1;
    for (size_t i = 0; i < 256; ++i)
        latin1->unicode_map[i] = (uint16_t)i;
    for (size_t i = 0xE0; i <= 0xF6; ++i)
        latin1->table_upper[i] = (uint8_t)(i - 0x20);
    for (size_t i = 0xF8; i <= 0xFE; ++i)
        latin1->table_upper[i] = (uint8_t)(i - 0x20);

    /* 2: CP437 */
    xlatTable *cp437 = &xlat_tables[XLAT_CP437];
    init_identity_table(cp437, "CP437");
    init_high_unicode(cp437, CP437_HIGH);
    cp437->table_upper[0x81] = 0x9A;
    cp437->table_upper[0x82] = 0x90;
    cp437->table_upper[0x84] = 0x8E;
    cp437->table_upper[0x86] = 0x8F;
    cp437->table_upper[0x87] = 0x80;
    cp437->table_upper[0x91] = 0x92;
    cp437->table_upper[0x94] = 0x99;
    cp437->table_upper[0xA4] = 0xA5;

    /* 3: CP866 (DOS Cyrillic) */
    xlatTable *cp866 = &xlat_tables[XLAT_CP866];
    init_identity_table(cp866, "CP866");
    init_high_unicode(cp866, CP866_HIGH);
    for (size_t i = 0xA0; i <= 0xAF; ++i)
        cp866->table_upper[i] = (uint8_t)(i - 0x20);
    for (size_t i = 0xE0; i <= 0xEF; ++i)
        cp866->table_upper[i] = (uint8_t)(i - 0x50);
    cp866->table_upper[0xF1] = 0xF0;
    cp866->table_upper[0xF3] = 0xF2;
    cp866->table_upper[0xF5] = 0xF4;
    cp866->table_upper[0xF7] = 0xF6;

    /* 4: Windows-1251 */
    xlatTable *cp1251 = &xlat_tables[XLAT_CP1251];
    init_identity_table(cp1251, "Windows-1251");
    init_high_unicode(cp1251, CP1251_HIGH);
    for (size_t i = 0xE0; i <= 0xFF; ++i)
        cp1251->table_upper[i] = (uint8_t)(i - 0x20);
    cp1251->table_upper[0xB8] = 0xA8;
    cp1251->table_upper[0xBA] = 0xAA;
    cp1251->table_upper[0xBF] = 0xAF;
    cp1251->table_upper[0xB3] = 0xB2;
    cp1251->table_upper[0xB4] = 0xA5;
    cp1251->table_upper[0xA2] = 0xA1;

    /* 5: KOI8-R */
    xlatTable *koi8r = &xlat_tables[XLAT_KOI8R];
    init_identity_table(koi8r, "KOI8-R");
    init_high_unicode(koi8r, KOI8R_HIGH);
    for (size_t i = 0xC0; i <= 0xDF; ++i)
        koi8r->table_upper[i] = (uint8_t)(i + 0x20);
    koi8r->table_upper[0xA3] = 0xB3;

    /* 6: EBCDIC (IBM CP037) */
    xlatTable *ebcdic = &xlat_tables[XLAT_EBCDIC];
    memset(ebcdic, 0, sizeof(*ebcdic));
    snprintf(ebcdic->title, sizeof(ebcdic->title), "EBCDIC");
    ebcdic->has_unicode = 1;
    for (size_t i = 0; i < 256; ++i) {
        uint8_t mapped = EBCDIC_TO_LATIN1[i];
        ebcdic->table_out[i] = mapped;
        ebcdic->table_in[mapped] = (uint8_t)i;
        ebcdic->table_upper[i] = (uint8_t)i;
        ebcdic->unicode_map[i] = (uint16_t)mapped;
    }
    for (size_t i = 0x81; i <= 0x89; ++i)
        ebcdic->table_upper[i] = (uint8_t)(i + 0x40);
    for (size_t i = 0x91; i <= 0x99; ++i)
        ebcdic->table_upper[i] = (uint8_t)(i + 0x40);
    for (size_t i = 0xA2; i <= 0xA9; ++i)
        ebcdic->table_upper[i] = (uint8_t)(i + 0x40);

    xlat_table_count = XLAT_BUILTIN_COUNT;
    xlat_initialized = 1;
}

static void ensure_initialized(void) {
    if (!xlat_initialized)
        init_builtins();
}

void xlat_reset(void) {
    init_builtins();
    global_cfg.xlat_table = 0;
}

static int xlat_load_impl(const uint8_t *data, byteSource *source, size_t size) {
    ensure_initialized();
    if ((!data && !source) || !byte_span(size, 0, XLAT_HEADER_SIZE))
        return 0;

    uint8_t header[XLAT_HEADER_SIZE];
    if (source) {
        if (!source_read(source, 0, header, sizeof(header)))
            return 0;
    } else {
        memcpy(header, data, sizeof(header));
    }

    static const uint8_t magic[9] = {'H', 'i', 'e', 'w', 'X', 'l', 'a', 't', '\0'};
    if (memcmp(header, magic, sizeof(magic)) != 0)
        return 0;
    if (header[14] != XLAT_VERSION_MAJOR || header[15] != XLAT_VERSION_MINOR)
        return 0;

    size_t payload_size = size - XLAT_HEADER_SIZE;
    if (!payload_size || payload_size % XLAT_TABLE_RECORD_SIZE != 0)
        return 0;
    size_t count = payload_size / XLAT_TABLE_RECORD_SIZE;
    if (count > XLAT_MAX_TABLES)
        return 0;

    xlatTable loaded[XLAT_SLOTS_MAX];
    init_identity_table(&loaded[0], "As Is");

    uint8_t record[XLAT_TABLE_RECORD_SIZE];
    for (size_t i = 0; i < count; ++i) {
        size_t offset = XLAT_HEADER_SIZE + i * XLAT_TABLE_RECORD_SIZE;
        if (!byte_span(size, offset, XLAT_TABLE_RECORD_SIZE))
            return 0;
        if (source) {
            if (!source_read(source, offset, record, sizeof(record)))
                return 0;
        } else {
            memcpy(record, data + offset, sizeof(record));
        }

        xlatTable *dst = &loaded[i + 1];
        memset(dst, 0, sizeof(*dst));
        size_t title_len = strnlen((const char *)record, XLAT_TITLE_SIZE);
        memcpy(dst->title, record, title_len);
        dst->title[title_len] = '\0';
        if (!dst->title[0])
            snprintf(dst->title, sizeof(dst->title), "Table %zu", i + 1);
        memcpy(dst->table_out, record + XLAT_TITLE_SIZE, 256);
        memcpy(dst->table_in, record + XLAT_TITLE_SIZE + 256, 256);
        memcpy(dst->table_upper, record + XLAT_TITLE_SIZE + 512, 256);
        for (size_t byte = 0; byte < 256; ++byte) {
            uint8_t shown = dst->table_out[byte];
            dst->unicode_map[byte] = shown < 0x80 ? shown : CP866_HIGH[shown - 0x80];
        }
        dst->has_unicode = 1;
    }

    memcpy(xlat_tables, loaded, (count + 1) * sizeof(xlatTable));
    xlat_table_count = count + 1;
    if (global_cfg.xlat_table >= xlat_table_count)
        global_cfg.xlat_table = 0;
    return 1;
}

int xlat_load_bytes(const uint8_t *data, size_t size) {
    return xlat_load_impl(data, NULL, size);
}

int xlat_load_source(byteSource *source) {
    if (!source)
        return 0;
    return xlat_load_impl(NULL, source, source->size);
}

int xlat_load_file(const char *path) {
    ensure_initialized();
    if (!path || !path[0])
        return 0;
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return 0;

    /* Maximum valid .xlt file size: 16 + 15 * 784 = 11776 bytes. Read one extra
       byte to detect oversized files cleanly. */
    uint8_t buf[XLAT_HEADER_SIZE + XLAT_MAX_TABLES * XLAT_TABLE_RECORD_SIZE + 1];
    size_t nread = fread(buf, 1, sizeof(buf), fp);
    int error = ferror(fp);
    fclose(fp);
    if (error || nread == sizeof(buf))
        return 0;

    return xlat_load_bytes(buf, nread);
}

size_t xlat_count(void) {
    ensure_initialized();
    return xlat_table_count;
}

static const xlatTable *active_table(void) {
    ensure_initialized();
    size_t index = global_cfg.xlat_table < xlat_table_count ? global_cfg.xlat_table : 0;
    return &xlat_tables[index];
}

int xlat_select(size_t index) {
    ensure_initialized();
    if (index >= xlat_table_count)
        return 0;
    global_cfg.xlat_table = index;
    return 1;
}

void xlat_cycle(void) {
    ensure_initialized();
    global_cfg.xlat_table = (global_cfg.xlat_table + 1) % xlat_table_count;
    editor_set_status_message("XLT: %s", xlat_current_name());
}

const char *xlat_name(size_t index) {
    ensure_initialized();
    if (index >= xlat_table_count)
        return xlat_tables[0].title;
    return xlat_tables[index].title;
}

const char *xlat_current_name(void) {
    return active_table()->title;
}

uint8_t xlat_map_out(uint8_t byte) {
    return active_table()->table_out[byte];
}

uint8_t xlat_map_in(uint8_t byte) {
    return active_table()->table_in[byte];
}

uint8_t xlat_upper(uint8_t byte) {
    return active_table()->table_upper[byte];
}

uint32_t xlat_to_unicode(uint8_t byte) {
    const xlatTable *table = active_table();
    if (table->has_unicode)
        return table->unicode_map[byte];
    return table->table_out[byte];
}

int xlat_from_unicode(uint32_t codepoint, uint8_t *out) {
    if (!out)
        return 0;
    const xlatTable *table = active_table();
    if (!table->has_unicode) {
        if (codepoint < 0x80) {
            *out = (uint8_t)codepoint;
            return 1;
        }
        return 0;
    }
    if (codepoint < 0x80) {
        uint8_t mapped = table->table_in[codepoint];
        if ((uint32_t)table->unicode_map[mapped] == codepoint) {
            *out = mapped;
            return 1;
        }
    }
    for (size_t b = 0; b < 256; ++b) {
        if ((uint32_t)table->unicode_map[b] == codepoint) {
            *out = (uint8_t)b;
            return 1;
        }
    }
    return 0;
}

int xlat_find_by_name(const char *name, size_t *index) {
    ensure_initialized();
    if (!name || !name[0] || !index)
        return 0;
    for (size_t i = 0; i < xlat_table_count; ++i) {
        if (!strcasecmp(name, xlat_tables[i].title)) {
            *index = i;
            return 1;
        }
    }
    static const struct {
        const char *alias;
        const char *title;
    } aliases[] = {
        {"asis", "As Is"},
        {"as-is", "As Is"},
        {"ascii", "As Is"},
        {"latin1", "Latin-1"},
        {"latin-1", "Latin-1"},
        {"iso-8859-1", "Latin-1"},
        {"cp437", "CP437"},
        {"cp866", "CP866"},
        {"cp1251", "Windows-1251"},
        {"windows-1251", "Windows-1251"},
        {"koi8r", "KOI8-R"},
        {"koi8-r", "KOI8-R"},
        {"ebcdic", "EBCDIC"},
        {"cp037", "EBCDIC"},
    };
    for (size_t a = 0; a < sizeof(aliases) / sizeof(aliases[0]); ++a) {
        if (!strcasecmp(name, aliases[a].alias)) {
            for (size_t i = 0; i < xlat_table_count; ++i) {
                if (!strcasecmp(aliases[a].title, xlat_tables[i].title)) {
                    *index = i;
                    return 1;
                }
            }
            break;
        }
    }
    return 0;
}

char xlat_printable_byte(uint8_t byte) {
    if (byte >= 32 && byte < 127)
        return (char)byte;
    if (byte < 32 || byte == 127)
        return byte <= 26 ? '.' : '@';
    return '?';
}

size_t xlat_format_cell(uint8_t byte, char out[4]) {
    uint32_t cp = byte;
    if (global_cfg.xlat_table) {
        cp = xlat_to_unicode(byte);
        /* Terminals disagree on the width of a soft hyphen. */
        if (cp >= 0xA0 && cp != 0xAD) {
            size_t len = xlat_encode_utf8(cp, out);
            if (len)
                return len;
        }
    }
    out[0] = xlat_printable_byte(cp < 256 ? (uint8_t)cp : 0xFF);
    return 1;
}

int xlat_decode_utf8(const uint8_t *bytes, size_t avail,
                     uint32_t *codepoint, size_t *seq_len) {
    if (!bytes || !avail) {
        if (codepoint) *codepoint = 0;
        if (seq_len) *seq_len = 0;
        return 0;
    }

    uint8_t b0 = bytes[0];
    if (b0 < 0x80) {
        if (codepoint) *codepoint = b0;
        if (seq_len) *seq_len = 1;
        return 1;
    }
    if (b0 >= 0xC2 && b0 <= 0xDF) {
        if (avail >= 2 && (bytes[1] & 0xC0) == 0x80) {
            uint32_t cp = ((uint32_t)(b0 & 0x1F) << 6) | (uint32_t)(bytes[1] & 0x3F);
            if (codepoint) *codepoint = cp;
            if (seq_len) *seq_len = 2;
            return 1;
        }
    } else if (b0 >= 0xE0 && b0 <= 0xEF) {
        if (avail >= 3 && (bytes[1] & 0xC0) == 0x80 && (bytes[2] & 0xC0) == 0x80) {
            if (!(b0 == 0xE0 && bytes[1] < 0xA0) &&
                !(b0 == 0xED && bytes[1] >= 0xA0)) {
                uint32_t cp = ((uint32_t)(b0 & 0x0F) << 12) |
                              ((uint32_t)(bytes[1] & 0x3F) << 6) |
                              (uint32_t)(bytes[2] & 0x3F);
                if (codepoint) *codepoint = cp;
                if (seq_len) *seq_len = 3;
                return 1;
            }
        }
    } else if (b0 >= 0xF0 && b0 <= 0xF4) {
        if (avail >= 4 && (bytes[1] & 0xC0) == 0x80 &&
            (bytes[2] & 0xC0) == 0x80 && (bytes[3] & 0xC0) == 0x80) {
            if (!(b0 == 0xF0 && bytes[1] < 0x90) &&
                !(b0 == 0xF4 && bytes[1] >= 0x90)) {
                uint32_t cp = ((uint32_t)(b0 & 0x07) << 18) |
                              ((uint32_t)(bytes[1] & 0x3F) << 12) |
                              ((uint32_t)(bytes[2] & 0x3F) << 6) |
                              (uint32_t)(bytes[3] & 0x3F);
                if (codepoint) *codepoint = cp;
                if (seq_len) *seq_len = 4;
                return 1;
            }
        }
    }

    if (codepoint) *codepoint = 0xFFFD;
    if (seq_len) *seq_len = 1;
    return 0;
}

size_t xlat_encode_utf8(uint32_t codepoint, char out[4]) {
    if (!out || codepoint > 0x10FFFF || (codepoint >= 0xD800 && codepoint <= 0xDFFF))
        return 0;
    if (codepoint < 0x80) {
        out[0] = (char)codepoint;
        return 1;
    }
    if (codepoint < 0x800) {
        out[0] = (char)(0xC0 | (codepoint >> 6));
        out[1] = (char)(0x80 | (codepoint & 0x3F));
        return 2;
    }
    if (codepoint < 0x10000) {
        out[0] = (char)(0xE0 | (codepoint >> 12));
        out[1] = (char)(0x80 | ((codepoint >> 6) & 0x3F));
        out[2] = (char)(0x80 | (codepoint & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (codepoint >> 18));
    out[1] = (char)(0x80 | ((codepoint >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((codepoint >> 6) & 0x3F));
    out[3] = (char)(0x80 | (codepoint & 0x3F));
    return 4;
}
