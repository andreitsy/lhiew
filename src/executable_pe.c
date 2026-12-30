#include "lhiew/types.h"
#include "executable_internal.h"

#include <inttypes.h>
#include <string.h>

/* https://learn.microsoft.com/en-us/windows/win32/debug/pe-format */
#define PE_EXPORT_LIMIT   65536u
#define PE_RSRC_LIMIT     16384u
#define PE_EXCEPTION_LIMIT 65536u

typedef struct peSection {
    uint32_t rva, length;
    size_t offset;
} peSection;

typedef struct peView {
    byteSource *file;
    size_t header;
    size_t optional;
    size_t optional_size;
    size_t sections, section_count, headers;
    unsigned width;
    uint16_t machine;
    uint64_t image_base;
    uint32_t timestamp;
    int bound;
    peSection *regions;
    size_t region_count;
} peView;

enum { PE_NAME = 1, PE_ORDINAL = 2 };

typedef struct peGuard {
    size_t start, end, name_end, ordinal_end;
    unsigned kinds;
} peGuard;

typedef struct peGuards {
    peGuard *spans;
    size_t count, capacity;
    int incomplete;
} peGuards;

/* Distinct RVA mappings can still alias physical bytes. Keep structural
 * fields browseable, but never let a semantic edit overwrite those fields. */
static int pe_guard(peGuards *guards, executableInfo *info, size_t start,
                    size_t length, unsigned kinds) {
    if (!length) return 1;
    if (guards->count == 500000) {
        guards->incomplete = 1;
        return exe_error(info, EXE_LIMIT, "PE metadata inspection limit reached");
    }
    if (guards->count == guards->capacity) {
        size_t capacity = guards->capacity ? guards->capacity * 2 : 64;
        peGuard *spans = realloc(guards->spans, capacity * sizeof(*spans));
        if (!spans) {
            guards->incomplete = 1;
            return exe_error(info, EXE_LIMIT, "Not enough memory for PE metadata");
        }
        guards->spans = spans;
        guards->capacity = capacity;
    }
    guards->spans[guards->count++] = (peGuard){start, start + length, 0, 0, kinds};
    return 1;
}

static int pe_guard_both(peGuards *guards, peGuards *dir_guards,
                         executableInfo *info, size_t start,
                         size_t length, unsigned kinds) {
    return pe_guard(guards, info, start, length, kinds) &&
           (!dir_guards || pe_guard(dir_guards, info, start, length, PE_NAME | PE_ORDINAL));
}

static int pe_compare_guards(const void *a, const void *b) {
    const peGuard *left = a, *right = b;
    return left->start < right->start ? -1 : left->start > right->start;
}

static void pe_prepare_guards(peGuards *guards) {
    if (!guards->count) return;
    qsort(guards->spans, guards->count, sizeof(*guards->spans), pe_compare_guards);
    size_t name_end = 0, ordinal_end = 0;
    for (size_t i = 0; i < guards->count; ++i) {
        peGuard *span = &guards->spans[i];
        if ((span->kinds & PE_NAME) && span->end > name_end) name_end = span->end;
        if ((span->kinds & PE_ORDINAL) && span->end > ordinal_end) ordinal_end = span->end;
        span->name_end = name_end;
        span->ordinal_end = ordinal_end;
    }
}

static int pe_guarded(const peGuards *guards, size_t start, size_t length, unsigned kind) {
    size_t left = 0, right = guards->count;
    while (left < right) {
        size_t middle = left + (right - left) / 2;
        if (guards->spans[middle].start < start + length) left = middle + 1;
        else right = middle;
    }
    if (!left) return 0;
    const peGuard *last = &guards->spans[left - 1];
    return (kind == PE_NAME ? last->name_end : last->ordinal_end) > start;
}

static void pe_read_only(executableRow *row, const char *reason) {
    row->editable = 0;
    size_t length = strlen(row->label);
    snprintf(row->label + length, sizeof(row->label) - length, " [%s/read-only]", reason);
}

static void pe_guard_edits(peGuards *guards, executableInfo *info) {
    pe_prepare_guards(guards);
    for (size_t i = 0; i < info->count; ++i) {
        executableRow *row = &info->rows[i];
        if (!row->editable || row->is_hex_field) continue;
        int collision = row->name_offset != SIZE_MAX &&
            pe_guarded(guards, row->name_offset, row->name_length, PE_NAME);
        if (row->ordinal_offset != SIZE_MAX) {
            collision |= pe_guarded(guards, row->ordinal_offset, row->ordinal_width, PE_ORDINAL);
            if (row->mirror_offset != SIZE_MAX)
                collision |= pe_guarded(guards, row->mirror_offset, row->ordinal_width, PE_ORDINAL);
        }
        if (collision) {
            pe_read_only(row, "metadata overlap");
            snprintf(info->message, sizeof(info->message), "Overlapping metadata fields are read-only");
        }
    }
}

static int pe_overlaps_headers(const peView *pe, size_t off, size_t len) {
    return (pe->header >= 64 && byte_overlap(0, 64, off, len)) ||
           byte_overlap(pe->header, 24 + pe->optional_size, off, len) ||
           byte_overlap(pe->sections, pe->section_count * 40, off, len);
}

static int pe_add_table_hex_field(const peView *pe, executableInfo *info,
                                  size_t field_off, unsigned width,
                                  uint64_t value, const char *label) {
    int overlap = pe_overlaps_headers(pe, field_off, width);
    executableRow *row = exe_add(info, EXE_HEADER, field_off, width, "%s%s",
                                 label, overlap ? " [metadata overlap/read-only]" : "");
    if (!row) return 0;
    row->ordinal_offset = field_off;
    row->ordinal_width = width;
    row->field_value = value;
    row->field_max = width == 8 ? UINT64_MAX
                   : width == 4 ? UINT32_MAX
                   : width == 2 ? UINT16_MAX : UINT8_MAX;
    row->is_hex_field = 1;
    row->editable = !overlap;
    return 1;
}

/* A lookup or address table field, which is as wide as an address. */
static uint64_t pe_field(const peView *pe, size_t offset) {
    return pe->width == 8 ? source_le64(pe->file, offset) : source_le32(pe->file, offset);
}

/* Let calls to rva show the name in row. After a failed read, zeros may stand for the
   ordinal or address of another function, so give no more names. */
static void pe_set_address(const peView *pe, executableRow *row, uint64_t rva) {
    if (pe->file->failed || rva > UINT64_MAX - pe->image_base)
        return;
    row->address = pe->image_base + rva;
    row->has_address = 1;
}

/* Exports of ARM code have bit 0 set to say that it is Thumb code. */
static uint64_t pe_code_rva(const peView *pe, uint32_t rva) {
    int arm = pe->machine == 0x1c0 || pe->machine == 0x1c2 || pe->machine == 0x1c4;
    return arm ? rva & ~UINT32_C(1) : rva;
}

/* A metadata item must occupy one unambiguous, file-backed RVA interval. */
static int pe_rva(const peView *pe, uint32_t rva, size_t length,
                  size_t *offset, size_t *end) {
    if (rva < pe->headers) {
        if (!byte_span(pe->headers, rva, length)) return 0;
        *offset = rva;
        *end = pe->headers;
        return 1;
    }
    size_t low = 0, high = pe->region_count;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        if (pe->regions[mid].rva <= rva) low = mid + 1;
        else high = mid;
    }
    if (!low) return 0;
    const peSection *region = &pe->regions[low - 1];
    size_t delta = rva - region->rva;
    if (delta >= region->length || length > region->length - delta) return 0;
    *offset = region->offset + delta;
    *end = region->offset + region->length;
    return 1;
}

static int pe_string(const peView *pe, uint32_t rva, unsigned skip,
                     char name[256], size_t *offset, size_t *length) {
    size_t start, end;
    if (!pe_rva(pe, rva, skip + 1, &start, &end)) return 0;
    return exe_name(pe->file, start + skip, end, 0,
                    name, offset, length) && *length;
}

static int pe_section_compare(const void *a, const void *b) {
    const peSection *left = a, *right = b;
    return left->rva < right->rva ? -1 : left->rva > right->rva;
}

static int pe_init_view(byteSource *file, size_t header, peView *pe,
                        int *wide_out, size_t *dir_table_out,
                        uint32_t *dir_count_out, executableInfo *info) {
    size_t size = file->size;
    if (!byte_span(size, header, 24))
        return info ? exe_error(info, EXE_MALFORMED, "Truncated PE header") : 0;
    size_t optional = header + 24, optional_size = source_le16(file, header + 20);
    if (!byte_span(size, optional, optional_size) || optional_size < 2)
        return info ? exe_error(info, EXE_MALFORMED, "Truncated PE optional header") : 0;
    uint16_t magic = source_le16(file, optional);
    if (magic != 0x10b && magic != 0x20b)
        return info ? exe_error(info, EXE_UNSUPPORTED, "Unsupported PE optional header") : 0;
    int wide = magic == 0x20b;
    size_t fixed = wide ? 112 : 96;
    if (optional_size < fixed)
        return info ? exe_error(info, EXE_MALFORMED, "Truncated PE data directories") : 0;
    uint32_t directories = source_le32(file, optional + fixed - 4);
    if (directories > (optional_size - fixed) / 8)
        return info ? exe_error(info, EXE_MALFORMED, "PE directory count exceeds optional header") : 0;
    *pe = (peView){
        .file = file,
        .header = header,
        .optional = optional,
        .optional_size = optional_size,
        .sections = optional + optional_size,
        .section_count = source_le16(file, header + 6),
        .headers = source_le32(file, optional + 60),
        .width = wide ? 8u : 4u,
        .machine = source_le16(file, header + 4),
        .image_base = wide ? source_le64(file, optional + 24)
                           : (uint64_t)source_le32(file, optional + 28),
        .timestamp = source_le32(file, header + 8),
        .bound = 0,
        .regions = NULL,
        .region_count = 0,
    };
    if (!byte_span(size, pe->sections, pe->section_count * 40) || pe->headers > size)
        return info ? exe_error(info, EXE_MALFORMED, "Invalid PE section/header span") : 0;
    if (pe->section_count > 4096)
        return info ? exe_error(info, EXE_LIMIT, "PE section count exceeds browser limit (4096)") : 0;
    *wide_out = wide;
    *dir_table_out = optional + fixed;
    *dir_count_out = directories;
    return 1;
}

