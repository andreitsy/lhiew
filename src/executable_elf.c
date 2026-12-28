#include "lhiew/types.h"
#include "executable_internal.h"

#include <inttypes.h>
#include <string.h>

/* Symbols or relocations looked at in one file. Section headers can share a table, so
   the file size does not limit them. */
#define ELF_INSPECTION_LIMIT 262144u

enum {
    ELF_MACHINE_386 = 3,
    ELF_MACHINE_ARM = 40,
    ELF_MACHINE_X86_64 = 62,
    ELF_MACHINE_AARCH64 = 183,
    ELF_MACHINE_RISCV = 243,
};

enum {
    ELF_SYMBOL_NOTYPE = 0,
    ELF_SYMBOL_OBJECT = 1,
    ELF_SYMBOL_FUNC = 2,
    ELF_SYMBOL_SECTION = 3,
    ELF_SYMBOL_FILE = 4,
    ELF_SYMBOL_TLS = 6,
    ELF_SYMBOL_IFUNC = 10,
};

typedef struct elfLoadSeg {
    uint64_t vaddr;
    uint64_t offset;
    uint64_t filesz;
} elfLoadSeg;

typedef struct elfView {
    byteSource *file;
    int wide;
    int be;
    uint16_t e_type;
    uint16_t e_machine;
    size_t inspected;            /* Counts towards ELF_INSPECTION_LIMIT. */
    uint64_t entry;
    size_t ehsize;
    uint64_t phoff;
    uint64_t phnum;
    size_t phentsize;
    uint64_t shoff;
    uint64_t shnum;
    size_t shentsize;
    uint64_t shstrndx;
    elfLoadSeg *loads;
    size_t load_count;
    size_t load_capacity;
} elfView;

static int elf_table_span(size_t size, uint64_t offset, uint64_t count,
                          uint64_t stride, size_t min_stride) {
    if (!count) return offset <= size;
    return stride >= min_stride && offset <= size &&
           count <= (size - (size_t)offset) / stride;
}

static const char *elf_type_name(uint16_t type, char buf[16]) {
    switch (type) {
        case 0: return "NONE";
        case 1: return "REL";
        case 2: return "EXEC";
        case 3: return "DYN";
        case 4: return "CORE";
        default:
            snprintf(buf, 16, "0x%04x", type);
            return buf;
    }
}

static const char *elf_machine_name(uint16_t machine, char buf[16]) {
    switch (machine) {
        case 2: case 18: return "SPARC";
        case 3: case 6: return "x86";
        case 4: return "M68K";
        case 8: case 10: return "MIPS";
        case 20: return "PPC";
        case 21: return "PPC64";
        case 22: return "s390";
        case 40: return "ARM";
        case 42: return "SH";
        case 43: return "SPARC64";
        case 44: return "TriCore";
        case 62: return "x86-64";
        case 140: return "TMS320C64x";
        case 183: return "AArch64";
        case 203: return "XCore";
        case 243: return "RISC-V";
        case 247: return "eBPF";
        default:
            snprintf(buf, 16, "0x%04x", machine);
            return buf;
    }
}

static const char *elf_phdr_type_name(uint32_t type, char buf[20]) {
    switch (type) {
        case 0: return "PT_NULL";
        case 1: return "PT_LOAD";
        case 2: return "PT_DYNAMIC";
        case 3: return "PT_INTERP";
        case 4: return "PT_NOTE";
        case 5: return "PT_SHLIB";
        case 6: return "PT_PHDR";
        case 7: return "PT_TLS";
        case 0x6474e550u: return "PT_GNU_EH_FRAME";
        case 0x6474e551u: return "PT_GNU_STACK";
        case 0x6474e552u: return "PT_GNU_RELRO";
        case 0x6474e553u: return "PT_GNU_PROPERTY";
        default:
            snprintf(buf, 20, "PT_0x%x", type);
            return buf;
    }
}

static const char *elf_shdr_type_name(uint32_t type, char buf[20]) {
    switch (type) {
        case 0: return "SHT_NULL";
        case 1: return "SHT_PROGBITS";
        case 2: return "SHT_SYMTAB";
        case 3: return "SHT_STRTAB";
        case 4: return "SHT_RELA";
        case 5: return "SHT_HASH";
        case 6: return "SHT_DYNAMIC";
        case 7: return "SHT_NOTE";
        case 8: return "SHT_NOBITS";
        case 9: return "SHT_REL";
        case 10: return "SHT_SHLIB";
        case 11: return "SHT_DYNSYM";
        case 14: return "SHT_INIT_ARRAY";
        case 15: return "SHT_FINI_ARRAY";
        case 16: return "SHT_PREINIT_ARRAY";
        case 0x6ffffff6u: return "SHT_GNU_HASH";
        case 0x6ffffffdu: return "SHT_GNU_VERDEF";
        case 0x6ffffffeu: return "SHT_GNU_VERNEED";
        case 0x6fffffffu: return "SHT_GNU_VERSYM";
        default:
            snprintf(buf, 20, "SHT_0x%x", type);
            return buf;
    }
}

