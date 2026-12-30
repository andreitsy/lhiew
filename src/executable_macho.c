#include "lhiew/types.h"
#include "lhiew/binary.h"
#include "executable_internal.h"

#include <inttypes.h>
#include <string.h>

typedef struct machoSeg {
    uint64_t vmaddr;
    uint64_t fileoff;
    uint64_t filesize;
} machoSeg;

static const char *macho_cpu_name(uint32_t cpu, char buf[20]) {
    switch (cpu) {
        case 6: return "M68K";
        case 7: return "x86";
        case 0x01000007u: return "x86-64";
        case 12: return "ARM";
        case 0x0100000cu: case 0x0200000cu: return "ARM64";
        case 14: return "SPARC";
        case 18: return "PPC";
        case 0x01000012u: return "PPC64";
        default:
            snprintf(buf, 20, "cpu=0x%x", cpu);
            return buf;
    }
}

static const char *macho_filetype_name(uint32_t ft, char buf[16]) {
    switch (ft) {
        case 1: return "OBJECT";
        case 2: return "EXECUTE";
        case 3: return "FVMLIB";
        case 4: return "CORE";
        case 5: return "PRELOAD";
        case 6: return "DYLIB";
        case 7: return "DYLINKER";
        case 8: return "BUNDLE";
        case 10: return "DSYM";
        case 11: return "KEXT";
        default:
            snprintf(buf, 16, "type=%u", ft);
            return buf;
    }
}

static const char *macho_sym_type(uint8_t n_type) {
    switch (n_type & 0x0eu) {
        case 0x00u: return "UNDF";
        case 0x02u: return "ABS";
        case 0x0au: return "INDR";
        case 0x0cu: return "PBUD";
        case 0x0eu: return "SECT";
        default: return "SYM";
    }
}

static void copy_fixed_name(const uint8_t *src, size_t max_len, char *dst) {
    size_t len = 0;
    while (len < max_len && src[len] != '\0') {
        dst[len] = (char)src[len];
        len++;
    }
    dst[len] = '\0';
}

static int macho_add_seg(machoSeg **segs, size_t *count, size_t *cap,
                         executableInfo *info, uint64_t vmaddr,
                         uint64_t fileoff, uint64_t filesize) {
    if (!filesize) return 1;
    if (*count == *cap) {
        size_t next = *cap ? *cap * 2 : 16;
        machoSeg *grown = realloc(*segs, next * sizeof(*grown));
        if (!grown)
            return exe_error(info, EXE_LIMIT, "Not enough memory for Mach-O segments");
        *segs = grown;
        *cap = next;
    }
    (*segs)[(*count)++] = (machoSeg){vmaddr, fileoff, filesize};
    return 1;
}

static int macho_vaddr_to_offset(const machoSeg *segs, size_t count,
                                 uint64_t vmaddr, size_t *out_offset) {
    for (size_t i = 0; i < count; ++i) {
        if (vmaddr >= segs[i].vmaddr && vmaddr - segs[i].vmaddr < segs[i].filesize) {
            *out_offset = (size_t)(segs[i].fileoff + (vmaddr - segs[i].vmaddr));
            return 1;
        }
    }
    return 0;
}

typedef struct machoField {
    size_t offset;
    unsigned width;
    uint64_t value;
    char label[128];
} machoField;

typedef struct machoFields {
    machoField *items;
    size_t count, capacity;
} machoFields;

static int macho_queue_field(machoFields *fields, executableInfo *info,
                             size_t offset, unsigned width, uint64_t value,
                             const char *label) {
    if (fields->count == fields->capacity) {
        size_t next = fields->capacity ? fields->capacity * 2 : 32;
        machoField *grown = realloc(fields->items, next * sizeof(*grown));
        if (!grown)
            return exe_error(info, EXE_LIMIT, "Not enough memory for Mach-O fields");
        fields->items = grown;
        fields->capacity = next;
    }
    machoField *f = &fields->items[fields->count++];
    f->offset = offset;
    f->width = width;
    f->value = value;
    snprintf(f->label, sizeof(f->label), "%s", label);
    return 1;
}

static int macho_add_hex_field(executableInfo *info, size_t offset, unsigned width,
                               int be, uint64_t value, const char *label) {
    executableRow *row = exe_add(info, EXE_HEADER, offset, width, "%s", label);
    if (!row)
        return 0;
    row->ordinal_offset = offset;
    row->ordinal_width = width;
    row->field_value = value;
    row->field_max = width == 8 ? UINT64_MAX : UINT32_MAX;
    row->is_hex_field = 1;
    row->big_endian_field = be;
    row->editable = 1;
    return 1;
}

