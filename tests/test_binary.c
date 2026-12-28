#include "lhiew/types.h"
#include "lhiew/binary.h"
#include "test_harness.h"
#include "test_bytes.h"

static void put16(uint8_t *p, uint16_t value, int be) {
    p[be ? 1 : 0] = (uint8_t)value;
    p[be ? 0 : 1] = (uint8_t)(value >> 8);
}

static void put32(uint8_t *p, uint32_t value, int be) {
    for (size_t i = 0; i < 4; ++i) p[be ? 3 - i : i] = (uint8_t)(value >> (8 * i));
}

static void put64(uint8_t *p, uint64_t value, int be) {
    for (size_t i = 0; i < 8; ++i) p[be ? 7 - i : i] = (uint8_t)(value >> (8 * i));
}

/* Small serialized headers, independent of platform ELF/PE/Mach-O structs. */
static void make_elf(uint8_t data[512], int wide, int be, uint16_t machine) {
    memset(data, 0, 512);
    memcpy(data, "\x7f" "ELF", 4);
    data[4] = wide ? 2 : 1;
    data[5] = be ? 2 : 1;
    data[6] = 1;
    put16(data + 16, 2, be);
    put16(data + 18, machine, be);
    put32(data + 20, 1, be);
    size_t phoff = wide ? 64 : 52;
    put16(data + (wide ? 52 : 40), (uint16_t)phoff, be);
    put16(data + (wide ? 54 : 42), wide ? 56 : 32, be);
    put16(data + (wide ? 56 : 44), 1, be);
    put32(data + phoff, 1, be);
    if (wide) {
        put64(data + 24, 0x401004, be);
        put64(data + 32, phoff, be);
        put32(data + phoff + 4, 5, be);
        put64(data + phoff + 8, 256, be);
        put64(data + phoff + 16, 0x401000, be);
        put64(data + phoff + 32, 16, be);
        put64(data + phoff + 40, 16, be);
    } else {
        put32(data + 24, 0x401004, be);
        put32(data + 28, (uint32_t)phoff, be);
        put32(data + phoff + 4, 256, be);
        put32(data + phoff + 8, 0x401000, be);
        put32(data + phoff + 16, 16, be);
        put32(data + phoff + 20, 16, be);
        put32(data + phoff + 24, 5, be);
    }
}

static void test_elf_architectures_and_addresses(void) {
    const struct {
        uint16_t machine;
        int wide;
        architectureId id;
    } cases[] = {
        {2, 0, ARCH_SPARC32}, {18, 0, ARCH_SPARC32}, {43, 1, ARCH_SPARC64},
        {3, 0, ARCH_X86}, {62, 1, ARCH_X86}, {4, 0, ARCH_M68K},
        {8, 0, ARCH_MIPS32}, {8, 1, ARCH_MIPS64}, {10, 0, ARCH_MIPS32},
        {20, 0, ARCH_PPC32}, {21, 1, ARCH_PPC64}, {22, 1, ARCH_SYSTEMZ},
        {40, 0, ARCH_ARM}, {42, 0, ARCH_SH}, {44, 0, ARCH_TRICORE},
        {140, 0, ARCH_TMS320C64X}, {183, 1, ARCH_AARCH64}, {203, 0, ARCH_XCORE},
        {243, 0, ARCH_RISCV32}, {243, 1, ARCH_RISCV64}, {247, 1, ARCH_EBPF},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        for (int be = 0; be <= 1; ++be) {
            uint8_t data[512];
            binaryInfo info;
            binaryRegion region;
            make_elf(data, cases[i].wide, be, cases[i].machine);
            binary_detect(memory_source(data, sizeof(data)), &info);
            int unsupported = (cases[i].id == ARCH_SPARC32 || cases[i].id == ARCH_SPARC64 ||
                               cases[i].id == ARCH_SYSTEMZ || cases[i].id == ARCH_M68K) ? !be :
                              (cases[i].id == ARCH_RISCV32 || cases[i].id == ARCH_RISCV64 ||
                               cases[i].id == ARCH_TRICORE || cases[i].id == ARCH_XCORE ||
                               cases[i].id == ARCH_TMS320C64X) ? be : 0;
            ASSERT_EQ(info.status, unsupported ? BINARY_UNSUPPORTED : BINARY_DETECTED);
            ASSERT_EQ(info.architecture.id, unsupported ? ARCH_UNKNOWN : cases[i].id);
            ASSERT_EQ(info.architecture.big_endian,
                      cases[i].id == ARCH_X86 || cases[i].id == ARCH_AARCH64 ? 0 : be);
            ASSERT_EQ(info.entry_offset, (size_t)260);
            ASSERT(info.has_entry);
            ASSERT(binary_region_at(memory_source(data, sizeof(data)), &info, 260, &region));
            ASSERT_EQ(region.offset, (size_t)256);
            ASSERT_EQ(region.size, (size_t)16);
            ASSERT_EQ(region.address, UINT64_C(0x401000));
            ASSERT(region.executable);
            ASSERT(!binary_region_at(memory_source(data, sizeof(data)), &info, 272, &region));
            ASSERT(!binary_region_at(memory_source(data, sizeof(data)), &info, 0, &region));
        }
    }
}

static void test_elf_machine_modes(void) {
    uint8_t data[512];
    binaryInfo info;
    make_elf(data, 0, 1, 40);
    put32(data + 24, 0x401005, 1);
    put32(data + 36, 0x00800000, 1);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.architecture.id, ARCH_THUMB);
    ASSERT_EQ(info.architecture.big_endian, 0);
    ASSERT_EQ(info.entry_offset, (size_t)260);
    make_elf(data, 0, 0, 62); /* x32 ABI still uses 64-bit x86 instructions. */
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.architecture.x86_mode, MODE_LONG_COMPAT_64);
    make_elf(data, 0, 1, 8);
    put32(data + 36, 0x60000000, 1); /* MIPS64 ISA, ELF32 ABI. */
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.architecture.id, ARCH_MIPS64);
    put32(data + 36, 0x02000000, 1); /* microMIPS is not ordinary MIPS32. */
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_UNSUPPORTED);
    ASSERT_EQ(info.architecture.id, ARCH_UNKNOWN);
    make_elf(data, 0, 0, 243);
    put32(data + 36, 0x20, 0); /* RV64 ILP32. */
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.architecture.id, ARCH_RISCV64);
    make_elf(data, 1, 0, 258); /* LoongArch needs a different decoder. */
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_UNSUPPORTED);
    ASSERT_EQ(info.architecture.id, ARCH_UNKNOWN);
}

static void test_elf_unaligned_headers(void) {
    uint8_t storage[513];
    uint8_t *data = storage + 1;
    for (int wide = 0; wide <= 1; ++wide) {
        for (int be = 0; be <= 1; ++be) {
            make_elf(data, wide, be, wide ? 21 : 20);
            binaryInfo info;
            binaryRegion region;
            binary_detect(memory_source(data, 512), &info);
            ASSERT_EQ(info.status, BINARY_DETECTED);
            ASSERT_EQ(info.entry_offset, (size_t)260);
            ASSERT(binary_region_at(memory_source(data, 512), &info, 260, &region));
            ASSERT_EQ(region.address, UINT64_C(0x401000));
            ASSERT_EQ(region.offset, (size_t)256);
            ASSERT_EQ(region.size, (size_t)16);
        }
    }
}