/* Validate once, retaining disjoint RVA mappings for logarithmic lookup.
   Browser rows remain in file table order, independent of the sorted index. */
static int pe_sections(peView *pe, executableInfo *info) {
    if (!pe->section_count) return 1;
    pe->regions = malloc(pe->section_count * sizeof(*pe->regions));
    if (!pe->regions)
        return info ? exe_error(info, EXE_LIMIT, "Not enough memory for PE section mappings") : 0;
    for (size_t i = 0; i < pe->section_count; ++i) {
        uint8_t section[40];
        if (!source_read(pe->file, pe->sections + i * 40, section, sizeof(section))) return 0;
        size_t offset = read_le32(section + 20), length = read_le32(section + 16);
        if (!byte_span(pe->file->size, offset, length))
            return info ? exe_error(info, EXE_MALFORMED, "PE section extends past file") : 0;
        uint32_t va = read_le32(section + 12), mapped = read_le32(section + 16);
        uint32_t virtual_size = read_le32(section + 8);
        if (virtual_size && virtual_size < mapped) mapped = virtual_size;
        if ((uint64_t)va + mapped > UINT64_C(0x100000000) ||
            (mapped && va < pe->headers))
            return info ? exe_error(info, EXE_MALFORMED, "Ambiguous PE header/section RVA mapping") : 0;
        if (mapped) pe->regions[pe->region_count++] = (peSection){va, mapped, offset};
        if (info) {
            char name[9];
            memcpy(name, section, 8);
            name[8] = '\0';
            if (!exe_add(info, EXE_REGION, length ? offset : pe->sections + i * 40,
                         length ? length : 40, "Section %s RVA=%08x size=%zx flags=%08x",
                         name, read_le32(section + 12), length, read_le32(section + 36))) return 0;
        }
    }
    qsort(pe->regions, pe->region_count, sizeof(*pe->regions), pe_section_compare);
    for (size_t i = 1; i < pe->region_count; ++i) {
        const peSection *previous = &pe->regions[i - 1], *current = &pe->regions[i];
        if ((uint64_t)previous->rva + previous->length > current->rva)
            return info ? exe_error(info, EXE_MALFORMED, "Overlapping PE section RVA mappings") : 0;
    }
    return 1;
}

/* --- Directory 1: Standard Imports --- */

static int pe_import_rows(const peView *pe, uint32_t rva, uint32_t length,
                          executableInfo *info, peGuards *guards, peGuards *dir_guards) {
    if (!rva && !length) return 1;
    size_t directory, end;
    if (!rva || length < 20 || !pe_rva(pe, rva, length, &directory, &end))
        return exe_error(info, EXE_MALFORMED, "Invalid PE import directory span");
    end = directory + length;
    for (size_t descriptor = directory; byte_span(end, descriptor, 20); descriptor += 20) {
        uint8_t record[20];
        if (!source_read(pe->file, descriptor, record, sizeof(record))) return 0;
        /* Guard the descriptors, not the declared length: linkers often make that cover
           the lookup tables and names too, which are what an edit changes. */
        if (!pe_guard_both(guards, dir_guards, info, descriptor, sizeof(record),
                           PE_NAME | PE_ORDINAL)) return 0;
        uint32_t lookup = read_le32(record), stamp = read_le32(record + 4);
        uint32_t name_rva = read_le32(record + 12), iat = read_le32(record + 16);
        if (!lookup && !stamp && !read_le32(record + 8) && !name_rva && !iat)
            return 1;
        char module[256];
        size_t name_offset, name_length;
        if (!pe_string(pe, name_rva, 0, module, &name_offset, &name_length) || !iat)
            return exe_error(info, EXE_MALFORMED, "Invalid PE imported module");
        int editable = !pe->bound && !stamp;
        executableRow *row = exe_add(info, EXE_MODULE, descriptor, 20,
                                     "Module %s%s", module, editable ? "" : " [bound/read-only]");
        if (!row) return 0;
        row->name_offset = name_offset;
        row->name_length = name_length;
        row->editable = editable;
        size_t module_row = info->count - 1;
        char ts_label[320];
        snprintf(ts_label, sizeof(ts_label),
                 "Field Import %s TimeDateStamp=0x%08" PRIx32, module, stamp);
        if (!pe_add_table_hex_field(pe, info, descriptor + 4, 4, stamp, ts_label))
            return 0;
        if (!pe_guard_both(guards, dir_guards, info, name_offset, name_length + 1,
                           PE_ORDINAL | (editable ? 0 : PE_NAME))) return 0;
        if (!lookup && !editable) {
            size_t bound_iat, bound_end;
            if (!pe_rva(pe, iat, pe->width, &bound_iat, &bound_end))
                return exe_error(info, EXE_MALFORMED, "Invalid bound PE import address table");
            int terminated = 0;
            for (size_t field = bound_iat; byte_span(bound_end, field, pe->width); field += pe->width) {
                if (!pe_guard_both(guards, dir_guards, info, field, pe->width,
                                   PE_NAME | PE_ORDINAL)) return 0;
                if (!pe_field(pe, field)) { terminated = 1; break; }
            }
            if (!terminated)
                return exe_error(info, EXE_MALFORMED, "Unterminated bound PE import address table");
            snprintf(info->message, sizeof(info->message), "Bound IAT without lookup table: symbols unavailable");
            continue;
        }
        size_t table, table_end, iat_offset, iat_end;
        if (!pe_rva(pe, lookup ? lookup : iat, pe->width, &table, &table_end) ||
            !pe_rva(pe, iat, pe->width, &iat_offset, &iat_end))
            return exe_error(info, EXE_MALFORMED, "Invalid PE import lookup/address table");
        int terminated = 0;
        for (size_t index = 0; index < (table_end - table) / pe->width; ++index) {
            size_t field = table + index * pe->width;
            if (index >= (iat_end - iat_offset) / pe->width)
                return exe_error(info, EXE_MALFORMED, "Truncated PE import address table");
            size_t mirror = iat_offset + index * pe->width;
            if (!pe_guard_both(guards, dir_guards, info, field, pe->width, PE_NAME) ||
                !pe_guard_both(guards, dir_guards, info, mirror, pe->width, PE_NAME)) return 0;
            uint64_t value = pe_field(pe, field), actual = pe_field(pe, mirror);
            if (!value) {
                if (!actual) terminated = 1;
                break;
            }
            /* An unbound IAT must agree with the lookup table before editing. */
            int field_editable = editable && actual == value;
            if (editable && actual != value) {
                executableRow *module_entry = &info->rows[module_row];
                if (module_entry->editable) {
                    pe_read_only(module_entry, "IAT mismatch");
                    if (!pe_guard(guards, info, module_entry->name_offset,
                                  module_entry->name_length + 1, PE_NAME)) return 0;
                }
                snprintf(info->message, sizeof(info->message), "Inconsistent import lookup/address fields are read-only");
            }
            uint64_t flag = UINT64_C(1) << (pe->width * 8 - 1);
            if (value & flag) {
                if (value & ~(flag | UINT64_C(0xffff)))
                    return exe_error(info, EXE_MALFORMED, "Reserved bits in PE import ordinal");
                row = exe_add(info, EXE_IMPORT, field, pe->width,
                              "%s!#%u", module, (unsigned)(value & 0xffff));
                if (!row) return 0;
                row->ordinal_offset = field;
                row->ordinal_width = pe->width;
                row->ordinal = (uint32_t)(value & 0xffff);
                row->ordinal_max = 0xffff;
                row->ordinal_flags = flag;
                row->mirror_offset = mirror;
                row->has_ordinal = 1;
            } else {
                char function[256];
                if (value > 0x7fffffff ||
                    !pe_string(pe, (uint32_t)value, 2, function, &name_offset, &name_length))
                    return exe_error(info, EXE_MALFORMED, "Invalid PE imported function name");
                row = exe_add(info, EXE_IMPORT, field, pe->width, "%s!%s", module, function);
                if (!row) return 0;
                row->name_offset = name_offset;
                row->name_length = name_length;
                if (!pe_guard_both(guards, dir_guards, info, name_offset - 2, 2,
                                   PE_NAME | PE_ORDINAL) ||
                    !pe_guard_both(guards, dir_guards, info, name_offset, name_length + 1,
                                   PE_ORDINAL | (field_editable ? 0 : PE_NAME))) return 0;
            }
            row->editable = field_editable;
            pe_set_address(pe, row, (uint64_t)iat + (uint64_t)index * pe->width);
            if (!field_editable) {
                pe_read_only(row, editable ? "IAT mismatch" : "bound");
                if (!pe_guard(guards, info, field, pe->width, PE_ORDINAL) ||
                    !pe_guard(guards, info, mirror, pe->width, PE_ORDINAL)) return 0;
            }
        }
        if (!terminated)
            return exe_error(info, EXE_MALFORMED, "Unterminated PE import lookup/address table");
    }
    return exe_error(info, EXE_MALFORMED, "Unterminated PE import directory");
}

/* --- Directory 13: Delay-Load Imports (ImgDelayDescr, 32 bytes each) --- */

static int pe_delay_addr_to_rva(const peView *pe, uint32_t attrs,
                                uint64_t raw, uint32_t *out_rva) {
    if (!raw) {
        *out_rva = 0;
        return 1;
    }
    if (attrs & 1u) {
        if (raw > UINT32_MAX) return 0;
        *out_rva = (uint32_t)raw;
        return 1;
    }
    if (raw < pe->image_base || raw - pe->image_base > UINT32_MAX)
        return 0;
    *out_rva = (uint32_t)(raw - pe->image_base);
    return 1;
}