int exe_parse_macho_at(byteSource *file, size_t base_offset, size_t slice_size,
                       executableInfo *info) {
    snprintf(info->format, sizeof(info->format), "Mach-O");
    if (!byte_span(file->size, base_offset, slice_size))
        return exe_error(info, EXE_MALFORMED, "Mach-O slice extends past file");
    size_t size = slice_size;
    uint8_t hdr[32];
    if (size < 28 || !source_read(file, base_offset, hdr, size < 32 ? size : 32))
        return exe_error(info, EXE_MALFORMED, "Truncated Mach-O header");

    uint32_t magic = read_le32(hdr);
    int be = magic == 0xcefaedfeu || magic == 0xcffaedfeu;
    int wide = magic == 0xfeedfacfu || magic == 0xcffaedfeu;
    if (magic != 0xfeedfaceu && magic != 0xfeedfacfu &&
        magic != 0xcefaedfeu && magic != 0xcffaedfeu)
        return exe_error(info, EXE_UNSUPPORTED, "Unsupported Mach-O magic");

    size_t header_size = wide ? 32 : 28;
    if (size < header_size)
        return exe_error(info, EXE_MALFORMED, "Truncated Mach-O header");

    uint32_t cputype = read_u32(hdr + 4, be);
    uint32_t filetype = read_u32(hdr + 12, be);
    uint32_t ncmds = read_u32(hdr + 16, be);
    uint32_t sizeofcmds = read_u32(hdr + 20, be);
    uint32_t flags = read_u32(hdr + 24, be);

    if (!byte_span(size, header_size, sizeofcmds) || ncmds > sizeofcmds / 8)
        return exe_error(info, EXE_MALFORMED, "Invalid Mach-O load command table");

    snprintf(info->format, sizeof(info->format), "%s", wide ? "Mach-O 64" : "Mach-O 32");
    char cpu_buf[20], ft_buf[16];
    if (!exe_add(info, EXE_HEADER, base_offset, header_size,
                 "%s %s %s %s ncmds=%u flags=%08x",
                 info->format, be ? "BE" : "LE",
                 macho_cpu_name(cputype, cpu_buf),
                 macho_filetype_name(filetype, ft_buf),
                 ncmds, flags))
        return 0;

    machoSeg *segs = NULL;
    size_t seg_count = 0, seg_cap = 0;
    machoFields fields = {0};
    char flabel[128];

    snprintf(flabel, sizeof(flabel), "Field filetype=0x%08" PRIx32, filetype);
    if (!macho_queue_field(&fields, info, base_offset + 12, 4, filetype, flabel))
        return 0;
    snprintf(flabel, sizeof(flabel), "Field flags=0x%08" PRIx32, flags);
    if (!macho_queue_field(&fields, info, base_offset + 24, 4, flags, flabel)) {
        free(fields.items);
        return 0;
    }

    int has_symtab = 0;
    uint32_t symoff = 0, nsyms = 0, stroff = 0, strsize = 0;

    size_t offset = base_offset + header_size;
    size_t end = offset + sizeofcmds;
    int ok = 1;

    for (uint32_t i = 0; ok && i < ncmds; ++i) {
        uint8_t cmd_hdr[8];
        if (!byte_span(end, offset, 8) || !source_read(file, offset, cmd_hdr, 8)) {
            ok = exe_error(info, EXE_MALFORMED, "Truncated Mach-O load command");
            break;
        }
        uint32_t cmd = read_u32(cmd_hdr, be);
        uint32_t cmdsize = read_u32(cmd_hdr + 4, be);
        if (cmdsize < 8 || !byte_span(end, offset, cmdsize)) {
            ok = exe_error(info, EXE_MALFORMED, "Invalid Mach-O load command size");
            break;
        }

        if (cmd == 0x1u || cmd == 0x19u) { /* LC_SEGMENT / LC_SEGMENT_64 */
            int seg64 = cmd == 0x19u;
            size_t fixed = seg64 ? 72 : 56;
            size_t stride = seg64 ? 80 : 68;
            unsigned w = seg64 ? 8u : 4u;
            if (cmdsize < fixed) {
                ok = exe_error(info, EXE_MALFORMED, "Truncated Mach-O segment command");
                break;
            }
            uint8_t p[72];
            if (!source_read(file, offset, p, fixed)) { ok = 0; break; }
            uint32_t nsects = read_u32(p + (seg64 ? 64 : 48), be);
            if (nsects > (cmdsize - fixed) / stride) {
                ok = exe_error(info, EXE_MALFORMED, "Invalid Mach-O section count");
                break;
            }
            uint64_t vmaddr = seg64 ? read_u64(p + 24, be) : read_u32(p + 24, be);
            uint64_t vmsize = seg64 ? read_u64(p + 32, be) : read_u32(p + 28, be);
            uint64_t fileoff = seg64 ? read_u64(p + 40, be) : read_u32(p + 32, be);
            uint64_t filesize = seg64 ? read_u64(p + 48, be) : read_u32(p + 36, be);
            uint32_t maxprot = read_u32(p + (seg64 ? 56 : 40), be);
            uint32_t initprot = read_u32(p + (seg64 ? 60 : 44), be);
            uint32_t segflags = read_u32(p + (seg64 ? 68 : 52), be);
            if (!byte_span(size, fileoff, filesize)) {
                ok = exe_error(info, EXE_MALFORMED, "Mach-O segment extends past file");
                break;
            }
            size_t abs_fileoff = base_offset + (size_t)fileoff;
            if (!macho_add_seg(&segs, &seg_count, &seg_cap, info, vmaddr, abs_fileoff, filesize)) {
                ok = 0;
                break;
            }
            char segname[17];
            copy_fixed_name(p + 8, 16, segname);
            const char *seg_tag = segname[0] ? segname : "(unnamed)";
            size_t jump_off = filesize ? abs_fileoff : offset;
            size_t jump_len = filesize ? (size_t)filesize : cmdsize;
            if (!exe_add(info, EXE_REGION, jump_off, jump_len,
                         "Segment %s vmaddr=%" PRIx64 " vmsize=%" PRIx64 " off=%" PRIx64 " size=%" PRIx64,
                         segname, vmaddr, vmsize, fileoff, filesize)) {
                ok = 0;
                break;
            }
            snprintf(flabel, sizeof(flabel),
                     seg64 ? "Field Segment %s vmaddr=0x%016" PRIx64
                           : "Field Segment %s vmaddr=0x%08" PRIx64, seg_tag, vmaddr);
            if (!macho_queue_field(&fields, info, offset + 24, w, vmaddr, flabel)) { ok = 0; break; }
            snprintf(flabel, sizeof(flabel),
                     seg64 ? "Field Segment %s vmsize=0x%016" PRIx64
                           : "Field Segment %s vmsize=0x%08" PRIx64, seg_tag, vmsize);
            if (!macho_queue_field(&fields, info, offset + (seg64 ? 32 : 28), w, vmsize, flabel)) { ok = 0; break; }
            snprintf(flabel, sizeof(flabel),
                     seg64 ? "Field Segment %s fileoff=0x%016" PRIx64
                           : "Field Segment %s fileoff=0x%08" PRIx64, seg_tag, fileoff);
            if (!macho_queue_field(&fields, info, offset + (seg64 ? 40 : 32), w, fileoff, flabel)) { ok = 0; break; }
            snprintf(flabel, sizeof(flabel),
                     seg64 ? "Field Segment %s filesize=0x%016" PRIx64
                           : "Field Segment %s filesize=0x%08" PRIx64, seg_tag, filesize);
            if (!macho_queue_field(&fields, info, offset + (seg64 ? 48 : 36), w, filesize, flabel)) { ok = 0; break; }
            snprintf(flabel, sizeof(flabel), "Field Segment %s maxprot=0x%08" PRIx32, seg_tag, maxprot);
            if (!macho_queue_field(&fields, info, offset + (seg64 ? 56 : 40), 4, maxprot, flabel)) { ok = 0; break; }
            snprintf(flabel, sizeof(flabel), "Field Segment %s initprot=0x%08" PRIx32, seg_tag, initprot);
            if (!macho_queue_field(&fields, info, offset + (seg64 ? 60 : 44), 4, initprot, flabel)) { ok = 0; break; }
            snprintf(flabel, sizeof(flabel), "Field Segment %s flags=0x%08" PRIx32, seg_tag, segflags);
            if (!macho_queue_field(&fields, info, offset + (seg64 ? 68 : 52), 4, segflags, flabel)) { ok = 0; break; }

            for (uint32_t j = 0; j < nsects; ++j) {
                size_t sect_hdr_off = offset + fixed + (size_t)j * stride;
                uint8_t s[80];
                if (!source_read(file, sect_hdr_off, s, stride)) { ok = 0; break; }
                char sectname[17], ssegname[17];
                copy_fixed_name(s, 16, sectname);
                copy_fixed_name(s + 16, 16, ssegname);
                uint64_t saddr = seg64 ? read_u64(s + 32, be) : read_u32(s + 32, be);
                uint64_t ssize = seg64 ? read_u64(s + 40, be) : read_u32(s + 36, be);
                uint32_t soff = read_u32(s + (seg64 ? 48 : 40), be);
                uint32_t sflags = read_u32(s + (seg64 ? 64 : 56), be);
                unsigned stype = sflags & 0xffu;
                int zerofill = stype == 1 || stype == 12 || stype == 18;
                if (!zerofill && ssize && !byte_span(size, soff, ssize)) {
                    ok = exe_error(info, EXE_MALFORMED, "Mach-O section extends past file");
                    break;
                }
                size_t sjump = (!zerofill && ssize) ? base_offset + (size_t)soff : sect_hdr_off;
                size_t sjlen = (!zerofill && ssize) ? (size_t)ssize : stride;
                if (!exe_add(info, EXE_REGION, sjump, sjlen,
                             "Section %s,%s addr=%" PRIx64 " size=%" PRIx64 " flags=%08x",
                             ssegname, sectname, saddr, ssize, sflags)) {
                    ok = 0;
                    break;
                }
                snprintf(flabel, sizeof(flabel),
                         seg64 ? "Field Section %s,%s addr=0x%016" PRIx64
                               : "Field Section %s,%s addr=0x%08" PRIx64,
                         ssegname, sectname, saddr);
                if (!macho_queue_field(&fields, info, sect_hdr_off + 32, w, saddr, flabel)) { ok = 0; break; }
                snprintf(flabel, sizeof(flabel),
                         seg64 ? "Field Section %s,%s size=0x%016" PRIx64
                               : "Field Section %s,%s size=0x%08" PRIx64,
                         ssegname, sectname, ssize);
                if (!macho_queue_field(&fields, info, sect_hdr_off + (seg64 ? 40 : 36), w, ssize, flabel)) { ok = 0; break; }
                snprintf(flabel, sizeof(flabel), "Field Section %s,%s offset=0x%08" PRIx32,
                         ssegname, sectname, soff);
                if (!macho_queue_field(&fields, info, sect_hdr_off + (seg64 ? 48 : 40), 4, soff, flabel)) { ok = 0; break; }
                snprintf(flabel, sizeof(flabel), "Field Section %s,%s flags=0x%08" PRIx32,
                         ssegname, sectname, sflags);
                if (!macho_queue_field(&fields, info, sect_hdr_off + (seg64 ? 64 : 56), 4, sflags, flabel)) { ok = 0; break; }
            }
        } else if (cmd == 0x80000028u) { /* LC_MAIN */
            if (cmdsize < 24) {
                ok = exe_error(info, EXE_MALFORMED, "Truncated Mach-O LC_MAIN command");
                break;
            }
            uint8_t p[24];
            if (!source_read(file, offset, p, 24)) { ok = 0; break; }
            uint64_t entryoff = read_u64(p + 8, be);
            uint64_t stacksize = read_u64(p + 16, be);
            if (!exe_add(info, EXE_HEADER, offset, cmdsize,
                         "LC_MAIN entryoff=%" PRIx64 " stacksize=%" PRIx64,
                         entryoff, stacksize)) {
                ok = 0;
                break;
            }
            snprintf(flabel, sizeof(flabel), "Field LC_MAIN entryoff=0x%016" PRIx64, entryoff);
            if (!macho_queue_field(&fields, info, offset + 8, 8, entryoff, flabel)) { ok = 0; break; }
            snprintf(flabel, sizeof(flabel), "Field LC_MAIN stacksize=0x%016" PRIx64, stacksize);
            if (!macho_queue_field(&fields, info, offset + 16, 8, stacksize, flabel)) { ok = 0; break; }
        } else if (cmd == 0x2u) { /* LC_SYMTAB */
            if (cmdsize < 24) {
                ok = exe_error(info, EXE_MALFORMED, "Truncated Mach-O LC_SYMTAB command");
                break;
            }
            uint8_t p[24];
            if (!source_read(file, offset, p, 24)) { ok = 0; break; }
            symoff = read_u32(p + 8, be);
            nsyms = read_u32(p + 12, be);
            stroff = read_u32(p + 16, be);
            strsize = read_u32(p + 20, be);
            has_symtab = 1;
            if (!exe_add(info, EXE_HEADER, offset, cmdsize,
                         "LC_SYMTAB symoff=%x nsyms=%u stroff=%x strsize=%x",
                         symoff, nsyms, stroff, strsize)) {
                ok = 0;
                break;
            }
        } else if (cmd == 0x0cu || cmd == 0x80000018u || cmd == 0x8000001fu ||
                   cmd == 0x20u || cmd == 0x80000023u) { /* LC_LOAD*_DYLIB */
            if (cmdsize < 24) {
                ok = exe_error(info, EXE_MALFORMED, "Truncated Mach-O dylib command");
                break;
            }
            uint8_t p[24];
            if (!source_read(file, offset, p, 24)) { ok = 0; break; }
            uint32_t name_off = read_u32(p + 8, be);
            if (name_off < 24 || name_off >= cmdsize) {
                ok = exe_error(info, EXE_MALFORMED, "Invalid Mach-O dylib name offset");
                break;
            }
            char dylib[256];
            size_t chars, len;
            if (!exe_name(file, offset + name_off, offset + cmdsize, 0,
                          dylib, &chars, &len) || !len) {
                ok = exe_error(info, EXE_MALFORMED, "Invalid Mach-O dylib name");
                break;
            }
            executableRow *drow = exe_add(info, EXE_MODULE, offset, cmdsize, "Dylib %s", dylib);
            if (!drow) {
                ok = 0;
                break;
            }
            drow->name_offset = chars;
            drow->name_length = len;
            drow->editable = 1;
        }
        offset += cmdsize;
    }

    if (ok && offset != end)
        ok = exe_error(info, EXE_MALFORMED, "Mach-O load commands do not fill sizeofcmds");

    for (size_t i = 0; ok && i < fields.count; ++i) {
        const machoField *f = &fields.items[i];
        ok = macho_add_hex_field(info, f->offset, f->width, be, f->value, f->label);
    }

    if (ok && has_symtab && nsyms) {
        size_t stride = wide ? 16 : 12;
        if (!byte_span(size, stroff, strsize) ||
            symoff > size || nsyms > (size - symoff) / stride) {
            ok = exe_error(info, EXE_MALFORMED, "Invalid Mach-O symbol/string table span");
        } else {
            size_t abs_symoff = base_offset + (size_t)symoff;
            size_t sym_bytes = (size_t)nsyms * stride;
            size_t abs_stroff = base_offset + (size_t)stroff;
            size_t str_end = abs_stroff + strsize;
            for (size_t k = 0; k < info->count; ++k) {
                executableRow *r = &info->rows[k];
                if (!r->editable) continue;
                size_t edit_off = r->name_offset != SIZE_MAX ? r->name_offset : r->ordinal_offset;
                size_t edit_len = r->name_offset != SIZE_MAX ? r->name_length + 1 : r->ordinal_width;
                if (byte_overlap(edit_off, edit_len, abs_symoff, sym_bytes) ||
                    byte_overlap(edit_off, edit_len, abs_stroff, strsize)) {
                    r->editable = 0;
                }
            }
            for (uint32_t i = 0; ok && i < nsyms; ++i) {
                size_t rec_off = abs_symoff + (size_t)i * stride;
                uint8_t sym[16];
                if (!source_read(file, rec_off, sym, stride)) { ok = 0; break; }
                uint32_t n_strx = read_u32(sym, be);
                uint8_t n_type = sym[4];
                uint64_t n_value = wide ? read_u64(sym + 8, be) : read_u32(sym + 8, be);
                if ((n_type & 0xe0u) && !n_strx) continue; /* Empty STAB entry */
                if (!n_strx || n_strx >= strsize) continue;
                char name[256];
                size_t chars, len;
                if (!exe_name(file, abs_stroff + n_strx, str_end, 0,
                              name, &chars, &len) || !len)
                    continue;
                size_t jump_off = rec_off;
                if ((n_type & 0x0eu) == 0x0eu &&
                    macho_vaddr_to_offset(segs, seg_count, n_value, &jump_off)) {
                    /* Resolved to mapped file offset. */
                }
                executableRow *row = exe_add(info, EXE_IMPORT, jump_off, stride,
                                             "[symtab] %s (%s%s val=%" PRIx64 ")",
                                             name, macho_sym_type(n_type),
                                             (n_type & 0x01u) ? " EXT" : "",
                                             n_value);
                if (!row) {
                    ok = 0;
                    break;
                }
                if ((n_type & 0xe0u) == 0 && (n_type & 0x0eu) == 0x0eu) {
                    row->address = n_value;
                    row->has_address = 1;
                }
            }
        }
    }

    free(fields.items);
    free(segs);
    return ok;
}

