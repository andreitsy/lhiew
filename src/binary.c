#include "lhiew/types.h"
#include "lhiew/binary.h"
#include "lhiew/archive.h"
#include "byte_reader.h"
#include "nlm_internal.h"

#include <string.h>

static int table_span(size_t size, uint64_t offset, uint64_t count,
                      uint64_t stride, size_t minimum_stride) {
    if (!count) return offset <= size;
    return stride >= minimum_stride && offset <= size &&
           count <= (size - (size_t)offset) / stride;
}

static int set_region(size_t size, uint64_t offset, uint64_t length,
                      uint64_t address, int executable, binaryRegion *region) {
    if (!length || !byte_span(size, offset, length) || length - 1 > UINT64_MAX - address)
        return 0;
    *region = (binaryRegion){(size_t)offset, (size_t)length, address, executable};
    return 1;
}

static int contains(const binaryRegion *region, size_t offset) {
    return offset >= region->offset && offset - region->offset < region->size;
}

/* Copy the start of a record, as much of it as the source has. */
static int read_head(byteSource *file, size_t offset, uint8_t *bytes, size_t length) {
    size_t left = offset < file->size ? file->size - offset : 0;
    memset(bytes, 0, length);
    return source_read(file, offset, bytes, left < length ? left : length);
}

static void set_architecture(binaryInfo *info, architectureId id, int be) {
    info->architecture.id = id;
    info->architecture.big_endian = be;
    info->architecture.x86_mode = MODE_LONG_COMPAT_32;
}

static int supported_byte_order(architectureSpec architecture) {
    switch (architecture.id) {
        case ARCH_SPARC32: case ARCH_SPARC64: case ARCH_SYSTEMZ: case ARCH_M68K:
            return architecture.big_endian;
        case ARCH_RISCV32: case ARCH_RISCV64: case ARCH_TRICORE:
        case ARCH_XCORE: case ARCH_TMS320C64X:
            return !architecture.big_endian;
        default:
            return 1;
    }
}

static void elf_architecture(binaryInfo *info, uint16_t machine, uint32_t flags,
                             uint64_t entry) {
    int wide = info->container_64;
    int be = info->container_big_endian;
    architectureId id = ARCH_UNKNOWN;
    switch (machine) {
        case 2: case 18: id = ARCH_SPARC32; break;
        case 3: case 6: id = ARCH_X86; be = 0; break;
        case 4: id = ARCH_M68K; break;
        case 8: case 10: {
            unsigned isa = flags >> 28;
            wide = wide || isa == 2 || isa == 3 || isa == 4 || isa == 6 || isa == 8;
            /* MIPS16, microMIPS and release 6 need distinct decoder profiles. */
            if (!(flags & 0x06000000) && isa != 9 && isa != 10)
                id = wide ? ARCH_MIPS64 : ARCH_MIPS32;
            break;
        }
        case 20: id = ARCH_PPC32; break;
        case 21: id = ARCH_PPC64; break;
        case 22: id = ARCH_SYSTEMZ; break;
        case 40:
            id = entry & 1 ? ARCH_THUMB : ARCH_ARM;
            if (flags & 0x00800000) be = 0; /* ARM BE8 instruction encoding. */
            break;
        case 42: id = ARCH_SH; break;
        case 43: id = ARCH_SPARC64; break;
        case 44: id = ARCH_TRICORE; break;
        case 62: id = ARCH_X86; be = 0; break;
        case 140: id = ARCH_TMS320C64X; break;
        case 183: id = ARCH_AARCH64; be = 0; break;
        case 203: id = ARCH_XCORE; break;
        case 243: id = wide || (flags & 0x20) ? ARCH_RISCV64 : ARCH_RISCV32; break;
        case 247: id = ARCH_EBPF; break;
    }
    set_architecture(info, id, be);
    if (machine == 62) info->architecture.x86_mode = MODE_LONG_COMPAT_64;
}

static int elf_section(byteSource *file, const binaryInfo *info,
                       size_t index, binaryRegion *region) {
    uint8_t p[64];
    if (!source_read(file, info->secondary_offset + index * info->secondary_stride, p,
                     info->container_64 ? 64 : 40)) return 0;
    int be = info->container_big_endian;
    uint32_t type = read_u32(p + 4, be);
    if (!type || type == 8) return 0; /* SHT_NULL and SHT_NOBITS have no bytes. */
    uint64_t flags = info->container_64 ? read_u64(p + 8, be) : read_u32(p + 8, be);
    uint64_t address = info->container_64 ? read_u64(p + 16, be) : read_u32(p + 12, be);
    uint64_t offset = info->container_64 ? read_u64(p + 24, be) : read_u32(p + 16, be);
    uint64_t length = info->container_64 ? read_u64(p + 32, be) : read_u32(p + 20, be);
    return set_region(file->size, offset, length, address, !!(flags & 4), region);
}

static int elf_segment(byteSource *file, const binaryInfo *info,
                       size_t index, binaryRegion *region) {
    uint8_t p[56];
    if (!source_read(file, info->table_offset + index * info->table_stride, p,
                     info->container_64 ? 56 : 32)) return 0;
    int be = info->container_big_endian;
    if (read_u32(p, be) != 1) return 0; /* PT_LOAD */
    uint64_t offset = info->container_64 ? read_u64(p + 8, be) : read_u32(p + 4, be);
    uint64_t address = info->container_64 ? read_u64(p + 16, be) : read_u32(p + 8, be);
    uint64_t length = info->container_64 ? read_u64(p + 32, be) : read_u32(p + 16, be);
    uint32_t flags = read_u32(p + (info->container_64 ? 4 : 24), be);
    return set_region(file->size, offset, length, address, !!(flags & 1), region);
}

static void choose_entry(binaryInfo *info, const binaryRegion *region,
                         uint64_t address, int *exact) {
    if (region->executable && !info->has_entry) {
        info->has_entry = 1;
        info->entry_offset = region->offset;
    }
    if (!*exact && region->executable && address >= region->address &&
        address - region->address < region->size) {
        info->has_entry = 1;
        info->entry_offset = region->offset + (size_t)(address - region->address);
        *exact = 1;
    }
}

static int detect_elf(byteSource *file, binaryInfo *info) {
    info->format = BINARY_FORMAT_ELF;
    size_t size = file->size;
    uint8_t data[64];
    if (!read_head(file, 0, data, sizeof(data)) || size < 16 || (data[4] != 1 && data[4] != 2) ||
        (data[5] != 1 && data[5] != 2) || data[6] != 1) return 0;
    info->container_64 = data[4] == 2;
    info->container_big_endian = data[5] == 2;
    int wide = info->container_64;
    int be = info->container_big_endian;
    size_t header = wide ? 64 : 52;
    if (size < header || read_u32(data + 20, be) != 1 ||
        read_u16(data + (wide ? 52 : 40), be) < header ||
        read_u16(data + (wide ? 52 : 40), be) > size) return 0;
    info->is_object = read_u16(data + 16, be) == 1;
    uint64_t entry = wide ? read_u64(data + 24, be) : read_u32(data + 24, be);
    uint64_t phoff = wide ? read_u64(data + 32, be) : read_u32(data + 28, be);
    uint64_t shoff = wide ? read_u64(data + 40, be) : read_u32(data + 32, be);
    uint32_t flags = read_u32(data + (wide ? 48 : 36), be);
    uint64_t phnum = read_u16(data + (wide ? 56 : 44), be);
    uint64_t shnum = read_u16(data + (wide ? 60 : 48), be);
    size_t phstride = read_u16(data + (wide ? 54 : 42), be);
    size_t shstride = read_u16(data + (wide ? 58 : 46), be);
    if ((!shnum && shoff) || phnum == 0xffff) {
        if (!shoff || !table_span(size, shoff, 1, shstride, wide ? 64 : 40)) return 0;
        uint8_t zero[64];
        if (!source_read(file, (size_t)shoff, zero, wide ? 64 : 40)) return 0;
        if (read_u32(zero + 4, be)) return 0;
        if (!shnum) shnum = wide ? read_u64(zero + 32, be) : read_u32(zero + 20, be);
        if (phnum == 0xffff) phnum = read_u32(zero + (wide ? 44 : 28), be);
    }
    if ((phnum && !phoff) || (shnum && !shoff) ||
        !table_span(size, phoff, phnum, phstride, wide ? 56 : 32) ||
        !table_span(size, shoff, shnum, shstride, wide ? 64 : 40)) return 0;
    info->table_offset = (size_t)phoff;
    info->table_count = (size_t)phnum;
    info->table_stride = phstride;
    info->secondary_offset = (size_t)shoff;
    info->secondary_count = (size_t)shnum;
    info->secondary_stride = shstride;
    elf_architecture(info, read_u16(data + 18, be), flags, entry);
    if (info->architecture.id == ARCH_THUMB) entry &= ~(uint64_t)1;
    int exact = 0;
    /* Sections offer tighter instruction-alignment boundaries than segments. */
    for (size_t i = 0; i < info->secondary_count; ++i) {
        uint8_t p[64];
        if (!source_read(file, info->secondary_offset + i * shstride, p, wide ? 64 : 40)) return 0;
        uint32_t type = read_u32(p + 4, be);
        if (!type || type == 8) continue;
        uint64_t offset = wide ? read_u64(p + 24, be) : read_u32(p + 16, be);
        uint64_t length = wide ? read_u64(p + 32, be) : read_u32(p + 20, be);
        uint64_t address = wide ? read_u64(p + 16, be) : read_u32(p + 12, be);
        if (!byte_span(size, offset, length) || (length && length - 1 > UINT64_MAX - address)) return 0;
        binaryRegion region;
        if (elf_section(file, info, i, &region)) choose_entry(info, &region, entry, &exact);
    }
    for (size_t i = 0; i < info->table_count; ++i) {
        uint8_t p[56];
        if (!source_read(file, info->table_offset + i * phstride, p, wide ? 56 : 32)) return 0;
        uint64_t offset = wide ? read_u64(p + 8, be) : read_u32(p + 4, be);
        uint64_t length = wide ? read_u64(p + 32, be) : read_u32(p + 16, be);
        uint64_t memsize = wide ? read_u64(p + 40, be) : read_u32(p + 20, be);
        uint64_t address = wide ? read_u64(p + 16, be) : read_u32(p + 8, be);
        if (!byte_span(size, offset, length) || (length && length - 1 > UINT64_MAX - address) ||
            (read_u32(p, be) == 1 && length > memsize)) return 0;
        binaryRegion region;
        if (elf_segment(file, info, i, &region)) choose_entry(info, &region, entry, &exact);
    }
    return 1;
}