static const char *elf_sym_bind(unsigned bind, char buf[12]) {
    switch (bind) {
        case 0: return "LOCAL";
        case 1: return "GLOBAL";
        case 2: return "WEAK";
        default:
            snprintf(buf, 12, "B%u", bind);
            return buf;
    }
}

static const char *elf_sym_type(unsigned type, char buf[12]) {
    switch (type) {
        case 0: return "NOTYPE";
        case 1: return "OBJECT";
        case 2: return "FUNC";
        case 3: return "SECTION";
        case 4: return "FILE";
        case 5: return "COMMON";
        case 6: return "TLS";
        case 10: return "IFUNC";
        default:
            snprintf(buf, 12, "T%u", type);
            return buf;
    }
}

static int elf_add_load(elfView *elf, executableInfo *info,
                        uint64_t vaddr, uint64_t offset, uint64_t filesz) {
    if (!filesz) return 1;
    if (elf->load_count == elf->load_capacity) {
        size_t cap = elf->load_capacity ? elf->load_capacity * 2 : 16;
        elfLoadSeg *segs = realloc(elf->loads, cap * sizeof(*segs));
        if (!segs)
            return exe_error(info, EXE_LIMIT, "Not enough memory for ELF segments");
        elf->loads = segs;
        elf->load_capacity = cap;
    }
    elf->loads[elf->load_count++] = (elfLoadSeg){vaddr, offset, filesz};
    return 1;
}

static int elf_vaddr_to_offset(const elfView *elf, uint64_t vaddr,
                               size_t *out_offset, size_t *out_end) {
    for (size_t i = 0; i < elf->load_count; ++i) {
        const elfLoadSeg *seg = &elf->loads[i];
        if (vaddr >= seg->vaddr && vaddr - seg->vaddr < seg->filesz) {
            size_t delta = (size_t)(vaddr - seg->vaddr);
            *out_offset = (size_t)seg->offset + delta;
            if (out_end)
                *out_end = (size_t)(seg->offset + seg->filesz);
            return 1;
        }
    }
    return 0;
}

static int elf_read_shdr(const elfView *elf, size_t index, uint8_t buf[64]) {
    size_t need = elf->wide ? 64 : 40;
    size_t pos = (size_t)elf->shoff + index * elf->shentsize;
    return source_read(elf->file, pos, buf, need);
}

static void elf_shdr_fields(const elfView *elf, const uint8_t p[64],
                            uint32_t *sh_name, uint32_t *sh_type,
                            uint64_t *sh_flags, uint64_t *sh_addr,
                            uint64_t *sh_offset, uint64_t *sh_size,
                            uint32_t *sh_link, uint64_t *sh_entsize) {
    int be = elf->be;
    *sh_name = read_u32(p, be);
    *sh_type = read_u32(p + 4, be);
    if (elf->wide) {
        *sh_flags = read_u64(p + 8, be);
        *sh_addr = read_u64(p + 16, be);
        *sh_offset = read_u64(p + 24, be);
        *sh_size = read_u64(p + 32, be);
        *sh_link = read_u32(p + 40, be);
        *sh_entsize = read_u64(p + 56, be);
    } else {
        *sh_flags = read_u32(p + 8, be);
        *sh_addr = read_u32(p + 12, be);
        *sh_offset = read_u32(p + 16, be);
        *sh_size = read_u32(p + 20, be);
        *sh_link = read_u32(p + 24, be);
        *sh_entsize = read_u32(p + 36, be);
    }
}