/* --- Relocated operands of object files ---
   Little-endian files only: the others are for PowerPC, whose branches get no targets. */

enum { MACHO_ARM64 = 0x0100000c, MACHO_ARM64_32 = 0x0200000c };

typedef struct machoObject {
    byteSource *file;
    size_t base, size;           /* The file, or its slice. */
    int wide;
    uint32_t cpu;
    size_t symbols, symbol_count;
    size_t strings, strings_end;
    size_t inspected;            /* Relocations looked at. */
} machoObject;

/* Whether the operand of a branch refers to the symbol itself, not to an address near it.
   end is the address after its field. */
static int macho_operand_is_exact(const machoObject *object, unsigned type, int relative,
                                  uint32_t stored, uint32_t end) {
    switch (object->cpu) {
        case 0x01000007u:                                           /* x86-64 */
            return (type == 1 || type == 2 || type == 4) && !stored; /* SIGNED, BRANCH, GOT */
        case 7:                                                     /* x86 */
            /* The distance to a symbol counts as if that were at address zero. */
            return !type && stored + (relative ? end : 0) == 0;     /* VANILLA */
        case MACHO_ARM64: case MACHO_ARM64_32:
            return type == 2 && !(stored & 0x3ffffffu);             /* BRANCH26 */
        default:
            return 0;
    }
}