static void pe_architecture(binaryInfo *info, uint16_t machine) {
    architectureId id = ARCH_UNKNOWN;
    switch (machine) {
        case 0x14c: case 0x8664: id = ARCH_X86; break;
        case 0x1c0: id = ARCH_ARM; break;
        case 0x1c2: case 0x1c4: id = ARCH_THUMB; break;
        case 0xaa64: id = ARCH_AARCH64; break;
        case 0xa641:
            id = ARCH_AARCH64;
            info->hybrid_pe = BINARY_HYBRID_PE_ARM64EC;
            break;
        case 0xa64e:
            id = ARCH_AARCH64;
            info->hybrid_pe = BINARY_HYBRID_PE_ARM64X;
            break;
        case 0x166: case 0x169: id = ARCH_MIPS32; break;
        case 0x1f0: case 0x1f1: id = ARCH_PPC32; break;
        case 0x1a2: case 0x1a3: case 0x1a6: case 0x1a8: id = ARCH_SH; break;
        case 0x5032: id = ARCH_RISCV32; break;
        case 0x5064: id = ARCH_RISCV64; break;
    }
    set_architecture(info, id, 0);
    if (machine == 0x8664) info->architecture.x86_mode = MODE_LONG_COMPAT_64;
}

static int pe_section(byteSource *file, const binaryInfo *info,
                      size_t index, binaryRegion *region) {
    uint8_t p[40];
    if (!source_read(file, info->table_offset + index * 40, p, sizeof(p))) return 0;
    uint64_t offset = read_u32(p + 20, 0);
    uint64_t length = read_u32(p + 16, 0);
    uint64_t virtual_size = read_u32(p + 8, 0);
    uint64_t address = read_u32(p + 12, 0);
    if (offset < info->stripped_size || address > UINT64_MAX - info->image_base) return 0;
    offset -= info->stripped_size;
    if (virtual_size && virtual_size < length) length = virtual_size;
    return set_region(file->size, offset, length, info->image_base + address,
                      !!(read_u32(p + 36, 0) & 0x20000000), region);
}

static int validate_pe_sections(byteSource *file, binaryInfo *info,
                                uint64_t entry) {
    size_t size = file->size;
    if (!table_span(size, info->table_offset, info->table_count, 40, 40)) return 0;
    int exact = 0;
    for (size_t i = 0; i < info->table_count; ++i) {
        uint8_t p[40];
        if (!source_read(file, info->table_offset + i * 40, p, sizeof(p))) return 0;
        uint64_t length = read_u32(p + 16, 0);
        uint64_t offset = read_u32(p + 20, 0);
        uint64_t address = read_u32(p + 12, 0);
        if (length && (offset < info->stripped_size ||
            !byte_span(size, offset - info->stripped_size, length))) return 0;
        if (address > UINT64_MAX - info->image_base ||
            (length && length - 1 > UINT64_MAX - (info->image_base + address))) return 0;
        binaryRegion region;
        if (pe_section(file, info, i, &region)) choose_entry(info, &region, entry, &exact);
    }
    return 1;
}

static int pe_rva_span(byteSource *file, const binaryInfo *info,
                       size_t size_of_headers, uint32_t rva, size_t min_len,
                       size_t *out_offset, size_t *out_avail) {
    if (size_of_headers <= file->size && rva < size_of_headers) {
        size_t avail = size_of_headers - rva;
        if (avail < min_len) return 0;
        *out_offset = rva;
        *out_avail = avail;
        return 1;
    }
    for (size_t i = 0; i < info->table_count; ++i) {
        uint8_t p[40];
        if (!source_read(file, info->table_offset + i * 40, p, sizeof(p)))
            return 0;
        uint32_t sec_va = read_u32(p + 12, 0);
        uint32_t raw_size = read_u32(p + 16, 0);
        uint32_t raw_off = read_u32(p + 20, 0);
        uint32_t virt_size = read_u32(p + 8, 0);
        uint32_t mapped = raw_size;
        if (virt_size && virt_size < mapped)
            mapped = virt_size;
        if (!mapped || raw_off < info->stripped_size)
            continue;
        size_t file_off = raw_off - info->stripped_size;
        if (!byte_span(file->size, file_off, mapped))
            continue;
        if (rva >= sec_va && rva - sec_va < mapped) {
            size_t delta = (size_t)(rva - sec_va);
            size_t avail = (size_t)mapped - delta;
            if (avail < min_len) return 0;
            *out_offset = file_off + delta;
            *out_avail = avail;
            return 1;
        }
    }
    return 0;
}

static void detect_pe_hybrid(byteSource *file, size_t dir_table,
                             uint32_t directories, size_t size_of_headers,
                             uint16_t machine, binaryInfo *info) {
    if (!info->container_64 || directories <= 10)
        return;
    uint8_t dir[8];
    if (!source_read(file, dir_table + 10 * 8, dir, sizeof(dir)))
        return;
    uint32_t lc_rva = read_u32(dir, 0);
    uint32_t lc_dir_size = read_u32(dir + 4, 0);
    if (!lc_rva || !lc_dir_size)
        return;
    size_t lc_off = 0, lc_avail = 0;
    if (!pe_rva_span(file, info, size_of_headers, lc_rva, 4, &lc_off, &lc_avail))
        return;
    uint32_t lc_size = source_le32(file, lc_off);
    size_t eff = (lc_size >= 4 && lc_size <= lc_avail)
        ? (size_t)lc_size : (lc_dir_size <= lc_avail ? (size_t)lc_dir_size : 0);
    if (eff < 0xd0)
        return;

    uint64_t dvrt_va = source_le64(file, lc_off + 0xc0);
    uint64_t chpe_va = source_le64(file, lc_off + 0xc8);
    uint32_t dvrt_sec_off = eff >= 0xe8 ? source_le32(file, lc_off + 0xe0) : 0;
    uint16_t dvrt_sec = eff >= 0xe8 ? source_le16(file, lc_off + 0xe4) : 0;

    int has_arm64x = 0;
    size_t dvrt_off = 0, dvrt_avail = 0;
    int have_dvrt = 0;
    if (dvrt_sec > 0 && dvrt_sec <= info->table_count) {
        uint8_t sec[40];
        if (source_read(file, info->table_offset + (size_t)(dvrt_sec - 1) * 40, sec, sizeof(sec))) {
            uint32_t raw_size = read_u32(sec + 16, 0);
            uint32_t raw_ptr = read_u32(sec + 20, 0);
            if (raw_ptr >= info->stripped_size && dvrt_sec_off <= raw_size) {
                size_t cand_off = (size_t)(raw_ptr - info->stripped_size) + dvrt_sec_off;
                size_t cand_avail = (size_t)(raw_size - dvrt_sec_off);
                if (cand_avail >= 8 && byte_span(file->size, cand_off, cand_avail)) {
                    dvrt_off = cand_off;
                    dvrt_avail = cand_avail;
                    have_dvrt = 1;
                }
            }
        }
    } else if (dvrt_va > info->image_base && dvrt_va - info->image_base <= UINT32_MAX) {
        have_dvrt = pe_rva_span(file, info, size_of_headers,
                                (uint32_t)(dvrt_va - info->image_base),
                                8, &dvrt_off, &dvrt_avail);
    }

    if (have_dvrt) {
        uint8_t dhdr[8];
        if (source_read(file, dvrt_off, dhdr, sizeof(dhdr))) {
            uint32_t ver = read_u32(dhdr, 0);
            uint32_t tbl_size = read_u32(dhdr + 4, 0);
            if ((ver == 1 || ver == 2) && tbl_size > 0 && byte_span(dvrt_avail, 8, tbl_size)) {
                size_t cur = dvrt_off + 8;
                size_t end = cur + tbl_size;
                for (size_t i = 0; i < 256 && cur < end; ++i) {
                    if (ver == 1) {
                        uint8_t ent[12];
                        if (!byte_span(end, cur, sizeof(ent)) ||
                            !source_read(file, cur, ent, sizeof(ent)))
                            break;
                        uint64_t sym = read_u64(ent, 0);
                        uint32_t reloc_sz = read_u32(ent + 8, 0);
                        if (!byte_span(end, cur + sizeof(ent), reloc_sz))
                            break;
                        if (sym == 6u) {
                            has_arm64x = 1;
                            break;
                        }
                        cur += sizeof(ent) + (size_t)reloc_sz;
                    } else {
                        uint8_t ent[24];
                        if (!byte_span(end, cur, sizeof(ent)) ||
                            !source_read(file, cur, ent, sizeof(ent)))
                            break;
                        uint32_t hdr_sz = read_u32(ent, 0);
                        uint32_t fixup_sz = read_u32(ent + 4, 0);
                        uint64_t sym = read_u64(ent + 8, 0);
                        if (hdr_sz < sizeof(ent) || !byte_span(end, cur, hdr_sz) ||
                            !byte_span(end, cur + hdr_sz, fixup_sz))
                            break;
                        if (sym == 6u) {
                            has_arm64x = 1;
                            break;
                        }
                        cur += (size_t)hdr_sz + (size_t)fixup_sz;
                    }
                }
            }
        }
    }

    int has_chpe = 0;
    if (chpe_va > info->image_base && chpe_va - info->image_base <= UINT32_MAX) {
        size_t chpe_off = 0, chpe_avail = 0;
        uint32_t chpe_rva = (uint32_t)(chpe_va - info->image_base);
        if (pe_rva_span(file, info, size_of_headers, chpe_rva, 0x50, &chpe_off, &chpe_avail)) {
            uint8_t meta[0x50];
            if (source_read(file, chpe_off, meta, sizeof(meta))) {
                uint32_t ver = read_u32(meta, 0);
                uint32_t cm_rva = read_u32(meta + 4, 0);
                uint32_t cm_count = read_u32(meta + 8, 0);
                if (ver >= 1 && ver <= 2) {
                    if (!cm_count) {
                        has_chpe = 1;
                    } else if (cm_count <= 4096 && cm_rva) {
                        size_t cm_off = 0, cm_avail = 0;
                        if (pe_rva_span(file, info, size_of_headers, cm_rva,
                                        (size_t)cm_count * 8, &cm_off, &cm_avail))
                            has_chpe = 1;
                    }
                }
            }
        }
    }

    if (has_arm64x) {
        info->hybrid_pe = BINARY_HYBRID_PE_ARM64X;
    } else if (has_chpe && info->hybrid_pe == BINARY_HYBRID_PE_NONE &&
               (machine == 0xaa64 || machine == 0x8664 || machine == 0xa641)) {
        info->hybrid_pe = BINARY_HYBRID_PE_ARM64EC;
    }
}

