#include "lhiew/types.h"
#include "lhiew/executable.h"
#include "lhiew/executable_browser.h"
#include "test_harness.h"
#include "test_bytes.h"

#include <unistd.h>

enum { HEADER = 0x80, OPTIONAL = 0x98, RAW = 0x200,
       LOOKUP = 0x240, IAT = 0x280, MODULE = 0x300, FUNCTION = 0x320 };

static void put16(uint8_t *p, uint16_t value) {
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

static void put32(uint8_t *p, uint32_t value) {
    put16(p, (uint16_t)value);
    put16(p + 2, (uint16_t)(value >> 16));
}

static void put64(uint8_t *p, uint64_t value) {
    put32(p, (uint32_t)value);
    put32(p + 4, (uint32_t)(value >> 32));
}

static void put_thunk(uint8_t *p, uint64_t value, int wide) {
    put32(p, (uint32_t)value);
    if (wide) put32(p + 4, (uint32_t)(value >> 32));
}

static size_t directories_offset(int wide) {
    return OPTIONAL + (wide ? 112 : 96);
}

static size_t sections_offset(int wide) {
    return OPTIONAL + (wide ? 240 : 224);
}

/* Serialized PE32/PE32+: .idata with named and ordinal imports.
 * https://learn.microsoft.com/en-us/windows/win32/debug/pe-format */
static void make_pe(uint8_t data[2048], int wide) {
    memset(data, 0, 2048);
    memcpy(data, "MZ", 2);
    put32(data + 0x3c, HEADER);
    memcpy(data + HEADER, "PE\0\0", 4);
    put16(data + HEADER + 4, wide ? 0x8664 : 0x14c);
    put16(data + HEADER + 6, 1);
    put16(data + HEADER + 20, wide ? 240 : 224);
    put16(data + OPTIONAL, wide ? 0x20b : 0x10b);
    put32(data + OPTIONAL + 16, 0x1000);
    put32(data + OPTIONAL + 60, RAW);
    size_t directories = directories_offset(wide);
    put32(data + directories - 4, 16);
    put32(data + directories + 8, 0x1000);
    put32(data + directories + 12, 40);
    size_t section = sections_offset(wide);
    memcpy(data + section, ".idata", 6);
    put32(data + section + 8, 0x400);
    put32(data + section + 12, 0x1000);
    put32(data + section + 16, 0x400);
    put32(data + section + 20, RAW);
    put32(data + section + 36, 0xc0000040);
    put32(data + RAW, 0x1040);
    put32(data + RAW + 12, 0x1100);
    put32(data + RAW + 16, 0x1080);
    size_t width = wide ? 8 : 4;
    uint64_t ordinal = (UINT64_C(1) << (width * 8 - 1)) | 123;
    put_thunk(data + LOOKUP, 0x1120, wide);
    put_thunk(data + LOOKUP + width, ordinal, wide);
    memcpy(data + IAT, data + LOOKUP, width * 3);
    memcpy(data + MODULE, "KERNEL32.dll", 13);
    put16(data + FUNCTION, 42);
    memcpy(data + FUNCTION + 2, "ExitProcess", 12);
}

static executableRow *find_row(executableInfo *info, executableRowKind kind, size_t index) {
    for (size_t i = 0; i < info->count; ++i) {
        if (info->rows[i].kind == kind && index-- == 0) return info->rows + i;
    }
    return NULL;
}

static void test_pe32_and_pe64_name_and_ordinal_imports(void) {
    for (int wide = 0; wide <= 1; ++wide) {
        uint8_t data[2048];
        make_pe(data, wide);
        executableInfo info = {0};
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_OK);
        ASSERT_STR_EQ(info.format, wide ? "PE32+" : "PE32");
        executableRow *header = find_row(&info, EXE_HEADER, 0);
        executableRow *region = find_row(&info, EXE_REGION, 0);
        executableRow *module = find_row(&info, EXE_MODULE, 0);
        executableRow *named = find_row(&info, EXE_IMPORT, 0);
        executableRow *ordinal = find_row(&info, EXE_IMPORT, 1);
        ASSERT(header && region && module && named && ordinal);
        ASSERT_EQ(header->offset, (size_t)HEADER);
        ASSERT_EQ(region->offset, (size_t)RAW);
        ASSERT_EQ(region->length, (size_t)0x400);
        ASSERT_EQ(module->offset, (size_t)RAW);
        ASSERT_EQ(module->name_offset, (size_t)MODULE);
        ASSERT_EQ(module->name_length, (size_t)12);
        ASSERT(module->editable);
        ASSERT_STR_EQ(named->label, "KERNEL32.dll!ExitProcess");
        ASSERT_EQ(named->offset, (size_t)LOOKUP);
        ASSERT_EQ(named->name_offset, (size_t)FUNCTION + 2);
        ASSERT_EQ(named->name_length, (size_t)11);
        ASSERT_EQ(named->ordinal_offset, SIZE_MAX);
        ASSERT(named->editable);
        ASSERT_STR_EQ(ordinal->label, "KERNEL32.dll!#123");
        ASSERT_EQ(ordinal->ordinal_width, wide ? 8u : 4u);
        ASSERT_EQ(ordinal->ordinal_offset, (size_t)LOOKUP + ordinal->ordinal_width);
        ASSERT_EQ(ordinal->mirror_offset, (size_t)IAT + ordinal->ordinal_width);
        ASSERT_EQ(ordinal->ordinal, 123u);
        ASSERT_EQ(ordinal->ordinal_max, 65535u);
        ASSERT_EQ(ordinal->ordinal_flags, UINT64_C(1) << (ordinal->ordinal_width * 8 - 1));
        ASSERT_EQ(ordinal->name_offset, SIZE_MAX);
        ASSERT(ordinal->editable);
        executable_free(&info);
    }
}

static void test_pe_reparse_changed_name_and_mirrored_ordinal(void) {
    for (int wide = 0; wide <= 1; ++wide) {
        uint8_t data[2048];
        make_pe(data, wide);
        executableInfo info = {0};
        executable_parse(memory_source(data, sizeof(data)), &info);
        executableRow *ordinal = find_row(&info, EXE_IMPORT, 1);
        ASSERT(ordinal);
        put_thunk(data + ordinal->ordinal_offset, ordinal->ordinal_flags | 456, wide);
        put_thunk(data + ordinal->mirror_offset, ordinal->ordinal_flags | 456, wide);
        memcpy(data + FUNCTION + 2, "ExitThreads", 11);
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_OK);
        executableRow *named = find_row(&info, EXE_IMPORT, 0);
        ordinal = find_row(&info, EXE_IMPORT, 1);
        ASSERT(named && ordinal);
        ASSERT_STR_EQ(named->label, "KERNEL32.dll!ExitThreads");
        ASSERT_STR_EQ(ordinal->label, "KERNEL32.dll!#456");
        ASSERT(ordinal->editable);
        executable_free(&info);
    }
}

static void test_pe_unbound_iat_fallback(void) {
    for (int wide = 0; wide <= 1; ++wide) {
        uint8_t data[2048];
        make_pe(data, wide);
        put32(data + RAW, 0);
        executableInfo info = {0};
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_OK);
        executableRow *named = find_row(&info, EXE_IMPORT, 0);
        executableRow *ordinal = find_row(&info, EXE_IMPORT, 1);
        ASSERT(named && ordinal);
        ASSERT_EQ(named->offset, (size_t)IAT);
        ASSERT_EQ(ordinal->ordinal_offset, ordinal->mirror_offset);
        ASSERT(named->editable && ordinal->editable);
        executable_free(&info);
    }
}

static void test_pe_bound_imports_are_read_only(void) {
    uint8_t data[2048];
    make_pe(data, 0);
    put32(data + RAW + 4, 1);
    put32(data + IAT, 0x76543210);
    put32(data + IAT + 4, 0x76543220);
    executableInfo info = {0};
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_OK);
    executableRow *module = find_row(&info, EXE_MODULE, 0);
    executableRow *named = find_row(&info, EXE_IMPORT, 0);
    executableRow *ordinal = find_row(&info, EXE_IMPORT, 1);
    ASSERT(module && named && ordinal);
    ASSERT(!module->editable && !named->editable && !ordinal->editable);
    put32(data + RAW, 0);
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_OK);
    module = find_row(&info, EXE_MODULE, 0);
    ASSERT_NE(module, NULL);
    ASSERT(!module->editable);
    ASSERT(!find_row(&info, EXE_IMPORT, 0));
    ASSERT(strstr(info.message, "Bound"));
    executable_free(&info);
}