static int elf_parse_dynamic(const elfView *elf, executableInfo *info,
                             size_t dyn_off, size_t dyn_size,
                             int has_strtab, size_t str_off, size_t str_end) {
    size_t entsz = elf->wide ? 16 : 8;
    if (!byte_span(elf->file->size, dyn_off, dyn_size))
        return exe_error(info, EXE_MALFORMED, "Invalid ELF dynamic section span");
    size_t count = dyn_size / entsz;
    uint64_t dt_strtab = 0, dt_strsz = 0;
    int found_strtab = 0, found_strsz = 0;

    for (size_t i = 0; i < count; ++i) {
        uint8_t entry[16];
        if (!source_read(elf->file, dyn_off + i * entsz, entry, entsz)) return 0;
        uint64_t tag = elf->wide ? read_u64(entry, elf->be) : read_u32(entry, elf->be);
        uint64_t val = elf->wide ? read_u64(entry + 8, elf->be) : read_u32(entry + 4, elf->be);
        if (tag == 0) break; /* DT_NULL */
        if (tag == 5) { dt_strtab = val; found_strtab = 1; } /* DT_STRTAB */
        else if (tag == 10) { dt_strsz = val; found_strsz = 1; } /* DT_STRSZ */
    }

    if (!has_strtab && found_strtab) {
        size_t mapped_off = 0, mapped_end = 0;
        if (elf_vaddr_to_offset(elf, dt_strtab, &mapped_off, &mapped_end)) {
            str_off = mapped_off;
            if (found_strsz && dt_strsz <= mapped_end - mapped_off)
                str_end = mapped_off + (size_t)dt_strsz;
            else
                str_end = mapped_end;
            has_strtab = 1;
        }
    }

    if (!has_strtab) return 1;

    for (size_t i = 0; i < count; ++i) {
        uint8_t entry[16];
        size_t rec_off = dyn_off + i * entsz;
        if (!source_read(elf->file, rec_off, entry, entsz)) return 0;
        uint64_t tag = elf->wide ? read_u64(entry, elf->be) : read_u32(entry, elf->be);
        uint64_t val = elf->wide ? read_u64(entry + 8, elf->be) : read_u32(entry + 4, elf->be);
        if (tag == 0) break;
        if (tag != 1) continue; /* DT_NEEDED */
        if (val >= str_end - str_off) continue;
        char name[256];
        size_t chars, len;
        if (!exe_name(elf->file, str_off + (size_t)val, str_end, 0, name, &chars, &len) || !len)
            continue;
        executableRow *row = exe_add(info, EXE_MODULE, rec_off, entsz, "Needed %s", name);
        if (!row) return 0;
    }
    return 1;
}

static size_t elf_symbol_jump_offset(const elfView *elf, uint16_t st_shndx,
                                     uint64_t st_value, size_t fallback) {
    if (st_shndx == 0 || st_shndx >= 0xff00u)
        return fallback;
    if (st_shndx < elf->shnum) {
        uint8_t sh[64];
        if (elf_read_shdr(elf, st_shndx, sh)) {
            uint32_t sh_name, sh_type, sh_link;
            uint64_t sh_flags, sh_addr, sh_offset, sh_size, sh_entsize;
            elf_shdr_fields(elf, sh, &sh_name, &sh_type, &sh_flags, &sh_addr,
                            &sh_offset, &sh_size, &sh_link, &sh_entsize);
            if (sh_type != 8 && byte_span(elf->file->size, sh_offset, sh_size)) {
                if (elf->e_type == 1) { /* ET_REL: section-relative */
                    if (st_value < sh_size)
                        return (size_t)(sh_offset + st_value);
                } else if (st_value >= sh_addr && st_value - sh_addr < sh_size) {
                    return (size_t)(sh_offset + (st_value - sh_addr));
                }
            }
        }
    }
    size_t mapped = 0;
    if (st_value && elf_vaddr_to_offset(elf, st_value, &mapped, NULL))
        return mapped;
    return fallback;
}

/* Marks where code or data starts in a section; no name of what is there. */
static int elf_is_mapping_symbol(const elfView *elf, unsigned type, const char *name) {
    if (type != ELF_SYMBOL_NOTYPE || name[0] != '$' || !name[1])
        return 0;
    const char *kinds;
    switch (elf->e_machine) {
        case ELF_MACHINE_ARM: kinds = "atd"; break;
        case ELF_MACHINE_AARCH64: kinds = "xd"; break;
        case ELF_MACHINE_RISCV:
            /* The code symbol can carry the instruction set: $xrv64i2p1. */
            if (!strncmp(name, "$xrv", 4))
                return 1;
            kinds = "xd";
            break;
        default: return 0;
    }
    return strchr(kinds, name[1]) && (!name[2] || name[2] == '.');
}

/* Prefer functions to data and to labels, then visible symbols to local ones. */
static uint8_t elf_symbol_rank(unsigned bind, unsigned type) {
    unsigned kind = type == ELF_SYMBOL_FUNC || type == ELF_SYMBOL_IFUNC ? 2
                  : type == ELF_SYMBOL_OBJECT ? 1 : 0;
    return (uint8_t)(kind * 2 + (bind != 0));
}