static int detect_pe(byteSource *file, size_t offset, binaryInfo *info) {
    info->format = BINARY_FORMAT_PE;
    size_t size = file->size;
    uint8_t coff[20], optional[112];
    if (!byte_span(size, offset, 24) ||
        !source_read(file, offset + 4, coff, sizeof(coff))) return 0;
    size_t optional_size = read_u16(coff + 16, 0);
    if (!byte_span(size, offset + 24, optional_size) || optional_size < 2) return 0;
    if (!read_head(file, offset + 24, optional, sizeof(optional))) return 0;
    unsigned magic = read_u16(optional, 0);
    if (magic != 0x10b && magic != 0x20b) return 0;
    int wide = magic == 0x20b;
    size_t fixed = wide ? 112 : 96;
    if (optional_size < fixed) return 0;
    uint32_t directories = read_u32(optional + (wide ? 108 : 92), 0);
    if (directories > (optional_size - fixed) / 8) return 0;
    info->container_64 = wide;
    info->table_offset = offset + 24 + optional_size;
    info->table_count = read_u16(coff + 2, 0);
    info->table_stride = 40;
    info->image_base = wide ? read_u64(optional + 24, 0) : read_u32(optional + 28, 0);
    info->section_alignment = read_u32(optional + 32, 0);
    uint64_t entry = read_u32(optional + 16, 0);
    if (entry > UINT64_MAX - info->image_base) return 0;
    uint16_t machine = read_u16(coff, 0);
    pe_architecture(info, machine);
    if (!validate_pe_sections(file, info, info->image_base + entry))
        return 0;
    detect_pe_hybrid(file, offset + 24 + fixed, directories,
                     read_u32(optional + 60, 0), machine, info);
    return 1;
}

static int detect_te(byteSource *file, binaryInfo *info) {
    info->format = BINARY_FORMAT_TE;
    uint8_t data[40];
    if (!source_read(file, 0, data, sizeof(data)) || read_u16(data + 6, 0) < 40) return 0;
    info->stripped_size = read_u16(data + 6, 0) - 40;
    info->table_offset = 40;
    info->table_count = data[4];
    info->table_stride = 40;
    info->image_base = read_u64(data + 16, 0);
    uint64_t entry = read_u32(data + 8, 0);
    if (entry > UINT64_MAX - info->image_base) return 0;
    pe_architecture(info, read_u16(data + 2, 0));
    return validate_pe_sections(file, info, info->image_base + entry);
}

static int ne_segment(byteSource *file, const binaryInfo *info,
                      size_t index, binaryRegion *region) {
    uint8_t p[8];
    if (!source_read(file, info->table_offset + index * 8, p, sizeof(p))) return 0;
    uint16_t sector = read_le16(p);
    uint32_t length = read_le16(p + 2);
    uint16_t flags = read_le16(p + 4);
    if (!sector || info->page_shift >= 32u) return 0;
    uint64_t offset = (uint64_t)sector << info->page_shift;
    if (!length) length = 65536u;
    uint64_t address = ((uint64_t)(index + 1) << 16);
    return set_region(file->size, offset, length, address, !(flags & 1u), region);
}

static int detect_ne(byteSource *file, size_t offset, binaryInfo *info) {
    info->format = BINARY_FORMAT_NE;
    size_t size = file->size;
    uint8_t h[64];
    if (!byte_span(size, offset, sizeof(h)) ||
        !source_read(file, offset, h, sizeof(h))) return 0;
    if ((read_le16(h + 12) & 0x0800u) && (h[54] == 2 || h[54] == 4))
        return 1; /* Self-loading Windows NE remains unsupported. */
    uint16_t init_ip = read_le16(h + 20);
    uint16_t init_cs = read_le16(h + 22);
    size_t segments = read_le16(h + 28);
    size_t seg_table = read_le16(h + 34);
    unsigned align = read_le16(h + 50);
    unsigned shift = align ? align : 9u;
    size_t remaining = size - offset;
    if (shift >= 32u ||
        (segments && (seg_table < 64 || !table_span(remaining, seg_table, segments, 8, 8))) ||
        init_cs > segments) return 0;
    info->header_offset = offset;
    info->table_offset = segments ? offset + seg_table : 0;
    info->table_count = segments;
    info->table_stride = 8;
    info->page_shift = shift;
    set_architecture(info, ARCH_X86, 0);
    info->architecture.x86_mode = MODE_LONG_COMPAT_16;
    int exact = 0;
    for (size_t i = 0; i < segments; ++i) {
        uint8_t p[8];
        if (!source_read(file, info->table_offset + i * 8, p, sizeof(p))) return 0;
        uint16_t sector = read_le16(p);
        if (!sector) continue;
        uint64_t seg_off = (uint64_t)sector << shift;
        uint64_t length = read_le16(p + 2);
        if (!length) length = 65536u;
        if (seg_off < offset + 64 || !byte_span(size, seg_off, length)) return 0;
        binaryRegion region;
        if (ne_segment(file, info, i, &region)) {
            if (init_cs && i + 1 == init_cs && init_ip < region.size) {
                info->has_entry = 1;
                info->entry_offset = region.offset + init_ip;
                exact = 1;
            } else if (!exact) {
                choose_entry(info, &region, 0, &exact);
            }
        }
    }
    return 1;
}

#define LINEAR_HEADER_SIZE 0xb0u
#define LINEAR_TABLE_LIMIT 1000000u

static int linear_page_info(byteSource *file, const binaryInfo *info, size_t page_index,
                            uint64_t *file_offset, uint64_t *file_len, int *physical) {
    *file_offset = 0;
    *file_len = 0;
    *physical = 0;
    if (page_index >= info->secondary_count || !info->page_size) return 0;
    uint8_t pg[8];
    if (!source_read(file, info->secondary_offset + page_index * info->secondary_stride,
                     pg, info->secondary_stride)) return 0;
    if (info->format == BINARY_FORMAT_LX) {
        uint32_t data_off = read_le32(pg);
        uint16_t data_size = read_le16(pg + 4);
        uint16_t flags = read_le16(pg + 6);
        if (flags != 0) return 1;
        if (data_size > info->page_size || info->page_shift >= 32u) return 0;
        uint64_t shifted = (uint64_t)data_off << info->page_shift;
        if (shifted > UINT64_MAX - info->data_offset) return 0;
        uint64_t off = (uint64_t)info->data_offset + shifted;
        if (!byte_span(file->size, off, data_size)) return 0;
        *physical = 1;
        *file_offset = off;
        *file_len = data_size;
        return 1;
    }
    /* LE: 24-bit big-endian 1-based physical page index + 1-byte flags. */
    uint32_t phys_page = ((uint32_t)pg[0] << 16) | ((uint32_t)pg[1] << 8) | (uint32_t)pg[2];
    uint8_t flags = pg[3];
    if (flags != 0) return 1;
    if (!phys_page || phys_page > info->secondary_count) return 0;
    uint64_t index0 = (uint64_t)(phys_page - 1);
    if (index0 > (UINT64_MAX - info->data_offset) / info->page_size) return 0;
    uint64_t off = (uint64_t)info->data_offset + index0 * (uint64_t)info->page_size;
    uint64_t len = (phys_page == info->secondary_count && info->last_page_size)
        ? info->last_page_size : info->page_size;
    if (!byte_span(file->size, off, len)) return 0;
    *physical = 1;
    *file_offset = off;
    *file_len = len;
    return 1;
}