static void test_pe_bound_directory_disables_edits(void) {
    uint8_t data[2048];
    make_pe(data, 1);
    size_t bound = directories_offset(1) + 11 * 8;
    put32(data + bound, 0x1180);
    put32(data + bound + 4, 16);
    executableInfo info = {0};
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_OK);
    executableRow *module = find_row(&info, EXE_MODULE, 0);
    executableRow *named = find_row(&info, EXE_IMPORT, 0);
    executableRow *ordinal = find_row(&info, EXE_IMPORT, 1);
    ASSERT(module && named && ordinal);
    ASSERT(!module->editable && !named->editable && !ordinal->editable);
    executable_free(&info);
}

static void test_pe_mismatched_iat_is_read_only(void) {
    uint8_t data[2048];
    make_pe(data, 0);
    put32(data + IAT + 4, 0x80000055);
    executableInfo info = {0};
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_OK);
    executableRow *ordinal = find_row(&info, EXE_IMPORT, 1);
    ASSERT_NE(ordinal, NULL);
    ASSERT(!ordinal->editable);
    executable_free(&info);
}

static void test_pe_header_rvas(void) {
    uint8_t data[2048];
    make_pe(data, 0);
    memcpy(data + 0x1a0, data + RAW, 40);
    put32(data + directories_offset(0) + 8, 0x1a0);
    put32(data + 0x1a0 + 12, 0x1d0);
    memcpy(data + 0x1d0, data + MODULE, 13);
    memcpy(data + 0x1e0, data + FUNCTION, 14);
    put32(data + LOOKUP, 0x1e0);
    put32(data + IAT, 0x1e0);
    executableInfo info = {0};
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_OK);
    executableRow *module = find_row(&info, EXE_MODULE, 0);
    executableRow *named = find_row(&info, EXE_IMPORT, 0);
    ASSERT(module && named);
    ASSERT_EQ(module->name_offset, (size_t)0x1d0);
    ASSERT_EQ(named->name_offset, (size_t)0x1e2);
    ASSERT(module->editable && named->editable);
    executable_free(&info);
}

static void test_pe_missing_import_directory(void) {
    uint8_t data[2048];
    make_pe(data, 0);
    put32(data + directories_offset(0) + 8, 0);
    put32(data + directories_offset(0) + 12, 0);
    executableInfo info = {0};
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_OK);
    ASSERT(!find_row(&info, EXE_MODULE, 0));
    ASSERT(!find_row(&info, EXE_IMPORT, 0));
    executable_free(&info);
}

static void test_pe_rejects_invalid_directory_spans(void) {
    uint8_t data[2048];
    executableInfo info = {0};
    const uint32_t rvas[] = {0, 0x1400, UINT32_MAX};
    for (size_t i = 0; i < sizeof(rvas) / sizeof(rvas[0]); ++i) {
        make_pe(data, 0);
        put32(data + directories_offset(0) + 8, rvas[i]);
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_MALFORMED);
    }
    make_pe(data, 0);
    put32(data + directories_offset(0) + 12, 20);
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_MALFORMED);
    make_pe(data, 0);
    put32(data + directories_offset(0) + 12, UINT32_MAX);
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_MALFORMED);
    executable_free(&info);
}

static void test_pe_rejects_invalid_thunks(void) {
    for (int wide = 0; wide <= 1; ++wide) {
        uint8_t data[2048];
        executableInfo info = {0};
        make_pe(data, wide);
        size_t width = wide ? 8 : 4;
        uint64_t flag = UINT64_C(1) << (width * 8 - 1);
        put_thunk(data + LOOKUP + width, flag | 0x10001, wide);
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_MALFORMED);
        make_pe(data, wide);
        put_thunk(data + LOOKUP, 0x7fffffff, wide);
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_MALFORMED);
        make_pe(data, wide);
        put32(data + RAW, (uint32_t)(0x1400 - width));
        put_thunk(data + 0x600 - width, flag | 123, wide);
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_MALFORMED);
        make_pe(data, wide);
        put32(data + RAW + 16, (uint32_t)(0x1400 - width));
        put_thunk(data + 0x600 - width, 0x1120, wide);
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_MALFORMED);
        make_pe(data, wide);
        put_thunk(data + IAT + width * 2, flag | 321, wide);
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_MALFORMED);
        executable_free(&info);
    }
}

static void test_pe_rejects_truncated_strings_and_sections(void) {
    uint8_t data[2048];
    make_pe(data, 0);
    put32(data + RAW + 12, 0x13fc);
    memcpy(data + 0x5fc, "NAME", 4);
    executableInfo info = {0};
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_MALFORMED);
    make_pe(data, 0);
    put32(data + LOOKUP, 0x13fc);
    memcpy(data + 0x5fe, "FN", 2);
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_MALFORMED);
    make_pe(data, 0);
    put32(data + sections_offset(0) + 20, UINT32_MAX);
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_MALFORMED);
    make_pe(data, 0);
    put32(data + directories_offset(0) - 4, UINT32_MAX);
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_MALFORMED);
    executable_free(&info);
}

static void add_overlapping_section(uint8_t data[2048], uint32_t rva, uint32_t length) {
    size_t section = sections_offset(0) + 40;
    put16(data + HEADER + 6, 2);
    memcpy(data + section, ".alias", 6);
    put32(data + section + 8, length);
    put32(data + section + 12, rva);
    put32(data + section + 16, length);
    put32(data + section + 20, 0x600);
}

static void test_pe_rejects_ambiguous_rvas(void) {
    const uint32_t overlaps[] = {0x1000, 0x100a, 0x1100, 0x1105, 0x1125, 0x1044, 0x1084};
    for (size_t i = 0; i < sizeof(overlaps) / sizeof(overlaps[0]); ++i) {
        uint8_t data[2048];
        make_pe(data, 0);
        add_overlapping_section(data, overlaps[i], 16);
        executableInfo info = {0};
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_MALFORMED);
        executable_free(&info);
    }
}

static void test_pe_unsorted_adjacent_and_empty_sections(void) {
    for (int wide = 0; wide <= 1; ++wide) {
        uint8_t data[2048], first[40];
        make_pe(data, wide);
        size_t sections = sections_offset(wide);
        put16(data + HEADER + 6, 3);
        memcpy(data + sections + 40, data + sections, 40);
        put32(data + sections + 8, 0x100);
        put32(data + sections + 16, 0x100);
        memcpy(data + sections + 40, ".names", 7);
        put32(data + sections + 48, 0x300);
        put32(data + sections + 52, 0x1100);
        put32(data + sections + 56, 0x300);
        put32(data + sections + 60, MODULE);
        /* An empty region at the same RVA must not hide the mapped region. */
        put32(data + sections + 92, 0x1100);
        memcpy(first, data + sections, 40);
        memcpy(data + sections, data + sections + 40, 40);
        memcpy(data + sections + 40, first, 40);

        executableInfo info = {0};
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_OK);
        executableRow *names = find_row(&info, EXE_REGION, 0);
        executableRow *imports = find_row(&info, EXE_REGION, 1);
        executableRow *module = find_row(&info, EXE_MODULE, 0);
        executableRow *named = find_row(&info, EXE_IMPORT, 0);
        executableRow *ordinal = find_row(&info, EXE_IMPORT, 1);
        ASSERT(names && imports && module && named && ordinal);
        ASSERT_EQ(names->offset, (size_t)MODULE);
        ASSERT_EQ(imports->offset, (size_t)RAW);
        ASSERT_EQ(module->name_offset, (size_t)MODULE);
        ASSERT_EQ(named->name_offset, (size_t)FUNCTION + 2);
        ASSERT(ordinal->editable);

        /* A missing boundary byte or a directory crossing sections is invalid. */
        put32(data + sections + 12, 0x1101);
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_MALFORMED);
        put32(data + sections + 12, 0x1100);
        put32(data + directories_offset(wide) + 12, 0x101);
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_MALFORMED);
        executable_free(&info);
    }
}

static void test_pe_rva_end_at_uint32_limit(void) {
    uint8_t data[2048];
    make_pe(data, 0);
    add_overlapping_section(data, UINT32_MAX - 15, 16);
    executableInfo info = {0};
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_OK);
    add_overlapping_section(data, UINT32_MAX - 15, 17);
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_MALFORMED);
    for (size_t i = 0; i < info.count; ++i) ASSERT(!info.rows[i].editable);
    executable_free(&info);
}