/* The name of a symbol, or NULL. */
static char *macho_symbol_name(const machoObject *object, uint32_t index) {
    uint8_t symbol[4];
    if (index >= object->symbol_count ||
        !source_read(object->file, object->symbols + (size_t)index * (object->wide ? 16 : 12),
                     symbol, sizeof(symbol)))
        return NULL;
    uint32_t offset = read_le32(symbol);
    char name[256];
    size_t start, length;
    if (!offset ||
        !exe_name(object->file, object->strings + offset, object->strings_end, 0,
                  name, &start, &length) || !length)
        return NULL;
    return strdup(name);
}

static int macho_collect_section(machoObject *object, const uint8_t section[80],
                                 executableSymbols *relocations) {
    const uint8_t *rest = section + (object->wide ? 48 : 40);
    uint64_t address = object->wide ? read_le64(section + 32) : read_le32(section + 32);
    uint64_t size = object->wide ? read_le64(section + 40) : read_le32(section + 36);
    uint32_t code = read_le32(rest), table = read_le32(rest + 8);
    uint32_t count = read_le32(rest + 12), flags = read_le32(rest + 16);
    if (!count || !(flags & 0x80000400u))                           /* Has instructions. */
        return 1;
    if (!byte_span(object->size, code, size) ||
        !byte_span(object->size, table, (uint64_t)count * 8))
        return 0;
    int is_arm64 = object->cpu == MACHO_ARM64 || object->cpu == MACHO_ARM64_32, has_addend = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint8_t entry[8], stored[4];
        if (!exe_count_relocation(object->file, &object->inspected) ||
            !source_read(object->file, object->base + table + (size_t)i * 8, entry, sizeof(entry)))
            return 0;
        uint32_t field = read_le32(entry), bits = read_le32(entry + 4);
        int relative = bits >> 24 & 1, external = bits >> 27 & 1;
        unsigned type = bits >> 28;
        /* ARM64 stores an addend as a relocation before the one it belongs to. */
        int near = has_addend;
        has_addend = is_arm64 && type == 10;
        /* Those for a section leave an address in this file. So do scattered ones, which have
           the top bit of the field set. */
        if (!external || field >= size)
            continue;
        size_t offset = object->base + code + field;
        char *name = !near && source_read(object->file, offset, stored, sizeof(stored)) &&
                     macho_operand_is_exact(object, type, relative, read_le32(stored),
                                            (uint32_t)address + field + 4)
            ? macho_symbol_name(object, bits & 0xffffffu) : NULL;
        if (!exe_symbols_add(relocations, (executableSymbol){
                .address = offset, .name = name, .priority = name != NULL, .order = i}))
            return 0;
    }
    return 1;
}