static int linear_visit_object_runs(byteSource *file, const binaryInfo *info, size_t obj_index,
                                    int (*visit)(const binaryRegion *region, void *ctx),
                                    void *ctx) {
    uint8_t p[24];
    if (!source_read(file, info->table_offset + obj_index * 24, p, sizeof(p))) return 1;
    uint64_t vsize = read_le32(p);
    uint64_t vbase = read_le32(p + 4);
    uint32_t flags = read_le32(p + 8);
    uint32_t pagemap = read_le32(p + 12);
    uint32_t mapsize = read_le32(p + 16);
    if (!vsize || !mapsize || !pagemap || pagemap > info->secondary_count ||
        mapsize > info->secondary_count - (pagemap - 1)) return 1;
    int executable = !!(flags & 4u);
    binaryRegion run = {0};
    int has_run = 0;
    for (uint32_t k = 0; k < mapsize; ++k) {
        uint64_t v_off = (uint64_t)k * info->page_size;
        if (v_off >= vsize) break;
        uint64_t pg_off = 0, pg_len = 0;
        int physical = 0;
        if (!linear_page_info(file, info, (size_t)(pagemap - 1) + k,
                              &pg_off, &pg_len, &physical)) {
            has_run = 0;
            break;
        }
        uint64_t avail = vsize - v_off;
        uint64_t mapped_len = pg_len < avail ? pg_len : avail;
        if (!physical || !mapped_len) {
            if (has_run) {
                if (!visit(&run, ctx)) return 0;
                has_run = 0;
            }
            continue;
        }
        binaryRegion page_reg;
        if (!set_region(file->size, pg_off, mapped_len, vbase + v_off, executable, &page_reg)) {
            if (has_run) {
                if (!visit(&run, ctx)) return 0;
                has_run = 0;
            }
            continue;
        }
        if (has_run &&
            page_reg.offset == run.offset + run.size &&
            page_reg.address == run.address + run.size &&
            page_reg.size <= SIZE_MAX - run.size &&
            run.size <= UINT64_MAX - run.address &&
            page_reg.size <= UINT64_MAX - (run.address + run.size)) {
            run.size += page_reg.size;
        } else {
            if (has_run && !visit(&run, ctx)) return 0;
            run = page_reg;
            has_run = 1;
        }
    }
    if (has_run && !visit(&run, ctx)) return 0;
    return 1;
}

static int detect_linear(byteSource *file, size_t offset, int is_lx, binaryInfo *info) {
    info->format = is_lx ? BINARY_FORMAT_LX : BINARY_FORMAT_LE;
    size_t size = file->size;
    uint8_t h[LINEAR_HEADER_SIZE];
    if (!byte_span(size, offset, sizeof(h)) ||
        !source_read(file, offset, h, sizeof(h))) return 0;
    if (h[2] || h[3] || read_le32(h + 4))
        return 1; /* Non-LE byte/word order or format level != 0 is unsupported. */
    uint16_t cpu = read_le16(h + 8);
    uint32_t mpages = read_le32(h + 0x14);
    uint32_t start_obj = read_le32(h + 0x18);
    uint32_t start_eip = read_le32(h + 0x1c);
    uint32_t page_size = read_le32(h + 0x28);
    uint32_t field_2c = read_le32(h + 0x2c);
    uint32_t objtab_rel = read_le32(h + 0x40);
    uint32_t objcnt = read_le32(h + 0x44);
    uint32_t objmap_rel = read_le32(h + 0x48);
    uint32_t datapage = read_le32(h + 0x80);
    size_t page_stride = is_lx ? 8 : 4;
    size_t remaining = size - offset;
    if (!page_size || (is_lx ? field_2c >= 32u : field_2c > page_size) ||
        objcnt > LINEAR_TABLE_LIMIT || mpages > LINEAR_TABLE_LIMIT ||
        (objcnt && (objtab_rel < LINEAR_HEADER_SIZE ||
                    !table_span(remaining, objtab_rel, objcnt, 24, 24))) ||
        (mpages && (objmap_rel < LINEAR_HEADER_SIZE ||
                    !table_span(remaining, objmap_rel, mpages, page_stride, page_stride))) ||
        start_obj > objcnt || (mpages && datapage > size))
        return 0;
    info->header_offset = offset;
    info->table_offset = objcnt ? offset + objtab_rel : 0;
    info->table_count = objcnt;
    info->table_stride = 24;
    info->secondary_offset = mpages ? offset + objmap_rel : 0;
    info->secondary_count = mpages;
    info->secondary_stride = page_stride;
    info->data_offset = datapage;
    info->page_size = page_size;
    info->page_shift = is_lx ? field_2c : 0;
    info->last_page_size = is_lx ? 0 : field_2c;

    int exact = 0;
    int have_mode_flags = 0;
    int have_exec_flags = 0;
    uint32_t mode_flags = 0;
    for (size_t i = 0; i < objcnt; ++i) {
        uint8_t p[24];
        if (!source_read(file, info->table_offset + i * 24, p, sizeof(p))) return 0;
        uint64_t vsize = read_le32(p);
        uint32_t flags = read_le32(p + 8);
        uint32_t pagemap = read_le32(p + 12);
        uint32_t mapsize = read_le32(p + 16);
        if (mapsize && (!pagemap || pagemap > mpages || mapsize > mpages - (pagemap - 1)))
            return 0;
        if (start_obj && i + 1 == start_obj) {
            mode_flags = flags;
            have_mode_flags = 2;
        } else if (have_mode_flags < 2) {
            if ((flags & 4u) && !have_exec_flags) {
                mode_flags = flags;
                have_mode_flags = 1;
                have_exec_flags = 1;
            } else if (!have_mode_flags) {
                mode_flags = flags;
                have_mode_flags = 1;
            }
        }
        for (uint32_t k = 0; k < mapsize; ++k) {
            uint64_t pg_off = 0, pg_len = 0;
            int physical = 0;
            if (!linear_page_info(file, info, (size_t)(pagemap - 1) + k,
                                  &pg_off, &pg_len, &physical)) return 0;
            uint64_t v_off = (uint64_t)k * page_size;
            if (!physical || v_off >= vsize) continue;
            uint64_t avail = vsize - v_off;
            uint64_t mapped_len = pg_len < avail ? pg_len : avail;
            if (!mapped_len) continue;
            if (start_obj && i + 1 == start_obj &&
                start_eip >= v_off && start_eip - v_off < mapped_len) {
                info->has_entry = 1;
                info->entry_offset = (size_t)(pg_off + (start_eip - v_off));
                exact = 1;
            } else if (!exact && (flags & 4u) && !info->has_entry) {
                info->has_entry = 1;
                info->entry_offset = (size_t)pg_off;
            }
        }
    }
    if (cpu <= 4) {
        set_architecture(info, ARCH_X86, 0);
        if (have_mode_flags)
            info->architecture.x86_mode = (mode_flags & 0x2000u)
                ? MODE_LONG_COMPAT_32 : MODE_LONG_COMPAT_16;
        else
            info->architecture.x86_mode = cpu == 1 ? MODE_LONG_COMPAT_16 : MODE_LONG_COMPAT_32;
    } else {
        set_architecture(info, ARCH_UNKNOWN, 0);
    }
    return 1;
}

static int detect_mz(byteSource *file, int prefer_mz, binaryInfo *info) {
    info->format = BINARY_FORMAT_MZ;
    size_t size = file->size;
    uint8_t data[64];
    if (!read_head(file, 0, data, sizeof(data)) || size < 28) return 0;
    size_t mz_limit = size;
    if (size >= 64) {
        /* DOS itself ignores this field, and older linkers put relocations, code or
           text here. It is a pointer only if it leads to a known signature. */
        uint32_t new_header = read_u32(data + 60, 0);
        if (new_header >= 64 && byte_span(size, new_header, 2)) {
            uint8_t p[4];
            if (!read_head(file, new_header, p, sizeof(p))) return 0;
            if (p[0] == 'P' && p[1] == 'E') {
                if (!byte_span(size, new_header, 4) || p[2] || p[3]) {
                    info->format = BINARY_FORMAT_PE;
                    return 0;
                }
                info->is_dual_header = 1;
                if (!prefer_mz) {
                    info->format = BINARY_FORMAT_PE;
                    return detect_pe(file, new_header, info);
                }
                mz_limit = new_header;
            } else if (p[0] == 'N' && p[1] == 'E') {
                info->is_dual_header = 1;
                if (!prefer_mz) return detect_ne(file, new_header, info);
                mz_limit = new_header;
            } else if (p[0] == 'L' && (p[1] == 'E' || p[1] == 'X')) {
                info->is_dual_header = 1;
                if (!prefer_mz) return detect_linear(file, new_header, p[1] == 'X', info);
                mz_limit = new_header;
            } else if ((p[0] == 'N' || p[0] == 'L') && (p[1] == 'E' || p[1] == 'X')) {
                return 0;
            }
        }
    }
    size_t pages = read_u16(data + 4, 0);
    size_t last_page = read_u16(data + 2, 0);
    size_t header = (size_t)read_u16(data + 8, 0) * 16;
    if (!pages || last_page >= 512 || header < 28) return 0;
    size_t image_size = (pages - 1) * 512 + (last_page ? last_page : 512);
    if (info->is_dual_header && image_size > mz_limit)
        image_size = mz_limit;
    if (image_size > mz_limit || header > image_size) return 0;
    size_t relocations = read_u16(data + 6, 0);
    size_t relocation_offset = read_u16(data + 24, 0);
    if (relocations && !table_span(header, relocation_offset, relocations, 4, 4)) return 0;
    info->data_offset = header;
    info->data_size = image_size - header;
    set_architecture(info, ARCH_X86, 0);
    info->architecture.x86_mode = REAL;
    size_t entry = (size_t)read_u16(data + 22, 0) * 16 + read_u16(data + 20, 0);
    if (entry < info->data_size) {
        info->has_entry = 1;
        info->entry_offset = header + entry;
    } else if (info->data_size) {
        info->has_entry = 1;
        info->entry_offset = header;
    }
    return 1;
}

static architectureSpec macho_cpu_spec(uint32_t cpu, int container_be) {
    architectureSpec spec = {ARCH_UNKNOWN, MODE_LONG_COMPAT_32, container_be};
    switch (cpu) {
        case 7: spec.id = ARCH_X86; spec.big_endian = 0; break;
        case 0x01000007u:
            spec.id = ARCH_X86;
            spec.x86_mode = MODE_LONG_COMPAT_64;
            spec.big_endian = 0;
            break;
        case 6: spec.id = ARCH_M68K; break;
        case 12: spec.id = ARCH_ARM; break;
        case 0x0100000cu: case 0x0200000cu:
            spec.id = ARCH_AARCH64;
            spec.big_endian = 0;
            break;
        case 18: spec.id = ARCH_PPC32; break;
        case 0x01000012u: spec.id = ARCH_PPC64; break;
        case 14: spec.id = ARCH_SPARC32; break;
    }
    if (!supported_byte_order(spec))
        spec.id = ARCH_UNKNOWN;
    return spec;
}