static void test_pe_delay_import_directory_is_explicit(void) {
    uint8_t data[2048];
    make_pe(data, 0);
    size_t directory = directories_offset(0) + 13 * 8;
    put32(data + directory, 0x13f0);
    put32(data + directory + 4, 16);
    executableInfo info = {0};
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_OK);
    ASSERT(strstr(info.message, "delay"));
    executableRow *delay = find_row(&info, EXE_HEADER, 1);
    ASSERT(delay);
    ASSERT_EQ(delay->offset, (size_t)0x5f0);
    ASSERT(!delay->editable);
    put32(data + directory, 0x1400);
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_MALFORMED);
    executable_free(&info);
}

/* Linkers let the declared import directory cover its lookup tables and names. */
static void test_pe_import_directory_size_may_cover_its_names(void) {
    for (int wide = 0; wide <= 1; ++wide) {
        uint8_t data[2048];
        make_pe(data, wide);
        put32(data + directories_offset(wide) + 12, 0x400);
        executableInfo info = {0};
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_OK);
        executableRow *module = find_row(&info, EXE_MODULE, 0);
        executableRow *named = find_row(&info, EXE_IMPORT, 0);
        executableRow *ordinal = find_row(&info, EXE_IMPORT, 1);
        ASSERT(module && named && ordinal);
        ASSERT(module->editable && named->editable && ordinal->editable);
        ASSERT_STR_EQ(named->label, "KERNEL32.dll!ExitProcess");

        /* A name inside a descriptor stays protected. */
        put32(data + RAW + 12, 0x100c);
        executable_parse(memory_source(data, sizeof(data)), &info);
        module = find_row(&info, EXE_MODULE, 0);
        ASSERT(module && !module->editable);
        executable_free(&info);
    }
}

static void test_pe_metadata_aliases_are_read_only(void) {
    /* Readable names may still occupy structural bytes. */
    const uint32_t aliases[] = {0, HEADER, 0x178, 0x100c, 0x1041, 0x1081};
    for (size_t i = 0; i < sizeof(aliases) / sizeof(aliases[0]); ++i) {
        uint8_t data[2048];
        make_pe(data, 0);
        put32(data + RAW + 12, aliases[i]);
        executableInfo info = {0};
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_OK);
        executableRow *module = find_row(&info, EXE_MODULE, 0);
        ASSERT(module);
        ASSERT(!module->editable);
        ASSERT(strstr(module->label, "metadata overlap"));
        executable_free(&info);
    }
    uint8_t data[2048];
    make_pe(data, 0);
    /* Function's character bytes alias the address-table field. */
    put32(data + LOOKUP, 0x107e);
    put32(data + IAT, 0x107e);
    executableInfo info = {0};
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_OK);
    executableRow *import = find_row(&info, EXE_IMPORT, 0);
    ASSERT_NE(import, NULL);
    ASSERT(!import->editable);
    make_pe(data, 0);
    /* Ordinal encoding can itself inhabit the DOS header. */
    put32(data + RAW, 0x20);
    put32(data + 0x20, 0x8000007b);
    put32(data + IAT, 0x8000007b);
    put32(data + IAT + 4, 0);
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_OK);
    import = find_row(&info, EXE_IMPORT, 0);
    ASSERT_NE(import, NULL);
    ASSERT(!import->editable);
    make_pe(data, 0);
    /* An otherwise normal ordinal's mirrored IAT cannot overwrite DOS. */
    put32(data + RAW + 16, 0x20);
    put32(data + LOOKUP, 0x8000007b);
    put32(data + LOOKUP + 4, 0);
    put32(data + 0x20, 0x8000007b);
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_OK);
    import = find_row(&info, EXE_IMPORT, 0);
    ASSERT_NE(import, NULL);
    ASSERT(!import->editable);
    executable_free(&info);
}

static void test_pe_rejects_invalid_auxiliary_directories(void) {
    uint8_t data[2048];
    executableInfo info = {0};
    const unsigned indices[] = {11, 13};
    for (size_t i = 0; i < sizeof(indices) / sizeof(indices[0]); ++i) {
        make_pe(data, 0);
        size_t directory = directories_offset(0) + indices[i] * 8;
        put32(data + directory, 0x1180);
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_MALFORMED);
        put32(data + directory + 4, 16);
        put32(data + directory, 0x1400);
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_MALFORMED);
    }
    executable_free(&info);
}

static void test_pe_shared_bound_fields_stay_read_only(void) {
    uint8_t data[2048];
    make_pe(data, 0);
    memcpy(data + RAW + 20, data + RAW, 20);
    put32(data + RAW + 24, 1);
    put32(data + directories_offset(0) + 12, 60);
    executableInfo info = {0};
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_OK);
    executableRow *module = find_row(&info, EXE_MODULE, 0);
    executableRow *named = find_row(&info, EXE_IMPORT, 0);
    executableRow *ordinal = find_row(&info, EXE_IMPORT, 1);
    executableRow *bound = find_row(&info, EXE_MODULE, 1);
    ASSERT(module && named && ordinal && bound);
    ASSERT(!module->editable && !named->editable && !ordinal->editable && !bound->editable);
    executable_free(&info);
}

static executableRow *find_label(executableInfo *info, executableRowKind kind, const char *needle) {
    for (size_t i = 0; i < info->count; ++i) {
        if (info->rows[i].kind == kind && strstr(info->rows[i].label, needle))
            return info->rows + i;
    }
    return NULL;
}

static void test_pe_exports_named_ordinal_forwarded_and_undecorated(void) {
    for (int wide = 0; wide <= 1; ++wide) {
        uint8_t data[4096];
        memset(data, 0, sizeof(data));
        make_pe(data, wide);
        /* Enlarge section 0 (.idata -> mapped 0x1000..0x1e00 at file 0x200..0x1000). */
        size_t sec = sections_offset(wide);
        put32(data + sec + 8, 0xe00);
        put32(data + sec + 16, 0xe00);

        /* Export directory at RVA 0x1400 (file 0x600), size 0x180. */
        size_t dirs = directories_offset(wide);
        put32(data + dirs + 0, 0x1400);
        put32(data + dirs + 4, 0x180);

        size_t exp = 0x600;
        put32(data + exp + 12, 0x1480); /* DLL Name */
        put32(data + exp + 16, 5);      /* Base ordinal = 5 */
        put32(data + exp + 20, 4);      /* NumberOfFunctions = 4 */
        put32(data + exp + 24, 3);      /* NumberOfNames = 3 */
        put32(data + exp + 28, 0x1430); /* AddressOfFunctions (4 * 4) */
        put32(data + exp + 32, 0x1440); /* AddressOfNames (3 * 4) */
        put32(data + exp + 36, 0x1450); /* AddressOfNameOrdinals (3 * 2) */

        /* EAT (4 entries at file 0x630). */
        put32(data + 0x630, 0x1010); /* ord 5: PlainExport -> file 0x210 */
        put32(data + 0x634, 0x1020); /* ord 6: MSVC decorated -> file 0x220 */
        put32(data + 0x638, 0x1500); /* ord 7: forwarder inside [0x1400, 0x1580) */
        put32(data + 0x63c, 0x1030); /* ord 8: ordinal-only -> file 0x230 */

        /* ENPT (3 name RVAs at file 0x640). */
        put32(data + 0x640, 0x1490);
        put32(data + 0x644, 0x14a0);
        put32(data + 0x648, 0x14c0);

        /* EOT (3 ordinal indices at file 0x650). */
        put16(data + 0x650, 0);
        put16(data + 0x652, 1);
        put16(data + 0x654, 2);

        memcpy(data + 0x680, "SAMPLE.dll", 11);
        memcpy(data + 0x690, "PlainExport", 12);
        memcpy(data + 0x6a0, "?Add@Math@@SAHHH@Z", 19);
        memcpy(data + 0x6c0, "FwdSleep", 9);
        memcpy(data + 0x700, "KERNEL32.Sleep", 15);

        executableInfo info = {0};
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_OK);

        executableRow *e0 = find_row(&info, EXE_EXPORT, 0);
        executableRow *e1 = find_row(&info, EXE_EXPORT, 1);
        executableRow *e2 = find_row(&info, EXE_EXPORT, 2);
        executableRow *e3 = find_row(&info, EXE_EXPORT, 3);
        ASSERT(e0 && e1 && e2 && e3);
        ASSERT(find_row(&info, EXE_EXPORT, 4) == NULL);

        ASSERT_EQ(e0->offset, (size_t)0x210);
        ASSERT_EQ(e0->rva, 0x1010u);
        ASSERT_EQ(e0->ordinal, 5u);
        ASSERT(e0->has_ordinal);
        ASSERT_EQ(e0->name_offset, (size_t)0x690);
        ASSERT_EQ(e0->name_length, (size_t)11);
        ASSERT(e0->editable);
        ASSERT(e1->editable);
        ASSERT(e2->editable);
        ASSERT(strstr(e0->label, "SAMPLE.dll!PlainExport") != NULL);

        ASSERT_EQ(e1->offset, (size_t)0x220);
        ASSERT_EQ(e1->ordinal, 6u);
        ASSERT(strstr(e1->label, "?Add@Math@@SAHHH@Z") != NULL);
        ASSERT(strstr(e1->label, "int Math::Add(int, int)") != NULL);

        ASSERT_EQ(e2->offset, (size_t)0x700);
        ASSERT_EQ(e2->ordinal, 7u);
        ASSERT(strstr(e2->label, "FwdSleep -> KERNEL32.Sleep") != NULL);

        ASSERT_EQ(e3->offset, (size_t)0x230);
        ASSERT_EQ(e3->ordinal, 8u);
        ASSERT_EQ(e3->name_offset, SIZE_MAX);
        ASSERT(!e3->editable);
        ASSERT(strstr(e3->label, "#8") != NULL);

        /* Export header fields and in-place export name editing + validation. */
        executableRow *exp_ts = find_label(&info, EXE_HEADER, "Field Export TimeDateStamp=");
        executableRow *exp_base = find_label(&info, EXE_HEADER, "Field Export OrdinalBase=");
        ASSERT(exp_ts && exp_ts->editable && exp_base && exp_base->editable);
        ASSERT_EQ(exp_base->field_value, UINT64_C(5));

        executableEdit edit;
        ASSERT(executable_encode_edit(e0, "RenamedFunc", 11, &edit));
        ASSERT(executable_validate_edit_source(memory_source(data, sizeof(data)), 0, 0, &edit));
        memcpy(data + edit.patches[0].offset, edit.patches[0].bytes, edit.patches[0].length);

        /* Overflowing OrdinalBase (UINT32_MAX with slot > 0) must fail validation. */
        ASSERT(executable_encode_edit(exp_base, "0xffffffff", 10, &edit));
        ASSERT(!executable_validate_edit_source(memory_source(data, sizeof(data)), 0, 0, &edit));

        ASSERT(executable_encode_edit(exp_base, "0x10", 4, &edit));
        ASSERT(executable_validate_edit_source(memory_source(data, sizeof(data)), 0, 0, &edit));
        memcpy(data + edit.patches[0].offset, edit.patches[0].bytes, edit.patches[0].length);

        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_OK);
        e0 = find_row(&info, EXE_EXPORT, 0);
        ASSERT(e0 && strstr(e0->label, "SAMPLE.dll!RenamedFunc") != NULL);
        ASSERT_EQ(e0->ordinal, 16u);

        executable_free(&info);
    }
}