int exe_collect_macho_relocations(byteSource *file, size_t base, size_t size,
                                  executableSymbols *relocations) {
    uint8_t header[28];
    if (size < sizeof(header) || !byte_span(file->size, base, size))
        return 1;
    if (!source_read(file, base, header, sizeof(header)))
        return 0;
    uint32_t magic = read_le32(header);
    if ((magic != 0xfeedfaceu && magic != 0xfeedfacfu) || read_le32(header + 12) != 1)
        return 1;                                                   /* MH_OBJECT */
    machoObject object = {
        .file = file, .base = base, .size = size,
        .wide = magic == 0xfeedfacfu, .cpu = read_le32(header + 4),
    };
    size_t offset = object.wide ? 32 : 28;
    uint32_t commands = read_le32(header + 16), commands_size = read_le32(header + 20);
    if (!byte_span(size, offset, commands_size))
        return 0;
    size_t end = offset + commands_size, sections = 0;
    uint32_t section_count = 0;
    size_t fixed = object.wide ? 72 : 56, stride = object.wide ? 80 : 68;
    for (uint32_t i = 0; i < commands; ++i) {
        uint8_t command[72];
        if (!byte_span(end, offset, 8) || !source_read(file, base + offset, command, 8))
            return 0;
        uint32_t type = read_le32(command), length = read_le32(command + 4);
        if (length < 8 || !byte_span(end, offset, length))
            return 0;
        if (type == 1 || type == 0x19) {                            /* The only segment. */
            if (sections || (type == 0x19) != object.wide || length < fixed ||
                !source_read(file, base + offset, command, fixed))
                return 0;
            sections = base + offset + fixed;
            section_count = read_le32(command + fixed - 8);
            if (section_count > (length - fixed) / stride)
                return 0;
        } else if (type == 2 && length >= 24) {                     /* The symbols. */
            if (!source_read(file, base + offset, command, 24))
                return 0;
            uint32_t symbols = read_le32(command + 8), count = read_le32(command + 12);
            uint32_t strings = read_le32(command + 16), strings_size = read_le32(command + 20);
            if (byte_span(size, symbols, (uint64_t)count * (object.wide ? 16 : 12)) &&
                byte_span(size, strings, strings_size)) {
                object.symbols = base + symbols;
                object.symbol_count = count;
                object.strings = base + strings;
                object.strings_end = object.strings + strings_size;
            }
        }
        offset += length;
    }
    for (uint32_t i = 0; i < section_count; ++i) {
        uint8_t section[80];
        if (!source_read(file, sections + (size_t)i * stride, section, stride) ||
            !macho_collect_section(&object, section, relocations))
            return 0;
    }
    return 1;
}