static int pe_delay_import_rows(const peView *pe, size_t directory, size_t length,
                                executableInfo *info, peGuards *guards,
                                peGuards *dir_guards) {
    size_t end = directory + length;
    for (size_t desc = directory; byte_span(end, desc, 32); desc += 32) {
        uint8_t record[32];
        if (!source_read(pe->file, desc, record, sizeof(record))) return 0;
        if (!pe_guard_both(guards, dir_guards, info, desc, sizeof(record),
                           PE_NAME | PE_ORDINAL)) return 0;
        int all_zero = 1;
        for (size_t i = 0; i < sizeof(record); ++i) {
            if (record[i]) { all_zero = 0; break; }
        }
        if (all_zero)
            return 1;
        uint32_t attrs = read_le32(record);
        uint32_t name_raw = read_le32(record + 4);
        uint32_t iat_raw = read_le32(record + 12);
        uint32_t int_raw = read_le32(record + 16);
        uint32_t bound_stamp = read_le32(record + 28);
        uint32_t name_rva = 0, iat_rva = 0, int_rva = 0;
        if (!pe_delay_addr_to_rva(pe, attrs, name_raw, &name_rva) || !name_rva ||
            !pe_delay_addr_to_rva(pe, attrs, iat_raw, &iat_rva) ||
            !pe_delay_addr_to_rva(pe, attrs, int_raw, &int_rva))
            return exe_error(info, EXE_MALFORMED, "Invalid PE delay import descriptor");
        char module[256];
        size_t name_offset, name_length;
        if (!pe_string(pe, name_rva, 0, module, &name_offset, &name_length))
            return exe_error(info, EXE_MALFORMED, "Invalid PE delay imported module");
        int editable = int_rva != 0 && bound_stamp == 0;
        if (!pe_guard_both(guards, dir_guards, info, name_offset, name_length + 1,
                           PE_ORDINAL | (editable ? 0 : PE_NAME))) return 0;
        char dlabel[320];
        snprintf(dlabel, sizeof(dlabel),
                 "Field DelayImport %s grAttrs=0x%08" PRIx32, module, attrs);
        if (!pe_add_table_hex_field(pe, info, desc, 4, attrs, dlabel))
            return 0;
        snprintf(dlabel, sizeof(dlabel),
                 "Field DelayImport %s TimeDateStamp=0x%08" PRIx32, module, bound_stamp);
        if (!pe_add_table_hex_field(pe, info, desc + 28, 4, bound_stamp, dlabel))
            return 0;

        executableRow *row = exe_add(info, EXE_MODULE, desc, 32,
                                     "Module %s [delay]", module);
        if (!row) return 0;
        row->name_offset = name_offset;
        row->name_length = name_length;
        row->editable = editable;
        if (!editable)
            pe_read_only(row, "bound");

        uint32_t table_rva = int_rva ? int_rva : iat_rva;
        if (!table_rva) continue;
        size_t table, table_end;
        if (!pe_rva(pe, table_rva, pe->width, &table, &table_end))
            return exe_error(info, EXE_MALFORMED, "Invalid PE delay import name table");
        size_t iat_off = 0, iat_end = 0;
        int have_iat_map = iat_rva && iat_rva != table_rva &&
                           pe_rva(pe, iat_rva, pe->width, &iat_off, &iat_end);
        int terminated = 0;
        size_t delay_index = 0;
        for (size_t field = table; byte_span(table_end, field, pe->width);
             field += pe->width, ++delay_index) {
            if (!pe_guard_both(guards, dir_guards, info, field, pe->width,
                               PE_NAME | (editable ? 0 : PE_ORDINAL))) return 0;
            if (have_iat_map && byte_span(iat_end, iat_off + delay_index * pe->width, pe->width)) {
                if (!pe_guard_both(guards, dir_guards, info,
                                   iat_off + delay_index * pe->width, pe->width,
                                   PE_NAME | PE_ORDINAL))
                    return 0;
            }
            uint64_t value = pe_field(pe, field);
            if (!value) {
                terminated = 1;
                break;
            }
            uint64_t flag = UINT64_C(1) << (pe->width * 8 - 1);
            if (value & flag) {
                if (value & ~(flag | UINT64_C(0xffff)))
                    return exe_error(info, EXE_MALFORMED, "Reserved bits in PE delay import ordinal");
                row = exe_add(info, EXE_IMPORT, field, pe->width,
                              "%s!#%u [delay]", module, (unsigned)(value & 0xffff));
                if (!row) return 0;
                row->ordinal_offset = field;
                row->ordinal_width = pe->width;
                row->ordinal = (uint32_t)(value & 0xffff);
                row->ordinal_max = 0xffff;
                row->ordinal_flags = flag;
                row->has_ordinal = 1;
                row->editable = editable;
            } else {
                uint32_t fn_rva = 0;
                if (!pe_delay_addr_to_rva(pe, attrs, value, &fn_rva) || fn_rva > 0x7fffffffu)
                    return exe_error(info, EXE_MALFORMED, "Invalid PE delay import function RVA");
                char function[256];
                size_t fn_off, fn_len;
                if (!pe_string(pe, fn_rva, 2, function, &fn_off, &fn_len))
                    return exe_error(info, EXE_MALFORMED, "Invalid PE delay imported function name");
                if (!pe_guard_both(guards, dir_guards, info, fn_off - 2, 2,
                                   PE_NAME | PE_ORDINAL) ||
                    !pe_guard_both(guards, dir_guards, info, fn_off, fn_len + 1,
                                   PE_ORDINAL | (editable ? 0 : PE_NAME))) return 0;
                row = exe_add(info, EXE_IMPORT, field, pe->width,
                              "%s!%s [delay]", module, function);
                if (!row) return 0;
                row->name_offset = fn_off;
                row->name_length = fn_len;
                row->editable = editable;
            }
            if (!editable)
                pe_read_only(row, "bound");
            if (iat_rva)
                pe_set_address(pe, row, (uint64_t)iat_rva + (uint64_t)delay_index * pe->width);
        }
        if (!terminated)
            return exe_error(info, EXE_MALFORMED, "Unterminated PE delay import name table");
    }
    return 1;
}

/* --- Directory 11: Bound Import Directory (IMAGE_BOUND_IMPORT_DESCRIPTOR) --- */

static int pe_bound_import_rows(const peView *pe, size_t bound_off, size_t bound_len,
                                executableInfo *info, peGuards *guards,
                                peGuards *dir_guards) {
    if (!pe_guard(dir_guards, info, bound_off, bound_len, PE_NAME | PE_ORDINAL))
        return 0;
    if (!exe_add(info, EXE_HEADER, bound_off, bound_len, "Bound import directory"))
        return 0;

    size_t rel = 0, desc_end_rel = 0;
    int terminated = 0;
    while (byte_span(bound_len, rel, 8)) {
        uint8_t rec[8];
        if (!source_read(pe->file, bound_off + rel, rec, sizeof(rec)))
            return 0;
        int zero = 1;
        for (size_t k = 0; k < sizeof(rec); ++k) {
            if (rec[k]) { zero = 0; break; }
        }
        if (zero) {
            terminated = 1;
            desc_end_rel = rel + 8;
            break;
        }
        uint16_t fwds = read_le16(rec + 6);
        if (!byte_span(bound_len, rel + 8, (uint64_t)fwds * 8))
            break;
        rel += 8 + (size_t)fwds * 8;
    }
    if (!terminated)
        return exe_error(info, EXE_MALFORMED, "Unterminated PE bound import directory");
    if (!pe_guard(guards, info, bound_off, desc_end_rel, PE_NAME | PE_ORDINAL))
        return 0;

    size_t first_bound_row = info->count;
    size_t cur = 0;
    while (cur + 8 < desc_end_rel) {
        uint8_t primary[8];
        if (!source_read(pe->file, bound_off + cur, primary, sizeof(primary)))
            return 0;
        uint16_t fwds = read_le16(primary + 6);
        for (size_t f = 0; f <= (size_t)fwds; ++f) {
            size_t rec_off = bound_off + cur + f * 8;
            uint8_t rec[8];
            if (!source_read(pe->file, rec_off, rec, sizeof(rec)))
                return 0;
            uint32_t ts = read_le32(rec);
            uint16_t name_rel = read_le16(rec + 4);
            char mod_name[256];
            size_t name_off = 0, name_len = 0;
            if (name_rel < desc_end_rel || name_rel >= bound_len ||
                !exe_name(pe->file, bound_off + name_rel, bound_off + bound_len, 0,
                          mod_name, &name_off, &name_len) || !name_len)
                return exe_error(info, EXE_MALFORMED, "Invalid PE bound import module name");
            /* Suffix-overlapping strings inside the bound string pool stay read-only. */
            for (size_t prev = first_bound_row; prev < info->count; ++prev) {
                const executableRow *pr = &info->rows[prev];
                if (pr->name_offset != SIZE_MAX && pr->name_offset != name_off &&
                    byte_overlap(pr->name_offset, pr->name_length + 1, name_off, name_len + 1)) {
                    if (!pe_guard(guards, info, pr->name_offset, pr->name_length + 1, PE_NAME) ||
                        !pe_guard(guards, info, name_off, name_len + 1, PE_NAME))
                        return 0;
                }
            }
            if (!pe_guard(guards, info, name_off, name_len + 1, PE_ORDINAL))
                return 0;
            executableRow *nrow = exe_add(info, EXE_HEADER, rec_off, 8,
                                          "Field BoundImport %s=%s",
                                          f ? "Forwarder" : "Module", mod_name);
            if (!nrow)
                return 0;
            nrow->name_offset = name_off;
            nrow->name_length = name_len;
            nrow->editable = 1;

            char tlabel[320];
            snprintf(tlabel, sizeof(tlabel),
                     "Field BoundImport %s%s TimeDateStamp=0x%08" PRIx32,
                     f ? "Forwarder " : "", mod_name, ts);
            if (!pe_add_table_hex_field(pe, info, rec_off, 4, ts, tlabel))
                return 0;
        }
        cur += 8 + (size_t)fwds * 8;
    }
    return 1;
}

/* --- Directory 0: Export Table --- */