/* The table of one kind of row failed, and the imports can still be edited. */
static int only_table_failed(executableInfo *info, executableRowKind kind, executableStatus status) {
    const executableRow *import = find_row(info, EXE_IMPORT, 0);
    for (size_t i = 0; i < EXE_KIND_COUNT; ++i)
        if (info->problems[i].status != (i == (size_t)kind ? status : EXE_OK))
            return 0;
    return info->status == EXE_OK && info->problems[kind].message[0] && import && import->editable;
}

static void test_pe_exports_malformed_and_overflow(void) {
    uint8_t data[4096];
    executableInfo info = {0};

    /* Export directory outside sections. */
    memset(data, 0, sizeof(data));
    make_pe(data, 0);
    put32(data + directories_offset(0) + 0, 0x5000);
    put32(data + directories_offset(0) + 4, 40);
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT(only_table_failed(&info, EXE_EXPORT, EXE_MALFORMED));

    /* Export directory shorter than 40 bytes. */
    memset(data, 0, sizeof(data));
    make_pe(data, 0);
    put32(data + directories_offset(0) + 0, 0x1380);
    put32(data + directories_offset(0) + 4, 39);
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT(only_table_failed(&info, EXE_EXPORT, EXE_MALFORMED));

    /* Ordinal index >= NumberOfFunctions. */
    memset(data, 0, sizeof(data));
    make_pe(data, 0);
    put32(data + directories_offset(0) + 0, 0x1340);
    put32(data + directories_offset(0) + 4, 0x80);
    put32(data + 0x540 + 16, 1);
    put32(data + 0x540 + 20, 1);
    put32(data + 0x540 + 24, 1);
    put32(data + 0x540 + 28, 0x1370);
    put32(data + 0x540 + 32, 0x1374);
    put32(data + 0x540 + 36, 0x1378);
    put32(data + 0x570, 0x1010);
    put32(data + 0x574, 0x137c);
    put16(data + 0x578, 1); /* Out of range for num_funcs == 1 */
    memcpy(data + 0x57c, "fn", 3);
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT(only_table_failed(&info, EXE_EXPORT, EXE_MALFORMED));

    /* Ordinal overflow (base == UINT32_MAX, slot == 1). */
    put32(data + 0x540 + 16, UINT32_MAX);
    put32(data + 0x540 + 20, 2);
    put32(data + 0x574, 0x1020);
    put32(data + 0x540 + 32, 0x1380);
    put32(data + 0x540 + 36, 0x1384);
    put32(data + 0x580, 0x1388);
    put16(data + 0x584, 1);
    memcpy(data + 0x588, "fn", 3);
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT(only_table_failed(&info, EXE_EXPORT, EXE_MALFORMED));

    /* Function count beyond browser cap -> EXE_LIMIT. */
    put32(data + 0x540 + 20, 70000);
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT(only_table_failed(&info, EXE_EXPORT, EXE_LIMIT));

    executable_free(&info);
}

static void test_msvc_undecoration(void) {
    char out[256];
    ASSERT(executable_undecorate_msvc("?foo@@YAXXZ", out, sizeof(out)));
    ASSERT_STR_EQ(out, "void foo(void)");

    ASSERT(executable_undecorate_msvc("?Add@Math@@SAHHH@Z", out, sizeof(out)));
    ASSERT_STR_EQ(out, "int Math::Add(int, int)");

    ASSERT(executable_undecorate_msvc("??0Widget@ui@@QEAA@H@Z", out, sizeof(out)));
    ASSERT_STR_EQ(out, "ui::Widget::Widget(int)");

    ASSERT(executable_undecorate_msvc("??1Widget@ui@@UEAA@XZ", out, sizeof(out)));
    ASSERT_STR_EQ(out, "ui::Widget::~Widget(void)");

    ASSERT(executable_undecorate_msvc("?g_count@@3HA", out, sizeof(out)));
    ASSERT_STR_EQ(out, "int g_count");

    ASSERT(executable_undecorate_msvc("?puts@@YAHPEBD@Z", out, sizeof(out)));
    ASSERT_STR_EQ(out, "int puts(const char *)");

    ASSERT(executable_undecorate_msvc("??2@YAPEAX_K@Z", out, sizeof(out)));
    ASSERT_STR_EQ(out, "void * operator new(unsigned __int64)");

    /* Non-MSVC or malformed inputs cleanly return 0. */
    ASSERT(!executable_undecorate_msvc("ExitProcess", out, sizeof(out)));
    ASSERT(!executable_undecorate_msvc("", out, sizeof(out)));
    ASSERT(!executable_undecorate_msvc("?", out, sizeof(out)));
    ASSERT(!executable_undecorate_msvc("?MissingTerminator", out, sizeof(out)));
    ASSERT(!executable_undecorate_msvc(NULL, out, sizeof(out)));

    /* Deeply nested pointers stay bounded and never overflow small buffers. */
    char tiny[12];
    ASSERT(executable_undecorate_msvc("?deep@@YAXPEAPEAPEAPEAPEAPEAPEAPEAPEAPEAH@Z",
                                      tiny, sizeof(tiny)));
    ASSERT(strlen(tiny) < sizeof(tiny));
}