static int elf_parse_symtab(elfView *elf, executableInfo *info,
                            const char *tag, uint64_t sym_off, uint64_t sym_size,
                            uint64_t entsize, uint32_t strtab_ndx) {
    size_t min_ent = elf->wide ? 24 : 16;
    size_t stride = entsize >= min_ent ? (size_t)entsize : min_ent;
    if (!sym_size || !byte_span(elf->file->size, sym_off, sym_size))
        return 1;
    if (strtab_ndx >= elf->shnum)
        return 1;

    uint8_t str_sh[64];
    if (!elf_read_shdr(elf, strtab_ndx, str_sh)) return 0;
    uint32_t sn, st, sl;
    uint64_t sf, sa, str_off, str_size, se;
    elf_shdr_fields(elf, str_sh, &sn, &st, &sf, &sa, &str_off, &str_size, &sl, &se);
    if (st != 3 || !str_size || !byte_span(elf->file->size, str_off, str_size))
        return 1;

    size_t str_end = (size_t)(str_off + str_size);
    size_t count = (size_t)(sym_size / stride);
    for (size_t i = 1; i < count; ++i) {
        if (elf->inspected++ == ELF_INSPECTION_LIMIT)
            return exe_error(info, EXE_LIMIT, "ELF symbol inspection limit reached");
        size_t rec_off = (size_t)sym_off + i * stride;
        uint8_t sym[24];
        if (!source_read(elf->file, rec_off, sym, min_ent)) return 0;
        uint32_t st_name = read_u32(sym, elf->be);
        uint8_t st_info;
        uint16_t st_shndx;
        uint64_t st_value;
        if (elf->wide) {
            st_info = sym[4];
            st_shndx = read_u16(sym + 6, elf->be);
            st_value = read_u64(sym + 8, elf->be);
        } else {
            st_value = read_u32(sym + 4, elf->be);
            st_info = sym[12];
            st_shndx = read_u16(sym + 14, elf->be);
        }
        if (!st_name || st_name >= str_size) continue;
        char name[256];
        size_t chars, len;
        if (!exe_name(elf->file, (size_t)str_off + st_name, str_end, 0,
                      name, &chars, &len) || !len)
            continue;

        unsigned bind = st_info >> 4, type = st_info & 0xf;
        char bind_buf[12], type_buf[12];
        const char *bind_str = elf_sym_bind(bind, bind_buf);
        const char *type_str = elf_sym_type(type, type_buf);
        /* Bit 0 of an ARM function says that it is Thumb code; it is not at an odd address. */
        uint64_t address = st_value;
        if (elf->e_machine == ELF_MACHINE_ARM &&
            (type == ELF_SYMBOL_FUNC || type == ELF_SYMBOL_IFUNC))
            address &= ~UINT64_C(1);
        size_t jump_off = elf_symbol_jump_offset(elf, st_shndx, address, rec_off);
        executableRow *row;
        if (st_shndx == 0) {
            row = exe_add(info, EXE_IMPORT, jump_off, stride,
                          "[%s] %s (%s %s UND)", tag, name, bind_str, type_str);
        } else {
            row = exe_add(info, EXE_IMPORT, jump_off, stride,
                          "[%s] %s (%s %s val=%" PRIx64 ")",
                          tag, name, bind_str, type_str, st_value);
            /* The value of a thread-local symbol is no address. */
            if (row && st_shndx < 0xff00u && type != ELF_SYMBOL_SECTION &&
                type != ELF_SYMBOL_FILE && type != ELF_SYMBOL_TLS &&
                !elf_is_mapping_symbol(elf, type, name)) {
                row->address = elf->e_type == 1 ? (uint64_t)jump_off : address;
                row->has_address = elf->e_type != 1 || jump_off != rec_off;
                row->name_rank = elf_symbol_rank(bind, type);
            }
        }
        if (!row) return 0;
    }
    return 1;
}