static int pe_exports(const peView *pe, uint32_t rva, uint32_t length,
                      executableInfo *info, peGuards *guards, peGuards *dir_guards) {
    if (!rva && !length) return 1;
    size_t dir_off, dir_end;
    if (!rva || length < 40 || !pe_rva(pe, rva, length, &dir_off, &dir_end))
        return exe_error(info, EXE_MALFORMED, "Invalid PE export directory span");
    if (!pe_guard(dir_guards, info, dir_off, length, PE_NAME | PE_ORDINAL) ||
        !pe_guard(guards, info, dir_off, 40, PE_NAME | PE_ORDINAL))
        return 0;

    uint8_t hdr[40];
    if (!source_read(pe->file, dir_off, hdr, sizeof(hdr))) return 0;
    uint32_t exp_stamp = read_le32(hdr + 4);
    uint32_t dll_rva = read_le32(hdr + 12);
    uint32_t ordinal_base = read_le32(hdr + 16);
    uint32_t num_funcs = read_le32(hdr + 20);
    uint32_t num_names = read_le32(hdr + 24);
    uint32_t funcs_rva = read_le32(hdr + 28);
    uint32_t names_rva = read_le32(hdr + 32);
    uint32_t ords_rva = read_le32(hdr + 36);

    if (num_funcs > PE_EXPORT_LIMIT || num_names > PE_EXPORT_LIMIT)
        return exe_error(info, EXE_LIMIT, "PE export table exceeds browser limit (65536)");

    char elabel[128];
    snprintf(elabel, sizeof(elabel), "Field Export TimeDateStamp=0x%08" PRIx32, exp_stamp);
    if (!pe_add_table_hex_field(pe, info, dir_off + 4, 4, exp_stamp, elabel))
        return 0;
    snprintf(elabel, sizeof(elabel), "Field Export OrdinalBase=0x%08" PRIx32, ordinal_base);
    if (!pe_add_table_hex_field(pe, info, dir_off + 16, 4, ordinal_base, elabel))
        return 0;

    char dll[256] = "";
    if (dll_rva) {
        size_t dll_off, dll_len;
        if (!pe_string(pe, dll_rva, 0, dll, &dll_off, &dll_len))
            return exe_error(info, EXE_MALFORMED, "Invalid PE export DLL name");
        if (!pe_guard_both(guards, dir_guards, info, dll_off, dll_len + 1,
                           PE_NAME | PE_ORDINAL)) return 0;
    }

    size_t funcs_off = 0, funcs_end = 0;
    size_t names_off = 0, names_end = 0;
    size_t ords_off = 0, ords_end = 0;
    if (num_funcs) {
        if (!funcs_rva || !pe_rva(pe, funcs_rva, (size_t)num_funcs * 4, &funcs_off, &funcs_end))
            return exe_error(info, EXE_MALFORMED, "Invalid PE export address table");
        if (!pe_guard_both(guards, dir_guards, info, funcs_off, (size_t)num_funcs * 4,
                           PE_NAME | PE_ORDINAL)) return 0;
    }
    if (num_names) {
        if (!names_rva || !ords_rva ||
            !pe_rva(pe, names_rva, (size_t)num_names * 4, &names_off, &names_end) ||
            !pe_rva(pe, ords_rva, (size_t)num_names * 2, &ords_off, &ords_end))
            return exe_error(info, EXE_MALFORMED, "Invalid PE export name/ordinal table");
        if (!pe_guard_both(guards, dir_guards, info, names_off, (size_t)num_names * 4,
                           PE_NAME | PE_ORDINAL) ||
            !pe_guard_both(guards, dir_guards, info, ords_off, (size_t)num_names * 2,
                           PE_NAME | PE_ORDINAL)) return 0;
    }

    uint8_t *named_slots = num_funcs ? calloc(num_funcs, 1) : NULL;
    if (num_funcs && !named_slots)
        return exe_error(info, EXE_LIMIT, "Not enough memory for PE export table");

    const char *prefix = dll[0] ? dll : "";
    const char *sep = dll[0] ? "!" : "";
    int ok = 1;
    size_t first_export_row = info->count;

    for (uint32_t i = 0; ok && i < num_names; ++i) {
        uint16_t ord_idx = source_le16(pe->file, ords_off + (size_t)i * 2);
        if (ord_idx >= num_funcs) {
            ok = exe_error(info, EXE_MALFORMED, "PE export ordinal index out of range");
            break;
        }
        uint32_t sym_rva = source_le32(pe->file, names_off + (size_t)i * 4);
        char sym[256];
        size_t sym_off, sym_len;
        if (!pe_string(pe, sym_rva, 0, sym, &sym_off, &sym_len)) {
            ok = exe_error(info, EXE_MALFORMED, "Invalid PE exported symbol name");
            break;
        }
        for (size_t prev = first_export_row; prev < info->count; ++prev) {
            const executableRow *pr = &info->rows[prev];
            if (pr->kind == EXE_EXPORT && pr->name_offset != SIZE_MAX &&
                pr->name_offset != sym_off &&
                byte_overlap(pr->name_offset, pr->name_length + 1, sym_off, sym_len + 1)) {
                if (!pe_guard(guards, info, pr->name_offset, pr->name_length + 1, PE_NAME) ||
                    !pe_guard(guards, info, sym_off, sym_len + 1, PE_NAME)) {
                    ok = 0;
                    break;
                }
            }
        }
        if (!ok || !pe_guard_both(guards, dir_guards, info, sym_off, sym_len + 1, PE_ORDINAL)) {
            ok = 0;
            break;
        }
        named_slots[ord_idx] = 1;
        size_t eat_entry = funcs_off + (size_t)ord_idx * 4;
        uint32_t func_rva = source_le32(pe->file, eat_entry);
        if (ord_idx > UINT32_MAX - ordinal_base) {
            ok = exe_error(info, EXE_MALFORMED, "PE export ordinal overflow");
            break;
        }
        uint32_t ordinal = ordinal_base + ord_idx;
        char undec[256];
        int has_undec = executable_undecorate_msvc(sym, undec, sizeof(undec));

        int forwarded = func_rva >= rva && (uint64_t)(func_rva - rva) < length;
        executableRow *row = NULL;
        if (forwarded) {
            char fwd[256];
            size_t fwd_off, fwd_len;
            if (!pe_string(pe, func_rva, 0, fwd, &fwd_off, &fwd_len)) {
                ok = exe_error(info, EXE_MALFORMED, "Invalid PE export forwarder string");
                break;
            }
            if (!pe_guard_both(guards, dir_guards, info, fwd_off, fwd_len + 1,
                               PE_NAME | PE_ORDINAL)) {
                ok = 0;
                break;
            }
            if (has_undec) {
                row = exe_add(info, EXE_EXPORT, fwd_off, fwd_len,
                              "%s%s%s [%s] -> %s (#%" PRIu32 " RVA=%08x)",
                              prefix, sep, sym, undec, fwd, ordinal, func_rva);
            } else {
                row = exe_add(info, EXE_EXPORT, fwd_off, fwd_len,
                              "%s%s%s -> %s (#%" PRIu32 " RVA=%08x)",
                              prefix, sep, sym, fwd, ordinal, func_rva);
            }
        } else {
            size_t code_off = eat_entry, code_end = 0;
            if (func_rva && pe_rva(pe, func_rva, 1, &code_off, &code_end)) {
                /* Mapped to file offset of exported target. */
            } else {
                code_off = eat_entry;
            }
            if (has_undec) {
                row = exe_add(info, EXE_EXPORT, code_off, 4,
                              "%s%s%s [%s] (#%" PRIu32 " RVA=%08x)",
                              prefix, sep, sym, undec, ordinal, func_rva);
            } else {
                row = exe_add(info, EXE_EXPORT, code_off, 4,
                              "%s%s%s (#%" PRIu32 " RVA=%08x)",
                              prefix, sep, sym, ordinal, func_rva);
            }
        }
        if (!row) { ok = 0; break; }
        row->rva = func_rva;
        if (!forwarded && func_rva)
            pe_set_address(pe, row, pe_code_rva(pe, func_rva));
        row->ordinal = ordinal;
        row->has_ordinal = 1;
        row->name_offset = sym_off;
        row->name_length = sym_len;
        row->editable = 1;
    }

    for (uint32_t j = 0; ok && j < num_funcs; ++j) {
        if (named_slots[j]) continue;
        size_t eat_entry = funcs_off + (size_t)j * 4;
        uint32_t func_rva = source_le32(pe->file, eat_entry);
        if (!func_rva) continue;
        if (j > UINT32_MAX - ordinal_base) {
            ok = exe_error(info, EXE_MALFORMED, "PE export ordinal overflow");
            break;
        }
        uint32_t ordinal = ordinal_base + j;
        int forwarded = func_rva >= rva && (uint64_t)(func_rva - rva) < length;
        executableRow *row = NULL;
        if (forwarded) {
            char fwd[256];
            size_t fwd_off, fwd_len;
            if (!pe_string(pe, func_rva, 0, fwd, &fwd_off, &fwd_len)) {
                ok = exe_error(info, EXE_MALFORMED, "Invalid PE export forwarder string");
                break;
            }
            row = exe_add(info, EXE_EXPORT, fwd_off, fwd_len,
                          "%s%s#%" PRIu32 " -> %s (RVA=%08x)",
                          prefix, sep, ordinal, fwd, func_rva);
        } else {
            size_t code_off = eat_entry, code_end = 0;
            if (!pe_rva(pe, func_rva, 1, &code_off, &code_end))
                code_off = eat_entry;
            row = exe_add(info, EXE_EXPORT, code_off, 4,
                          "%s%s#%" PRIu32 " (RVA=%08x)",
                          prefix, sep, ordinal, func_rva);
        }
        if (!row) { ok = 0; break; }
        row->rva = func_rva;
        if (!forwarded && func_rva)
            pe_set_address(pe, row, pe_code_rva(pe, func_rva));
        row->ordinal = ordinal;
        row->has_ordinal = 1;
        row->editable = 0;
    }

    free(named_slots);
    return ok;
}

/* --- Directory 2: Resource Table (.rsrc, bounded 3-level tree) --- */

static const char *pe_rsrc_type_name(uint32_t id, char buf[24]) {
    switch (id) {
        case 1:  return "RT_CURSOR";
        case 2:  return "RT_BITMAP";
        case 3:  return "RT_ICON";
        case 4:  return "RT_MENU";
        case 5:  return "RT_DIALOG";
        case 6:  return "RT_STRING";
        case 7:  return "RT_FONTDIR";
        case 8:  return "RT_FONT";
        case 9:  return "RT_ACCELERATOR";
        case 10: return "RT_RCDATA";
        case 11: return "RT_MESSAGETABLE";
        case 12: return "RT_GROUP_CURSOR";
        case 14: return "RT_GROUP_ICON";
        case 16: return "RT_VERSION";
        case 17: return "RT_DLGINCLUDE";
        case 19: return "RT_PLUGPLAY";
        case 20: return "RT_VXD";
        case 21: return "RT_ANICURSOR";
        case 22: return "RT_ANIICON";
        case 23: return "RT_HTML";
        case 24: return "RT_MANIFEST";
        default:
            snprintf(buf, 24, "#%" PRIu32, id);
            return buf;
    }
}