static void test_pe_delay_imports_rva_and_va(void) {
    /* Case 1: PE32+ RVA-based delay imports (grAttrs = 1). */
    {
        uint8_t data[4096];
        memset(data, 0, sizeof(data));
        make_pe(data, 1);
        size_t sec = sections_offset(1);
        put32(data + sec + 8, 0xe00);
        put32(data + sec + 16, 0xe00);

        size_t delay_dir = directories_offset(1) + 13 * 8;
        put32(data + delay_dir, 0x1400);
        put32(data + delay_dir + 4, 64);

        /* ImgDelayDescr at RVA 0x1400 (file 0x600). */
        put32(data + 0x600 + 0, 1);      /* grAttrs = dlattrRva */
        put32(data + 0x600 + 4, 0x1460); /* rvaDLLName */
        put32(data + 0x600 + 12, 0x1480); /* rvaIAT */
        put32(data + 0x600 + 16, 0x14a0); /* rvaINT */

        memcpy(data + 0x660, "DELAY64.dll", 12);
        put64(data + 0x6a0, 0x14d0);
        put64(data + 0x6a8, (UINT64_C(1) << 63) | 77u);
        put64(data + 0x6b0, 0);
        put16(data + 0x6d0, 1);
        memcpy(data + 0x6d2, "DelayFunc64", 12);

        executableInfo info = {0};
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_OK);

        executableRow *std_mod = find_row(&info, EXE_MODULE, 0);
        executableRow *dly_mod = find_row(&info, EXE_MODULE, 1);
        executableRow *dly_fn = find_row(&info, EXE_IMPORT, 2);
        executableRow *dly_ord = find_row(&info, EXE_IMPORT, 3);
        ASSERT(std_mod && dly_mod && dly_fn && dly_ord);
        ASSERT(std_mod->editable);
        ASSERT(dly_mod->editable);
        ASSERT_STR_EQ(dly_mod->label, "Module DELAY64.dll [delay]");
        ASSERT_STR_EQ(dly_fn->label, "DELAY64.dll!DelayFunc64 [delay]");
        ASSERT_EQ(dly_fn->name_offset, (size_t)0x6d2);
        ASSERT_EQ(dly_fn->name_length, (size_t)11);
        ASSERT(dly_fn->editable);
        ASSERT_STR_EQ(dly_ord->label, "DELAY64.dll!#77 [delay]");
        ASSERT_EQ(dly_ord->ordinal, 77u);
        ASSERT(dly_ord->has_ordinal);
        ASSERT_EQ(dly_ord->mirror_offset, SIZE_MAX);
        ASSERT(dly_ord->editable);

        /* Delay descriptor fields + validation of invalid grAttrs flip. */
        executableRow *dly_attrs = find_label(&info, EXE_HEADER, "Field DelayImport DELAY64.dll grAttrs=");
        executableRow *dly_ts = find_label(&info, EXE_HEADER, "Field DelayImport DELAY64.dll TimeDateStamp=");
        ASSERT(dly_attrs && dly_attrs->editable && dly_ts && dly_ts->editable);
        executableEdit edit;
        put64(data + OPTIONAL + 24, UINT64_C(0x140000000));
        ASSERT(executable_encode_edit(dly_attrs, "0x0", 3, &edit));
        ASSERT(!executable_validate_edit_source(memory_source(data, sizeof(data)), 0, 0, &edit));

        /* Edit delay module, named import, and ordinal import in place. */
        ASSERT(executable_encode_edit(dly_mod, "OTHER64.dll", 11, &edit));
        ASSERT(executable_validate_edit_source(memory_source(data, sizeof(data)), 0, 0, &edit));
        memcpy(data + edit.patches[0].offset, edit.patches[0].bytes, edit.patches[0].length);

        ASSERT(executable_encode_edit(dly_fn, "OtherFunc64", 11, &edit));
        ASSERT(executable_validate_edit_source(memory_source(data, sizeof(data)), 0, 0, &edit));
        memcpy(data + edit.patches[0].offset, edit.patches[0].bytes, edit.patches[0].length);

        ASSERT(executable_encode_edit(dly_ord, "99", 2, &edit));
        ASSERT_EQ(edit.count, (size_t)1);
        ASSERT(executable_validate_edit_source(memory_source(data, sizeof(data)), 0, 0, &edit));
        memcpy(data + edit.patches[0].offset, edit.patches[0].bytes, edit.patches[0].length);

        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_OK);
        dly_mod = find_row(&info, EXE_MODULE, 1);
        dly_fn = find_row(&info, EXE_IMPORT, 2);
        dly_ord = find_row(&info, EXE_IMPORT, 3);
        ASSERT(dly_mod && dly_fn && dly_ord);
        ASSERT_STR_EQ(dly_mod->label, "Module OTHER64.dll [delay]");
        ASSERT_STR_EQ(dly_fn->label, "OTHER64.dll!OtherFunc64 [delay]");
        ASSERT_STR_EQ(dly_ord->label, "OTHER64.dll!#99 [delay]");

        /* Nonzero dwTimeStamp marks delay imports bound/read-only. */
        put32(data + 0x600 + 28, 0x5f000000u);
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_OK);
        dly_mod = find_row(&info, EXE_MODULE, 1);
        dly_fn = find_row(&info, EXE_IMPORT, 2);
        dly_ord = find_row(&info, EXE_IMPORT, 3);
        ASSERT(dly_mod && dly_fn && dly_ord);
        ASSERT(!dly_mod->editable && !dly_fn->editable && !dly_ord->editable);
        executable_free(&info);
    }

    /* Case 2: PE32 VA-based delay imports (grAttrs = 0, ImageBase = 0x00400000). */
    {
        uint8_t data[4096];
        memset(data, 0, sizeof(data));
        make_pe(data, 0);
        put32(data + OPTIONAL + 28, 0x00400000u);
        size_t sec = sections_offset(0);
        put32(data + sec + 8, 0xe00);
        put32(data + sec + 16, 0xe00);

        size_t delay_dir = directories_offset(0) + 13 * 8;
        put32(data + delay_dir, 0x1400);
        put32(data + delay_dir + 4, 64);

        put32(data + 0x600 + 0, 0);           /* grAttrs = 0 (VA-based) */
        put32(data + 0x600 + 4, 0x00401460u); /* szName VA */
        put32(data + 0x600 + 12, 0x00401480u); /* pIAT VA */
        put32(data + 0x600 + 16, 0x004014a0u); /* pINT VA */

        memcpy(data + 0x660, "DELAY32.dll", 12);
        put32(data + 0x6a0, 0x004014d0u);
        put32(data + 0x6a4, 0x80000013u); /* ordinal 19 */
        put32(data + 0x6a8, 0);
        put16(data + 0x6d0, 3);
        memcpy(data + 0x6d2, "DelayFunc32", 12);

        executableInfo info = {0};
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_OK);
        executableRow *dly_mod = find_row(&info, EXE_MODULE, 1);
        executableRow *dly_fn = find_row(&info, EXE_IMPORT, 2);
        executableRow *dly_ord = find_row(&info, EXE_IMPORT, 3);
        ASSERT(dly_mod && dly_fn && dly_ord);
        ASSERT_STR_EQ(dly_mod->label, "Module DELAY32.dll [delay]");
        ASSERT_STR_EQ(dly_fn->label, "DELAY32.dll!DelayFunc32 [delay]");
        ASSERT_STR_EQ(dly_ord->label, "DELAY32.dll!#19 [delay]");

        /* VA below ImageBase must be rejected. */
        put32(data + 0x600 + 4, 0x00100000u);
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_MALFORMED);
        executable_free(&info);
    }
}