/* Read and check the ELF header and the extents of the header tables. */
static int elf_open(byteSource *file, executableInfo *info, elfView *elf) {
    snprintf(info->format, sizeof(info->format), "ELF");
    size_t size = file->size;
    uint8_t hdr[64];
    if (size < 16 || !source_read(file, 0, hdr, size < 64 ? size : 64))
        return exe_error(info, EXE_MALFORMED, "Truncated ELF header");
    if ((hdr[4] != 1 && hdr[4] != 2) || (hdr[5] != 1 && hdr[5] != 2) || hdr[6] != 1)
        return exe_error(info, EXE_MALFORMED, "Invalid ELF identification fields");

    int wide = hdr[4] == 2;
    int be = hdr[5] == 2;
    size_t min_hdr = wide ? 64 : 52;
    if (size < min_hdr)
        return exe_error(info, EXE_MALFORMED, "Truncated ELF header");
    if (read_u32(hdr + 20, be) != 1)
        return exe_error(info, EXE_MALFORMED, "Unsupported ELF version");

    uint16_t ehsize = read_u16(hdr + (wide ? 52 : 40), be);
    if (ehsize < min_hdr || ehsize > size)
        return exe_error(info, EXE_MALFORMED, "Invalid ELF header size");

    uint16_t e_type = read_u16(hdr + 16, be);
    uint16_t e_machine = read_u16(hdr + 18, be);
    uint64_t entry = wide ? read_u64(hdr + 24, be) : read_u32(hdr + 24, be);
    uint64_t phoff = wide ? read_u64(hdr + 32, be) : read_u32(hdr + 28, be);
    uint64_t shoff = wide ? read_u64(hdr + 40, be) : read_u32(hdr + 32, be);
    size_t phentsize = read_u16(hdr + (wide ? 54 : 42), be);
    uint64_t phnum = read_u16(hdr + (wide ? 56 : 44), be);
    size_t shentsize = read_u16(hdr + (wide ? 58 : 46), be);
    uint64_t shnum = read_u16(hdr + (wide ? 60 : 48), be);
    uint64_t shstrndx = read_u16(hdr + (wide ? 62 : 50), be);

    if ((!shnum && shoff) || phnum == 0xffffu || shstrndx == 0xffffu) {
        if (!shoff || !elf_table_span(size, shoff, 1, shentsize, wide ? 64 : 40))
            return exe_error(info, EXE_MALFORMED, "Invalid ELF extended header table");
        uint8_t zero[64];
        if (!source_read(file, (size_t)shoff, zero, wide ? 64 : 40)) return 0;
        if (read_u32(zero + 4, be) != 0)
            return exe_error(info, EXE_MALFORMED, "Invalid ELF section 0 header");
        if (!shnum)
            shnum = wide ? read_u64(zero + 32, be) : read_u32(zero + 20, be);
        if (phnum == 0xffffu)
            phnum = read_u32(zero + (wide ? 44 : 28), be);
        if (shstrndx == 0xffffu)
            shstrndx = read_u32(zero + (wide ? 40 : 24), be);
    }

    if ((phnum && !phoff) || (shnum && !shoff) ||
        !elf_table_span(size, phoff, phnum, phentsize, wide ? 56 : 32) ||
        !elf_table_span(size, shoff, shnum, shentsize, wide ? 64 : 40))
        return exe_error(info, EXE_MALFORMED, "Invalid ELF program/section header table");

    snprintf(info->format, sizeof(info->format), "%s", wide ? "ELF64" : "ELF32");
    *elf = (elfView){
        .file = file,
        .wide = wide,
        .be = be,
        .e_type = e_type,
        .e_machine = e_machine,
        .entry = entry,
        .ehsize = ehsize,
        .phoff = phoff,
        .phnum = phnum,
        .phentsize = phentsize,
        .shoff = shoff,
        .shnum = shnum,
        .shentsize = shentsize,
        .shstrndx = shstrndx,
    };
    return 1;
}