static int pe_rsrc_label(const peView *pe, size_t rsrc_off, size_t rsrc_len,
                         uint32_t name_field, unsigned depth,
                         char out[64]) {
    if (name_field & UINT32_C(0x80000000)) {
        uint32_t rel = name_field & UINT32_C(0x7fffffff);
        if (!byte_span(rsrc_len, rel, 2)) return 0;
        uint16_t chars = source_le16(pe->file, rsrc_off + rel);
        if (!byte_span(rsrc_len, (uint64_t)rel + 2, (uint64_t)chars * 2)) return 0;
        size_t take = chars < 63 ? chars : 63;
        for (size_t i = 0; i < take; ++i) {
            uint16_t ch = source_le16(pe->file, rsrc_off + rel + 2 + i * 2);
            out[i] = (ch >= 32 && ch < 127) ? (char)ch : '?';
        }
        out[take] = '\0';
        return 1;
    }
    if (depth == 0) {
        char tmp[24];
        snprintf(out, 64, "%s", pe_rsrc_type_name(name_field, tmp));
    } else if (depth == 1) {
        snprintf(out, 64, "#%" PRIu32, name_field);
    } else {
        snprintf(out, 64, "%04" PRIx32, name_field);
    }
    return 1;
}

static int pe_rsrc_walk(const peView *pe, size_t rsrc_off, size_t rsrc_len,
                        size_t dir_rel, unsigned depth, char path[3][64],
                        size_t *visited, executableInfo *info) {
    if (depth >= 3)
        return exe_error(info, EXE_MALFORMED, "PE resource directory exceeds max depth (3)");
    if (!byte_span(rsrc_len, dir_rel, 16))
        return exe_error(info, EXE_MALFORMED, "Truncated PE resource directory");
    uint8_t hdr[16];
    if (!source_read(pe->file, rsrc_off + dir_rel, hdr, sizeof(hdr))) return 0;
    size_t num_named = read_le16(hdr + 12);
    size_t num_id = read_le16(hdr + 14);
    size_t total = num_named + num_id;
    if (!byte_span(rsrc_len, dir_rel + 16, total * 8))
        return exe_error(info, EXE_MALFORMED, "Truncated PE resource directory entries");

    for (size_t i = 0; i < total; ++i) {
        if (++(*visited) > PE_RSRC_LIMIT)
            return exe_error(info, EXE_LIMIT, "PE resource table entry limit reached (16384)");
        uint8_t ent[8];
        if (!source_read(pe->file, rsrc_off + dir_rel + 16 + i * 8, ent, sizeof(ent))) return 0;
        uint32_t name_field = read_le32(ent);
        uint32_t data_field = read_le32(ent + 4);
        if (!pe_rsrc_label(pe, rsrc_off, rsrc_len, name_field, depth, path[depth]))
            return exe_error(info, EXE_MALFORMED, "Invalid PE resource entry name");

        if (data_field & UINT32_C(0x80000000)) {
            if (depth + 1 >= 3)
                return exe_error(info, EXE_MALFORMED, "PE resource directory exceeds max depth (3)");
            uint32_t child_rel = data_field & UINT32_C(0x7fffffff);
            if (!pe_rsrc_walk(pe, rsrc_off, rsrc_len, child_rel, depth + 1,
                              path, visited, info))
                return 0;
        } else {
            if (!byte_span(rsrc_len, data_field, 16))
                return exe_error(info, EXE_MALFORMED, "Invalid PE resource data entry");
            uint8_t leaf[16];
            if (!source_read(pe->file, rsrc_off + data_field, leaf, sizeof(leaf))) return 0;
            uint32_t data_rva = read_le32(leaf);
            uint32_t data_size = read_le32(leaf + 4);
            uint32_t codepage = read_le32(leaf + 8);
            size_t file_off = rsrc_off + data_field, file_end = 0;
            if (data_size) {
                if (!pe_rva(pe, data_rva, data_size, &file_off, &file_end))
                    return exe_error(info, EXE_MALFORMED, "Invalid PE resource data span");
            } else if (data_rva) {
                if (!pe_rva(pe, data_rva, 0, &file_off, &file_end))
                    file_off = rsrc_off + data_field;
            }
            const char *lvl0 = path[0][0] ? path[0] : "-";
            const char *lvl1 = depth >= 1 && path[1][0] ? path[1] : "-";
            const char *lvl2 = depth >= 2 && path[2][0] ? path[2] : "-";
            executableRow *row = exe_add(info, EXE_RESOURCE, file_off, data_size,
                                         "%s / %s / lang=%s RVA=%08x size=%" PRIu32,
                                         lvl0, lvl1, lvl2, data_rva, data_size);
            if (!row) return 0;
            row->rva = data_rva;
            row->extra_rva = codepage;
            row->editable = 0;
        }
    }
    return 1;
}

static int pe_resources(const peView *pe, uint32_t rva, uint32_t length,
                        executableInfo *info, peGuards *guards, peGuards *dir_guards) {
    if (!rva && !length) return 1;
    size_t rsrc_off, rsrc_end;
    if (!rva || length < 16 || !pe_rva(pe, rva, length, &rsrc_off, &rsrc_end))
        return exe_error(info, EXE_MALFORMED, "Invalid PE resource directory span");
    if (!pe_guard_both(guards, dir_guards, info, rsrc_off, length, PE_NAME | PE_ORDINAL)) return 0;
    char path[3][64];
    memset(path, 0, sizeof(path));
    size_t visited = 0;
    return pe_rsrc_walk(pe, rsrc_off, length, 0, 0, path, &visited, info);
}

/* --- Directory 3: Exception Table (.pdata RUNTIME_FUNCTION) --- */

/* Bytes in a record: x64 and Itanium give begin, end and unwind addresses, ARM only
   begin and unwind data. Zero for machines with other layouts. */
static uint32_t pe_exception_size(uint16_t machine) {
    switch (machine) {
        case 0x8664: case 0xa641: case 0x0200:
            return 12;
        case 0x01c4: case 0xaa64:
            return 8;
        default:
            return 0;
    }
}

/* Length of an ARM function. The low two bits of unwind say whether it holds the
   length itself, or is the address of a record that does. */
static uint32_t pe_arm_function_length(const peView *pe, uint32_t unwind) {
    uint32_t unit = pe->machine == 0xaa64 ? 4 : 2;
    if (unwind & 3u)
        return (unwind >> 2 & 0x7ffu) * unit;
    size_t record = 0, end = 0;
    if (!unwind || !pe_rva(pe, unwind, 4, &record, &end))
        return 0;
    return (source_le32(pe->file, record) & 0x3ffffu) * unit;
}

static int pe_exceptions(const peView *pe, uint32_t rva, uint32_t length,
                         executableInfo *info, peGuards *guards, peGuards *dir_guards) {
    if (!rva && !length) return 1;
    uint32_t size = pe_exception_size(pe->machine);
    if (!size)
        return exe_error(info, EXE_UNSUPPORTED,
                         "PE exception records of this machine are not supported");
    size_t pdata_off, pdata_end;
    if (!rva || length < size || (length % size) != 0 ||
        !pe_rva(pe, rva, length, &pdata_off, &pdata_end))
        return exe_error(info, EXE_MALFORMED, "Invalid PE exception directory span");
    if (!pe_guard_both(guards, dir_guards, info, pdata_off, length, PE_NAME | PE_ORDINAL)) return 0;
    size_t count = length / size;
    if (count > PE_EXCEPTION_LIMIT)
        return exe_error(info, EXE_LIMIT, "PE exception table exceeds browser limit (65536)");
    for (size_t i = 0; i < count; ++i) {
        size_t rec_off = pdata_off + i * size;
        uint8_t rec[12];
        if (!source_read(pe->file, rec_off, rec, size)) return 0;
        uint32_t begin_rva = read_le32(rec);
        uint32_t unwind_rva = read_le32(rec + size - 4);
        uint32_t end_rva = size == 12 ? read_le32(rec + 4) : 0;
        if (!begin_rva && !end_rva && !unwind_rva)
            continue;
        if (size == 8) {
            begin_rva &= ~1u;            /* Set for Thumb code. */
            uint32_t span = pe_arm_function_length(pe, unwind_rva);
            end_rva = span <= UINT32_MAX - begin_rva ? begin_rva + span : begin_rva;
        }
        if (end_rva < begin_rva)
            return exe_error(info, EXE_MALFORMED, "Invalid PE RUNTIME_FUNCTION address range");
        size_t jump_off = rec_off, span_len = size, dummy_end = 0;
        if (pe_rva(pe, begin_rva, 1, &jump_off, &dummy_end)) {
            uint32_t func_size = end_rva - begin_rva;
            if (func_size && pe_rva(pe, begin_rva, func_size, &jump_off, &dummy_end))
                span_len = func_size;
        } else {
            jump_off = rec_off;
        }
        executableRow *row = exe_add(info, EXE_EXCEPTION, jump_off, span_len,
                                     "Func RVA=%08x..%08x %s=%08x", begin_rva, end_rva,
                                     size == 8 && (unwind_rva & 3u) ? "packed" : "unwind",
                                     unwind_rva);
        if (!row) return 0;
        row->rva = begin_rva;
        row->end_rva = end_rva;
        row->extra_rva = unwind_rva;
        row->editable = 0;
    }
    return 1;
}

/* --- Directory 10: PE32+ Load Config Hybrid PE (ARM64EC / ARM64X CHPE & DVRT) --- */

static const char *pe_chpe_range_type_name(uint32_t kind) {
    switch (kind) {
        case 0: return "ARM64";
        case 1: return "ARM64EC";
        case 2: return "AMD64/x64";
        default: return "Unknown";
    }
}

