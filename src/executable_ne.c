#include "lhiew/types.h"
#include "executable_internal.h"

#include <inttypes.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* NE layout and fixup semantics:
 * https://raw.githubusercontent.com/open-watcom/open-watcom-v2/master/bld/watcom/h/exeos2.h
 * https://raw.githubusercontent.com/wine-mirror/wine/master/dlls/krnl386.exe16/ne_segment.c
 * The imported-name pool is shared by module references and name fixups.
 * A name's character bytes can be changed without moving any records. */

static int ne_name(byteSource *file, size_t pool, size_t end,
                   const uint8_t starts[8192], unsigned relative,
                   char name[256], size_t *offset, size_t *length) {
    if (relative >= end - pool || !(starts[relative / 8] & (1u << (relative % 8))))
        return 0;
    return exe_name(file, pool + relative, end, 1, name, offset, length) && *length;
}

static int ne_module_name(byteSource *file, size_t modules,
                          size_t count, unsigned index, size_t pool, size_t end,
                          const uint8_t starts[8192], char name[256],
                          size_t *offset, size_t *length) {
    if (!index || index > count) return 0;
    return ne_name(file, pool, end, starts,
                   source_le16(file, modules + (index - 1) * 2),
                   name, offset, length);
}

typedef struct neFileSpan {
    size_t start, end;
} neFileSpan;

static int ne_span_compare(const void *a, const void *b) {
    const neFileSpan *left = a, *right = b;
    return left->start < right->start ? -1 : left->start > right->start;
}

/* A relocation field must not also be another segment's code/data. Build
   one span per file-backed segment including its trailing relocation table,
   then check adjacency after sorting rather than comparing every pair. */
static int ne_segments_disjoint(byteSource *file, size_t table,
                                size_t segments, unsigned shift, size_t metadata_end,
                                neFileSpan **spans_out, size_t *span_count_out,
                                executableInfo *info) {
    *spans_out = NULL;
    *span_count_out = 0;
    if (!segments) return 1;
    neFileSpan *spans = malloc(segments * sizeof(*spans));
    if (!spans)
        return exe_error(info, EXE_LIMIT, "Cannot allocate NE segment ranges");
    size_t size = file->size, count = 0;
    for (size_t i = 0; i < segments; ++i) {
        uint8_t record[8];
        if (!source_read(file, table + i * 8, record, sizeof(record))) goto malformed;
        size_t sector = read_le16(record), length = read_le16(record + 2);
        unsigned flags = read_le16(record + 4);
        if (!sector) {
            if (flags & 0x100) goto malformed;
            continue;
        }
        if (sector > (SIZE_MAX >> shift)) goto malformed;
        size_t offset = sector << shift;
        if (!length) length = 65536;
        if (offset < metadata_end || !byte_span(size, offset, length)) goto malformed;
        size_t end = offset + length;
        if (flags & 0x100) {
            if (!byte_span(size, end, 2)) goto malformed;
            size_t relocations = source_le16(file, end);
            if (!byte_span(size, end + 2, relocations * 8)) goto malformed;
            end += 2 + relocations * 8;
        }
        spans[count++] = (neFileSpan){offset, end};
    }
    if (count > 1) qsort(spans, count, sizeof(*spans), ne_span_compare);
    for (size_t i = 1; i < count; ++i)
        if (spans[i].start < spans[i - 1].end) goto malformed;
    *spans_out = spans;
    *span_count_out = count;
    return 1;
malformed:
    free(spans);
    return exe_error(info, EXE_MALFORMED, "Invalid or overlapping NE segment/relocation spans");
}

static int ne_spans_overlap(const neFileSpan *spans, size_t count,
                            size_t start, size_t length) {
    for (size_t i = 0; i < count; ++i) {
        if (byte_overlap(spans[i].start, spans[i].end - spans[i].start, start, length))
            return 1;
    }
    return 0;
}

/* Parse NE Resident / Non-Resident Name Table exports (length-prefixed name
   followed by 16-bit ordinal; ordinal 0 is the module name/description). */