static void macho_cpu_label(uint32_t cpu, uint32_t subtype, char out[32]) {
    switch (cpu) {
        case 6: snprintf(out, 32, "M68K"); break;
        case 7: snprintf(out, 32, "x86"); break;
        case 0x01000007u: snprintf(out, 32, "x86-64"); break;
        case 12: snprintf(out, 32, "ARM"); break;
        case 0x0100000cu:
            snprintf(out, 32, "%s", (subtype & 0x00ffffffu) == 2u ? "ARM64e" : "ARM64");
            break;
        case 0x0200000cu: snprintf(out, 32, "ARM64_32"); break;
        case 14: snprintf(out, 32, "SPARC"); break;
        case 18: snprintf(out, 32, "PPC"); break;
        case 0x01000012u: snprintf(out, 32, "PPC64"); break;
        default: snprintf(out, 32, "cpu=0x%x", cpu); break;
    }
}

static void macho_architecture(binaryInfo *info, uint32_t cpu) {
    architectureId id = ARCH_UNKNOWN;
    switch (cpu) {
        case 7: case 0x01000007u: id = ARCH_X86; break;
        case 6: id = ARCH_M68K; break;
        case 12: id = ARCH_ARM; break;
        case 0x0100000cu: case 0x0200000cu: id = ARCH_AARCH64; break;
        case 18: id = ARCH_PPC32; break;
        case 0x01000012u: id = ARCH_PPC64; break;
        case 14: id = ARCH_SPARC32; break;
    }
    set_architecture(info, id, info->container_big_endian);
    if (id == ARCH_AARCH64 || id == ARCH_X86) info->architecture.big_endian = 0;
    if (cpu == 0x01000007u) info->architecture.x86_mode = MODE_LONG_COMPAT_64;
}

static int macho_segment(const uint8_t *p, size_t base_offset, size_t slice_size,
                         int be, int wide, binaryRegion *region) {
    uint64_t address = wide ? read_u64(p + 24, be) : read_u32(p + 24, be);
    uint64_t offset = wide ? read_u64(p + 40, be) : read_u32(p + 32, be);
    uint64_t length = wide ? read_u64(p + 48, be) : read_u32(p + 36, be);
    if (!byte_span(slice_size, offset, length)) return 0;
    return set_region(base_offset + slice_size, (uint64_t)base_offset + offset,
                      length, address,
                      !!(read_u32(p + (wide ? 60 : 44), be) & 4), region);
}

static int macho_section(const uint8_t *p, size_t base_offset, size_t slice_size,
                         int be, int wide, binaryRegion *region) {
    uint64_t address = wide ? read_u64(p + 32, be) : read_u32(p + 32, be);
    uint64_t length = wide ? read_u64(p + 40, be) : read_u32(p + 36, be);
    uint32_t offset = read_u32(p + (wide ? 48 : 40), be);
    uint32_t flags = read_u32(p + (wide ? 64 : 56), be);
    unsigned type = flags & 0xff;
    if (type == 1 || type == 12 || type == 18) return 0; /* Zerofill sections. */
    if (!byte_span(slice_size, offset, length)) return 0;
    return set_region(base_offset + slice_size, (uint64_t)base_offset + offset,
                      length, address, !!(flags & 0x80000400), region);
}

/* Segment commands are the longest that detection looks into. */
#define MACHO_COMMAND 72

static int detect_macho_at(byteSource *file, size_t base_offset, size_t slice_size,
                           binaryInfo *info, uint32_t magic) {
    info->format = BINARY_FORMAT_MACHO;
    int be = magic == 0xcefaedfeu || magic == 0xcffaedfeu;
    int wide = magic == 0xfeedfacfu || magic == 0xcffaedfeu;
    size_t header = wide ? 32 : 28;
    uint8_t data[32];
    if (!byte_span(file->size, base_offset, slice_size) || slice_size < header ||
        !source_read(file, base_offset, data, header)) return 0;
    info->container_big_endian = be;
    info->container_64 = wide;
    info->is_object = read_u32(data + 12, be) == 1;
    info->table_offset = base_offset + header;
    info->table_count = read_u32(data + 16, be);
    info->data_size = read_u32(data + 20, be);
    if (!byte_span(slice_size, header, info->data_size) ||
        info->table_count > info->data_size / 8) return 0;
    macho_architecture(info, read_u32(data + 4, be));
    size_t offset = base_offset + header;
    size_t end = offset + info->data_size;
    int have_main = 0;
    uint64_t main_relative_offset = 0;
    int have_text = 0;
    uint64_t text_address = 0;
    for (size_t i = 0; i < info->table_count; ++i) {
        uint8_t p[MACHO_COMMAND];
        if (!byte_span(end, offset, 8) || !read_head(file, offset, p, sizeof(p))) return 0;
        uint32_t command = read_u32(p, be);
        size_t length = read_u32(p + 4, be);
        if (length < 8 || !byte_span(end, offset, length)) return 0;
        if (command == 1 || command == 0x19) {
            int segment64 = command == 0x19;
            size_t fixed = segment64 ? 72 : 56;
            size_t stride = segment64 ? 80 : 68;
            if (length < fixed) return 0;
            size_t sections = read_u32(p + (segment64 ? 64 : 48), be);
            if (sections > (length - fixed) / stride) return 0;
            uint64_t fileoff = segment64 ? read_u64(p + 40, be) : read_u32(p + 32, be);
            uint64_t filesize = segment64 ? read_u64(p + 48, be) : read_u32(p + 36, be);
            uint64_t address = segment64 ? read_u64(p + 24, be) : read_u32(p + 24, be);
            if (!byte_span(slice_size, fileoff, filesize) ||
                (filesize && filesize - 1 > UINT64_MAX - address)) return 0;
            if (!have_text && !memcmp(p + 8, "__TEXT\0", 7)) {
                have_text = 1;
                text_address = address;
            }
            for (size_t j = 0; j < sections; ++j) {
                uint8_t s[80];
                if (!source_read(file, offset + fixed + j * stride, s, stride)) return 0;
                uint64_t section_length = segment64 ? read_u64(s + 40, be) : read_u32(s + 36, be);
                uint64_t section_address = segment64 ? read_u64(s + 32, be) : read_u32(s + 32, be);
                uint32_t section_offset = read_u32(s + (segment64 ? 48 : 40), be);
                unsigned type = read_u32(s + (segment64 ? 64 : 56), be) & 0xff;
                if (type != 1 && type != 12 && type != 18 &&
                    (!byte_span(slice_size, section_offset, section_length) ||
                     (section_length && section_length - 1 > UINT64_MAX - section_address))) return 0;
                binaryRegion region;
                if (!info->has_entry &&
                    macho_section(s, base_offset, slice_size, be, segment64, &region) &&
                    region.executable) {
                    info->has_entry = 1;
                    info->entry_offset = region.offset;
                }
            }
            binaryRegion region;
            if (!info->has_entry &&
                macho_segment(p, base_offset, slice_size, be, segment64, &region) &&
                region.executable) {
                info->has_entry = 1;
                info->entry_offset = region.offset;
            }
        } else if (command == 0x80000028u) { /* LC_MAIN */
            if (length < 24 || have_main) return 0;
            main_relative_offset = read_u64(p + 8, be);
            have_main = 1;
        }
        offset += length;
    }
    if (offset != end) return 0;
    if (have_main) {
        /* dyld interprets LC_MAIN relative to __TEXT's virtual address, then
           verifies segment permissions. Section instruction flags are hints. */
        if (!have_text || main_relative_offset > UINT64_MAX - text_address) return 0;
        uint64_t entry_address = text_address + main_relative_offset;
        int found = 0;
        offset = base_offset + header;
        for (size_t i = 0; i < info->table_count; ++i) {
            uint8_t p[MACHO_COMMAND];
            if (!read_head(file, offset, p, sizeof(p))) return 0;
            uint32_t command = read_u32(p, be);
            binaryRegion region;
            if ((command == 1 || command == 0x19) &&
                macho_segment(p, base_offset, slice_size, be, command == 0x19, &region) &&
                region.executable &&
                entry_address >= region.address && entry_address - region.address < region.size) {
                info->has_entry = 1;
                info->entry_offset = region.offset + (size_t)(entry_address - region.address);
                found = 1;
                break;
            }
            offset += read_u32(p + 4, be);
        }
        if (!found) return 0;
    }
    return 1;
}

static int detect_macho(byteSource *file, binaryInfo *info, uint32_t magic) {
    return detect_macho_at(file, 0, file->size, info, magic);
}