static int pe_load_config_hybrid(const peView *pe, uint32_t rva, uint32_t length,
                                 executableInfo *info, peGuards *guards,
                                 peGuards *dir_guards) {
    if (pe->width != 8 || (!rva && !length))
        return 1;
    size_t lc_off = 0, lc_sec_end = 0;
    if (!rva || length < 4 || !pe_rva(pe, rva, 4, &lc_off, &lc_sec_end))
        return exe_error(info, EXE_MALFORMED, "Invalid PE load configuration directory");
    uint32_t lc_size = source_le32(pe->file, lc_off);
    size_t avail = lc_sec_end - lc_off;
    size_t eff = (lc_size >= 4 && lc_size <= avail)
        ? (size_t)lc_size : ((size_t)length <= avail ? (size_t)length : 0);
    if (!eff)
        return exe_error(info, EXE_MALFORMED, "Truncated PE load configuration directory");
    if (!pe_guard_both(guards, dir_guards, info, lc_off, eff, PE_NAME | PE_ORDINAL))
        return 0;
    if (eff < 0xd0)
        return 1;

    uint64_t dvrt_va = source_le64(pe->file, lc_off + 0xc0);
    uint64_t chpe_va = source_le64(pe->file, lc_off + 0xc8);
    uint32_t dvrt_sec_off = eff >= 0xe8 ? source_le32(pe->file, lc_off + 0xe0) : 0;
    uint16_t dvrt_sec = eff >= 0xe8 ? source_le16(pe->file, lc_off + 0xe4) : 0;
    if (!dvrt_va && !chpe_va && !dvrt_sec)
        return 1;

    if (!exe_add(info, EXE_HEADER, lc_off, eff,
                 "LoadConfig size=0x%zx CHPE=0x%" PRIx64 " DVRT=sec%u+0x%x",
                 eff, chpe_va, (unsigned)dvrt_sec, dvrt_sec_off))
        return 0;

    int has_arm64x = 0;
    if (dvrt_sec || dvrt_va) {
        size_t dvrt_off = 0, dvrt_avail = 0;
        int have_dvrt = 0;
        if (dvrt_sec) {
            if (dvrt_sec > pe->section_count)
                return exe_error(info, EXE_MALFORMED, "Invalid PE DVRT section index");
            uint8_t sec[40];
            if (!source_read(pe->file, pe->sections + (size_t)(dvrt_sec - 1) * 40,
                             sec, sizeof(sec)))
                return 0;
            uint32_t raw_size = read_le32(sec + 16);
            uint32_t raw_ptr = read_le32(sec + 20);
            if (dvrt_sec_off > raw_size || raw_size - dvrt_sec_off < 8 ||
                !byte_span(pe->file->size, (uint64_t)raw_ptr + dvrt_sec_off, 8))
                return exe_error(info, EXE_MALFORMED, "Invalid PE DVRT section offset");
            dvrt_off = (size_t)raw_ptr + dvrt_sec_off;
            dvrt_avail = (size_t)(raw_size - dvrt_sec_off);
            have_dvrt = 1;
        } else {
            size_t dvrt_end = 0;
            if (dvrt_va <= pe->image_base || dvrt_va - pe->image_base > UINT32_MAX ||
                !pe_rva(pe, (uint32_t)(dvrt_va - pe->image_base), 8, &dvrt_off, &dvrt_end))
                return exe_error(info, EXE_MALFORMED, "Invalid PE DVRT pointer");
            dvrt_avail = dvrt_end - dvrt_off;
            have_dvrt = 1;
        }
        if (have_dvrt) {
            uint8_t dhdr[8];
            if (!source_read(pe->file, dvrt_off, dhdr, sizeof(dhdr)))
                return 0;
            uint32_t ver = read_le32(dhdr);
            uint32_t tbl_size = read_le32(dhdr + 4);
            if ((ver != 1 && ver != 2) || !tbl_size || !byte_span(dvrt_avail, 8, tbl_size))
                return exe_error(info, EXE_MALFORMED, "Invalid PE DVRT header");
            if (!pe_guard_both(guards, dir_guards, info, dvrt_off, 8 + (size_t)tbl_size,
                               PE_NAME | PE_ORDINAL))
                return 0;
            size_t cur = dvrt_off + 8;
            size_t end = cur + tbl_size;
            size_t entry_count = 0;
            size_t arm64x_off = 0, arm64x_len = 0;
            while (cur < end && entry_count < 256) {
                size_t step = 0;
                uint64_t sym = 0;
                if (ver == 1) {
                    uint8_t ent[12];
                    if (!byte_span(end, cur, sizeof(ent)) ||
                        !source_read(pe->file, cur, ent, sizeof(ent)))
                        return exe_error(info, EXE_MALFORMED, "Truncated PE DVRT v1 entry");
                    sym = read_le64(ent);
                    uint32_t reloc_sz = read_le32(ent + 8);
                    if (!byte_span(end, cur + sizeof(ent), reloc_sz))
                        return exe_error(info, EXE_MALFORMED, "PE DVRT v1 entry exceeds table");
                    step = sizeof(ent) + (size_t)reloc_sz;
                } else {
                    uint8_t ent[24];
                    if (!byte_span(end, cur, sizeof(ent)) ||
                        !source_read(pe->file, cur, ent, sizeof(ent)))
                        return exe_error(info, EXE_MALFORMED, "Truncated PE DVRT v2 entry");
                    uint32_t hdr_sz = read_le32(ent);
                    uint32_t fixup_sz = read_le32(ent + 4);
                    sym = read_le64(ent + 8);
                    if (hdr_sz < sizeof(ent) || !byte_span(end, cur, hdr_sz) ||
                        !byte_span(end, cur + hdr_sz, fixup_sz))
                        return exe_error(info, EXE_MALFORMED, "PE DVRT v2 entry exceeds table");
                    step = (size_t)hdr_sz + (size_t)fixup_sz;
                }
                if (sym == 6u) {
                    has_arm64x = 1;
                    arm64x_off = cur;
                    arm64x_len = step;
                }
                cur += step;
                entry_count++;
            }
            if (!exe_add(info, EXE_HEADER, dvrt_off, 8 + (size_t)tbl_size,
                         "DVRT v%u size=0x%x entries=%zu%s",
                         ver, tbl_size, entry_count, has_arm64x ? " [ARM64X]" : ""))
                return 0;
            if (has_arm64x) {
                if (!exe_add(info, EXE_REGION, arm64x_off, arm64x_len,
                             "ARM64X Dynamic Relocation (symbol=6) size=0x%zx", arm64x_len))
                    return 0;
                snprintf(info->format, sizeof(info->format), "PE32+ (ARM64X)");
            }
        }
    }

    if (chpe_va) {
        if (chpe_va <= pe->image_base || chpe_va - pe->image_base > UINT32_MAX)
            return exe_error(info, EXE_MALFORMED, "Invalid PE CHPE metadata pointer");
        uint32_t chpe_rva = (uint32_t)(chpe_va - pe->image_base);
        size_t chpe_off = 0, chpe_sec_end = 0;
        if (!pe_rva(pe, chpe_rva, 0x50, &chpe_off, &chpe_sec_end))
            return exe_error(info, EXE_MALFORMED, "Invalid PE CHPE metadata span");
        uint8_t meta[0x50];
        if (!source_read(pe->file, chpe_off, meta, sizeof(meta)))
            return 0;
        uint32_t ver = read_le32(meta + 0x00);
        uint32_t code_map_rva = read_le32(meta + 0x04);
        uint32_t code_map_count = read_le32(meta + 0x08);
        uint32_t ranges_ep_rva = read_le32(meta + 0x0c);
        uint32_t redir_rva = read_le32(meta + 0x10);
        uint32_t alt_entry_rva = read_le32(meta + 0x28);
        uint32_t aux_iat_rva = read_le32(meta + 0x2c);
        uint32_t ranges_ep_count = read_le32(meta + 0x30);
        uint32_t redir_count = read_le32(meta + 0x34);
        uint32_t extra_rfe_rva = read_le32(meta + 0x40);
        uint32_t extra_rfe_size = read_le32(meta + 0x44);
        if (ver < 1 || ver > 2)
            return exe_error(info, EXE_MALFORMED, "Unsupported PE CHPE metadata version");
        size_t meta_len = (ver >= 2 && chpe_sec_end - chpe_off >= 0x5c) ? 0x5c : 0x50;
        if (!pe_guard_both(guards, dir_guards, info, chpe_off, meta_len, PE_NAME | PE_ORDINAL))
            return 0;
        if (!has_arm64x && strcmp(info->format, "PE32+ (ARM64X)") != 0)
            snprintf(info->format, sizeof(info->format), "PE32+ (ARM64EC)");
        if (!exe_add(info, EXE_HEADER, chpe_off, meta_len,
                     "CHPE/ARM64EC Metadata v%u CodeMap=%u AltEntry=0x%08x AuxIAT=0x%08x Redir=%u",
                     ver, code_map_count, alt_entry_rva, aux_iat_rva, redir_count))
            return 0;
        if (alt_entry_rva) {
            size_t alt_off = chpe_off + 0x28, dummy_end = 0;
            if (!pe_rva(pe, alt_entry_rva, 1, &alt_off, &dummy_end))
                alt_off = chpe_off + 0x28;
            if (!exe_add(info, EXE_HEADER, alt_off, 4,
                         "CHPE AlternateEntryPoint RVA=%08x", alt_entry_rva))
                return 0;
        }
        if (code_map_count) {
            if (code_map_count > 4096)
                return exe_error(info, EXE_LIMIT, "PE CHPE CodeMap exceeds browser limit (4096)");
            size_t cm_off = 0, cm_end = 0;
            size_t cm_bytes = (size_t)code_map_count * 8;
            if (!code_map_rva || !pe_rva(pe, code_map_rva, cm_bytes, &cm_off, &cm_end))
                return exe_error(info, EXE_MALFORMED, "Invalid PE CHPE CodeMap span");
            if (!pe_guard_both(guards, dir_guards, info, cm_off, cm_bytes, PE_NAME | PE_ORDINAL))
                return 0;
            for (uint32_t i = 0; i < code_map_count; ++i) {
                uint8_t ent[8];
                size_t ent_off = cm_off + (size_t)i * 8;
                if (!source_read(pe->file, ent_off, ent, sizeof(ent)))
                    return 0;
                uint32_t raw_start = read_le32(ent);
                uint32_t range_len = read_le32(ent + 4);
                uint32_t range_type = raw_start & 3u;
                uint32_t range_rva = raw_start & ~3u;
                size_t jump_off = ent_off, dummy_end = 0;
                if (range_rva && pe_rva(pe, range_rva, range_len ? range_len : 1,
                                        &jump_off, &dummy_end)) {
                    /* Resolved to mapped code range file offset. */
                } else {
                    jump_off = ent_off;
                }
                uint64_t end_rva64 = (uint64_t)range_rva + range_len;
                if (!exe_add(info, EXE_REGION, jump_off, range_len ? range_len : 8,
                             "CHPE CodeRange [%s] RVA=%08x..%08" PRIx64 " size=0x%x",
                             pe_chpe_range_type_name(range_type),
                             range_rva, end_rva64, range_len))
                    return 0;
            }
        }
        if (redir_rva && redir_count) {
            if (redir_count > 4096)
                return exe_error(info, EXE_LIMIT, "PE CHPE Redirection table exceeds limit (4096)");
            size_t rd_off = 0, rd_end = 0;
            size_t rd_bytes = (size_t)redir_count * 8;
            if (!pe_rva(pe, redir_rva, rd_bytes, &rd_off, &rd_end))
                return exe_error(info, EXE_MALFORMED, "Invalid PE CHPE Redirection table span");
            if (!pe_guard_both(guards, dir_guards, info, rd_off, rd_bytes, PE_NAME | PE_ORDINAL))
                return 0;
            if (!exe_add(info, EXE_HEADER, rd_off, rd_bytes,
                         "CHPE RedirectionMetadata RVA=%08x count=%u", redir_rva, redir_count))
                return 0;
        }
        if (extra_rfe_rva && extra_rfe_size) {
            size_t er_off = 0, er_end = 0;
            if (!pe_rva(pe, extra_rfe_rva, extra_rfe_size, &er_off, &er_end))
                return exe_error(info, EXE_MALFORMED, "Invalid PE CHPE ExtraRFETable span");
            if (!pe_guard_both(guards, dir_guards, info, er_off, extra_rfe_size,
                               PE_NAME | PE_ORDINAL))
                return 0;
            if (!exe_add(info, EXE_HEADER, er_off, extra_rfe_size,
                         "CHPE ExtraRFETable RVA=%08x size=0x%x", extra_rfe_rva, extra_rfe_size))
                return 0;
        }
        if (ranges_ep_rva && ranges_ep_count) {
            if (ranges_ep_count > 4096)
                return exe_error(info, EXE_LIMIT, "PE CHPE entry range table exceeds limit (4096)");
            size_t ep_off = 0, ep_end = 0;
            size_t ep_bytes = (size_t)ranges_ep_count * 12;
            if (!pe_rva(pe, ranges_ep_rva, ep_bytes, &ep_off, &ep_end))
                return exe_error(info, EXE_MALFORMED, "Invalid PE CHPE CodeRangesToEntryPoints span");
            if (!pe_guard_both(guards, dir_guards, info, ep_off, ep_bytes, PE_NAME | PE_ORDINAL))
                return 0;
            if (!exe_add(info, EXE_HEADER, ep_off, ep_bytes,
                         "CHPE CodeRangesToEntryPoints RVA=%08x count=%u",
                         ranges_ep_rva, ranges_ep_count))
                return 0;
        }
    }
    return 1;
}