static void test_elf_relocatable_sections_and_extended_counts(void) {
    uint8_t data[512];
    binaryInfo info;
    binaryRegion region;
    for (int wide = 0; wide <= 1; ++wide) {
        for (int be = 0; be <= 1; ++be) {
            make_elf(data, wide, be, wide ? 21 : 20);
            put16(data + 16, 1, be);
            put16(data + (wide ? 56 : 44), 0, be);
            put16(data + (wide ? 58 : 46), wide ? 64 : 40, be);
            put16(data + (wide ? 60 : 48), 0, be); /* Extended section count. */
            size_t shoff = 128;
            size_t section = shoff + (wide ? 64 : 40);
            if (wide) {
                put64(data + 24, 0, be);
                put64(data + 32, 0, be);
                put64(data + 40, shoff, be);
                put64(data + shoff + 32, 2, be);
                put32(data + section + 4, 1, be);
                put64(data + section + 8, 6, be);
                put64(data + section + 24, 256, be);
                put64(data + section + 32, 16, be);
            } else {
                put32(data + 24, 0, be);
                put32(data + 28, 0, be);
                put32(data + 32, (uint32_t)shoff, be);
                put32(data + shoff + 20, 2, be);
                put32(data + section + 4, 1, be);
                put32(data + section + 8, 6, be);
                put32(data + section + 16, 256, be);
                put32(data + section + 20, 16, be);
            }
            binary_detect(memory_source(data, sizeof(data)), &info);
            ASSERT_EQ(info.status, BINARY_DETECTED);
            ASSERT_EQ(info.entry_offset, (size_t)256);
            ASSERT(binary_region_at(memory_source(data, sizeof(data)), &info, 264, &region));
            ASSERT_EQ(region.address, UINT64_C(0));
            ASSERT_EQ(region.offset, (size_t)256);
            /* SHT_NOBITS must not expose bytes even if sh_offset points inside. */
            put32(data + section + 4, 8, be);
            binary_detect(memory_source(data, sizeof(data)), &info);
            ASSERT_EQ(info.status, BINARY_DETECTED);
            ASSERT(!info.has_entry);
            ASSERT(!binary_region_at(memory_source(data, sizeof(data)), &info, 264, &region));
        }
    }
}

static void test_elf_rejects_overflow_and_invalid_extents(void) {
    uint8_t data[512];
    binaryInfo info;
    binaryRegion region;
    make_elf(data, 1, 0, 62);
    put64(data + 32, UINT64_MAX - 8, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);
    ASSERT(!binary_region_at(memory_source(data, sizeof(data)), &info, 256, &region));
    make_elf(data, 1, 0, 62);
    put64(data + 64 + 32, UINT64_MAX, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);
    make_elf(data, 1, 0, 62);
    put64(data + 64 + 16, UINT64_MAX - 4, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);
    make_elf(data, 1, 0, 62);
    put64(data + 64 + 40, 4, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);
    make_elf(data, 1, 0, 62);
    put16(data + 54, 1, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);
    make_elf(data, 1, 0, 62);
    put16(data + 56, 0xffff, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);
}

static size_t make_pe(uint8_t data[1024], int wide, uint16_t machine) {
    memset(data, 0, 1024);
    memcpy(data, "MZ", 2);
    put32(data + 60, 64, 0);
    memcpy(data + 64, "PE\0\0", 4);
    put16(data + 68, machine, 0);
    put16(data + 70, 1, 0);
    size_t optional = 88;
    size_t optional_size = wide ? 112 : 96;
    put16(data + 84, (uint16_t)optional_size, 0);
    put16(data + optional, wide ? 0x20b : 0x10b, 0);
    put32(data + optional + 16, 0x1004, 0);
    if (wide) put64(data + optional + 24, 0x140000000, 0);
    else put32(data + optional + 28, 0x400000, 0);
    size_t section = optional + optional_size;
    memcpy(data + section, ".text", 5);
    put32(data + section + 8, 16, 0);
    put32(data + section + 12, 0x1000, 0);
    put32(data + section + 16, 512, 0);
    put32(data + section + 20, 512, 0);
    put32(data + section + 36, 0x60000020, 0);
    return section;
}

static void test_pe_sections_modes_and_bounds(void) {
    uint8_t data[1024];
    binaryInfo info;
    binaryRegion region;
    const struct { uint16_t machine; architectureId id; } cases[] = {
        {0x14c, ARCH_X86}, {0x8664, ARCH_X86}, {0x1c0, ARCH_ARM},
        {0x1c2, ARCH_THUMB}, {0x1c4, ARCH_THUMB}, {0xaa64, ARCH_AARCH64},
        {0x166, ARCH_MIPS32}, {0x1f0, ARCH_PPC32}, {0x5032, ARCH_RISCV32},
        {0x5064, ARCH_RISCV64}, {0x1a6, ARCH_SH},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        int wide = cases[i].machine == 0x8664 || cases[i].machine == 0xaa64;
        make_pe(data, wide, cases[i].machine);
        binary_detect(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, BINARY_DETECTED);
        ASSERT_EQ(info.architecture.id, cases[i].id);
        ASSERT_EQ(info.entry_offset, (size_t)516);
        ASSERT(binary_region_at(memory_source(data, sizeof(data)), &info, 516, &region));
        ASSERT_EQ(region.address, wide ? UINT64_C(0x140001000) : UINT64_C(0x401000));
        ASSERT_EQ(region.size, (size_t)16); /* Raw alignment padding is not code. */
        ASSERT(!binary_region_at(memory_source(data, sizeof(data)), &info, 528, &region));
    }
    size_t section = make_pe(data, 1, 0xa641); /* ARM64EC hybrid. */
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_DETECTED);
    ASSERT_EQ(info.architecture.id, ARCH_AARCH64);
    ASSERT_EQ(info.hybrid_pe, BINARY_HYBRID_PE_ARM64EC);
    ASSERT_STR_EQ(binary_info_format_label(&info), "PE (ARM64EC)");
    put32(data + section + 20, UINT32_MAX, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);
    make_pe(data, 1, 0x0200); /* IA64 remains unsupported. */
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_UNSUPPORTED);
    ASSERT_EQ(info.architecture.id, ARCH_UNKNOWN);
    make_pe(data, 1, 0x8664);
    put64(data + 88 + 24, UINT64_MAX - 10, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);
    make_pe(data, 1, 0x8664);
    put32(data + 88 + 108, 16, 0); /* Directory table exceeds optional header. */
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);
}

static void test_te_header_adjustment(void) {
    uint8_t data[160] = {0};
    binaryInfo info;
    binaryRegion region;
    memcpy(data, "VZ", 2);
    put16(data + 2, 0xaa64, 0);
    data[4] = 1;
    put16(data + 6, 0x120, 0);
    put32(data + 8, 0x1004, 0);
    put64(data + 16, 0x80000000, 0);
    put32(data + 40 + 8, 16, 0);
    put32(data + 40 + 12, 0x1000, 0);
    put32(data + 40 + 16, 16, 0);
    put32(data + 40 + 20, 0x158, 0); /* 0x158 - (0x120 - 40) = 96. */
    put32(data + 40 + 36, 0x20000000, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_DETECTED);
    ASSERT_EQ(info.format, BINARY_FORMAT_TE);
    ASSERT_EQ(info.architecture.id, ARCH_AARCH64);
    ASSERT_EQ(info.entry_offset, (size_t)100);
    ASSERT(binary_region_at(memory_source(data, sizeof(data)), &info, 100, &region));
    ASSERT_EQ(region.offset, (size_t)96);
    ASSERT_EQ(region.address, UINT64_C(0x80001000));
    put32(data + 40 + 20, 1, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);
}

static void test_mz_and_extended_dos_formats(void) {
    uint8_t data[128] = {0};
    binaryInfo info;
    binaryRegion region;
    memcpy(data, "MZ", 2);
    put16(data + 2, sizeof(data), 0);
    put16(data + 4, 1, 0);
    put16(data + 8, 4, 0);
    put16(data + 20, 3, 0);
    put16(data + 22, 1, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_DETECTED);
    ASSERT_EQ(info.architecture.x86_mode, REAL);
    ASSERT_EQ(info.entry_offset, (size_t)83);
    ASSERT(binary_region_at(memory_source(data, sizeof(data)), &info, 83, &region));
    ASSERT_EQ(region.address, UINT64_C(0));
    ASSERT_EQ(region.offset, (size_t)64);
    put32(data + 60, 96, 0);
    const char *signatures[] = {"NE", "LE", "LX"};
    for (size_t i = 0; i < 3; ++i) {
        memcpy(data + 96, signatures[i], 2);
        binary_detect(memory_source(data, sizeof(data)), &info);
        /* Only 32 bytes remain at offset 96: NE (64B) and LE/LX (176B) headers are truncated. */
        ASSERT_EQ(info.status, BINARY_MALFORMED);
        ASSERT_EQ(info.architecture.id, ARCH_UNKNOWN);
        ASSERT(!info.has_entry);
    }
    put32(data + 60, 0, 0);
    put16(data + 6, 100, 0);
    put16(data + 24, 28, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);
}

/* Only newer formats keep a header pointer at 3Ch. In a DOS program, those bytes
   belong to whatever its linker put there. */