int exe_parse_elf(byteSource *file, executableInfo *info) {
    elfView elf;
    if (!elf_open(file, info, &elf))
        return 0;
    int wide = elf.wide, be = elf.be;
    size_t size = file->size, phentsize = elf.phentsize, shentsize = elf.shentsize;
    uint64_t phoff = elf.phoff, phnum = elf.phnum;
    uint64_t shoff = elf.shoff, shnum = elf.shnum, shstrndx = elf.shstrndx;

    char type_buf[16], mach_buf[16];
    if (!exe_add(info, EXE_HEADER, 0, elf.ehsize,
                 "%s %s %s %s entry=%" PRIx64 " phdrs=%" PRIu64 " shdrs=%" PRIu64,
                 info->format, be ? "BE" : "LE",
                 elf_type_name(elf.e_type, type_buf),
                 elf_machine_name(elf.e_machine, mach_buf),
                 elf.entry, phnum, shnum))
        return 0;

    int ok = 1;
    int has_pt_dynamic = 0;
    size_t pt_dyn_off = 0, pt_dyn_size = 0;

    /* Program headers (zero-PHDR ELFs are valid and handled cleanly). */
    for (size_t i = 0; ok && i < phnum; ++i) {
        size_t rec_off = (size_t)phoff + i * phentsize;
        uint8_t p[56];
        if (!source_read(file, rec_off, p, wide ? 56 : 32)) { ok = 0; break; }
        uint32_t p_type = read_u32(p, be);
        uint32_t p_flags;
        uint64_t p_offset, p_vaddr, p_filesz, p_memsz;
        if (wide) {
            p_flags = read_u32(p + 4, be);
            p_offset = read_u64(p + 8, be);
            p_vaddr = read_u64(p + 16, be);
            p_filesz = read_u64(p + 32, be);
            p_memsz = read_u64(p + 40, be);
        } else {
            p_offset = read_u32(p + 4, be);
            p_vaddr = read_u32(p + 8, be);
            p_filesz = read_u32(p + 16, be);
            p_memsz = read_u32(p + 20, be);
            p_flags = read_u32(p + 24, be);
        }
        if ((p_filesz && !byte_span(size, p_offset, p_filesz)) ||
            (p_type == 1 && p_filesz > p_memsz)) {
            ok = exe_error(info, EXE_MALFORMED, "ELF program header extends past file");
            break;
        }
        if (p_type == 1 && !elf_add_load(&elf, info, p_vaddr, p_offset, p_filesz)) {
            ok = 0;
            break;
        }
        if (p_type == 2 && p_filesz && !has_pt_dynamic) {
            has_pt_dynamic = 1;
            pt_dyn_off = (size_t)p_offset;
            pt_dyn_size = (size_t)p_filesz;
        }
        char pt_buf[20];
        size_t jump_off = (p_filesz && p_offset < size) ? (size_t)p_offset : rec_off;
        size_t jump_len = (p_filesz && p_offset < size) ? (size_t)p_filesz : phentsize;
        if (!exe_add(info, EXE_REGION, jump_off, jump_len,
                     "Phdr[%zu] %s %c%c%c vaddr=%" PRIx64 " off=%" PRIx64 " filesz=%" PRIx64 " memsz=%" PRIx64,
                     i, elf_phdr_type_name(p_type, pt_buf),
                     (p_flags & 4) ? 'r' : '-',
                     (p_flags & 2) ? 'w' : '-',
                     (p_flags & 1) ? 'x' : '-',
                     p_vaddr, p_offset, p_filesz, p_memsz)) {
            ok = 0;
            break;
        }
    }

    /* Locate .shstrtab if present. */
    int has_shstrtab = 0;
    size_t shstr_off = 0, shstr_end = 0;
    if (ok && shstrndx > 0 && shstrndx < shnum) {
        uint8_t sbuf[64];
        if (elf_read_shdr(&elf, (size_t)shstrndx, sbuf)) {
            uint32_t sn, st, sl;
            uint64_t sf, sa, so, ss, se;
            elf_shdr_fields(&elf, sbuf, &sn, &st, &sf, &sa, &so, &ss, &sl, &se);
            if (st == 3 && ss && byte_span(size, so, ss)) {
                has_shstrtab = 1;
                shstr_off = (size_t)so;
                shstr_end = (size_t)(so + ss);
            }
        }
    }

    /* Section headers. */
    int parsed_dynamic = 0;
    for (size_t i = 0; ok && i < shnum; ++i) {
        uint8_t sh[64];
        if (!elf_read_shdr(&elf, i, sh)) { ok = 0; break; }
        uint32_t sh_name, sh_type, sh_link;
        uint64_t sh_flags, sh_addr, sh_offset, sh_size, sh_entsize;
        elf_shdr_fields(&elf, sh, &sh_name, &sh_type, &sh_flags, &sh_addr,
                        &sh_offset, &sh_size, &sh_link, &sh_entsize);
        if (sh_type == 0) continue; /* SHT_NULL */
        if (sh_type != 8 && !byte_span(size, sh_offset, sh_size)) {
            ok = exe_error(info, EXE_MALFORMED, "ELF section extends past file");
            break;
        }
        char name[256] = "(unnamed)";
        if (has_shstrtab && sh_name < shstr_end - shstr_off) {
            size_t chars, len;
            char tmp[256];
            if (exe_name(file, shstr_off + sh_name, shstr_end, 0, tmp, &chars, &len) && len)
                memcpy(name, tmp, len + 1);
        }
        char flags_str[4] = "---";
        if (sh_flags & 1) flags_str[0] = 'W';
        if (sh_flags & 2) flags_str[1] = 'A';
        if (sh_flags & 4) flags_str[2] = 'X';

        char st_buf[20];
        size_t rec_off = (size_t)shoff + i * shentsize;
        size_t jump_off = (sh_type != 8 && sh_size) ? (size_t)sh_offset : rec_off;
        size_t jump_len = (sh_type != 8 && sh_size) ? (size_t)sh_size : shentsize;
        if (!exe_add(info, EXE_REGION, jump_off, jump_len,
                     "Section %s %s %s addr=%" PRIx64 " off=%" PRIx64 " size=%" PRIx64,
                     name, elf_shdr_type_name(sh_type, st_buf), flags_str,
                     sh_addr, sh_offset, sh_size)) {
            ok = 0;
            break;
        }
    }

    /* Second pass on sections for SHT_DYNAMIC, SHT_DYNSYM, SHT_SYMTAB. */
    for (size_t i = 0; ok && i < shnum; ++i) {
        uint8_t sh[64];
        if (!elf_read_shdr(&elf, i, sh)) { ok = 0; break; }
        uint32_t sh_name, sh_type, sh_link;
        uint64_t sh_flags, sh_addr, sh_offset, sh_size, sh_entsize;
        elf_shdr_fields(&elf, sh, &sh_name, &sh_type, &sh_flags, &sh_addr,
                        &sh_offset, &sh_size, &sh_link, &sh_entsize);
        if (sh_type == 6 && sh_size && !parsed_dynamic) { /* SHT_DYNAMIC */
            int has_dynstr = 0;
            size_t dynstr_off = 0, dynstr_end = 0;
            if (sh_link < shnum) {
                uint8_t lsh[64];
                if (elf_read_shdr(&elf, sh_link, lsh)) {
                    uint32_t ln, lt, ll;
                    uint64_t lf, la, lo, ls, le;
                    elf_shdr_fields(&elf, lsh, &ln, &lt, &lf, &la, &lo, &ls, &ll, &le);
                    if (lt == 3 && ls && byte_span(size, lo, ls)) {
                        has_dynstr = 1;
                        dynstr_off = (size_t)lo;
                        dynstr_end = (size_t)(lo + ls);
                    }
                }
            }
            ok = elf_parse_dynamic(&elf, info, (size_t)sh_offset, (size_t)sh_size,
                                   has_dynstr, dynstr_off, dynstr_end);
            parsed_dynamic = 1;
        } else if (sh_type == 11) { /* SHT_DYNSYM */
            ok = elf_parse_symtab(&elf, info, "dynsym", sh_offset, sh_size,
                                  sh_entsize, sh_link);
        } else if (sh_type == 2) { /* SHT_SYMTAB */
            ok = elf_parse_symtab(&elf, info, "symtab", sh_offset, sh_size,
                                  sh_entsize, sh_link);
        }
    }

    if (ok && !parsed_dynamic && has_pt_dynamic) {
        ok = elf_parse_dynamic(&elf, info, pt_dyn_off, pt_dyn_size, 0, 0, 0);
    }

    free(elf.loads);
    return ok;
}