/* --- Structured editable fixed-width PE header & section fields --- */

static const char *pe_directory_name(uint32_t dir_idx, char buf[16]) {
    static const char *const names[16] = {
        "Export", "Import", "Resource", "Exception",
        "Certificate", "BaseReloc", "Debug", "Architecture",
        "GlobalPtr", "TLS", "LoadConfig", "BoundImport",
        "IAT", "DelayImport", "CLR", "Reserved"
    };
    if (dir_idx < 16)
        return names[dir_idx];
    snprintf(buf, 16, "Dir%" PRIu32, dir_idx);
    return buf;
}

static int pe_add_hex_field(executableInfo *info, const peGuards *dir_guards,
                            size_t field_off, unsigned width, uint64_t value,
                            const char *label) {
    int overlap = pe_guarded(dir_guards, field_off, width, PE_ORDINAL);
    executableRow *row = exe_add(info, EXE_HEADER, field_off, width, "%s%s",
                                 label, overlap ? " [metadata overlap/read-only]" : "");
    if (!row) return 0;
    row->ordinal_offset = field_off;
    row->ordinal_width = width;
    row->field_value = value;
    row->field_max = width == 8 ? UINT64_MAX
                   : width == 4 ? UINT32_MAX
                   : width == 2 ? UINT16_MAX : UINT8_MAX;
    row->is_hex_field = 1;
    row->editable = !overlap;
    return 1;
}

static int pe_editable_fields(const peView *pe, size_t dir_table, uint32_t directories,
                              const peGuards *dir_guards, executableInfo *info) {
    char label[128], utc[28];

    uint16_t coff_chars = source_le16(pe->file, pe->header + 22);
    snprintf(label, sizeof(label), "Field Characteristics=0x%04x", (unsigned)coff_chars);
    if (!pe_add_hex_field(info, dir_guards, pe->header + 22, 2, coff_chars, label))
        return 0;

    uint32_t entry_rva = source_le32(pe->file, pe->optional + 16);
    snprintf(label, sizeof(label), "Field AddressOfEntryPoint=0x%08" PRIx32, entry_rva);
    if (!pe_add_hex_field(info, dir_guards, pe->optional + 16, 4, entry_rva, label))
        return 0;

    size_t imgbase_off = pe->optional + (pe->width == 8 ? 24 : 28);
    if (pe->width == 8)
        snprintf(label, sizeof(label), "Field ImageBase=0x%016" PRIx64, pe->image_base);
    else
        snprintf(label, sizeof(label), "Field ImageBase=0x%08" PRIx64, pe->image_base);
    if (!pe_add_hex_field(info, dir_guards, imgbase_off, pe->width, pe->image_base, label))
        return 0;

    executable_format_utc(pe->timestamp, utc);
    snprintf(label, sizeof(label), "Field TimeDateStamp=0x%08" PRIx32 " (%s)", pe->timestamp, utc);
    if (!pe_add_hex_field(info, dir_guards, pe->header + 8, 4, pe->timestamp, label))
        return 0;

    uint32_t sec_align = source_le32(pe->file, pe->optional + 32);
    snprintf(label, sizeof(label), "Field SectionAlignment=0x%08" PRIx32, sec_align);
    if (!pe_add_hex_field(info, dir_guards, pe->optional + 32, 4, sec_align, label))
        return 0;

    uint32_t file_align = source_le32(pe->file, pe->optional + 36);
    snprintf(label, sizeof(label), "Field FileAlignment=0x%08" PRIx32, file_align);
    if (!pe_add_hex_field(info, dir_guards, pe->optional + 36, 4, file_align, label))
        return 0;

    uint32_t size_of_image = source_le32(pe->file, pe->optional + 56);
    snprintf(label, sizeof(label), "Field SizeOfImage=0x%08" PRIx32, size_of_image);
    if (!pe_add_hex_field(info, dir_guards, pe->optional + 56, 4, size_of_image, label))
        return 0;

    uint32_t size_of_headers = source_le32(pe->file, pe->optional + 60);
    snprintf(label, sizeof(label), "Field SizeOfHeaders=0x%08" PRIx32, size_of_headers);
    if (!pe_add_hex_field(info, dir_guards, pe->optional + 60, 4, size_of_headers, label))
        return 0;

    uint32_t checksum = source_le32(pe->file, pe->optional + 64);
    snprintf(label, sizeof(label), "Field CheckSum=0x%08" PRIx32, checksum);
    if (!pe_add_hex_field(info, dir_guards, pe->optional + 64, 4, checksum, label))
        return 0;

    uint16_t subsystem = source_le16(pe->file, pe->optional + 68);
    snprintf(label, sizeof(label), "Field Subsystem=0x%04x", (unsigned)subsystem);
    if (!pe_add_hex_field(info, dir_guards, pe->optional + 68, 2, subsystem, label))
        return 0;

    uint16_t dll_chars = source_le16(pe->file, pe->optional + 70);
    snprintf(label, sizeof(label), "Field DllCharacteristics=0x%04x", (unsigned)dll_chars);
    if (!pe_add_hex_field(info, dir_guards, pe->optional + 70, 2, dll_chars, label))
        return 0;

    for (uint32_t i = 0; i < directories; ++i) {
        size_t entry_off = dir_table + (size_t)i * 8;
        uint32_t d_rva = source_le32(pe->file, entry_off);
        uint32_t d_size = source_le32(pe->file, entry_off + 4);
        if (!d_rva && !d_size)
            continue;
        char dbuf[16];
        const char *dname = pe_directory_name(i, dbuf);
        snprintf(label, sizeof(label), "Field Dir[%" PRIu32 "] %s RVA=0x%08" PRIx32,
                 i, dname, d_rva);
        if (!pe_add_hex_field(info, dir_guards, entry_off, 4, d_rva, label))
            return 0;
        snprintf(label, sizeof(label), "Field Dir[%" PRIu32 "] %s Size=0x%08" PRIx32,
                 i, dname, d_size);
        if (!pe_add_hex_field(info, dir_guards, entry_off + 4, 4, d_size, label))
            return 0;
    }

    for (size_t i = 0; i < pe->section_count; ++i) {
        size_t sec_off = pe->sections + i * 40;
        uint8_t sec[40];
        if (!source_read(pe->file, sec_off, sec, sizeof(sec))) return 0;
        char name[9];
        memcpy(name, sec, 8);
        name[8] = '\0';
        uint32_t vsize = read_le32(sec + 8);
        uint32_t va = read_le32(sec + 12);
        uint32_t raw_size = read_le32(sec + 16);
        uint32_t raw_ptr = read_le32(sec + 20);
        uint32_t flags = read_le32(sec + 36);

        snprintf(label, sizeof(label), "Field %s VirtualSize=0x%08" PRIx32, name, vsize);
        if (!pe_add_hex_field(info, dir_guards, sec_off + 8, 4, vsize, label)) return 0;
        snprintf(label, sizeof(label), "Field %s VirtualAddress=0x%08" PRIx32, name, va);
        if (!pe_add_hex_field(info, dir_guards, sec_off + 12, 4, va, label)) return 0;
        snprintf(label, sizeof(label), "Field %s SizeOfRawData=0x%08" PRIx32, name, raw_size);
        if (!pe_add_hex_field(info, dir_guards, sec_off + 16, 4, raw_size, label)) return 0;
        snprintf(label, sizeof(label), "Field %s PointerToRawData=0x%08" PRIx32, name, raw_ptr);
        if (!pe_add_hex_field(info, dir_guards, sec_off + 20, 4, raw_ptr, label)) return 0;
        snprintf(label, sizeof(label), "Field %s Characteristics=0x%08" PRIx32, name, flags);
        if (!pe_add_hex_field(info, dir_guards, sec_off + 36, 4, flags, label)) return 0;
    }
    return 1;
}