static void test_mz_without_a_new_header_pointer(void) {
    static const struct { uint16_t relocations, table, paragraphs; uint32_t value; } cases[] = {
        {9, 0x1c, 4, 0x00010010}, /* The ninth relocation. */
        {1, 0x3e, 8, 0x00010000}, /* Two header bytes, then the first relocation. */
        {1, 0x1c, 2, 0x90909090}, /* Code, after a header of two paragraphs. */
        {1, 0x52, 6, 0x74786574}, /* Text, before relocations beyond 40h. */
        {0, 0x40, 4, UINT32_MAX},
        {0, 0x40, 4, 256},        /* Just past the end of the file. */
        {0, 0x40, 4, 255},        /* Room for only half a signature. */
        {0, 0x40, 4, 128},        /* Inside the file, at no known signature. */
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        uint8_t data[256];
        binaryInfo info;
        binaryRegion region;
        size_t header = (size_t)cases[i].paragraphs * 16;
        memset(data, 0x90, sizeof(data));
        memcpy(data, "MZ", 2);
        put16(data + 2, sizeof(data), 0);
        put16(data + 4, 1, 0);
        put16(data + 6, cases[i].relocations, 0);
        put16(data + 8, cases[i].paragraphs, 0);
        put16(data + 20, 3, 0);
        put16(data + 22, 1, 0);
        put16(data + 24, cases[i].table, 0);
        put32(data + 60, cases[i].value, 0);
        binary_detect(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, BINARY_DETECTED);
        ASSERT_EQ(info.format, BINARY_FORMAT_MZ);
        ASSERT_EQ(info.architecture.id, ARCH_X86);
        ASSERT_EQ(info.architecture.x86_mode, REAL);
        ASSERT_EQ(info.entry_offset, header + 19);
        ASSERT(binary_region_at(memory_source(data, sizeof(data)), &info, info.entry_offset, &region));
        ASSERT_EQ(region.offset, header);
    }
}

static void test_newer_executable_cut_off_in_its_stub(void) {
    /* A usual stub: 1168 bytes with its header, and the new header at 80h. */
    uint8_t data[1024] = {0};
    binaryInfo info;
    memcpy(data, "MZ", 2);
    put16(data + 2, 0x90, 0);
    put16(data + 4, 3, 0);
    put16(data + 8, 4, 0);
    put16(data + 24, 0x40, 0);
    put32(data + 60, 0x80, 0);
    memcpy(data + 0x80, "PE\0\0", 4);
    for (size_t size = 2; size <= 0x84; ++size) {
        binary_detect(memory_source(data, size), &info);
        ASSERT_EQ(info.status, BINARY_MALFORMED);
        ASSERT(!info.has_entry);
    }
}

static void make_macho(uint8_t data[512], int wide, int be, uint32_t cpu) {
    memset(data, 0, 512);
    put32(data, wide ? 0xfeedfacf : 0xfeedface, be);
    put32(data + 4, cpu, be);
    put32(data + 12, 2, be);
    put32(data + 16, 2, be);
    size_t header = wide ? 32 : 28;
    size_t segment_size = wide ? 152 : 124;
    put32(data + 20, (uint32_t)(segment_size + 24), be);
    uint8_t *p = data + header;
    put32(p, wide ? 0x19 : 1, be);
    put32(p + 4, (uint32_t)segment_size, be);
    memcpy(p + 8, "__TEXT", 6);
    size_t fixed = wide ? 72 : 56;
    if (wide) {
        put64(p + 24, 0x100000000, be);
        put64(p + 32, 512, be);
        put64(p + 48, 512, be);
        put32(p + 60, 5, be);
        put32(p + 64, 1, be);
        put64(p + fixed + 32, 0x100000100, be);
        put64(p + fixed + 40, 16, be);
        put32(p + fixed + 48, 256, be);
        put32(p + fixed + 64, 0x80000400, be);
    } else {
        put32(p + 24, 0x10000, be);
        put32(p + 28, 512, be);
        put32(p + 36, 512, be);
        put32(p + 44, 5, be);
        put32(p + 48, 1, be);
        put32(p + fixed + 32, 0x10100, be);
        put32(p + fixed + 36, 16, be);
        put32(p + fixed + 40, 256, be);
        put32(p + fixed + 56, 0x80000400, be);
    }
    p += segment_size;
    put32(p, 0x80000028, be);
    put32(p + 4, 24, be);
    put64(p + 8, 260, be);
}

static void test_macho_endian_sections_and_commands(void) {
    uint8_t data[512];
    binaryInfo info;
    binaryRegion region;
    for (int wide = 0; wide <= 1; ++wide) {
        for (int be = 0; be <= 1; ++be) {
            make_macho(data, wide, be, wide ? 0x01000012 : 18);
            binary_detect(memory_source(data, sizeof(data)), &info);
            ASSERT_EQ(info.status, BINARY_DETECTED);
            ASSERT_EQ(info.architecture.id, wide ? ARCH_PPC64 : ARCH_PPC32);
            ASSERT_EQ(info.architecture.big_endian, be);
            ASSERT_EQ(info.entry_offset, (size_t)260);
            ASSERT(binary_region_at(memory_source(data, sizeof(data)), &info, 260, &region));
            ASSERT_EQ(region.offset, (size_t)256);
            ASSERT_EQ(region.size, (size_t)16);
            ASSERT_EQ(region.address, wide ? UINT64_C(0x100000100) : UINT64_C(0x10100));
        }
    }
    make_macho(data, 1, 0, 0x0100000c);
    put32(data + 32 + 4, UINT32_MAX, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);
    make_macho(data, 1, 0, 0x0100000c);
    put32(data + 32 + 64, UINT32_MAX, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);
    make_macho(data, 1, 0, 0x0100000c);
    put64(data + 32 + 72 + 32, UINT64_MAX - 1, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);
}

static void test_macho_main_uses_segment_address_and_permissions(void) {
    uint8_t data[512];
    binaryInfo info;
    binaryRegion region;
    make_macho(data, 1, 0, 0x0100000c);
    put32(data + 32 + 72 + 64, 0, 0); /* No instruction attributes on section. */
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_DETECTED);
    ASSERT_EQ(info.entry_offset, (size_t)260);
    ASSERT(binary_region_at(memory_source(data, sizeof(data)), &info, 260, &region));
    ASSERT(region.executable);

    put64(data + 32 + 40, 128, 0); /* Nonzero __TEXT file offset. */
    put64(data + 32 + 48, 384, 0);
    put64(data + 32 + 72 + 32, 0x100000080, 0);
    put64(data + 32 + 152 + 8, 132, 0); /* VM offset132 maps to file260. */
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_DETECTED);
    ASSERT_EQ(info.entry_offset, (size_t)260);
    ASSERT(binary_region_at(memory_source(data, sizeof(data)), &info, 260, &region));
    ASSERT_EQ(region.address, UINT64_C(0x100000080));
    ASSERT(region.executable);

    put32(data + 32 + 60, 1, 0); /* Readable, not executable. */
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);
    ASSERT(!info.has_entry);
    put32(data + 32 + 60, 5, 0);
    put64(data + 32 + 152 + 8, UINT64_MAX, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);
    ASSERT(!info.has_entry);
}

static void test_nested_sections_limit_segment_mappings(void) {
    uint8_t data[512];
    binaryInfo info;
    binaryRegion region;
    make_elf(data, 1, 0, 62);
    put64(data + 64 + 8, 0, 0);
    put64(data + 64 + 16, 0x400000, 0);
    put64(data + 64 + 32, sizeof(data), 0);
    put64(data + 64 + 40, sizeof(data), 0);
    put64(data + 24, 0x700004, 0);
    put64(data + 40, 128, 0);
    put16(data + 58, 64, 0);
    put16(data + 60, 2, 0);
    put32(data + 192 + 4, 1, 0);
    put64(data + 192 + 8, 6, 0);
    put64(data + 192 + 16, 0x700000, 0);
    put64(data + 192 + 24, 256, 0);
    put64(data + 192 + 32, 16, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_DETECTED);
    ASSERT_EQ(info.entry_offset, (size_t)260);
    ASSERT(binary_region_at(memory_source(data, sizeof(data)), &info, 255, &region));
    ASSERT_EQ(region.offset, (size_t)0);
    ASSERT_EQ(region.size, (size_t)256); /* Only one byte may be decoded here. */
    ASSERT_EQ(region.address, UINT64_C(0x400000));
    ASSERT(binary_region_at(memory_source(data, sizeof(data)), &info, 256, &region));
    ASSERT_EQ(region.offset, (size_t)256);
    ASSERT_EQ(region.size, (size_t)16);
    ASSERT_EQ(region.address, UINT64_C(0x700000));
    ASSERT(binary_region_at(memory_source(data, sizeof(data)), &info, 272, &region));
    ASSERT_EQ(region.offset, (size_t)272); /* Lookback cannot start in .text. */
    ASSERT_EQ(region.size, (size_t)240);
    ASSERT_EQ(region.address, UINT64_C(0x400110));

    make_macho(data, 1, 0, 0x0100000c);
    put64(data + 32 + 72 + 32, 0x700000, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_DETECTED);
    ASSERT(binary_region_at(memory_source(data, sizeof(data)), &info, 255, &region));
    ASSERT_EQ(region.offset, (size_t)0);
    ASSERT_EQ(region.size, (size_t)256);
    ASSERT(binary_region_at(memory_source(data, sizeof(data)), &info, 256, &region));
    ASSERT_EQ(region.address, UINT64_C(0x700000));
    ASSERT_EQ(region.size, (size_t)16);
    ASSERT(binary_region_at(memory_source(data, sizeof(data)), &info, 272, &region));
    ASSERT_EQ(region.offset, (size_t)272);
    ASSERT_EQ(region.size, (size_t)240);
    ASSERT_EQ(region.address, UINT64_C(0x100000110));
}