/* --- Relocated operands of object files --- */

typedef struct elfRelocations {
    uint64_t offset, size;       /* The relocation table. */
    size_t stride;
    int has_addend;              /* SHT_RELA; SHT_REL keeps the addend in the field. */
    uint64_t code, code_size;    /* The section it applies to. */
    uint64_t symbols, symbols_size;
    size_t symbol_stride;
    size_t strings, strings_end; /* Equal if there are no usable names. */
} elfRelocations;

/* Describe the table in section header sh. Zero if it does not relocate code. */
static int elf_relocation_table(const elfView *elf, const uint8_t sh[64],
                                elfRelocations *table) {
    uint32_t name, type, link;
    uint64_t flags, address, offset, size, stride;
    elf_shdr_fields(elf, sh, &name, &type, &flags, &address, &offset, &size, &link, &stride);
    if (type != 4 && type != 9)
        return 0;
    size_t least = type == 4 ? (elf->wide ? 24 : 12) : (elf->wide ? 16 : 8);
    *table = (elfRelocations){
        .offset = offset, .size = size, .has_addend = type == 4,
        .stride = stride >= least ? (size_t)stride : least,
    };
    uint8_t other[64];
    uint32_t target = read_u32(sh + (elf->wide ? 44 : 28), elf->be);
    if (target >= elf->shnum || !elf_read_shdr(elf, target, other))
        return 0;
    elf_shdr_fields(elf, other, &name, &type, &flags, &address,
                    &table->code, &table->code_size, &target, &stride);
    if (type == 8 || !(flags & 4))
        return 0;
    uint32_t strings;
    if (link >= elf->shnum || !elf_read_shdr(elf, link, other))
        return 1;
    elf_shdr_fields(elf, other, &name, &type, &flags, &address,
                    &table->symbols, &table->symbols_size, &strings, &stride);
    table->symbol_stride = stride >= (elf->wide ? 24 : 16) ? (size_t)stride
                                                           : (elf->wide ? 24 : 16);
    if (type != 2 || !byte_span(elf->file->size, table->symbols, table->symbols_size) ||
        strings >= elf->shnum || !elf_read_shdr(elf, strings, other))
        return 1;
    elf_shdr_fields(elf, other, &name, &type, &flags, &address, &offset, &size, &link, &stride);
    if (type == 3 && byte_span(elf->file->size, offset, size)) {
        table->strings = (size_t)offset;
        table->strings_end = (size_t)(offset + size);
    }
    return 1;
}