int binary_macho_fat_slices(byteSource *file, binaryFatSlice *slices,
                            size_t max_slices, size_t *out_count) {
    if (out_count)
        *out_count = 0;
    if (!file || file->size < 8)
        return 0;
    uint8_t data[8];
    if (!source_read(file, 0, data, sizeof(data)))
        return 0;
    uint32_t magic = read_u32(data, 0);
    if (magic != 0xcafebabeu && magic != 0xcafebabfu &&
        magic != 0xbebafecau && magic != 0xbfbafecau)
        return 0;
    int be = magic == 0xbebafecau || magic == 0xbfbafecau;
    int wide = magic == 0xcafebabfu || magic == 0xbfbafecau;
    size_t count = read_u32(data + 4, be);
    size_t stride = wide ? 32 : 20;
    /* Reject zero slices, bogus Java class major versions (>64), or truncated tables. */
    if (!count || count > BINARY_FAT_MAX_SLICES ||
        !table_span(file->size, 8, count, stride, stride))
        return 0;
    size_t header_end = 8 + count * stride;
    for (size_t i = 0; i < count; ++i) {
        uint8_t p[32];
        if (!source_read(file, 8 + i * stride, p, stride))
            return 0;
        uint32_t cpu = read_u32(p, be);
        uint32_t subtype = read_u32(p + 4, be);
        uint64_t offset = wide ? read_u64(p + 8, be) : read_u32(p + 8, be);
        uint64_t length = wide ? read_u64(p + 16, be) : read_u32(p + 12, be);
        uint32_t align = read_u32(p + (wide ? 24 : 16), be);
        if (!length || offset < header_end || !byte_span(file->size, offset, length) ||
            align > 63 || (offset & ((UINT64_C(1) << align) - 1)))
            return 0;
        if (slices && i < max_slices) {
            int slice_be = cpu == 6 || cpu == 14 || cpu == 18 || cpu == 0x01000012u;
            if (length >= 4) {
                uint8_t smagic_bytes[4];
                if (source_read(file, (size_t)offset, smagic_bytes, sizeof(smagic_bytes))) {
                    uint32_t smagic = read_u32(smagic_bytes, 0);
                    if (smagic == 0xfeedfaceu || smagic == 0xfeedfacfu)
                        slice_be = 0;
                    else if (smagic == 0xcefaedfeu || smagic == 0xcffaedfeu)
                        slice_be = 1;
                }
            }
            slices[i] = (binaryFatSlice){
                .cpu_type = cpu,
                .cpu_subtype = subtype,
                .offset = (size_t)offset,
                .size = (size_t)length,
                .arch = macho_cpu_spec(cpu, slice_be),
            };
            macho_cpu_label(cpu, subtype, slices[i].name);
        }
    }
    if (out_count)
        *out_count = count;
    return 1;
}

static int detect_fat(byteSource *file, binaryInfo *info, uint32_t magic) {
    (void)magic;
    info->format = BINARY_FORMAT_MACHO_FAT;
    size_t count = 0;
    if (!binary_macho_fat_slices(file, NULL, 0, &count))
        return 0;
    info->slice_count = count;
    return 1; /* A universal binary needs an explicit slice selection. */
}

int binary_detect_slice(byteSource *file, size_t slice_index, binaryInfo *info) {
    if (!info)
        return 0;
    memset(info, 0, sizeof(*info));
    set_architecture(info, ARCH_UNKNOWN, 0);
    if (!file || !file->size)
        return 0;
    info->archive = archive_name(file);
    if (info->archive) {
        info->status = BINARY_ARCHIVE;
        return 0;
    }
    binaryFatSlice slices[BINARY_FAT_MAX_SLICES];
    size_t count = 0;
    if (!binary_macho_fat_slices(file, slices, BINARY_FAT_MAX_SLICES, &count)) {
        uint8_t head[4];
        if (file->size >= 4 && source_read(file, 0, head, sizeof(head))) {
            uint32_t magic = read_u32(head, 0);
            if (magic == 0xcafebabeu || magic == 0xcafebabfu ||
                magic == 0xbebafecau || magic == 0xbfbafecau) {
                info->format = BINARY_FORMAT_MACHO_FAT;
                info->status = BINARY_MALFORMED;
            }
        }
        return 0;
    }
    info->slice_count = count;
    if (slice_index >= count) {
        info->format = BINARY_FORMAT_MACHO_FAT;
        info->status = BINARY_UNSUPPORTED;
        return 0;
    }
    const binaryFatSlice *slice = &slices[slice_index];
    uint8_t magic_bytes[4];
    if (slice->size < 4 || !source_read(file, slice->offset, magic_bytes, sizeof(magic_bytes))) {
        info->format = BINARY_FORMAT_MACHO;
        info->status = BINARY_MALFORMED;
        return 0;
    }
    uint32_t magic = read_u32(magic_bytes, 0);
    if (magic != 0xfeedfaceu && magic != 0xfeedfacfu &&
        magic != 0xcefaedfeu && magic != 0xcffaedfeu) {
        info->format = BINARY_FORMAT_MACHO;
        info->status = BINARY_MALFORMED;
        return 0;
    }
    int valid = detect_macho_at(file, slice->offset, slice->size, info, magic);
    info->has_slice = 1;
    info->slice_index = slice_index;
    info->slice_offset = slice->offset;
    info->slice_size = slice->size;
    info->slice_count = count;
    if (!valid) {
        info->status = BINARY_MALFORMED;
        info->architecture.id = ARCH_UNKNOWN;
        info->has_entry = 0;
        return 0;
    }
    if (!supported_byte_order(info->architecture))
        info->architecture.id = ARCH_UNKNOWN;
    info->status = info->architecture.id == ARCH_UNKNOWN ? BINARY_UNSUPPORTED : BINARY_DETECTED;
    return 1;
}

static int detect_nlm(byteSource *file, binaryInfo *info) {
    info->format = BINARY_FORMAT_NLM;
    size_t size = file->size;
    uint8_t data[NLM_HEADER_SIZE];
    if (!read_head(file, 0, data, sizeof(data)) || size < 24) return 0;
    if (memcmp(data, NLM_SIGNATURE, 24)) return 1;
    if (size < NLM_HEADER_SIZE) return 0;
    if (!nlm_version_supported(read_u32(data + 24, 0))) return 1;
    size_t header_end;
    if (!nlm_header_end(file, data, &header_end)) return 0;
    info->subtype = nlm_module_subtype(data);
    info->data_offset = read_u32(data + 42, 0);
    info->data_size = read_u32(data + 46, 0);
    info->table_offset = read_u32(data + 50, 0);
    info->table_count = read_u32(data + 54, 0);
    if (!byte_span(size, info->data_offset, info->data_size) ||
        !byte_span(size, info->table_offset, info->table_count)) return 0;
    if ((info->data_size && info->data_offset < header_end) ||
        (info->table_count && info->table_offset < header_end) ||
        byte_overlap(info->data_offset, info->data_size,
                     info->table_offset, info->table_count)) return 0;
    uint32_t entry = read_u32(data + 110, 0);
    if (info->data_size ? entry >= info->data_size : entry != 0) return 0;
    set_architecture(info, ARCH_X86, 0);
    info->architecture.x86_mode = MODE_LONG_COMPAT_32;
    if (info->data_size) {
        info->has_entry = 1;
        info->entry_offset = info->data_offset + entry;
    }
    return 1;
}

static int is_coff_machine(unsigned machine) {
    switch (machine) {
        case 0x14c: case 0x8664:                    /* x86 */
        case 0x1c4: case 0xaa64: case 0xa641:       /* ARM */
            return 1;
        default:
            return 0;
    }
}

int binary_is_coff_object(byteSource *file) {
    uint8_t header[20];
    if (!read_head(file, 0, header, sizeof(header)) || file->size < sizeof(header))
        return 0;
    unsigned sections = read_u16(header + 2, 0);
    uint32_t symbols = read_u32(header + 8, 0), symbol_count = read_u32(header + 12, 0);
    return is_coff_machine(read_u16(header, 0)) && sections &&
           !read_u16(header + 16, 0) &&             /* An image has an optional header, */
           !(read_u16(header + 18, 0) & 2) &&       /* and says that it can run. */
           table_span(file->size, sizeof(header), sections, 40, 40) &&
           (!symbol_count || table_span(file->size, symbols, symbol_count, 18, 18));
}

void binary_detect_with_options(byteSource *file, int prefer_mz, binaryInfo *info) {
    if (!info) return;
    memset(info, 0, sizeof(*info));
    set_architecture(info, ARCH_UNKNOWN, 0);
    size_t size = file->size;
    uint8_t data[8];
    if (!size) return;
    /* First, because a tar archive starts with a file name such as "MZ.txt". */
    info->archive = archive_name(file);
    if (info->archive) {
        info->status = BINARY_ARCHIVE;
        return;
    }
    int valid = read_head(file, 0, data, sizeof(data));
    if (size >= 4 && !memcmp(data, "\x7f" "ELF", 4)) valid = detect_elf(file, info);
    else if (size >= 8 && !memcmp(data, "NetWare ", 8)) valid = detect_nlm(file, info);
    else if (size >= 2 && data[0] == 'M' && data[1] == 'Z') valid = detect_mz(file, prefer_mz, info);
    else if (size >= 2 && data[0] == 'V' && data[1] == 'Z') valid = detect_te(file, info);
    else if (size >= 4) {
        uint32_t magic = read_u32(data, 0);
        if (magic == 0xfeedface || magic == 0xfeedfacf || magic == 0xcefaedfe || magic == 0xcffaedfe)
            valid = detect_macho(file, info, magic);
        else if (magic == 0xcafebabe || magic == 0xcafebabf || magic == 0xbebafeca || magic == 0xbfbafeca)
            valid = detect_fat(file, info, magic);
    }
    if (valid && info->format == BINARY_FORMAT_RAW)
        info->is_object = binary_is_coff_object(file);
    if (!valid) {
        info->status = BINARY_MALFORMED;
        info->architecture.id = ARCH_UNKNOWN;
        info->has_entry = 0;
    } else if (info->format != BINARY_FORMAT_RAW) {
        if (!supported_byte_order(info->architecture)) info->architecture.id = ARCH_UNKNOWN;
        info->status = info->architecture.id == ARCH_UNKNOWN ? BINARY_UNSUPPORTED : BINARY_DETECTED;
    }
}

void binary_detect(byteSource *file, binaryInfo *info) {
    binary_detect_with_options(file, global_cfg.prefer_mz_header, info);
}

/* Split broad segment mappings at section boundaries. The returned origin and
   extent must describe one contiguous mapping so lookback and decoding cannot
   cross into a section with a different address or instruction alignment. */