static void test_macho_fat_is_explicitly_unsupported(void) {
    uint8_t data[256];
    binaryInfo info;
    for (int wide = 0; wide <= 1; ++wide) {
        for (int be = 0; be <= 1; ++be) {
            memset(data, 0, sizeof(data));
            put32(data, wide ? 0xcafebabf : 0xcafebabe, be);
            put32(data + 4, 1, be);
            if (wide) {
                put64(data + 16, 128, be);
                put64(data + 24, 128, be);
                put32(data + 32, 7, be);
            } else {
                put32(data + 16, 128, be);
                put32(data + 20, 128, be);
                put32(data + 24, 7, be);
            }
            binary_detect(memory_source(data, sizeof(data)), &info);
            ASSERT_EQ(info.status, BINARY_UNSUPPORTED);
            ASSERT_EQ(info.format, BINARY_FORMAT_MACHO_FAT);
            ASSERT_EQ(info.architecture.id, ARCH_UNKNOWN);
            ASSERT(!info.has_entry);
            put32(data + (wide ? 32 : 24), 64, be);
            binary_detect(memory_source(data, sizeof(data)), &info);
            ASSERT_EQ(info.status, BINARY_MALFORMED);
        }
    }
}

static void test_truncated_headers_and_raw_bytes(void) {
    uint8_t data[1024];
    binaryInfo info;
    binaryRegion region;
    const size_t header_sizes[] = {64, 28, 32, 112};
    for (size_t format = 0; format < 4; ++format) {
        if (format == 0) make_elf(data, 1, 0, 62);
        else if (format == 1) make_macho(data, 0, 1, 18);
        else if (format == 2) make_macho(data, 1, 0, 0x0100000c);
        else make_pe(data, 1, 0x8664);
        for (size_t size = 4; size < header_sizes[format]; ++size) {
            binary_detect(memory_source(data, size), &info);
            ASSERT_EQ(info.status, BINARY_MALFORMED);
            ASSERT_EQ(info.architecture.id, ARCH_UNKNOWN);
            ASSERT(!binary_region_at(memory_source(data, size), &info, 0, &region));
        }
    }
    binary_detect(memory_source(NULL, 0), &info);
    ASSERT_EQ(info.status, BINARY_RAW);
    ASSERT_EQ(info.architecture.id, ARCH_UNKNOWN);
    memset(data, 0x90, sizeof(data));
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_RAW);
    ASSERT_EQ(info.architecture.id, ARCH_UNKNOWN);
    ASSERT_STR_EQ(binary_format_name(info.format), "Raw");
    ASSERT_STR_EQ(binary_format_name(BINARY_FORMAT_MACHO_FAT), "Mach-O universal");
}

static void make_nlm_image(uint8_t data[512]) {
    memset(data, 0, 512);
    memcpy(data, "NetWare Loadable Module\x1a", 24);
    put32(data + 24, 4, 0);
    data[28] = 8;
    memcpy(data + 29, "TEST.NLM", 8);
    put32(data + 42, 256, 0);
    put32(data + 46, 32, 0);
    put32(data + 50, 320, 0);
    put32(data + 54, 64, 0);
    put32(data + 110, 4, 0);
    memset(data + 256, 0x90, 32);
}

static void test_nlm_i386_images_and_entry(void) {
    uint8_t data[512];
    make_nlm_image(data);
    binaryInfo info;
    binaryRegion region;
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_DETECTED);
    ASSERT_EQ(info.format, BINARY_FORMAT_NLM);
    ASSERT_STR_EQ(binary_format_name(info.format), "NLM");
    ASSERT_EQ(info.architecture.id, ARCH_X86);
    ASSERT_EQ(info.architecture.x86_mode, MODE_LONG_COMPAT_32);
    ASSERT(!info.architecture.big_endian);
    ASSERT(info.has_entry);
    ASSERT_EQ(info.entry_offset, (size_t)260);
    ASSERT(binary_region_at(memory_source(data, sizeof(data)), &info, 260, &region));
    ASSERT_EQ(region.offset, (size_t)256);
    ASSERT_EQ(region.size, (size_t)32);
    ASSERT_EQ(region.address, UINT64_C(256));
    ASSERT(region.executable);
    ASSERT(binary_region_at(memory_source(data, sizeof(data)), &info, 383, &region));
    ASSERT_EQ(region.offset, (size_t)320);
    ASSERT_EQ(region.size, (size_t)64);
    ASSERT_EQ(region.address, UINT64_C(320));
    ASSERT(!region.executable);
    ASSERT(!binary_region_at(memory_source(data, sizeof(data)), &info, 255, &region));
    ASSERT(!binary_region_at(memory_source(data, sizeof(data)), &info, 288, &region));
    ASSERT(!binary_region_at(memory_source(data, sizeof(data)), &info, 384, &region));
    put32(data + 46, 0, 0);
    put32(data + 110, 0, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_DETECTED);
    ASSERT(!info.has_entry);
}

static void test_nlm_malformed_and_unsupported_headers(void) {
    uint8_t data[512];
    binaryInfo info;
    binaryRegion region;
    const struct { size_t field; uint32_t value; } cases[] = {
        {42, 128}, {42, 500}, {46, UINT32_MAX}, {50, 280},
        {50, 500}, {54, UINT32_MAX}, {110, 32}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        make_nlm_image(data);
        put32(data + cases[i].field, cases[i].value, 0);
        binary_detect(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, BINARY_MALFORMED);
        ASSERT_EQ(info.architecture.id, ARCH_UNKNOWN);
        ASSERT(!info.has_entry);
        ASSERT(!binary_region_at(memory_source(data, sizeof(data)), &info, 260, &region));
    }
    make_nlm_image(data);
    for (size_t length = 8; length < 150; ++length) {
        binary_detect(memory_source(data, length), &info);
        ASSERT_EQ(info.status, BINARY_MALFORMED);
    }
    data[130] = 128;
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);
    make_nlm_image(data);
    data[37] = 'X';
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);
    make_nlm_image(data);
    put32(data + 24, 5, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_UNSUPPORTED);
    ASSERT_EQ(info.architecture.id, ARCH_UNKNOWN);
    ASSERT(!info.has_entry);
    ASSERT(!binary_region_at(memory_source(data, sizeof(data)), &info, 260, &region));
    memcpy(data, "NetWare PowerPC Module \x1a", 24);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_UNSUPPORTED);
}