/* Whether the operand refers to the symbol itself, not to an address near it. x86
   counts from the end of its 4-byte field, which the addend makes up for. */
static int elf_relocation_is_exact(const elfView *elf, uint32_t type, int64_t addend) {
    int relative = 0;
    if (elf->e_machine == ELF_MACHINE_386)
        relative = type == 2 || type == 4;               /* PC32, PLT32 */
    else if (elf->e_machine == ELF_MACHINE_X86_64)
        relative = type == 2 || type == 4 || type == 9 ||    /* PC32, PLT32, GOTPCREL */
                   type == 41 || type == 42;             /* GOTPCRELX, REX_GOTPCRELX */
    return addend == (relative ? -4 : 0);
}

/* The name of a symbol, or NULL. */
static char *elf_relocation_symbol(const elfView *elf, const elfRelocations *table,
                                   uint32_t symbol) {
    size_t record = elf->wide ? 24 : 16;
    if (!symbol || table->strings == table->strings_end ||
        symbol >= table->symbols_size / table->symbol_stride)
        return NULL;
    uint8_t sym[24];
    if (!source_read(elf->file, (size_t)table->symbols + symbol * table->symbol_stride,
                     sym, record))
        return NULL;
    uint32_t offset = read_u32(sym, elf->be);
    unsigned type = sym[elf->wide ? 4 : 12] & 0xf;
    char name[256];
    size_t start, length;
    if (!offset || type == ELF_SYMBOL_SECTION ||
        offset >= table->strings_end - table->strings ||
        !exe_name(elf->file, table->strings + offset, table->strings_end, 0,
                  name, &start, &length) || !length)
        return NULL;
    return strdup(name);
}

static int elf_collect_relocations(elfView *elf, const elfRelocations *table,
                                   executableSymbols *relocations) {
    size_t width = elf->wide ? 8 : 4;
    if (!byte_span(elf->file->size, table->offset, table->size) ||
        !byte_span(elf->file->size, table->code, table->code_size))
        return 0;
    for (uint64_t i = 0; i < table->size / table->stride; ++i) {
        uint8_t entry[24];
        if (elf->inspected++ == ELF_INSPECTION_LIMIT ||
            !source_read(elf->file, (size_t)(table->offset + i * table->stride), entry,
                         width * (table->has_addend ? 3 : 2)))
            return 0;
        uint64_t field = elf->wide ? read_u64(entry, elf->be) : read_u32(entry, elf->be);
        uint64_t info = elf->wide ? read_u64(entry + 8, elf->be) : read_u32(entry + 4, elf->be);
        uint32_t type = (uint32_t)(elf->wide ? info & UINT32_MAX : info & 0xff);
        uint32_t symbol = (uint32_t)(elf->wide ? info >> 32 : info >> 8);
        if (!type || field >= table->code_size)
            continue;
        size_t offset = (size_t)(table->code + field);
        int64_t addend = 0;
        int known = 1;
        if (table->has_addend) {
            addend = elf->wide ? (int64_t)read_u64(entry + 16, elf->be)
                               : (int32_t)read_u32(entry + 8, elf->be);
        } else {
            /* Other machines spread the addend over the bits of the instruction. */
            uint8_t place[4];
            known = elf->e_machine == ELF_MACHINE_386 &&
                    source_read(elf->file, offset, place, sizeof(place));
            if (known)
                addend = (int32_t)read_u32(place, elf->be);
        }
        char *name = known && elf_relocation_is_exact(elf, type, addend)
            ? elf_relocation_symbol(elf, table, symbol) : NULL;
        if (!exe_symbols_add(relocations, (executableSymbol){
                .address = offset, .name = name, .priority = name != NULL, .order = (size_t)i}))
            return 0;
    }
    return 1;
}

int exe_collect_elf_relocations(byteSource *file, executableSymbols *relocations) {
    uint8_t magic[4];
    if (file->size < sizeof(magic) || !source_read(file, 0, magic, sizeof(magic)) ||
        memcmp(magic, "\x7f" "ELF", sizeof(magic)) != 0)
        return 1;
    executableInfo unused = {0};
    elfView elf;
    if (!elf_open(file, &unused, &elf))
        return 0;
    if (elf.e_type != 1)         /* ET_REL */
        return 1;
    for (size_t i = 0; i < elf.shnum; ++i) {
        uint8_t sh[64];
        elfRelocations table;
        if (!elf_read_shdr(&elf, i, sh))
            return 0;
        if (elf_relocation_table(&elf, sh, &table) &&
            !elf_collect_relocations(&elf, &table, relocations))
            return 0;
    }
    return 1;
}