static void clip_region(binaryRegion *region, const binaryRegion *other, size_t offset) {
    if (other->offset > offset && other->offset > region->offset &&
        other->offset - region->offset < region->size) {
        region->size = other->offset - region->offset;
    } else if (offset >= other->offset && offset - other->offset >= other->size) {
        size_t end = other->offset + other->size;
        if (end > region->offset && end - region->offset < region->size) {
            size_t delta = end - region->offset;
            region->offset = end;
            region->address += delta;
            region->size -= delta;
        }
    }
}

static int finish_region(byteSource *file, const binaryInfo *info,
                         size_t offset, binaryRegion candidate, binaryRegion *region) {
    size_t size = file->size;
    binaryRegion other;
    if (info->format == BINARY_FORMAT_ELF) {
        for (size_t i = 0; i < info->secondary_count; ++i)
            if (elf_section(file, info, i, &other)) clip_region(&candidate, &other, offset);
    } else if (info->format == BINARY_FORMAT_PE || info->format == BINARY_FORMAT_TE) {
        for (size_t i = 0; i < info->table_count; ++i)
            if (pe_section(file, info, i, &other)) clip_region(&candidate, &other, offset);
    } else if (info->format == BINARY_FORMAT_NE) {
        for (size_t i = 0; i < info->table_count; ++i)
            if (ne_segment(file, info, i, &other)) clip_region(&candidate, &other, offset);
    } else if (info->format == BINARY_FORMAT_MACHO) {
        size_t base = info->has_slice ? info->slice_offset : 0;
        size_t slice_size = info->has_slice ? info->slice_size : size;
        if (!byte_span(size, base, slice_size)) return 0;
        int be = info->container_big_endian;
        size_t command_offset = info->table_offset;
        for (size_t i = 0; i < info->table_count; ++i) {
            uint8_t p[MACHO_COMMAND];
            if (!read_head(file, command_offset, p, sizeof(p))) return 0;
            uint32_t command = read_u32(p, be);
            if (command == 1 || command == 0x19) {
                int wide = command == 0x19;
                binaryRegion segment;
                if (macho_segment(p, base, slice_size, be, wide, &segment) &&
                    contains(&segment, offset) && segment.executable)
                    candidate.executable = 1;
                size_t count = read_u32(p + (wide ? 64 : 48), be);
                size_t fixed = wide ? 72 : 56;
                size_t stride = wide ? 80 : 68;
                uint8_t s[80];
                for (size_t j = 0; j < count &&
                     source_read(file, command_offset + fixed + j * stride, s, stride); ++j)
                    if (macho_section(s, base, slice_size, be, wide, &other))
                        clip_region(&candidate, &other, offset);
            }
            command_offset += read_u32(p + 4, be);
        }
    }
    *region = candidate;
    return 1;
}

typedef struct linearOffsetFind {
    size_t offset;
    binaryRegion region;
    int found;
} linearOffsetFind;

static int linear_find_offset_cb(const binaryRegion *region, void *ctx) {
    linearOffsetFind *find = ctx;
    if (contains(region, find->offset)) {
        find->region = *region;
        find->found = 1;
        return 0;
    }
    return 1;
}

typedef struct linearEnumWrap {
    int (*visit)(const binaryRegion *region, void *ctx);
    void *ctx;
    int visited;
} linearEnumWrap;

static int linear_enum_wrap_cb(const binaryRegion *region, void *ctx) {
    linearEnumWrap *wrap = ctx;
    wrap->visited = 1;
    return wrap->visit(region, wrap->ctx);
}

int binary_region_at(byteSource *file, const binaryInfo *info,
                     size_t offset, binaryRegion *region) {
    if (!file || !info || !region || offset >= file->size ||
        (info->status != BINARY_DETECTED && info->status != BINARY_UNSUPPORTED)) return 0;
    size_t size = file->size;
    binaryRegion candidate;
    if (info->format == BINARY_FORMAT_ELF) {
        for (size_t i = 0; i < info->secondary_count; ++i)
            if (elf_section(file, info, i, &candidate) && contains(&candidate, offset)) {
                return finish_region(file, info, offset, candidate, region);
            }
        for (size_t i = 0; i < info->table_count; ++i)
            if (elf_segment(file, info, i, &candidate) && contains(&candidate, offset)) {
                return finish_region(file, info, offset, candidate, region);
            }
    } else if (info->format == BINARY_FORMAT_PE || info->format == BINARY_FORMAT_TE) {
        for (size_t i = 0; i < info->table_count; ++i)
            if (pe_section(file, info, i, &candidate) && contains(&candidate, offset)) {
                return finish_region(file, info, offset, candidate, region);
            }
    } else if (info->format == BINARY_FORMAT_NE) {
        for (size_t i = 0; i < info->table_count; ++i)
            if (ne_segment(file, info, i, &candidate) && contains(&candidate, offset)) {
                return finish_region(file, info, offset, candidate, region);
            }
    } else if (info->format == BINARY_FORMAT_LE || info->format == BINARY_FORMAT_LX) {
        linearOffsetFind find = {.offset = offset};
        for (size_t i = 0; i < info->table_count && !find.found; ++i)
            linear_visit_object_runs(file, info, i, linear_find_offset_cb, &find);
        if (find.found) {
            *region = find.region;
            return 1;
        }
    } else if (info->format == BINARY_FORMAT_MZ) {
        if (set_region(size, info->data_offset, info->data_size, 0, 1, &candidate) && contains(&candidate, offset)) {
            return finish_region(file, info, offset, candidate, region);
        }
    } else if (info->format == BINARY_FORMAT_NLM) {
        /* NLM load bases are supplied by the runtime; display file-relative
           addresses while keeping code/data decoding within their image spans. */
        if (set_region(size, info->data_offset, info->data_size, info->data_offset, 1, &candidate) &&
            contains(&candidate, offset)) {
            *region = candidate;
            return 1;
        }
        if (set_region(size, info->table_offset, info->table_count, info->table_offset, 0, &candidate) &&
            contains(&candidate, offset)) {
            *region = candidate;
            return 1;
        }
    } else if (info->format == BINARY_FORMAT_MACHO) {
        size_t base = info->has_slice ? info->slice_offset : 0;
        size_t slice_size = info->has_slice ? info->slice_size : size;
        if (!byte_span(size, base, slice_size)) return 0;
        int be = info->container_big_endian;
        /* Prefer sections, then segments, without retaining pointers to file bytes. */
        for (int sections_first = 1; sections_first >= 0; --sections_first) {
            size_t command_offset = info->table_offset;
            for (size_t i = 0; i < info->table_count; ++i) {
                uint8_t p[MACHO_COMMAND];
                if (!read_head(file, command_offset, p, sizeof(p))) return 0;
                uint32_t command = read_u32(p, be);
                if (command == 1 || command == 0x19) {
                    int wide = command == 0x19;
                    if (sections_first) {
                        size_t count = read_u32(p + (wide ? 64 : 48), be);
                        size_t fixed = wide ? 72 : 56;
                        size_t stride = wide ? 80 : 68;
                        uint8_t s[80];
                        for (size_t j = 0; j < count &&
                             source_read(file, command_offset + fixed + j * stride, s, stride); ++j)
                            if (macho_section(s, base, slice_size, be, wide, &candidate) &&
                                contains(&candidate, offset)) {
                                return finish_region(file, info, offset, candidate, region);
                            }
                    } else if (macho_segment(p, base, slice_size, be, wide, &candidate) &&
                               contains(&candidate, offset)) {
                        return finish_region(file, info, offset, candidate, region);
                    }
                }
                command_offset += read_u32(p + 4, be);
            }
        }
    }
    return 0;
}

static int contains_address(const binaryRegion *region, uint64_t address) {
    return address >= region->address && address - region->address < region->size;
}

/* A section that gets loaded. Others, such as the symbol table, have no address. */
static int elf_section_alloc(byteSource *file, const binaryInfo *info,
                             size_t index, binaryRegion *region) {
    uint8_t p[64];
    if (!source_read(file, info->secondary_offset + index * info->secondary_stride, p,
                     info->container_64 ? 64 : 40)) return 0;
    int be = info->container_big_endian;
    uint32_t type = read_u32(p + 4, be);
    if (!type || type == 8) return 0; /* SHT_NULL and SHT_NOBITS have no bytes. */
    uint64_t flags = info->container_64 ? read_u64(p + 8, be) : read_u32(p + 8, be);
    if (!(flags & 2)) return 0; /* SHF_ALLOC */
    uint64_t address = info->container_64 ? read_u64(p + 16, be) : read_u32(p + 12, be);
    uint64_t offset = info->container_64 ? read_u64(p + 24, be) : read_u32(p + 16, be);
    uint64_t length = info->container_64 ? read_u64(p + 32, be) : read_u32(p + 20, be);
    return set_region(file->size, offset, length, address, !!(flags & 4), region);
}