static void test_pe_resources_tree_and_extraction(void) {
    uint8_t data[4096];
    memset(data, 0, sizeof(data));
    make_pe(data, 1);
    size_t sec = sections_offset(1);
    put32(data + sec + 8, 0xe00);
    put32(data + sec + 16, 0xe00);

    /* .rsrc at RVA 0x1500 (file 0x700), size 0x300. */
    size_t dirs = directories_offset(1);
    put32(data + dirs + 2 * 8, 0x1500);
    put32(data + dirs + 2 * 8 + 4, 0x300);
    size_t rsrc = 0x700;

    /* Level 0 (Type dir at rel 0x00): 2 ID entries (RT_RCDATA=10, RT_MANIFEST=24). */
    put16(data + rsrc + 14, 2);
    put32(data + rsrc + 16, 10);                  /* RT_RCDATA */
    put32(data + rsrc + 20, 0x80000000u | 0x20u); /* subdir at rel 0x20 */
    put32(data + rsrc + 24, 24);                  /* RT_MANIFEST */
    put32(data + rsrc + 28, 0x80000000u | 0x40u); /* subdir at rel 0x40 */

    /* Level 1 for RT_RCDATA at rel 0x20: 1 named entry ("CFG" at rel 0xc0). */
    put16(data + rsrc + 0x20 + 12, 1);
    put32(data + rsrc + 0x20 + 16, 0x80000000u | 0xc0u);
    put32(data + rsrc + 0x20 + 20, 0x80000000u | 0x60u);

    /* Level 1 for RT_MANIFEST at rel 0x40: 1 ID entry (#1). */
    put16(data + rsrc + 0x40 + 14, 1);
    put32(data + rsrc + 0x40 + 16, 1);
    put32(data + rsrc + 0x40 + 20, 0x80000000u | 0x80u);

    /* Level 2 for CFG at rel 0x60: lang 0x0000 -> data entry at rel 0xa0. */
    put16(data + rsrc + 0x60 + 14, 1);
    put32(data + rsrc + 0x60 + 16, 0x0000);
    put32(data + rsrc + 0x60 + 20, 0xa0);

    /* Level 2 for Manifest at rel 0x80: lang 0x0409 -> data entry at rel 0xb0. */
    put16(data + rsrc + 0x80 + 14, 1);
    put32(data + rsrc + 0x80 + 16, 0x0409);
    put32(data + rsrc + 0x80 + 20, 0xb0);

    /* Data entry 0 at rel 0xa0: payload at RVA 0x1600 (file 0x800), 4 bytes. */
    put32(data + rsrc + 0xa0 + 0, 0x1600);
    put32(data + rsrc + 0xa0 + 4, 4);
    put32(data + rsrc + 0xa0 + 8, 1252);

    /* Data entry 1 at rel 0xb0: payload at RVA 0x1610 (file 0x810), 11 bytes. */
    put32(data + rsrc + 0xb0 + 0, 0x1610);
    put32(data + rsrc + 0xb0 + 4, 11);
    put32(data + rsrc + 0xb0 + 8, 65001);

    /* UTF-16LE name "CFG" at rel 0xc0. */
    put16(data + rsrc + 0xc0, 3);
    put16(data + rsrc + 0xc2, 'C');
    put16(data + rsrc + 0xc4, 'F');
    put16(data + rsrc + 0xc6, 'G');

    /* Payloads. */
    const uint8_t cfg_bytes[4] = {0xde, 0xad, 0xbe, 0xef};
    memcpy(data + 0x800, cfg_bytes, 4);
    memcpy(data + 0x810, "<assembly/>", 11);

    executableInfo info = {0};
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_OK);

    executableRow *r0 = find_row(&info, EXE_RESOURCE, 0);
    executableRow *r1 = find_row(&info, EXE_RESOURCE, 1);
    ASSERT(r0 && r1);
    ASSERT(find_row(&info, EXE_RESOURCE, 2) == NULL);
    ASSERT_EQ(r0->offset, (size_t)0x800);
    ASSERT_EQ(r0->length, (size_t)4);
    ASSERT_EQ(r0->rva, 0x1600u);
    ASSERT_EQ(r0->extra_rva, 1252u);
    ASSERT(strstr(r0->label, "RT_RCDATA / CFG / lang=0000") != NULL);

    ASSERT_EQ(r1->offset, (size_t)0x810);
    ASSERT_EQ(r1->length, (size_t)11);
    ASSERT_EQ(r1->extra_rva, 65001u);
    ASSERT(strstr(r1->label, "RT_MANIFEST / #1 / lang=0409") != NULL);

    /* Extract manifest payload to a temp file and verify byte-for-byte. */
    char out_path[96], bad_path[96];
    test_path(out_path, "rsrc.xml");
    char errbuf[160] = {0};
    ASSERT(executable_extract_resource_from(memory_source(data, sizeof(data)),
                                            r1->offset, r1->length, out_path,
                                            errbuf, sizeof(errbuf)));
    FILE *f = fopen(out_path, "rb");
    ASSERT(f != NULL);
    char extracted[32] = {0};
    ASSERT_EQ(fread(extracted, 1, sizeof(extracted), f), (size_t)11);
    fclose(f);
    unlink(out_path);
    ASSERT_STR_EQ(extracted, "<assembly/>");

    /* Out-of-bounds extraction fails without creating output. */
    test_path(bad_path, "rsrc-bad.bin");
    unlink(bad_path);
    ASSERT(!executable_extract_resource_from(memory_source(data, sizeof(data)),
                                             sizeof(data) - 2, 10, bad_path,
                                             errbuf, sizeof(errbuf)));
    ASSERT_NE(access(bad_path, F_OK), 0);

    /* Cyclic / depth > 3 resource directory fails for its own tab. */
    put32(data + rsrc + 0x60 + 20, 0x80000000u | 0x00u);
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT(only_table_failed(&info, EXE_RESOURCE, EXE_MALFORMED));

    executable_free(&info);
}

static void test_pe_exceptions_pdata(void) {
    uint8_t data[4096];
    memset(data, 0, sizeof(data));
    make_pe(data, 1);
    size_t sec = sections_offset(1);
    put32(data + sec + 8, 0xe00);
    put32(data + sec + 16, 0xe00);

    /* Exception directory (.pdata) at RVA 0x1700 (file 0x900), 36 bytes (2 entries + 1 zero). */
    size_t dirs = directories_offset(1);
    put32(data + dirs + 3 * 8, 0x1700);
    put32(data + dirs + 3 * 8 + 4, 36);

    put32(data + 0x900 + 0, 0x1010);
    put32(data + 0x900 + 4, 0x1050);
    put32(data + 0x900 + 8, 0x1780);

    put32(data + 0x900 + 12, 0x1060);
    put32(data + 0x900 + 16, 0x1090);
    put32(data + 0x900 + 20, 0x17a0);

    executableInfo info = {0};
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_OK);

    executableRow *x0 = find_row(&info, EXE_EXCEPTION, 0);
    executableRow *x1 = find_row(&info, EXE_EXCEPTION, 1);
    ASSERT(x0 && x1);
    ASSERT(find_row(&info, EXE_EXCEPTION, 2) == NULL);
    ASSERT_EQ(x0->offset, (size_t)0x210);
    ASSERT_EQ(x0->length, (size_t)0x40);
    ASSERT_EQ(x0->rva, 0x1010u);
    ASSERT_EQ(x0->end_rva, 0x1050u);
    ASSERT_EQ(x0->extra_rva, 0x1780u);
    ASSERT_STR_EQ(x0->label, "Func RVA=00001010..00001050 unwind=00001780");
    ASSERT_EQ(x1->offset, (size_t)0x260);
    ASSERT_EQ(x1->length, (size_t)0x30);

    /* EndAddress < BeginAddress is malformed. */
    put32(data + 0x900 + 4, 0x1008);
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT(only_table_failed(&info, EXE_EXCEPTION, EXE_MALFORMED));

    /* Non-12-byte-aligned .pdata size is malformed. */
    put32(data + 0x900 + 4, 0x1050);
    put32(data + dirs + 3 * 8 + 4, 14);
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT(only_table_failed(&info, EXE_EXCEPTION, EXE_MALFORMED));

    executable_free(&info);
}