static void test_macho_fat_slices_and_detection(void) {
    /* 32-bit and 64-bit universal Mach-O (BE & LE) with x86-64 and ARM64 slices. */
    for (int wide = 0; wide <= 1; ++wide) {
        for (int be = 0; be <= 1; ++be) {
            uint8_t fat[2048];
            uint8_t x86_slice[512];
            uint8_t arm_slice[512];
            memset(fat, 0, sizeof(fat));
            make_macho(x86_slice, 1, 0, 0x01000007u);
            make_macho(arm_slice, 1, 0, 0x0100000cu);
            /* Distinguish slice entries: x86_64 entryoff=260, arm64 entryoff=264. */
            put64(arm_slice + 32 + 152 + 8, 264, 0);

            put32(fat, wide ? 0xcafebabfu : 0xcafebabeu, be);
            put32(fat + 4, 2, be);
            size_t stride = wide ? 32 : 20;
            /* Slice 0: x86-64 at 0x200 (align 9 -> 512) */
            put32(fat + 8 + 0, 0x01000007u, be);
            put32(fat + 8 + 4, 3, be);
            if (wide) {
                put64(fat + 8 + 8, 0x200, be);
                put64(fat + 8 + 16, sizeof(x86_slice), be);
                put32(fat + 8 + 24, 9, be);
            } else {
                put32(fat + 8 + 8, 0x200, be);
                put32(fat + 8 + 12, (uint32_t)sizeof(x86_slice), be);
                put32(fat + 8 + 16, 9, be);
            }
            /* Slice 1: ARM64 at 0x400 (align 9 -> 512) */
            uint8_t *s1 = fat + 8 + stride;
            put32(s1 + 0, 0x0100000cu, be);
            put32(s1 + 4, 0, be);
            if (wide) {
                put64(s1 + 8, 0x400, be);
                put64(s1 + 16, sizeof(arm_slice), be);
                put32(s1 + 24, 9, be);
            } else {
                put32(s1 + 8, 0x400, be);
                put32(s1 + 12, (uint32_t)sizeof(arm_slice), be);
                put32(s1 + 16, 9, be);
            }
            memcpy(fat + 0x200, x86_slice, sizeof(x86_slice));
            memcpy(fat + 0x400, arm_slice, sizeof(arm_slice));

            /* Default binary_detect stays backwards-compatible. */
            binaryInfo info;
            binary_detect(memory_source(fat, sizeof(fat)), &info);
            ASSERT_EQ(info.status, BINARY_UNSUPPORTED);
            ASSERT_EQ(info.format, BINARY_FORMAT_MACHO_FAT);
            ASSERT_EQ(info.architecture.id, ARCH_UNKNOWN);
            ASSERT_EQ(info.slice_count, (size_t)2);
            ASSERT(!info.has_entry);

            /* Slice enumeration. */
            binaryFatSlice slices[4];
            size_t count = 0;
            ASSERT(binary_macho_fat_slices(memory_source(fat, sizeof(fat)), slices, 4, &count));
            ASSERT_EQ(count, (size_t)2);
            ASSERT_EQ(slices[0].cpu_type, 0x01000007u);
            ASSERT_EQ(slices[0].offset, (size_t)0x200);
            ASSERT_EQ(slices[0].size, sizeof(x86_slice));
            ASSERT_EQ(slices[0].arch.id, ARCH_X86);
            ASSERT_EQ(slices[0].arch.x86_mode, MODE_LONG_COMPAT_64);
            ASSERT_STR_EQ(slices[0].name, "x86-64");
            ASSERT_EQ(slices[1].cpu_type, 0x0100000cu);
            ASSERT_EQ(slices[1].offset, (size_t)0x400);
            ASSERT_EQ(slices[1].size, sizeof(arm_slice));
            ASSERT_EQ(slices[1].arch.id, ARCH_AARCH64);
            ASSERT_STR_EQ(slices[1].name, "ARM64");

            /* Slice 0 detection, rebased entry, region and VA mapping. */
            ASSERT(binary_detect_slice(memory_source(fat, sizeof(fat)), 0, &info));
            ASSERT_EQ(info.status, BINARY_DETECTED);
            ASSERT_EQ(info.format, BINARY_FORMAT_MACHO);
            ASSERT(info.has_slice);
            ASSERT_EQ(info.slice_index, (size_t)0);
            ASSERT_EQ(info.slice_offset, (size_t)0x200);
            ASSERT_EQ(info.slice_size, sizeof(x86_slice));
            ASSERT_EQ(info.architecture.id, ARCH_X86);
            ASSERT_EQ(info.architecture.x86_mode, MODE_LONG_COMPAT_64);
            ASSERT(info.has_entry);
            ASSERT_EQ(info.entry_offset, (size_t)(0x200 + 260));
            binaryRegion region;
            ASSERT(binary_region_at(memory_source(fat, sizeof(fat)), &info, 0x200 + 260, &region));
            ASSERT_EQ(region.offset, (size_t)(0x200 + 256));
            ASSERT_EQ(region.size, (size_t)16);
            ASSERT_EQ(region.address, UINT64_C(0x100000100));
            ASSERT(!binary_region_at(memory_source(fat, sizeof(fat)), &info, 0x400 + 260, &region));
            size_t mapped = 0;
            ASSERT(binary_address_to_offset(memory_source(fat, sizeof(fat)), &info,
                                            UINT64_C(0x100000104), &mapped));
            ASSERT_EQ(mapped, (size_t)(0x200 + 260));

            /* Slice 1 detection and rebasing. */
            ASSERT(binary_detect_slice(memory_source(fat, sizeof(fat)), 1, &info));
            ASSERT_EQ(info.status, BINARY_DETECTED);
            ASSERT_EQ(info.architecture.id, ARCH_AARCH64);
            ASSERT_EQ(info.entry_offset, (size_t)(0x400 + 264));
            ASSERT(binary_address_to_offset(memory_source(fat, sizeof(fat)), &info,
                                            UINT64_C(0x100000108), &mapped));
            ASSERT_EQ(mapped, (size_t)(0x400 + 264));

            /* Out-of-range slice index rejected. */
            ASSERT(!binary_detect_slice(memory_source(fat, sizeof(fat)), 2, &info));
            ASSERT_EQ(info.format, BINARY_FORMAT_MACHO_FAT);
            ASSERT_EQ(info.status, BINARY_UNSUPPORTED);
            ASSERT_EQ(info.slice_count, (size_t)2);
            ASSERT(!binary_detect_slice(memory_source(fat, sizeof(fat)), SIZE_MAX, &info));
        }
    }

    /* Java class files share 0xCAFEBABE: reject nfat_arch > 64 and invalid slice bounds. */
    uint8_t java21[256];
    memset(java21, 0, sizeof(java21));
    put32(java21, 0xcafebabeu, 1);
    put16(java21 + 4, 0, 1);  /* minor_version = 0 */
    put16(java21 + 6, 65, 1); /* Java 21 major_version = 65 (> 64) */
    size_t count = 99;
    ASSERT(!binary_macho_fat_slices(memory_source(java21, sizeof(java21)), NULL, 0, &count));
    ASSERT_EQ(count, (size_t)0);
    binaryInfo info;
    binary_detect(memory_source(java21, sizeof(java21)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);
    ASSERT(!binary_detect_slice(memory_source(java21, sizeof(java21)), 0, &info));

    /* Java 8 class (major=52 <= 64) fails slice bounds validation. */
    uint8_t java8[2048];
    memset(java8, 0, sizeof(java8));
    put32(java8, 0xcafebabeu, 1);
    put16(java8 + 4, 0, 1);
    put16(java8 + 6, 52, 1);
    put16(java8 + 8, 12, 1); /* constant_pool_count */
    ASSERT(!binary_macho_fat_slices(memory_source(java8, sizeof(java8)), NULL, 0, &count));
    binary_detect(memory_source(java8, sizeof(java8)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);

    /* Slice overlapping fat header is rejected. */
    uint8_t overlap[256];
    memset(overlap, 0, sizeof(overlap));
    put32(overlap, 0xcafebabeu, 1);
    put32(overlap + 4, 1, 1);
    put32(overlap + 8 + 8, 16, 1);  /* offset 16 < header end 28 */
    put32(overlap + 8 + 12, 64, 1);
    put32(overlap + 8 + 16, 4, 1);
    ASSERT(!binary_macho_fat_slices(memory_source(overlap, sizeof(overlap)), NULL, 0, &count));
}

static size_t make_hybrid_pe64(uint8_t data[4096], uint16_t machine) {
    memset(data, 0, 4096);
    memcpy(data, "MZ", 2);
    put32(data + 60, 0x80, 0);
    memcpy(data + 0x80, "PE\0\0", 4);
    put16(data + 0x84, machine, 0);
    put16(data + 0x86, 1, 0);
    size_t opt = 0x98;
    size_t opt_size = 240; /* 112 fixed + 16 * 8 directories */
    put16(data + 0x94, (uint16_t)opt_size, 0);
    put16(data + opt, 0x20b, 0);
    put32(data + opt + 16, 0x1000, 0);
    put64(data + opt + 24, UINT64_C(0x140000000), 0);
    put32(data + opt + 32, 0x1000, 0);
    put32(data + opt + 60, 0x200, 0);
    put32(data + opt + 108, 16, 0);
    size_t sec = opt + opt_size;
    memcpy(data + sec, ".text", 5);
    put32(data + sec + 8, 0xe00, 0);
    put32(data + sec + 12, 0x1000, 0);
    put32(data + sec + 16, 0xe00, 0);
    put32(data + sec + 20, 0x200, 0);
    put32(data + sec + 36, 0x60000020u, 0);
    return opt + 112; /* Data directories offset */
}

static void test_hybrid_pe_arm64ec_and_arm64x(void) {
    uint8_t data[4096];
    binaryInfo info;

    /* 1. ARM64EC (0xA641) with Load Config + CHPE metadata + CodeMap. */
    size_t dirs = make_hybrid_pe64(data, 0xa641);
    /* Directory 10 (Load Config) at RVA 0x1200 (file 0x400), size 0x100. */
    put32(data + dirs + 10 * 8, 0x1200, 0);
    put32(data + dirs + 10 * 8 + 4, 0x100, 0);
    put32(data + 0x400 + 0x00, 0x100, 0);                     /* Size */
    put64(data + 0x400 + 0xc8, UINT64_C(0x140001400), 0);     /* CHPEMetadataPointer */
    /* CHPE Metadata at RVA 0x1400 (file 0x600) */
    put32(data + 0x600 + 0x00, 1, 0);                         /* Version = 1 */
    put32(data + 0x600 + 0x04, 0x1500, 0);                    /* CodeMap RVA */
    put32(data + 0x600 + 0x08, 2, 0);                         /* CodeMapCount = 2 */
    /* CodeMap at RVA 0x1500 (file 0x700): ARM64EC + AMD64 */
    put32(data + 0x700 + 0, 0x1000u | 1u, 0);
    put32(data + 0x700 + 4, 0x40, 0);
    put32(data + 0x700 + 8, 0x1080u | 2u, 0);
    put32(data + 0x700 + 12, 0x40, 0);

    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_DETECTED);
    ASSERT_EQ(info.format, BINARY_FORMAT_PE);
    ASSERT_EQ(info.architecture.id, ARCH_AARCH64);
    ASSERT_EQ(info.hybrid_pe, BINARY_HYBRID_PE_ARM64EC);
    ASSERT_STR_EQ(binary_info_format_label(&info), "PE (ARM64EC)");

    /* 2. AMD64 (0x8664) image carrying valid CHPE ARM64EC metadata. */
    put16(data + 0x84, 0x8664, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_DETECTED);
    ASSERT_EQ(info.architecture.id, ARCH_X86);
    ASSERT_EQ(info.architecture.x86_mode, MODE_LONG_COMPAT_64);
    ASSERT_EQ(info.hybrid_pe, BINARY_HYBRID_PE_ARM64EC);
    ASSERT_STR_EQ(binary_info_format_label(&info), "PE (ARM64EC)");

    /* 3. ARM64X: 0xAA64 + Load Config DVRT v1 with symbol=6 (IMAGE_DYNAMIC_RELOCATION_ARM64X). */
    dirs = make_hybrid_pe64(data, 0xaa64);
    put32(data + dirs + 10 * 8, 0x1200, 0);
    put32(data + dirs + 10 * 8 + 4, 0x100, 0);
    put32(data + 0x400 + 0x00, 0x100, 0);
    put32(data + 0x400 + 0xe0, 0x600, 0); /* DynamicValueRelocTableOffset in sec 1 -> file 0x800 */
    put16(data + 0x400 + 0xe4, 1, 0);     /* DynamicValueRelocTableSection = 1 */
    /* DVRT v1 at file 0x800 */
    put32(data + 0x800 + 0, 1, 0);        /* Version = 1 */
    put32(data + 0x800 + 4, 16, 0);       /* Size = 12 hdr + 4 payload */
    put64(data + 0x800 + 8, 6, 0);        /* IMAGE_DYNAMIC_RELOCATION_ARM64X */
    put32(data + 0x800 + 16, 4, 0);       /* BaseRelocSize = 4 */

    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_DETECTED);
    ASSERT_EQ(info.architecture.id, ARCH_AARCH64);
    ASSERT_EQ(info.hybrid_pe, BINARY_HYBRID_PE_ARM64X);
    ASSERT_STR_EQ(binary_info_format_label(&info), "PE (ARM64X)");

    /* 4. ARM64X via DVRT v2 referenced by DynamicValueRelocTable VA. */
    dirs = make_hybrid_pe64(data, 0xa641);
    put32(data + dirs + 10 * 8, 0x1200, 0);
    put32(data + dirs + 10 * 8 + 4, 0x100, 0);
    put32(data + 0x400 + 0x00, 0x100, 0);
    put64(data + 0x400 + 0xc0, UINT64_C(0x140001600), 0); /* DVRT VA -> file 0x800 */
    put32(data + 0x800 + 0, 2, 0);        /* Version = 2 */
    put32(data + 0x800 + 4, 28, 0);       /* Size = 24 hdr + 4 payload */
    put32(data + 0x800 + 8, 24, 0);       /* HeaderSize */
    put32(data + 0x800 + 12, 4, 0);       /* FixupInfoSize */
    put64(data + 0x800 + 16, 6, 0);       /* IMAGE_DYNAMIC_RELOCATION_ARM64X */

    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_DETECTED);
    ASSERT_EQ(info.architecture.id, ARCH_AARCH64);
    ASSERT_EQ(info.hybrid_pe, BINARY_HYBRID_PE_ARM64X);
    ASSERT_STR_EQ(binary_info_format_label(&info), "PE (ARM64X)");

    /* 5. Non-ARM64X DVRT (symbol = 1) on normal ARM64 stays plain PE. */
    dirs = make_hybrid_pe64(data, 0xaa64);
    put32(data + dirs + 10 * 8, 0x1200, 0);
    put32(data + dirs + 10 * 8 + 4, 0x100, 0);
    put32(data + 0x400 + 0x00, 0x100, 0);
    put32(data + 0x400 + 0xe0, 0x600, 0);
    put16(data + 0x400 + 0xe4, 1, 0);
    put32(data + 0x800 + 0, 1, 0);
    put32(data + 0x800 + 4, 16, 0);
    put64(data + 0x800 + 8, 1, 0); /* GUARD_RF_PROLOGUE, not ARM64X */
    put32(data + 0x800 + 16, 4, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_DETECTED);
    ASSERT_EQ(info.hybrid_pe, BINARY_HYBRID_PE_NONE);
    ASSERT_STR_EQ(binary_info_format_label(&info), "PE");
}