int binary_address_to_offset(byteSource *file, const binaryInfo *info,
                             uint64_t address, size_t *offset) {
    if (!file || !info || !offset ||
        (info->status != BINARY_DETECTED && info->status != BINARY_UNSUPPORTED))
        return 0;
    size_t size = file->size;
    binaryRegion candidate;
    if (info->format == BINARY_FORMAT_ELF) {
        for (size_t i = 0; i < info->secondary_count; ++i)
            if (elf_section_alloc(file, info, i, &candidate) &&
                contains_address(&candidate, address)) {
                *offset = candidate.offset + (size_t)(address - candidate.address);
                return *offset < size;
            }
        for (size_t i = 0; i < info->table_count; ++i)
            if (elf_segment(file, info, i, &candidate) &&
                contains_address(&candidate, address)) {
                *offset = candidate.offset + (size_t)(address - candidate.address);
                return *offset < size;
            }
    } else if (info->format == BINARY_FORMAT_PE || info->format == BINARY_FORMAT_TE) {
        for (size_t i = 0; i < info->table_count; ++i)
            if (pe_section(file, info, i, &candidate) &&
                contains_address(&candidate, address)) {
                *offset = candidate.offset + (size_t)(address - candidate.address);
                return *offset < size;
            }
    } else if (info->format == BINARY_FORMAT_NE) {
        for (size_t i = 0; i < info->table_count; ++i)
            if (ne_segment(file, info, i, &candidate) &&
                contains_address(&candidate, address)) {
                *offset = candidate.offset + (size_t)(address - candidate.address);
                return *offset < size;
            }
    } else if (info->format == BINARY_FORMAT_LE || info->format == BINARY_FORMAT_LX) {
        if (!info->page_size) return 0;
        for (size_t i = 0; i < info->table_count; ++i) {
            uint8_t p[24];
            if (!source_read(file, info->table_offset + i * 24, p, sizeof(p))) break;
            uint64_t vsize = read_le32(p);
            uint64_t vbase = read_le32(p + 4);
            uint32_t pagemap = read_le32(p + 12);
            uint32_t mapsize = read_le32(p + 16);
            if (!vsize || address < vbase || address - vbase >= vsize) continue;
            uint64_t rel = address - vbase;
            uint64_t page_in_obj = rel / info->page_size;
            uint64_t in_page = rel % info->page_size;
            if (page_in_obj >= mapsize || !pagemap || pagemap > info->secondary_count ||
                page_in_obj > info->secondary_count - (pagemap - 1)) continue;
            uint64_t pg_off = 0, pg_len = 0;
            int physical = 0;
            if (!linear_page_info(file, info, (size_t)(pagemap - 1) + (size_t)page_in_obj,
                                  &pg_off, &pg_len, &physical) || !physical) continue;
            uint64_t v_off = page_in_obj * info->page_size;
            uint64_t avail = vsize - v_off;
            uint64_t mapped_len = pg_len < avail ? pg_len : avail;
            if (in_page < mapped_len && pg_off + in_page < size) {
                *offset = (size_t)(pg_off + in_page);
                return 1;
            }
        }
    } else if (info->format == BINARY_FORMAT_MZ) {
        if (set_region(size, info->data_offset, info->data_size, 0, 1, &candidate) &&
            contains_address(&candidate, address)) {
            *offset = candidate.offset + (size_t)(address - candidate.address);
            return *offset < size;
        }
    } else if (info->format == BINARY_FORMAT_NLM) {
        if (set_region(size, info->data_offset, info->data_size, info->data_offset, 1, &candidate) &&
            contains_address(&candidate, address)) {
            *offset = candidate.offset + (size_t)(address - candidate.address);
            return *offset < size;
        }
        if (set_region(size, info->table_offset, info->table_count, info->table_offset, 0, &candidate) &&
            contains_address(&candidate, address)) {
            *offset = candidate.offset + (size_t)(address - candidate.address);
            return *offset < size;
        }
    } else if (info->format == BINARY_FORMAT_MACHO) {
        size_t base = info->has_slice ? info->slice_offset : 0;
        size_t slice_size = info->has_slice ? info->slice_size : size;
        if (!byte_span(size, base, slice_size)) return 0;
        int be = info->container_big_endian;
        for (int sections_first = 1; sections_first >= 0; --sections_first) {
            size_t command_offset = info->table_offset;
            for (size_t i = 0; i < info->table_count; ++i) {
                uint8_t p[MACHO_COMMAND];
                if (!read_head(file, command_offset, p, sizeof(p))) return 0;
                uint32_t command = read_u32(p, be);
                if (command == 1 || command == 0x19) {
                    int wide = command == 0x19;
                    if (sections_first) {
                        size_t count = read_u32(p + (wide ? 64 : 48), be);
                        size_t fixed = wide ? 72 : 56;
                        size_t stride = wide ? 80 : 68;
                        uint8_t s[80];
                        for (size_t j = 0; j < count &&
                             source_read(file, command_offset + fixed + j * stride, s, stride); ++j)
                            if (macho_section(s, base, slice_size, be, wide, &candidate) &&
                                contains_address(&candidate, address)) {
                                *offset = candidate.offset + (size_t)(address - candidate.address);
                                return *offset < size;
                            }
                    } else if (macho_segment(p, base, slice_size, be, wide, &candidate) &&
                               contains_address(&candidate, address)) {
                        *offset = candidate.offset + (size_t)(address - candidate.address);
                        return *offset < size;
                    }
                }
                command_offset += read_u32(p + 4, be);
            }
        }
    }
    return 0;
}

int binary_offset_for_address(byteSource *file, const binaryInfo *info,
                              uint64_t address, size_t *offset) {
    return binary_address_to_offset(file, info, address, offset);
}

int binary_enum_regions(byteSource *file, const binaryInfo *info,
                        int (*visit)(const binaryRegion *region, void *ctx),
                        void *ctx) {
    if (!file || !info || !visit ||
        (info->status != BINARY_DETECTED && info->status != BINARY_UNSUPPORTED))
        return 0;
    size_t size = file->size;
    int visited = 0;
    binaryRegion region;

    if (info->format == BINARY_FORMAT_ELF) {
        int found_section = 0;
        for (size_t i = 0; i < info->secondary_count; ++i) {
            if (elf_section_alloc(file, info, i, &region)) {
                found_section = 1;
                visited = 1;
                if (!visit(&region, ctx))
                    return 1;
            }
        }
        if (!found_section) {
            for (size_t i = 0; i < info->table_count; ++i) {
                if (elf_segment(file, info, i, &region)) {
                    visited = 1;
                    if (!visit(&region, ctx))
                        return 1;
                }
            }
        }
    } else if (info->format == BINARY_FORMAT_PE || info->format == BINARY_FORMAT_TE) {
        for (size_t i = 0; i < info->table_count; ++i) {
            if (pe_section(file, info, i, &region)) {
                visited = 1;
                if (!visit(&region, ctx))
                    return 1;
            }
        }
    } else if (info->format == BINARY_FORMAT_NE) {
        for (size_t i = 0; i < info->table_count; ++i) {
            if (ne_segment(file, info, i, &region)) {
                visited = 1;
                if (!visit(&region, ctx))
                    return 1;
            }
        }
    } else if (info->format == BINARY_FORMAT_LE || info->format == BINARY_FORMAT_LX) {
        linearEnumWrap wrap = {.visit = visit, .ctx = ctx, .visited = 0};
        for (size_t i = 0; i < info->table_count; ++i) {
            if (!linear_visit_object_runs(file, info, i, linear_enum_wrap_cb, &wrap))
                return 1;
        }
        visited = wrap.visited;
    } else if (info->format == BINARY_FORMAT_MZ) {
        if (set_region(size, info->data_offset, info->data_size, 0, 1, &region)) {
            visited = 1;
            (void)visit(&region, ctx);
        }
    } else if (info->format == BINARY_FORMAT_NLM) {
        if (set_region(size, info->data_offset, info->data_size, info->data_offset, 1, &region)) {
            visited = 1;
            if (!visit(&region, ctx))
                return 1;
        }
        if (set_region(size, info->table_offset, info->table_count, info->table_offset, 0, &region)) {
            visited = 1;
            (void)visit(&region, ctx);
        }
    } else if (info->format == BINARY_FORMAT_MACHO) {
        size_t base = info->has_slice ? info->slice_offset : 0;
        size_t slice_size = info->has_slice ? info->slice_size : size;
        if (!byte_span(size, base, slice_size)) return 0;
        int be = info->container_big_endian;
        size_t command_offset = info->table_offset;
        for (size_t i = 0; i < info->table_count; ++i) {
            uint8_t p[MACHO_COMMAND];
            if (!read_head(file, command_offset, p, sizeof(p)))
                break;
            uint32_t command = read_u32(p, be);
            if (command == 1 || command == 0x19) {
                int wide = command == 0x19;
                size_t count = read_u32(p + (wide ? 64 : 48), be);
                if (count > 0) {
                    size_t fixed = wide ? 72 : 56;
                    size_t stride = wide ? 80 : 68;
                    uint8_t s[80];
                    for (size_t j = 0; j < count &&
                         source_read(file, command_offset + fixed + j * stride, s, stride); ++j) {
                        if (macho_section(s, base, slice_size, be, wide, &region)) {
                            visited = 1;
                            if (!visit(&region, ctx))
                                return 1;
                        }
                    }
                } else if (macho_segment(p, base, slice_size, be, wide, &region)) {
                    visited = 1;
                    if (!visit(&region, ctx))
                        return 1;
                }
            }
            command_offset += read_u32(p + 4, be);
        }
    }
    return visited;
}

const char *binary_format_name(binaryFormat format) {
    switch (format) {
        case BINARY_FORMAT_ELF: return "ELF";
        case BINARY_FORMAT_PE: return "PE";
        case BINARY_FORMAT_TE: return "TE";
        case BINARY_FORMAT_MACHO: return "Mach-O";
        case BINARY_FORMAT_MACHO_FAT: return "Mach-O universal";
        case BINARY_FORMAT_MZ: return "DOS MZ";
        case BINARY_FORMAT_NE: return "NE";
        case BINARY_FORMAT_LE: return "LE";
        case BINARY_FORMAT_LX: return "LX";
        case BINARY_FORMAT_NLM: return "NLM";
        default: return "Raw";
    }
}

const char *binary_info_format_label(const binaryInfo *info) {
    if (!info)
        return "Raw";
    if (info->format == BINARY_FORMAT_PE) {
        if (info->hybrid_pe == BINARY_HYBRID_PE_ARM64X)
            return "PE (ARM64X)";
        if (info->hybrid_pe == BINARY_HYBRID_PE_ARM64EC)
            return "PE (ARM64EC)";
    }
    return binary_format_name(info->format);
}
