#include "lhiew/types.h"
#include "lhiew/binary.h"
#include "executable_internal.h"

#include <string.h>

/* COFF object files are shown as raw files; only the relocations of their code are read.
   https://learn.microsoft.com/en-us/windows/win32/debug/pe-format */

enum { COFF_HEADER = 20, COFF_SECTION = 40, COFF_RELOCATION = 10, COFF_SYMBOL = 18 };

typedef struct coffObject {
    byteSource *file;
    unsigned machine;
    size_t symbols, symbol_count;
    size_t strings, strings_end;
    size_t inspected;            /* Relocations looked at. */
} coffObject;

/* Whether the operand of a branch refers to the symbol itself, not to an address near it. */
static int coff_operand_is_exact(const coffObject *object, unsigned type, uint32_t stored) {
    switch (object->machine) {
        case 0x8664:
            return type == 4 && !stored;                            /* REL32 */
        case 0x14c:
            return (type == 6 || type == 20) && !stored;            /* DIR32, REL32 */
        case 0xaa64: case 0xa641:
            return type == 3 && !(stored & 0x3ffffffu);             /* BRANCH26 */
        default:
            return 0;
    }
}

/* The name of a symbol, or NULL. */
static char *coff_symbol_name(const coffObject *object, uint32_t index) {
    uint8_t symbol[COFF_SYMBOL];
    if (index >= object->symbol_count ||
        !source_read(object->file, object->symbols + (size_t)index * COFF_SYMBOL,
                     symbol, sizeof(symbol)))
        return NULL;
    /* A static symbol without a value or type, but with another record, is a section. */
    if (symbol[16] == 3 && symbol[17] && !read_le32(symbol + 8) && !read_le16(symbol + 14))
        return NULL;
    if (read_le32(symbol))
        return strndup((const char *)symbol, 8);
    uint32_t offset = read_le32(symbol + 4);
    char name[256];
    size_t start, length;
    if (offset < 4 ||
        !exe_name(object->file, object->strings + offset, object->strings_end, 0,
                  name, &start, &length) || !length)
        return NULL;
    return strdup(name);
}

static int coff_collect_section(coffObject *object, const uint8_t section[COFF_SECTION],
                                executableSymbols *relocations) {
    uint32_t address = read_le32(section + 12), size = read_le32(section + 16);
    uint32_t code = read_le32(section + 20), table = read_le32(section + 24);
    uint32_t count = read_le16(section + 32), flags = read_le32(section + 36), first = 0;
    if (!(flags & 0x20000020u))                                     /* Code or executable. */
        return 1;
    if (count == UINT16_MAX && flags & 0x01000000u) {
        /* There are more. The first one holds the count, which includes itself. */
        count = source_le32(object->file, table);
        first = 1;
    }
    if (count <= first)
        return 1;
    if (!byte_span(object->file->size, code, size) ||
        !byte_span(object->file->size, table, (uint64_t)count * COFF_RELOCATION))
        return 0;
    for (uint32_t i = first; i < count; ++i) {
        uint8_t entry[COFF_RELOCATION], stored[4];
        if (!exe_count_relocation(object->file, &object->inspected) ||
            !source_read(object->file, table + (size_t)i * COFF_RELOCATION, entry, sizeof(entry)))
            return 0;
        uint32_t field = read_le32(entry) - address;
        unsigned type = read_le16(entry + 8);
        if (!type || field >= size)
            continue;
        size_t offset = (size_t)code + field;
        char *name = source_read(object->file, offset, stored, sizeof(stored)) &&
                     coff_operand_is_exact(object, type, read_le32(stored))
            ? coff_symbol_name(object, read_le32(entry + 4)) : NULL;
        if (!exe_symbols_add(relocations, (executableSymbol){
                .address = offset, .name = name, .priority = name != NULL, .order = i}))
            return 0;
    }
    return 1;
}

int exe_collect_coff_relocations(byteSource *file, executableSymbols *relocations) {
    uint8_t header[COFF_HEADER];
    if (!binary_is_coff_object(file))
        return 1;
    if (!source_read(file, 0, header, sizeof(header)))
        return 0;
    coffObject object = {
        .file = file, .machine = read_le16(header),
        .symbols = read_le32(header + 8), .symbol_count = read_le32(header + 12),
    };
    /* The strings follow the symbols and start with their size. */
    object.strings = object.strings_end = object.symbols + object.symbol_count * COFF_SYMBOL;
    uint32_t strings_size = source_le32(file, object.strings);
    if (byte_span(file->size, object.strings, strings_size))
        object.strings_end += strings_size;
    for (size_t i = 0; i < read_le16(header + 2); ++i) {
        uint8_t section[COFF_SECTION];
        if (!source_read(file, COFF_HEADER + i * COFF_SECTION, section, sizeof(section)) ||
            !coff_collect_section(&object, section, relocations))
            return 0;
    }
    return 1;
}