static void make_ne_image(uint8_t data[1024]) {
    memset(data, 0, 1024);
    memcpy(data, "MZ", 2);
    put16(data + 2, 0x80, 0);
    put16(data + 4, 1, 0);
    put16(data + 8, 4, 0);
    put16(data + 20, 0x08, 0);
    put16(data + 22, 0, 0);
    put32(data + 60, 0x80, 0);
    memcpy(data + 0x80, "NE", 2);
    put16(data + 0x80 + 20, 0x06, 0); /* initial IP */
    put16(data + 0x80 + 22, 1, 0);    /* initial CS (1-based seg 1) */
    put16(data + 0x80 + 28, 2, 0);    /* 2 segments */
    put16(data + 0x80 + 34, 0x40, 0); /* segment table at 0xc0 */
    put16(data + 0x80 + 50, 4, 0);    /* align shift 4 (16-byte sectors) */
    data[0x80 + 54] = 2;              /* Windows */
    /* Segment 1: code at 0x20 << 4 = 0x200, len 0x40 */
    put16(data + 0xc0, 0x20, 0);
    put16(data + 0xc2, 0x40, 0);
    put16(data + 0xc4, 0x0000, 0);
    put16(data + 0xc6, 0x40, 0);
    /* Segment 2: data at 0x25 << 4 = 0x250, len 0x20 */
    put16(data + 0xc8, 0x25, 0);
    put16(data + 0xca, 0x20, 0);
    put16(data + 0xcc, 0x0001, 0);
    put16(data + 0xce, 0x20, 0);
    memset(data + 0x200, 0x90, 0x40);
}