static void test_pe_utc_timestamp_and_structured_header_edits(void) {
    char utc[28];
    executable_format_utc(0u, utc);
    ASSERT_STR_EQ(utc, "1970-01-01 00:00:00 UTC");
    executable_format_utc(1700000000u, utc);
    ASSERT_STR_EQ(utc, "2023-11-14 22:13:20 UTC");
    executable_format_utc(UINT32_MAX, utc);
    ASSERT_STR_EQ(utc, "2106-02-07 06:28:15 UTC");

    for (int wide = 0; wide <= 1; ++wide) {
        uint8_t data[2048];
        make_pe(data, wide);
        put32(data + HEADER + 8, 1700000000u);
        if (wide)
            put64(data + OPTIONAL + 24, UINT64_C(0x140000000));
        else
            put32(data + OPTIONAL + 28, 0x00400000u);

        executableInfo info = {0};
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_OK);

        executableRow *hdr = find_row(&info, EXE_HEADER, 0);
        ASSERT(hdr && strstr(hdr->label, "2023-11-14 22:13:20 UTC") != NULL);

        executableRow *coff_chars = find_label(&info, EXE_HEADER, "Field Characteristics=");
        executableRow *entry_ep = find_label(&info, EXE_HEADER, "Field AddressOfEntryPoint=");
        executableRow *imgbase = find_label(&info, EXE_HEADER, "Field ImageBase=");
        executableRow *stamp = find_label(&info, EXE_HEADER, "Field TimeDateStamp=");
        executableRow *subsys = find_label(&info, EXE_HEADER, "Field Subsystem=");
        executableRow *dll_chars = find_label(&info, EXE_HEADER, "Field DllCharacteristics=");
        executableRow *dir_imp_rva = find_label(&info, EXE_HEADER, "Field Dir[1] Import RVA=");
        executableRow *dir_imp_sz = find_label(&info, EXE_HEADER, "Field Dir[1] Import Size=");
        executableRow *sec_vsz = find_label(&info, EXE_HEADER, "Field .idata VirtualSize=");
        executableRow *sec_va = find_label(&info, EXE_HEADER, "Field .idata VirtualAddress=");
        executableRow *sec_rsz = find_label(&info, EXE_HEADER, "Field .idata SizeOfRawData=");
        executableRow *sec_raw = find_label(&info, EXE_HEADER, "Field .idata PointerToRawData=");
        executableRow *sec_flags = find_label(&info, EXE_HEADER, "Field .idata Characteristics=");
        ASSERT(coff_chars && entry_ep && imgbase && stamp && subsys && dll_chars);
        ASSERT(dir_imp_rva && dir_imp_sz && sec_vsz && sec_va && sec_rsz && sec_raw && sec_flags);
        ASSERT_EQ(coff_chars->ordinal_width, 2u);
        ASSERT_EQ(coff_chars->field_max, UINT64_C(0xffff));
        ASSERT_EQ(subsys->ordinal_width, 2u);
        ASSERT_EQ(dll_chars->ordinal_width, 2u);
        ASSERT(imgbase->editable && imgbase->is_hex_field);
        ASSERT_EQ(imgbase->ordinal_width, wide ? 8u : 4u);
        ASSERT(sec_flags->editable && sec_flags->is_hex_field);

        /* Encode and apply ImageBase, Subsystem, DllCharacteristics & section Characteristics. */
        executableEdit edit;
        const char *new_base = wide ? "0x180000000" : "0x10000000";
        ASSERT(executable_encode_edit(imgbase, new_base, strlen(new_base), &edit));
        ASSERT_EQ(edit.count, (size_t)1);
        ASSERT(executable_validate_edit_source(memory_source(data, sizeof(data)), 0, 0, &edit));
        memcpy(data + edit.patches[0].offset, edit.patches[0].bytes, edit.patches[0].length);

        ASSERT(executable_encode_edit(subsys, "0x3", 3, &edit));
        ASSERT(executable_validate_edit_source(memory_source(data, sizeof(data)), 0, 0, &edit));
        memcpy(data + edit.patches[0].offset, edit.patches[0].bytes, edit.patches[0].length);

        ASSERT(executable_encode_edit(dll_chars, "0x8160", 6, &edit));
        ASSERT(executable_validate_edit_source(memory_source(data, sizeof(data)), 0, 0, &edit));
        memcpy(data + edit.patches[0].offset, edit.patches[0].bytes, edit.patches[0].length);

        ASSERT(executable_encode_edit(sec_flags, "60000020", 8, &edit));
        ASSERT(executable_validate_edit_source(memory_source(data, sizeof(data)), 0, 0, &edit));
        memcpy(data + edit.patches[0].offset, edit.patches[0].bytes, edit.patches[0].length);

        /* Invalid hex / width overflow / parser-breaking edits rejected cleanly. */
        ASSERT(!executable_encode_edit(subsys, "0x10000", 7, &edit));
        ASSERT(!executable_encode_edit(sec_flags, "0x100000000", 11, &edit));
        ASSERT(!executable_encode_edit(sec_flags, "nothex", 6, &edit));
        ASSERT(!executable_encode_edit(sec_flags, "", 0, &edit));

        ASSERT(executable_encode_edit(sec_raw, "0xffff000", 9, &edit));
        ASSERT(!executable_validate_edit_source(memory_source(data, sizeof(data)), 0, 0, &edit));
        ASSERT(executable_encode_edit(dir_imp_rva, "0x9999000", 9, &edit));
        ASSERT(!executable_validate_edit_source(memory_source(data, sizeof(data)), 0, 0, &edit));

        /* Reparse and verify updated fields. */
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_OK);
        imgbase = find_label(&info, EXE_HEADER, "Field ImageBase=");
        subsys = find_label(&info, EXE_HEADER, "Field Subsystem=");
        dll_chars = find_label(&info, EXE_HEADER, "Field DllCharacteristics=");
        sec_flags = find_label(&info, EXE_HEADER, "Field .idata Characteristics=");
        ASSERT(imgbase && subsys && dll_chars && sec_flags);
        ASSERT_EQ(imgbase->field_value, wide ? UINT64_C(0x180000000) : UINT64_C(0x10000000));
        ASSERT_EQ(subsys->field_value, UINT64_C(3));
        ASSERT_EQ(dll_chars->field_value, UINT64_C(0x8160));
        ASSERT_EQ(sec_flags->field_value, UINT64_C(0x60000020));
        executable_free(&info);
    }
}

static void test_pe_and_mz_fixups(void) {
    /* PE32+ Base Relocation Directory (index 5) with HIGH/LOW/HIGHLOW/HIGHADJ/DIR64/ABSOLUTE. */
    {
        uint8_t data[4096];
        memset(data, 0, sizeof(data));
        make_pe(data, 1);
        size_t sec = sections_offset(1);
        put32(data + sec + 8, 0xe00);
        put32(data + sec + 16, 0xe00);

        size_t dirs = directories_offset(1);
        put32(data + dirs + 5 * 8, 0x1800);
        put32(data + dirs + 5 * 8 + 4, 24); /* 8-byte header + 8 words (16 bytes) */

        size_t rel = 0xa00; /* RVA 0x1800 -> file 0xa00 */
        put32(data + rel + 0, 0x1000); /* PageRVA */
        put32(data + rel + 4, 24);     /* SizeOfBlock */
        put16(data + rel + 8,  (0u << 12) | 0x004u); /* ABSOLUTE (ignored) */
        put16(data + rel + 10, (1u << 12) | 0x010u); /* HIGH: file 0x210..0x211 */
        put16(data + rel + 12, (2u << 12) | 0x020u); /* LOW: file 0x220..0x221 */
        put16(data + rel + 14, (3u << 12) | 0x030u); /* HIGHLOW: file 0x230..0x233 */
        put16(data + rel + 16, (4u << 12) | 0x040u); /* HIGHADJ: file 0x240..0x241 (+ extra word) */
        put16(data + rel + 18, 0x3050u);             /* Extra word for HIGHADJ (must be skipped!) */
        put16(data + rel + 20, (10u << 12) | 0x060u);/* DIR64: file 0x260..0x267 */
        put16(data + rel + 22, 0);                   /* ABSOLUTE padding */

        executableFixups fixups = {0};
        ASSERT(executable_collect_fixups(memory_source(data, sizeof(data)), &fixups));
        ASSERT(!executable_fixups_contains(&fixups, 0x204));
        ASSERT(executable_fixups_contains(&fixups, 0x210));
        ASSERT(executable_fixups_contains(&fixups, 0x211));
        ASSERT(!executable_fixups_contains(&fixups, 0x212));
        ASSERT(executable_fixups_contains(&fixups, 0x220));
        ASSERT(executable_fixups_contains(&fixups, 0x221));
        ASSERT(!executable_fixups_contains(&fixups, 0x222));
        for (size_t off = 0x230; off < 0x234; ++off)
            ASSERT(executable_fixups_contains(&fixups, off));
        ASSERT(!executable_fixups_contains(&fixups, 0x234));
        ASSERT(executable_fixups_contains(&fixups, 0x240));
        ASSERT(executable_fixups_contains(&fixups, 0x241));
        ASSERT(!executable_fixups_contains(&fixups, 0x250)); /* HIGHADJ extra word was NOT treated as entry */
        for (size_t off = 0x260; off < 0x268; ++off)
            ASSERT(executable_fixups_contains(&fixups, off));
        ASSERT(!executable_fixups_contains(&fixups, 0x268));
        ASSERT(executable_fixups_overlaps(&fixups, 0x25e, 0x262));
        ASSERT(!executable_fixups_overlaps(&fixups, 0x258, 0x260));

        /* Zero block_size must terminate cleanly without hanging. */
        put32(data + rel + 4, 0);
        ASSERT(executable_collect_fixups(memory_source(data, sizeof(data)), &fixups));
        ASSERT_EQ(fixups.count, (size_t)0);
        executable_fixups_free(&fixups);
    }

    /* DOS MZ relocation table (e_crlc / e_lfarlc) with adjacent merged spans. */
    {
        uint8_t mz[512];
        memset(mz, 0, sizeof(mz));
        memcpy(mz, "MZ", 2);
        put16(mz + 2, 0);    /* last page = 512 */
        put16(mz + 4, 1);    /* 1 page = 512 bytes */
        put16(mz + 6, 2);    /* e_crlc = 2 */
        put16(mz + 8, 4);    /* e_cparhdr = 4 -> 0x40 header bytes */
        put16(mz + 24, 0x1c);/* e_lfarlc = 0x1c */
        /* Reloc 0: seg=0x0001, off=0x0002 -> 0x40 + 0x12 = 0x52..0x53 */
        put16(mz + 0x1c, 0x0002);
        put16(mz + 0x1e, 0x0001);
        /* Reloc 1: seg=0x0000, off=0x0010 -> 0x40 + 0x10 = 0x50..0x51 (merges with 0x52..0x53) */
        put16(mz + 0x20, 0x0010);
        put16(mz + 0x22, 0x0000);

        executableFixups fixups = {0};
        ASSERT(executable_collect_fixups(memory_source(mz, sizeof(mz)), &fixups));
        ASSERT_EQ(fixups.count, (size_t)1);
        ASSERT_EQ(fixups.spans[0].start, (size_t)0x50);
        ASSERT_EQ(fixups.spans[0].end, (size_t)0x54);
        ASSERT(!executable_fixups_contains(&fixups, 0x4f));
        ASSERT(executable_fixups_contains(&fixups, 0x50));
        ASSERT(executable_fixups_contains(&fixups, 0x53));
        ASSERT(!executable_fixups_contains(&fixups, 0x54));
        executable_fixups_free(&fixups);
    }
}