static int ne_export_table(byteSource *file, size_t start, size_t end,
                           const char *scope, size_t metadata_end,
                           const neFileSpan *seg_spans, size_t seg_span_count,
                           size_t other_start, size_t other_len,
                           size_t *consumed_out, executableInfo *info) {
    if (consumed_out) *consumed_out = 0;
    if (start >= end || end > file->size) return 1;
    size_t cursor = start;
    size_t count = 0;
    while (cursor < end && count < 65536) {
        size_t len = source_byte(file, cursor);
        if (!len) {
            cursor++;
            break;
        }
        if (!byte_span(end, cursor + 1, len + 2)) break;
        char name[256];
        if (!source_read(file, cursor + 1, name, len)) return 0;
        if (memchr(name, 0, len)) break;
        name[len] = '\0';
        uint16_t ordinal = source_le16(file, cursor + 1 + len);
        if (ordinal > 0) {
            int overlap = cursor < metadata_end ||
                          ne_spans_overlap(seg_spans, seg_span_count, cursor, 1 + len + 2) ||
                          byte_overlap(cursor, 1 + len + 2, other_start, other_len);
            executableRow *row = exe_add(info, EXE_EXPORT, cursor, 1 + len + 2,
                                         "%s (#%u %s)", name, ordinal, scope);
            if (!row) return 0;
            row->ordinal = ordinal;
            row->has_ordinal = 1;
            row->name_offset = cursor + 1;
            row->name_length = len;
            row->editable = !overlap;
        }
        cursor += 1 + len + 2;
        count++;
    }
    if (consumed_out) *consumed_out = cursor - start;
    return 1;
}

static int ne_add_hex_field(executableInfo *info, size_t offset, unsigned width,
                            uint64_t value, const char *label) {
    executableRow *row = exe_add(info, EXE_HEADER, offset, width, "%s", label);
    if (!row)
        return 0;
    row->ordinal_offset = offset;
    row->ordinal_width = width;
    row->field_value = value;
    row->field_max = width == 4 ? UINT32_MAX : width == 2 ? UINT16_MAX : UINT8_MAX;
    row->is_hex_field = 1;
    row->editable = 1;
    return 1;
}

static int ne_editable_fields(byteSource *file, size_t header, const uint8_t h[64],
                              size_t segment_table, size_t segments,
                              executableInfo *info) {
    char label[128];
    uint16_t ne_flags = read_le16(h + 12);
    uint16_t auto_data = read_le16(h + 14);
    uint16_t heap_size = read_le16(h + 16);
    uint16_t stack_size = read_le16(h + 18);
    uint32_t entry_csip = read_le32(h + 20);
    uint32_t init_sssp = read_le32(h + 24);
    uint8_t target_os = h[54];

    snprintf(label, sizeof(label), "Field Flags=0x%04x", (unsigned)ne_flags);
    if (!ne_add_hex_field(info, header + 12, 2, ne_flags, label)) return 0;
    snprintf(label, sizeof(label), "Field AutoDataSeg=0x%04x", (unsigned)auto_data);
    if (!ne_add_hex_field(info, header + 14, 2, auto_data, label)) return 0;
    snprintf(label, sizeof(label), "Field HeapSize=0x%04x", (unsigned)heap_size);
    if (!ne_add_hex_field(info, header + 16, 2, heap_size, label)) return 0;
    snprintf(label, sizeof(label), "Field StackSize=0x%04x", (unsigned)stack_size);
    if (!ne_add_hex_field(info, header + 18, 2, stack_size, label)) return 0;
    snprintf(label, sizeof(label), "Field EntryCSIP=0x%08" PRIx32, entry_csip);
    if (!ne_add_hex_field(info, header + 20, 4, entry_csip, label)) return 0;
    snprintf(label, sizeof(label), "Field InitSSSP=0x%08" PRIx32, init_sssp);
    if (!ne_add_hex_field(info, header + 24, 4, init_sssp, label)) return 0;
    snprintf(label, sizeof(label), "Field TargetOS=0x%02x", (unsigned)target_os);
    if (!ne_add_hex_field(info, header + 54, 1, target_os, label)) return 0;

    for (size_t i = 0; i < segments; ++i) {
        size_t record = segment_table + i * 8;
        uint8_t seg[8];
        if (!source_read(file, record, seg, sizeof(seg))) return 0;
        uint16_t sector = read_le16(seg);
        uint16_t length = read_le16(seg + 2);
        uint16_t flags = read_le16(seg + 4);
        uint16_t min_alloc = read_le16(seg + 6);

        snprintf(label, sizeof(label), "Field Seg%zu Sector=0x%04x", i + 1, (unsigned)sector);
        if (!ne_add_hex_field(info, record, 2, sector, label)) return 0;
        snprintf(label, sizeof(label), "Field Seg%zu Length=0x%04x", i + 1, (unsigned)length);
        if (!ne_add_hex_field(info, record + 2, 2, length, label)) return 0;
        snprintf(label, sizeof(label), "Field Seg%zu Flags=0x%04x", i + 1, (unsigned)flags);
        if (!ne_add_hex_field(info, record + 4, 2, flags, label)) return 0;
        snprintf(label, sizeof(label), "Field Seg%zu MinAlloc=0x%04x", i + 1, (unsigned)min_alloc);
        if (!ne_add_hex_field(info, record + 6, 2, min_alloc, label)) return 0;
    }
    return 1;
}