static void test_ne_detection_entry_and_segments(void) {
    uint8_t data[1024];
    make_ne_image(data);
    binaryInfo info;
    binaryRegion region;
    size_t offset = 0;

    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_DETECTED);
    ASSERT_EQ(info.format, BINARY_FORMAT_NE);
    ASSERT_STR_EQ(binary_format_name(info.format), "NE");
    ASSERT_EQ(info.architecture.id, ARCH_X86);
    ASSERT_EQ(info.architecture.x86_mode, MODE_LONG_COMPAT_16);
    ASSERT(!info.architecture.big_endian);
    ASSERT(info.is_dual_header);
    ASSERT(info.has_entry);
    ASSERT_EQ(info.entry_offset, (size_t)0x206);

    /* Hiew SSSSOOOO segment addressing */
    ASSERT(binary_region_at(memory_source(data, sizeof(data)), &info, 0x206, &region));
    ASSERT_EQ(region.offset, (size_t)0x200);
    ASSERT_EQ(region.size, (size_t)0x40);
    ASSERT_EQ(region.address, UINT64_C(0x00010000));
    ASSERT(region.executable);
    ASSERT(binary_region_at(memory_source(data, sizeof(data)), &info, 0x255, &region));
    ASSERT_EQ(region.offset, (size_t)0x250);
    ASSERT_EQ(region.size, (size_t)0x20);
    ASSERT_EQ(region.address, UINT64_C(0x00020000));
    ASSERT(!region.executable);
    ASSERT(!binary_region_at(memory_source(data, sizeof(data)), &info, 0x240, &region));

    ASSERT(binary_address_to_offset(memory_source(data, sizeof(data)), &info, 0x00010006, &offset));
    ASSERT_EQ(offset, (size_t)0x206);
    ASSERT(binary_address_to_offset(memory_source(data, sizeof(data)), &info, 0x00020010, &offset));
    ASSERT_EQ(offset, (size_t)0x260);
    ASSERT(!binary_address_to_offset(memory_source(data, sizeof(data)), &info, 0x00010040, &offset));
    ASSERT(!binary_address_to_offset(memory_source(data, sizeof(data)), &info, 0x00030000, &offset));
    ASSERT(!binary_address_to_offset(memory_source(data, sizeof(data)), &info, 0x00000006, &offset));

    /* CS=0 falls back to first executable segment */
    put16(data + 0x80 + 22, 0, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_DETECTED);
    ASSERT(info.has_entry);
    ASSERT_EQ(info.entry_offset, (size_t)0x200);

    /* Align shift 0 defaults to 9 (512-byte sectors) */
    make_ne_image(data);
    put16(data + 0x80 + 50, 0, 0);
    put16(data + 0xc0, 1, 0); /* 1 << 9 = 0x200 */
    put16(data + 0xc8, 0, 0); /* zero-fill seg 2 */
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_DETECTED);
    ASSERT_EQ(info.entry_offset, (size_t)0x206);

    /* Self-loading Windows NE is explicitly unsupported */
    make_ne_image(data);
    put16(data + 0x80 + 12, 0x0800, 0);
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_UNSUPPORTED);
    ASSERT_EQ(info.architecture.id, ARCH_UNKNOWN);

    /* Malformed cases */
    make_ne_image(data);
    put16(data + 0x80 + 22, 5, 0); /* CS > segments */
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);
    make_ne_image(data);
    put16(data + 0x80 + 50, 32, 0); /* shift >= 32 */
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);
    make_ne_image(data);
    put16(data + 0xc0, 0x100, 0); /* segment past EOF */
    binary_detect(memory_source(data, sizeof(data)), &info);
    ASSERT_EQ(info.status, BINARY_MALFORMED);
}

static uint8_t *make_linear_image(int is_lx, uint32_t obj_flags, size_t pages,
                                  uint32_t eip, size_t *out_size) {
    size_t hdr = 0x80;
    size_t datapage = 0x400;
    size_t page_size = 4096;
    size_t total = datapage + pages * page_size;
    uint8_t *data = calloc(total, 1);
    if (!data) return NULL;
    memcpy(data, "MZ", 2);
    put16(data + 2, 0x80, 0);
    put16(data + 4, 3, 0); /* Intentionally larger than e_lfanew to test clamping. */
    put16(data + 8, 4, 0);
    put16(data + 20, 0x0a, 0);
    put16(data + 22, 0, 0);
    put32(data + 60, (uint32_t)hdr, 0);
    uint8_t *h = data + hdr;
    memcpy(h, is_lx ? "LX" : "LE", 2);
    put16(h + 8, 2, 0); /* 386 */
    put16(h + 10, 1, 0);
    put32(h + 0x14, (uint32_t)pages, 0);
    put32(h + 0x18, 1, 0); /* start_obj = 1 */
    put32(h + 0x1c, eip, 0);
    put32(h + 0x28, (uint32_t)page_size, 0);
    put32(h + 0x2c, is_lx ? 0 : (uint32_t)page_size, 0);
    put32(h + 0x40, 0xb0, 0); /* objtab */
    put32(h + 0x44, 1, 0);    /* 1 object */
    put32(h + 0x48, 0xc8, 0); /* objmap */
    put32(h + 0x80, (uint32_t)datapage, 0);
    /* Object 1: virtual_size = pages * 4096, reloc_base_addr = 0x10000 */
    put32(h + 0xb0, (uint32_t)(pages * page_size), 0);
    put32(h + 0xb4, 0x10000, 0);
    put32(h + 0xb8, obj_flags, 0);
    put32(h + 0xbc, 1, 0);
    put32(h + 0xc0, (uint32_t)pages, 0);
    for (size_t k = 0; k < pages; ++k) {
        if (is_lx) {
            uint8_t *pg = h + 0xc8 + k * 8;
            put32(pg, (uint32_t)(k * page_size), 0);
            put16(pg + 4, (uint16_t)page_size, 0);
            put16(pg + 6, 0, 0);
        } else {
            uint8_t *pg = h + 0xc8 + k * 4;
            uint32_t phys = (uint32_t)(k + 1);
            pg[0] = (uint8_t)(phys >> 16);
            pg[1] = (uint8_t)(phys >> 8);
            pg[2] = (uint8_t)phys;
            pg[3] = 0;
        }
    }
    *out_size = total;
    return data;
}

static void test_le_and_lx_detection_va_and_large_objects(void) {
    /* 20 pages = 80 KiB (> 64 KiB!) in both LE and LX, 32-bit and 16-bit objects. */
    for (int is_lx = 0; is_lx <= 1; ++is_lx) {
        size_t size = 0;
        uint8_t *data = make_linear_image(is_lx, 0x2005, 20, 0x12345, &size);
        ASSERT_NE(data, NULL);
        binaryInfo info;
        binaryRegion region;
        size_t offset = 0;

        binary_detect(memory_source(data, size), &info);
        ASSERT_EQ(info.status, BINARY_DETECTED);
        ASSERT_EQ(info.format, is_lx ? BINARY_FORMAT_LX : BINARY_FORMAT_LE);
        ASSERT_EQ(info.architecture.id, ARCH_X86);
        ASSERT_EQ(info.architecture.x86_mode, MODE_LONG_COMPAT_32);
        ASSERT(info.is_dual_header);
        ASSERT(info.has_entry);
        ASSERT_EQ(info.entry_offset, (size_t)(0x400 + 0x12345));

        /* Contiguous 80 KiB object coalesces into a single region > 64 KiB. */
        ASSERT(binary_region_at(memory_source(data, size), &info, 0x400 + 0x12345, &region));
        ASSERT_EQ(region.offset, (size_t)0x400);
        ASSERT_EQ(region.size, (size_t)(20 * 4096));
        ASSERT_EQ(region.address, UINT64_C(0x10000));
        ASSERT(region.executable);

        ASSERT(binary_address_to_offset(memory_source(data, size), &info, 0x22345, &offset));
        ASSERT_EQ(offset, (size_t)(0x400 + 0x12345));
        ASSERT(!binary_address_to_offset(memory_source(data, size), &info, 0x24000, &offset));
        ASSERT(!binary_address_to_offset(memory_source(data, size), &info, 0x0ffff, &offset));

        /* 16-bit entry object (OBJBIGDEF = 0x2000 cleared) selects 16-bit mode. */
        put32(data + 0x80 + 0xb8, 0x0005, 0);
        binary_detect(memory_source(data, size), &info);
        ASSERT_EQ(info.status, BINARY_DETECTED);
        ASSERT_EQ(info.architecture.x86_mode, MODE_LONG_COMPAT_16);

        /* Non-contiguous page (page 1 zero-filled) splits mapped runs cleanly. */
        if (is_lx) put16(data + 0x80 + 0xc8 + 8 + 6, 3, 0);
        else data[0x80 + 0xc8 + 4 + 3] = 3;
        binary_detect(memory_source(data, size), &info);
        ASSERT_EQ(info.status, BINARY_DETECTED);
        ASSERT(binary_region_at(memory_source(data, size), &info, 0x400, &region));
        ASSERT_EQ(region.size, (size_t)4096);
        ASSERT(!binary_address_to_offset(memory_source(data, size), &info, 0x11000, &offset));
        ASSERT(binary_address_to_offset(memory_source(data, size), &info, 0x12000, &offset));
        ASSERT_EQ(offset, (size_t)(0x400 + 2 * 4096));

        /* Malformed / unsupported checks */
        put32(data + 0x80 + 0x28, 0, 0); /* page_size == 0 */
        binary_detect(memory_source(data, size), &info);
        ASSERT_EQ(info.status, BINARY_MALFORMED);
        put32(data + 0x80 + 0x28, 4096, 0);
        put16(data + 0x80 + 8, 0x20, 0); /* i860 CPU */
        binary_detect(memory_source(data, size), &info);
        ASSERT_EQ(info.status, BINARY_UNSUPPORTED);
        free(data);
    }
}