int exe_parse_macho(byteSource *file, executableInfo *info) {
    return exe_parse_macho_at(file, 0, file->size, info);
}

int exe_parse_macho_fat(byteSource *file, executableInfo *info) {
    snprintf(info->format, sizeof(info->format), "Mach-O Fat");
    uint8_t hdr[8];
    if (file->size < 8 || !source_read(file, 0, hdr, sizeof(hdr)))
        return exe_error(info, EXE_MALFORMED, "Truncated universal Mach-O header");
    uint32_t magic = read_le32(hdr);
    int be = magic == 0xbebafecau || magic == 0xbfbafecau;
    int wide = magic == 0xcafebabfu || magic == 0xbfbafecau;
    uint32_t raw_count = read_u32(hdr + 4, be);

    binaryFatSlice slices[BINARY_FAT_MAX_SLICES];
    size_t count = 0;
    if (!binary_macho_fat_slices(file, slices, BINARY_FAT_MAX_SLICES, &count)) {
        if (magic == 0xbebafecau && raw_count > BINARY_FAT_MAX_SLICES)
            return exe_error(info, EXE_UNSUPPORTED,
                             "Not a universal Mach-O binary (possible Java class file)");
        return exe_error(info, EXE_MALFORMED, "Invalid universal Mach-O header");
    }

    snprintf(info->format, sizeof(info->format), "%s", wide ? "Mach-O Fat64" : "Mach-O Fat");
    size_t stride = wide ? 32 : 20;
    if (!exe_add(info, EXE_HEADER, 0, 8 + count * stride,
                 "Mach-O universal (%s %s) slices=%zu",
                 wide ? "64-bit" : "32-bit", be ? "BE" : "LE", count))
        return 0;

    for (size_t i = 0; i < count; ++i) {
        executableRow *row = exe_add(info, EXE_REGION, slices[i].offset, slices[i].size,
                                     "Slice #%zu %s cpu=0x%x sub=0x%x off=0x%zx size=0x%zx",
                                     i, slices[i].name, slices[i].cpu_type,
                                     slices[i].cpu_subtype, slices[i].offset, slices[i].size);
        if (!row)
            return 0;
        row->is_slice = 1;
        row->slice_index = i;
    }
    return 1;
}