int exe_parse_ne(byteSource *file, size_t header, executableInfo *info) {
    snprintf(info->format, sizeof(info->format), "NE");
    uint8_t h[64];
    if (!source_read(file, header, h, sizeof(h)))
        return exe_error(info, EXE_MALFORMED, "Truncated NE header");
    if (!exe_add(info, EXE_HEADER, header, 64, "NE header")) return 0;
    if ((read_le16(h + 12) & 0x0800) && (h[54] == 2 || h[54] == 4))
        return exe_error(info, EXE_UNSUPPORTED, "Self-loading NE modules are unsupported");

    size_t segments = read_le16(h + 28);
    size_t modules = read_le16(h + 30);
    size_t segment_table = read_le16(h + 34);
    size_t module_table = read_le16(h + 40);
    size_t names = read_le16(h + 42);
    size_t entry = read_le16(h + 4);
    size_t entry_length = read_le16(h + 6);
    unsigned shift = read_le16(h + 50);
    size_t remaining = file->size - header;
    if (shift >= sizeof(size_t) * CHAR_BIT ||
        read_le16(h + 22) > segments ||
        (segments && (segment_table < 64 || !byte_span(remaining, segment_table, segments * 8))) ||
        (modules && (module_table < 64 || !byte_span(remaining, module_table, modules * 2))) ||
        (entry_length && (entry < 64 || !byte_span(remaining, entry, entry_length))))
        return exe_error(info, EXE_MALFORMED, "Invalid NE table or segment alignment");

    /* Standard NE puts the name pool immediately before the entry table.
     * Reject overlapping metadata rather than offering unsafe semantic edits. */
    if (modules && (names < module_table + modules * 2 || entry <= names ||
                    !byte_span(remaining, names, entry - names)))
        return exe_error(info, EXE_MALFORMED, "Invalid NE imported-name pool");
    if (segments && modules && segment_table + segments * 8 > module_table)
        return exe_error(info, EXE_MALFORMED, "Overlapping NE metadata tables");
    size_t metadata_end = 64;
    if (segments && segment_table + segments * 8 > metadata_end)
        metadata_end = segment_table + segments * 8;
    if (modules && entry > metadata_end) metadata_end = entry;
    if (entry_length && entry + entry_length > metadata_end) metadata_end = entry + entry_length;
    metadata_end += header;
    size_t pool = header + names;
    size_t pool_end = modules ? header + entry : pool;
    segment_table += header;
    module_table += header;
    neFileSpan *seg_spans = NULL;
    size_t seg_span_count = 0;
    if (!ne_segments_disjoint(file, segment_table, segments, shift, metadata_end,
                              &seg_spans, &seg_span_count, info))
        return 0;

    /* Mark complete strings once. This also rejects references into the
     * middle of another string, which would make an in-place edit ambiguous. */
    uint8_t starts[8192] = {0};
    for (size_t at = pool; at < pool_end;) {
        size_t length = source_byte(file, at);
        if (!byte_span(pool_end, at + 1, length)) {
            free(seg_spans);
            return exe_error(info, EXE_MALFORMED, "Truncated NE imported name");
        }
        size_t relative = at - pool;
        starts[relative / 8] |= (uint8_t)(1u << (relative % 8));
        at += length + 1;
    }

    for (size_t i = 0; i < modules; ++i) {
        char name[256];
        size_t name_offset, name_length;
        if (!ne_module_name(file, module_table, modules, (unsigned)i + 1,
                             pool, pool_end, starts, name, &name_offset, &name_length)) {
            free(seg_spans);
            return exe_error(info, EXE_MALFORMED, "Invalid NE module name reference");
        }
        executableRow *row = exe_add(info, EXE_MODULE, module_table + i * 2, 2,
                                     "Module %zu: %s", i + 1, name);
        if (!row) { free(seg_spans); return 0; }
        row->name_offset = name_offset;
        row->name_length = name_length;
        row->editable = 1;
    }

    /* ne_segments_disjoint already validated all segment and relocation spans. */
    size_t examined = 0;
    for (size_t i = 0; i < segments; ++i) {
        size_t record = segment_table + i * 8;
        size_t sector = source_le16(file, record);
        size_t length = source_le16(file, record + 2);
        unsigned flags = source_le16(file, record + 4);
        if (!sector) {
            if (!exe_add(info, EXE_REGION, record, 8, "Segment %zu: no file data", i + 1)) {
                free(seg_spans);
                return 0;
            }
            continue;
        }
        size_t offset = sector << shift;
        if (!length) length = 65536;
        if (!exe_add(info, EXE_REGION, offset, length, "Segment %zu: %s%s", i + 1,
                     flags & 1 ? "data" : "code", flags & 8 ? " (iterated)" : "")) {
            free(seg_spans);
            return 0;
        }
        if (!(flags & 0x100)) continue;
        size_t relocations = offset + length;
        size_t count = source_le16(file, relocations);
        relocations += 2;
        if (count > 1000000 - examined) {
            free(seg_spans);
            return exe_error(info, EXE_LIMIT, "NE relocation inspection limit reached");
        }
        examined += count;
        for (size_t j = 0; j < count; ++j) {
            size_t relocation = relocations + j * 8;
            uint8_t p[8];
            if (!source_read(file, relocation, p, sizeof(p))) { free(seg_spans); return 0; }
            unsigned kind = p[1] & 3;
            if (kind != 1 && kind != 2) continue;
            char module[256], name[256];
            size_t name_offset, name_length;
            unsigned module_index = read_le16(p + 4);
            if (!ne_module_name(file, module_table, modules, module_index,
                                 pool, pool_end, starts, module, &name_offset, &name_length)) {
                free(seg_spans);
                return exe_error(info, EXE_MALFORMED, "Invalid NE import module index");
            }
            unsigned target = read_le16(p + 6);
            executableRow *row;
            if (kind == 2) {
                if (!ne_name(file, pool, pool_end, starts, target,
                             name, &name_offset, &name_length)) {
                    free(seg_spans);
                    return exe_error(info, EXE_MALFORMED, "Invalid NE import name reference");
                }
                row = exe_add(info, EXE_IMPORT, relocation, 8,
                              "%s!%s [segment %zu]", module, name, i + 1);
            } else {
                row = exe_add(info, EXE_IMPORT, relocation, 8,
                              "%s!#%u [segment %zu]", module, target, i + 1);
            }
            if (!row) { free(seg_spans); return 0; }
            if (kind == 2) {
                row->name_offset = name_offset;
                row->name_length = name_length;
            } else {
                row->ordinal_offset = relocation + 6;
                row->ordinal_width = 2;
                row->ordinal = target;
                row->ordinal_max = UINT16_MAX;
            }
            row->editable = 1;
        }
    }

    size_t resident_names = read_le16(h + 38);
    size_t nonres_off = read_le32(h + 44);
    size_t nonres_len = read_le16(h + 32);
    int has_nonres = nonres_off && nonres_len && byte_span(file->size, nonres_off, nonres_len);
    size_t res_start = 0, res_consumed = 0;
    if (resident_names >= 64 && resident_names < remaining) {
        res_start = header + resident_names;
        size_t res_end = file->size;
        if (modules && module_table > res_start && module_table < res_end)
            res_end = module_table;
        if (!ne_export_table(file, res_start, res_end, "resident", metadata_end,
                             seg_spans, seg_span_count,
                             has_nonres ? nonres_off : 0, has_nonres ? nonres_len : 0,
                             &res_consumed, info)) {
            free(seg_spans);
            return 0;
        }
    }
    if (has_nonres) {
        if (!ne_export_table(file, nonres_off, nonres_off + nonres_len, "non-resident",
                             metadata_end, seg_spans, seg_span_count,
                             res_start, res_consumed, NULL, info)) {
            free(seg_spans);
            return 0;
        }
    }
    free(seg_spans);
    return ne_editable_fields(file, header, h, segment_table, segments, info);
}