/* Record why one table could not be read, and go on with the others. The guards must
   stay complete, because edits rely on them. */
static int pe_table_problem(executableInfo *info, executableRowKind kind, size_t first_row,
                            const char *message, const peGuards *guards,
                            const peGuards *dir_guards) {
    if (info->status == EXE_OK || guards->incomplete || dir_guards->incomplete)
        return 0;
    executableProblem *problem = &info->problems[kind];
    problem->status = info->status;
    snprintf(problem->message, sizeof(problem->message), "%.*s",
             (int)sizeof(problem->message) - 1, info->message);
    /* A table that used up the rows would leave none for the header fields. */
    if (info->status == EXE_LIMIT)
        info->count = first_row;
    for (size_t i = first_row; i < info->count; ++i)
        info->rows[i].editable = 0;
    info->status = EXE_OK;
    snprintf(info->message, sizeof(info->message), "%s", message);
    return 1;
}

/* Table holds the addresses and sizes of the data directories. */
static int pe_directories(peView *pe, size_t table,
                          uint32_t directories, executableInfo *info) {
    peGuards guards = {0};
    peGuards dir_guards = {0};
    int ok = 1;
    int has_delay = 0;
    size_t delay_off = 0, delay_len = 0;

    if (info->count && info->rows[0].offset)
        ok = pe_guard(&guards, info, 0, 64, PE_NAME | PE_ORDINAL);
    for (size_t i = 0; ok && i < info->count; ++i) {
        const executableRow *row = &info->rows[i];
        if (row->kind == EXE_HEADER)
            ok = pe_guard(&guards, info, row->offset, row->length, PE_NAME | PE_ORDINAL);
    }
    if (ok)
        ok = pe_guard(&guards, info, pe->sections, pe->section_count * 40, PE_NAME | PE_ORDINAL);

    if (ok && directories > 11) {
        uint8_t bound[8];
        if (!source_read(pe->file, table + 11 * 8, bound, sizeof(bound))) {
            ok = 0;
        } else {
            uint32_t b_rva = read_le32(bound), b_len = read_le32(bound + 4);
            pe->bound = b_rva || b_len;
            if (pe->bound) {
                size_t offset, end;
                if (!b_rva || b_len < 8 || !pe_rva(pe, b_rva, b_len, &offset, &end))
                    ok = exe_error(info, EXE_MALFORMED, "Invalid PE bound import directory");
                else
                    ok = pe_bound_import_rows(pe, offset, b_len, info, &guards, &dir_guards);
            }
        }
    }
    if (ok && directories > 13) {
        uint8_t delay[8];
        if (!source_read(pe->file, table + 13 * 8, delay, sizeof(delay))) {
            ok = 0;
        } else if (read_le32(delay) || read_le32(delay + 4)) {
            uint32_t d_rva = read_le32(delay), d_len = read_le32(delay + 4);
            size_t end;
            if (d_rva && d_len && pe_rva(pe, d_rva, d_len, &delay_off, &end)) {
                has_delay = 1;
                delay_len = d_len;
                ok = (delay_len >= 32
                      ? pe_guard(&dir_guards, info, delay_off, delay_len, PE_NAME | PE_ORDINAL)
                      : pe_guard_both(&guards, &dir_guards, info, delay_off, delay_len,
                                      PE_NAME | PE_ORDINAL)) &&
                     exe_add(info, EXE_HEADER, delay_off, delay_len,
                             "Delay import directory") != NULL;
            } else {
                ok = exe_error(info, EXE_MALFORMED, "Invalid PE delay import directory");
            }
        }
    }
    if (ok && pe->bound)
        snprintf(info->message, sizeof(info->message), "Bound imports are browse-only");

    /* Standard imports (index 1). */
    if (ok && directories > 1) {
        ok = pe_import_rows(pe, source_le32(pe->file, table + 8),
                            source_le32(pe->file, table + 12), info, &guards, &dir_guards);
    }
    /* Delay-load imports (index 13). */
    if (ok && has_delay) {
        if (delay_len < 32) {
            if (!info->message[0])
                snprintf(info->message, sizeof(info->message),
                         "Standard imports shown; delay import table too short");
        } else {
            ok = pe_delay_import_rows(pe, delay_off, delay_len, info, &guards, &dir_guards);
        }
    }
    /* Tables that only show information. The last describes hybrid PE files. */
    static const struct {
        uint32_t index;
        executableRowKind kind;
        int (*parse)(const peView *pe, uint32_t rva, uint32_t length,
                     executableInfo *info, peGuards *guards, peGuards *dir_guards);
    } tables[] = {
        {0, EXE_EXPORT, pe_exports},
        {2, EXE_RESOURCE, pe_resources},
        {3, EXE_EXCEPTION, pe_exceptions},
        {10, EXE_HEADER, pe_load_config_hybrid},
    };
    for (size_t i = 0; ok && i < sizeof(tables) / sizeof(tables[0]); ++i) {
        if (directories <= tables[i].index)
            break;
        size_t entry = table + tables[i].index * 8, first_row = info->count;
        char message[sizeof(info->message)];
        memcpy(message, info->message, sizeof(message));
        ok = tables[i].parse(pe, source_le32(pe->file, entry), source_le32(pe->file, entry + 4),
                             info, &guards, &dir_guards) ||
             pe_table_problem(info, tables[i].kind, first_row, message, &guards, &dir_guards);
    }

    if (ok) {
        pe_guard_edits(&guards, info);
        pe_prepare_guards(&dir_guards);
        ok = pe_editable_fields(pe, table, directories, &dir_guards, info);
    }

    free(guards.spans);
    free(dir_guards.spans);
    return ok;
}

int exe_parse_pe(byteSource *file, size_t header, executableInfo *info) {
    snprintf(info->format, sizeof(info->format), "PE");
    peView pe;
    int wide = 0;
    size_t dir_table = 0;
    uint32_t directories = 0;
    if (!pe_init_view(file, header, &pe, &wide, &dir_table, &directories, info))
        return 0;
    const char *hybrid_tag = "";
    if (wide && pe.machine == 0xa641) {
        snprintf(info->format, sizeof(info->format), "PE32+ (ARM64EC)");
        hybrid_tag = " (ARM64EC)";
    } else if (wide && pe.machine == 0xa64e) {
        snprintf(info->format, sizeof(info->format), "PE32+ (ARM64X)");
        hybrid_tag = " (ARM64X)";
    } else {
        snprintf(info->format, sizeof(info->format), "%s", wide ? "PE32+" : "PE32");
    }
    char utc[28];
    executable_format_utc(pe.timestamp, utc);
    if (!exe_add(info, EXE_HEADER, header, 24 + pe.optional_size,
                 "%s machine=%04x%s sections=%zu entry RVA=%08x time=%s",
                 wide ? "PE32+" : "PE32", pe.machine, hybrid_tag, pe.section_count,
                 source_le32(file, pe.optional + 16), utc)) return 0;
    int ok = pe_sections(&pe, info) &&
             pe_directories(&pe, dir_table, directories, info);
    free(pe.regions);
    return ok;
}

/* --- Directory 5: PE Base Relocations (for Hex/Disasm fixup highlighting) --- */

int exe_collect_pe_fixups(byteSource *file, size_t header, executableFixups *fixups) {
    peView pe;
    int wide = 0;
    size_t dir_table = 0;
    uint32_t directories = 0;
    if (!pe_init_view(file, header, &pe, &wide, &dir_table, &directories, NULL))
        return 1;
    if (!pe_sections(&pe, NULL) || directories <= 5) {
        free(pe.regions);
        return 1;
    }
    uint32_t reloc_rva = source_le32(file, dir_table + 5 * 8);
    uint32_t reloc_size = source_le32(file, dir_table + 5 * 8 + 4);
    size_t reloc_off = 0, reloc_end = 0;
    if (!reloc_rva || !reloc_size || !pe_rva(&pe, reloc_rva, reloc_size, &reloc_off, &reloc_end)) {
        free(pe.regions);
        return 1;
    }
    size_t end = reloc_off + reloc_size;
    size_t cursor = reloc_off;
    while (byte_span(end, cursor, 8)) {
        uint8_t blk[8];
        if (!source_read(file, cursor, blk, sizeof(blk))) break;
        uint32_t page_rva = read_le32(blk);
        uint32_t block_size = read_le32(blk + 4);
        if (block_size < 8 || !byte_span(end, cursor, block_size))
            break;
        size_t entries = (block_size - 8) / 2;
        for (size_t i = 0; i < entries; ++i) {
            uint16_t word = source_le16(file, cursor + 8 + i * 2);
            unsigned type = word >> 12;
            uint32_t off12 = word & 0x0fffu;
            size_t span_len = 0;
            switch (type) {
                case 0:  continue;          /* IMAGE_REL_BASED_ABSOLUTE */
                case 1:  span_len = 2; break; /* IMAGE_REL_BASED_HIGH */
                case 2:  span_len = 2; break; /* IMAGE_REL_BASED_LOW */
                case 3:  span_len = 4; break; /* IMAGE_REL_BASED_HIGHLOW */
                case 4:  span_len = 2; if (i + 1 < entries) ++i; break; /* HIGHADJ */
                case 10: span_len = 8; break; /* IMAGE_REL_BASED_DIR64 */
                default: continue;
            }
            if ((uint64_t)page_rva + off12 > UINT32_MAX)
                continue;
            uint32_t target_rva = page_rva + off12;
            size_t file_off = 0, file_end = 0;
            if (pe_rva(&pe, target_rva, span_len, &file_off, &file_end)) {
                if (!exe_fixups_add(fixups, file_off, span_len)) {
                    free(pe.regions);
                    return 1;
                }
            }
        }
        cursor += block_size;
    }
    free(pe.regions);
    return 1;
}