int exe_parse_te(byteSource *file, executableInfo *info) {
    snprintf(info->format, sizeof(info->format), "TE");
    size_t size = file->size;
    uint8_t hdr[40];
    if (size < 40 || !source_read(file, 0, hdr, 40))
        return exe_error(info, EXE_MALFORMED, "Truncated TE header");
    uint16_t machine = read_le16(hdr + 2);
    uint8_t num_sections = hdr[4];
    uint16_t stripped_raw = read_le16(hdr + 6);
    if (stripped_raw < 40)
        return exe_error(info, EXE_MALFORMED, "Invalid TE stripped size");
    size_t stripped = (size_t)(stripped_raw - 40);
    uint32_t entry_rva = read_le32(hdr + 8);
    uint64_t image_base = read_le64(hdr + 16);

    if (!byte_span(size, 40, (uint64_t)num_sections * 40))
        return exe_error(info, EXE_MALFORMED, "Truncated TE section table");

    if (!exe_add(info, EXE_HEADER, 0, 40,
                 "TE machine=%04x sections=%u stripped=%zu base=%" PRIx64 " entry RVA=%08x",
                 machine, num_sections, stripped, image_base, entry_rva))
        return 0;

    for (unsigned i = 0; i < num_sections; ++i) {
        size_t sec_hdr = 40 + (size_t)i * 40;
        uint8_t s[40];
        if (!source_read(file, sec_hdr, s, 40)) return 0;
        char name[9];
        copy_fixed_name(s, 8, name);
        uint32_t rva = read_le32(s + 12);
        uint32_t raw_size = read_le32(s + 16);
        uint32_t raw_off = read_le32(s + 20);
        uint32_t flags = read_le32(s + 36);
        size_t file_off = sec_hdr;
        size_t span_len = 40;
        if (raw_size) {
            if (raw_off < stripped || !byte_span(size, raw_off - stripped, raw_size))
                return exe_error(info, EXE_MALFORMED, "TE section extends past file");
            file_off = raw_off - stripped;
            span_len = raw_size;
        }
        if (!exe_add(info, EXE_REGION, file_off, span_len,
                     "Section %s RVA=%08x size=%x flags=%08x",
                     name, rva, raw_size, flags))
            return 0;
    }
    return 1;
}