static void test_pe_arm_exceptions_use_eight_byte_records(void) {
    uint8_t data[4096];
    memset(data, 0, sizeof(data));
    make_pe(data, 1);
    size_t section = sections_offset(1), directories = directories_offset(1);
    put32(data + section + 8, 0xe00);
    put32(data + section + 16, 0xe00);
    put32(data + directories + 3 * 8, 0x1700);
    put32(data + directories + 3 * 8 + 4, 16);
    put32(data + 0x900, 0x1010);
    put32(data + 0x904, 0x1780);                /* Record with the length in words. */
    put32(data + 0x980, 0x10);
    put32(data + 0x908, 0x1061);
    put32(data + 0x90c, 8u << 2 | 1u);          /* Packed: the length is in the entry. */

    static const struct { uint16_t machine; uint32_t unit; } machines[] = {
        {0xaa64, 4}, {0x01c4, 2},
    };
    executableInfo info = {0};
    for (size_t i = 0; i < 2; ++i) {
        put16(data + HEADER + 4, machines[i].machine);
        executable_parse(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, EXE_OK);
        ASSERT_EQ(info.problems[EXE_EXCEPTION].status, EXE_OK);
        const executableRow *full = find_row(&info, EXE_EXCEPTION, 0);
        const executableRow *packed = find_row(&info, EXE_EXCEPTION, 1);
        ASSERT(full && packed);
        ASSERT_EQ(full->rva, 0x1010u);
        ASSERT_EQ(full->end_rva, 0x1010u + 0x10 * machines[i].unit);
        ASSERT_EQ(packed->rva, 0x1060u);
        ASSERT_EQ(packed->end_rva, 0x1060u + 8 * machines[i].unit);
        ASSERT(strstr(packed->label, "packed=") != NULL);
    }
    /* Other machines have other layouts; do not guess. */
    put16(data + HEADER + 4, 0x0166);
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT(only_table_failed(&info, EXE_EXCEPTION, EXE_UNSUPPORTED));
    executable_free(&info);
}

static void test_pe_bound_import_descriptor_edits(void) {
    uint8_t data[2048];
    make_pe(data, 0);
    /* Place Bound Import table at RVA 0x1180 (file 0x380), size 0x40:
       +0x00: primary descriptor (TimeDateStamp=0x11223344, OffsetModuleName=24, Forwarders=1)
       +0x08: forwarder ref (TimeDateStamp=0x55667788, OffsetModuleName=37, Reserved=0)
       +0x10: 8-byte zero terminator (descriptors end at rel 24)
       +0x18 (24): "BOUNDLIB.dll\0" (13 bytes)
       +0x25 (37): "FWDLIB.dll\0" (11 bytes) */
    size_t bdir = directories_offset(0) + 11 * 8;
    put32(data + bdir, 0x1180);
    put32(data + bdir + 4, 0x40);
    size_t boff = 0x380;
    put32(data + boff + 0, 0x11223344u);
    put16(data + boff + 4, 24);
    put16(data + boff + 6, 1);
    put32(data + boff + 8, 0x55667788u);
    put16(data + boff + 12, 37);
    put16(data + boff + 14, 0);
    memcpy(data + boff + 24, "BOUNDLIB.dll", 13);
    memcpy(data + boff + 37, "FWDLIB.dll", 11);

    executableInfo info = {0};
    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_OK);

    /* Standard Directory 1 rows remain bound/read-only. */
    executableRow *std_mod = find_row(&info, EXE_MODULE, 0);
    executableRow *std_imp = find_row(&info, EXE_IMPORT, 0);
    ASSERT(std_mod && std_imp && !std_mod->editable && !std_imp->editable);

    /* Bound directory records in Headers/regions are structured and editable. */
    executableRow *bmod = find_label(&info, EXE_HEADER, "Field BoundImport Module=BOUNDLIB.dll");
    executableRow *bts = find_label(&info, EXE_HEADER, "Field BoundImport BOUNDLIB.dll TimeDateStamp=");
    executableRow *bfwd = find_label(&info, EXE_HEADER, "Field BoundImport Forwarder=FWDLIB.dll");
    executableRow *bdir_rva = find_label(&info, EXE_HEADER, "Field Dir[11] BoundImport RVA=");
    ASSERT(bmod && bts && bfwd && bdir_rva);
    ASSERT(bmod->editable && bts->editable && bfwd->editable && bdir_rva->editable);

    executableEdit edit;
    ASSERT(executable_encode_edit(bmod, "PATCHLIB.dll", 12, &edit));
    ASSERT(executable_validate_edit_source(memory_source(data, sizeof(data)), 0, 0, &edit));
    memcpy(data + edit.patches[0].offset, edit.patches[0].bytes, edit.patches[0].length);

    ASSERT(executable_encode_edit(bts, "0xaabbccdd", 10, &edit));
    ASSERT(executable_validate_edit_source(memory_source(data, sizeof(data)), 0, 0, &edit));
    memcpy(data + edit.patches[0].offset, edit.patches[0].bytes, edit.patches[0].length);

    /* Zeroing only Dir[11] RVA while leaving Dir[11] Size != 0 is rejected by parser validation. */
    ASSERT(executable_encode_edit(bdir_rva, "0x0", 3, &edit));
    ASSERT(!executable_validate_edit_source(memory_source(data, sizeof(data)), 0, 0, &edit));

    executable_parse(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, EXE_OK);
    ASSERT(find_label(&info, EXE_HEADER, "Field BoundImport Module=PATCHLIB.dll") != NULL);
    bts = find_label(&info, EXE_HEADER, "Field BoundImport PATCHLIB.dll TimeDateStamp=");
    ASSERT(bts && bts->field_value == UINT64_C(0xaabbccdd));
    executable_free(&info);
}

int main(void) {
    RUN_TEST(test_pe32_and_pe64_name_and_ordinal_imports);
    RUN_TEST(test_pe_reparse_changed_name_and_mirrored_ordinal);
    RUN_TEST(test_pe_unbound_iat_fallback);
    RUN_TEST(test_pe_bound_imports_are_read_only);
    RUN_TEST(test_pe_bound_directory_disables_edits);
    RUN_TEST(test_pe_mismatched_iat_is_read_only);
    RUN_TEST(test_pe_header_rvas);
    RUN_TEST(test_pe_missing_import_directory);
    RUN_TEST(test_pe_rejects_invalid_directory_spans);
    RUN_TEST(test_pe_rejects_invalid_thunks);
    RUN_TEST(test_pe_rejects_truncated_strings_and_sections);
    RUN_TEST(test_pe_rejects_ambiguous_rvas);
    RUN_TEST(test_pe_unsorted_adjacent_and_empty_sections);
    RUN_TEST(test_pe_rva_end_at_uint32_limit);
    RUN_TEST(test_pe_delay_import_directory_is_explicit);
    RUN_TEST(test_pe_import_directory_size_may_cover_its_names);
    RUN_TEST(test_pe_metadata_aliases_are_read_only);
    RUN_TEST(test_pe_rejects_invalid_auxiliary_directories);
    RUN_TEST(test_pe_shared_bound_fields_stay_read_only);
    RUN_TEST(test_pe_exports_named_ordinal_forwarded_and_undecorated);
    RUN_TEST(test_pe_exports_malformed_and_overflow);
    RUN_TEST(test_msvc_undecoration);
    RUN_TEST(test_pe_delay_imports_rva_and_va);
    RUN_TEST(test_pe_resources_tree_and_extraction);
    RUN_TEST(test_pe_exceptions_pdata);
    RUN_TEST(test_pe_utc_timestamp_and_structured_header_edits);
    RUN_TEST(test_pe_bound_import_descriptor_edits);
    RUN_TEST(test_pe_and_mz_fixups);
    RUN_TEST(test_pe_arm_exceptions_use_eight_byte_records);
    TEST_REPORT();
}