static void test_dual_exe_prefer_mz_header(void) {
    uint8_t pe[1024];
    make_pe(pe, 0, 0x14c);
    put16(pe + 2, 0x80, 0);
    put16(pe + 4, 3, 0); /* Exceeds e_lfanew (0x40 -> bump to 0x80 below) */
    put16(pe + 8, 4, 0); /* 0x40 header */
    put16(pe + 20, 0x0c, 0);
    put16(pe + 22, 0, 0);
    /* Rebuild PE at e_lfanew = 0x80 so DOS stub sits cleanly at 0x40..0x80. */
    memmove(pe + 0x80, pe + 0x40, 24 + 96 + 40);
    memset(pe + 0x40, 0x90, 0x40);
    put32(pe + 60, 0x80, 0);

    binaryInfo info;
    binaryRegion region;
    global_cfg.prefer_mz_header = 0;
    binary_detect(memory_source(pe, sizeof(pe)), &info);
    ASSERT_EQ(info.status, BINARY_DETECTED);
    ASSERT_EQ(info.format, BINARY_FORMAT_PE);
    ASSERT(info.is_dual_header);
    ASSERT_EQ(info.architecture.x86_mode, MODE_LONG_COMPAT_32);
    ASSERT_EQ(info.entry_offset, (size_t)516);

    global_cfg.prefer_mz_header = 1;
    binary_detect(memory_source(pe, sizeof(pe)), &info);
    ASSERT_EQ(info.status, BINARY_DETECTED);
    ASSERT_EQ(info.format, BINARY_FORMAT_MZ);
    ASSERT(info.is_dual_header);
    ASSERT_EQ(info.architecture.id, ARCH_X86);
    ASSERT_EQ(info.architecture.x86_mode, REAL);
    ASSERT(info.has_entry);
    ASSERT_EQ(info.entry_offset, (size_t)0x4c);
    ASSERT_EQ(info.data_offset, (size_t)0x40);
    ASSERT_EQ(info.data_size, (size_t)0x40); /* Bounded strictly before e_lfanew (0x80). */
    ASSERT(binary_region_at(memory_source(pe, sizeof(pe)), &info, 0x4c, &region));
    ASSERT_EQ(region.offset, (size_t)0x40);
    ASSERT_EQ(region.size, (size_t)0x40);
    ASSERT(!binary_region_at(memory_source(pe, sizeof(pe)), &info, 0x80, &region));

    /* Same check on dual-header NE and LE files */
    uint8_t ne[1024];
    make_ne_image(ne);
    binary_detect(memory_source(ne, sizeof(ne)), &info);
    ASSERT_EQ(info.status, BINARY_DETECTED);
    ASSERT_EQ(info.format, BINARY_FORMAT_MZ);
    ASSERT(info.is_dual_header);
    ASSERT_EQ(info.entry_offset, (size_t)0x48);
    ASSERT_EQ(info.data_size, (size_t)0x40);

    size_t le_size = 0;
    uint8_t *le = make_linear_image(0, 0x2005, 2, 0x10, &le_size);
    ASSERT_NE(le, NULL);
    binary_detect(memory_source(le, le_size), &info);
    ASSERT_EQ(info.status, BINARY_DETECTED);
    ASSERT_EQ(info.format, BINARY_FORMAT_MZ);
    ASSERT(info.is_dual_header);
    ASSERT_EQ(info.entry_offset, (size_t)0x4a);
    ASSERT_EQ(info.data_size, (size_t)0x40);
    free(le);
    global_cfg.prefer_mz_header = 0;
}

static void test_nlm_versions_and_subtypes(void) {
    uint8_t data[512];
    binaryInfo info;
    const struct {
        uint32_t version;
        uint32_t module_type;
        const char *name;
        const char *expected;
    } cases[] = {
        {3, 0, "CORE.NLM", "NLM"},
        {4, 1, "NE2000.NLM", "LAN"},
        {4, 2, "IDEATA.NLM", "DSK"},
        {3, 3, "LONG.NLM", "NAM"},
        {4, 14, "AHA2940.NLM", "HAM"},
        {4, 15, "IDEHD.NLM", "CDM"},
        {4, 5, "MIRROR.NLM", "MSL"},
        {4, 20, "MIR2.NLM", "MSL"},
        {4, 0, "IDE.DSK", "DSK"},
        {3, 0, "NIC.LAN", "LAN"},
        {4, 0, "MAC.NAM", "NAM"},
        {4, 0, "SCSI.HAM", "HAM"},
        {4, 0, "TAPE.CDM", "CDM"},
        {4, 0, "SFT3.MSL", "MSL"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        make_nlm_image(data);
        put32(data + 24, cases[i].version, 0);
        memset(data + 28, 0, 14);
        size_t len = strlen(cases[i].name);
        data[28] = (uint8_t)len;
        memcpy(data + 29, cases[i].name, len);
        put32(data + 122, cases[i].module_type, 0);
        binary_detect(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, BINARY_DETECTED);
        ASSERT_EQ(info.format, BINARY_FORMAT_NLM);
        ASSERT_EQ(info.architecture.id, ARCH_X86);
        ASSERT_EQ(info.architecture.x86_mode, MODE_LONG_COMPAT_32);
        ASSERT_NE(info.subtype, NULL);
        ASSERT_STR_EQ(info.subtype, cases[i].expected);
    }
}

int main(void) {
    RUN_TEST(test_elf_architectures_and_addresses);
    RUN_TEST(test_elf_machine_modes);
    RUN_TEST(test_elf_unaligned_headers);
    RUN_TEST(test_elf_relocatable_sections_and_extended_counts);
    RUN_TEST(test_elf_rejects_overflow_and_invalid_extents);
    RUN_TEST(test_pe_sections_modes_and_bounds);
    RUN_TEST(test_te_header_adjustment);
    RUN_TEST(test_mz_and_extended_dos_formats);
    RUN_TEST(test_mz_without_a_new_header_pointer);
    RUN_TEST(test_newer_executable_cut_off_in_its_stub);
    RUN_TEST(test_macho_endian_sections_and_commands);
    RUN_TEST(test_macho_main_uses_segment_address_and_permissions);
    RUN_TEST(test_nested_sections_limit_segment_mappings);
    RUN_TEST(test_macho_fat_is_explicitly_unsupported);
    RUN_TEST(test_macho_fat_slices_and_detection);
    RUN_TEST(test_hybrid_pe_arm64ec_and_arm64x);
    RUN_TEST(test_truncated_headers_and_raw_bytes);
    RUN_TEST(test_nlm_i386_images_and_entry);
    RUN_TEST(test_nlm_malformed_and_unsupported_headers);
    RUN_TEST(test_ne_detection_entry_and_segments);
    RUN_TEST(test_le_and_lx_detection_va_and_large_objects);
    RUN_TEST(test_dual_exe_prefer_mz_header);
    RUN_TEST(test_nlm_versions_and_subtypes);
    TEST_REPORT();
}