int exe_parse_mz(byteSource *file, executableInfo *info) {
    snprintf(info->format, sizeof(info->format), "MZ");
    size_t size = file->size;
    uint8_t hdr[64] = {0};
    size_t head = size < sizeof(hdr) ? size : sizeof(hdr);
    if (size < 28 || !source_read(file, 0, hdr, head))
        return exe_error(info, EXE_MALFORMED, "Truncated DOS header");

    uint16_t last_page = read_le16(hdr + 2);
    uint16_t pages = read_le16(hdr + 4);
    uint16_t relocs = read_le16(hdr + 6);
    uint16_t header_paras = read_le16(hdr + 8);
    uint16_t init_ss = read_le16(hdr + 14);
    uint16_t init_sp = read_le16(hdr + 16);
    uint16_t init_ip = read_le16(hdr + 20);
    uint16_t init_cs = read_le16(hdr + 22);
    uint16_t reloc_off = read_le16(hdr + 24);

    size_t header_bytes = (size_t)header_paras * 16;
    if (!pages || last_page >= 512 || header_bytes < 28)
        return exe_error(info, EXE_MALFORMED, "Invalid DOS MZ header");
    size_t mz_limit = size;
    if (size >= 64) {
        size_t e_lfanew = read_le32(hdr + 60);
        if (e_lfanew >= 64 && byte_span(size, e_lfanew, 2)) {
            uint8_t sig[4] = {0};
            size_t left = size - e_lfanew;
            source_read(file, e_lfanew, sig, left < sizeof(sig) ? left : sizeof(sig));
            if ((left >= 4 && !memcmp(sig, "PE\0\0", 4)) ||
                !memcmp(sig, "NE", 2) || !memcmp(sig, "LE", 2) || !memcmp(sig, "LX", 2))
                mz_limit = e_lfanew;
        }
    }
    size_t image_size = (size_t)(pages - 1) * 512 + (last_page ? last_page : 512);
    if (mz_limit < size && image_size > mz_limit)
        image_size = mz_limit;
    if (image_size > mz_limit || header_bytes > image_size)
        return exe_error(info, EXE_MALFORMED, "DOS MZ image extends past file");
    if (relocs && (reloc_off > header_bytes || relocs > (header_bytes - reloc_off) / 4))
        return exe_error(info, EXE_MALFORMED, "Invalid DOS MZ relocation table");

    if (!exe_add(info, EXE_HEADER, 0, header_bytes,
                 "MZ CS:IP=%04x:%04x SS:SP=%04x:%04x pages=%u relocs=%u hdr_paras=%u",
                 init_cs, init_ip, init_ss, init_sp, pages, relocs, header_paras))
        return 0;

    size_t code_size = image_size - header_bytes;
    if (code_size) {
        if (!exe_add(info, EXE_REGION, header_bytes, code_size,
                     "Code image off=%zx size=%zx", header_bytes, code_size))
            return 0;
    }
    return 1;
}
