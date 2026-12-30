#include "lhiew/types.h"
#include "lhiew/executable.h"
#include "lhiew/executable_browser.h"
#include "test_harness.h"
#include "test_bytes.h"

#include <string.h>

static void put16(uint8_t *p, uint16_t v, int be) {
    if (be) {
        p[0] = (uint8_t)(v >> 8);
        p[1] = (uint8_t)v;
    } else {
        p[0] = (uint8_t)v;
        p[1] = (uint8_t)(v >> 8);
    }
}

static void put32(uint8_t *p, uint32_t v, int be) {
    if (be) {
        put16(p, (uint16_t)(v >> 16), 1);
        put16(p + 2, (uint16_t)v, 1);
    } else {
        put16(p, (uint16_t)v, 0);
        put16(p + 2, (uint16_t)(v >> 16), 0);
    }
}

static void put64(uint8_t *p, uint64_t v, int be) {
    if (be) {
        put32(p, (uint32_t)(v >> 32), 1);
        put32(p + 4, (uint32_t)v, 1);
    } else {
        put32(p, (uint32_t)v, 0);
        put32(p + 4, (uint32_t)(v >> 32), 0);
    }
}

static const executableRow *find_label(const executableInfo *info,
                                       executableRowKind kind,
                                       const char *needle) {
    for (size_t i = 0; i < info->count; ++i) {
        if (info->rows[i].kind == kind && strstr(info->rows[i].label, needle))
            return &info->rows[i];
    }
    return NULL;
}

/* Build a synthetic ELF64 (LE or BE) with phdrs, sections, .shstrtab,
 * .dynamic (DT_NEEDED via DT_STRTAB), .dynstr, .dynsym, and .symtab. */
static void make_elf64(uint8_t buf[2048], int be) {
    memset(buf, 0, 2048);
    memcpy(buf, "\x7f" "ELF", 4);
    buf[4] = 2; /* ELF64 */
    buf[5] = be ? 2 : 1;
    buf[6] = 1;
    put16(buf + 16, 2, be); /* ET_EXEC */
    put16(buf + 18, be ? 21 : 62, be); /* PPC64 or x86-64 */
    put32(buf + 20, 1, be);
    put64(buf + 24, 0x400200, be); /* e_entry */
    put64(buf + 32, 64, be);       /* e_phoff */
    put64(buf + 40, 0x400, be);    /* e_shoff */
    put16(buf + 52, 64, be);       /* e_ehsize */
    put16(buf + 54, 56, be);       /* e_phentsize */
    put16(buf + 56, 3, be);        /* e_phnum */
    put16(buf + 58, 64, be);       /* e_shentsize */
    put16(buf + 60, 7, be);        /* e_shnum */
    put16(buf + 62, 6, be);        /* e_shstrndx */

    /* Phdr[0]: PT_LOAD */
    uint8_t *ph = buf + 64;
    put32(ph + 0, 1, be);          /* PT_LOAD */
    put32(ph + 4, 5, be);          /* PF_R | PF_X */
    put64(ph + 8, 0, be);          /* p_offset */
    put64(ph + 16, 0x400000, be);  /* p_vaddr */
    put64(ph + 32, 0x400, be);     /* p_filesz */
    put64(ph + 40, 0x400, be);     /* p_memsz */

    /* Phdr[1]: PT_DYNAMIC */
    ph += 56;
    put32(ph + 0, 2, be);          /* PT_DYNAMIC */
    put32(ph + 4, 6, be);          /* PF_R | PF_W */
    put64(ph + 8, 0x240, be);
    put64(ph + 16, 0x400240, be);
    put64(ph + 32, 64, be);
    put64(ph + 40, 64, be);

    /* Phdr[2]: PT_GNU_STACK */
    ph += 56;
    put32(ph + 0, 0x6474e551u, be);
    put32(ph + 4, 6, be);

    /* .text at 0x200 (size 0x40) */
    buf[0x200] = 0xc3;

    /* .dynamic at 0x240 (4 entries of 16 bytes) */
    uint8_t *dyn = buf + 0x240;
    put64(dyn + 0, 5, be);         /* DT_STRTAB */
    put64(dyn + 8, 0x400280, be);
    put64(dyn + 16, 10, be);       /* DT_STRSZ */
    put64(dyn + 24, 0x40, be);
    put64(dyn + 32, 1, be);        /* DT_NEEDED */
    put64(dyn + 40, 1, be);        /* "libc.so.6" */
    put64(dyn + 48, 0, be);        /* DT_NULL */

    /* .dynstr at 0x280 */
    memcpy(buf + 0x281, "libc.so.6", 10);
    memcpy(buf + 0x28b, "printf", 7);
    memcpy(buf + 0x292, "main", 5);

    /* .dynsym at 0x2c0 (3 entries of 24 bytes: UNDEF, printf UND, main defined) */
    uint8_t *sym = buf + 0x2c0 + 24;
    put32(sym + 0, 0x0b, be);      /* "printf" */
    sym[4] = (1 << 4) | 2;         /* GLOBAL FUNC */
    put16(sym + 6, 0, be);         /* SHN_UNDEF */
    put64(sym + 8, 0, be);

    sym += 24;
    put32(sym + 0, 0x12, be);      /* "main" */
    sym[4] = (1 << 4) | 2;         /* GLOBAL FUNC */
    put16(sym + 6, 1, be);         /* .text */
    put64(sym + 8, 0x400200, be);

    /* .symtab at 0x320 (2 entries of 24 bytes: UNDEF, helper defined at 0x400210) */
    memcpy(buf + 0x297, "helper_fn", 10);
    sym = buf + 0x320 + 24;
    put32(sym + 0, 0x17, be);      /* "helper_fn" */
    sym[4] = (0 << 4) | 2;         /* LOCAL FUNC */
    put16(sym + 6, 1, be);         /* .text */
    put64(sym + 8, 0x400210, be);

    /* .shstrtab at 0x360 */
    memcpy(buf + 0x361, ".text", 6);
    memcpy(buf + 0x367, ".dynamic", 9);
    memcpy(buf + 0x370, ".dynstr", 8);
    memcpy(buf + 0x378, ".dynsym", 8);
    memcpy(buf + 0x380, ".symtab", 8);
    memcpy(buf + 0x388, ".shstrtab", 10);

    /* Section headers at 0x400 (7 * 64 = 448 bytes) */
    uint8_t *sh = buf + 0x400;
    /* [0] SHT_NULL */
    /* [1] .text */
    sh += 64;
    put32(sh + 0, 1, be);
    put32(sh + 4, 1, be);          /* SHT_PROGBITS */
    put64(sh + 8, 6, be);          /* SHF_ALLOC | SHF_EXECINSTR */
    put64(sh + 16, 0x400200, be);
    put64(sh + 24, 0x200, be);
    put64(sh + 32, 0x40, be);
    /* [2] .dynamic */
    sh += 64;
    put32(sh + 0, 7, be);
    put32(sh + 4, 6, be);          /* SHT_DYNAMIC */
    put64(sh + 8, 3, be);
    put64(sh + 16, 0x400240, be);
    put64(sh + 24, 0x240, be);
    put64(sh + 32, 64, be);
    put32(sh + 40, 3, be);         /* sh_link -> .dynstr */
    put64(sh + 56, 16, be);
    /* [3] .dynstr */
    sh += 64;
    put32(sh + 0, 16, be);
    put32(sh + 4, 3, be);          /* SHT_STRTAB */
    put64(sh + 16, 0x400280, be);
    put64(sh + 24, 0x280, be);
    put64(sh + 32, 0x40, be);
    /* [4] .dynsym */
    sh += 64;
    put32(sh + 0, 24, be);
    put32(sh + 4, 11, be);         /* SHT_DYNSYM */
    put64(sh + 16, 0x4002c0, be);
    put64(sh + 24, 0x2c0, be);
    put64(sh + 32, 72, be);
    put32(sh + 40, 3, be);         /* sh_link -> .dynstr */
    put64(sh + 56, 24, be);
    /* [5] .symtab */
    sh += 64;
    put32(sh + 0, 32, be);
    put32(sh + 4, 2, be);          /* SHT_SYMTAB */
    put64(sh + 24, 0x320, be);
    put64(sh + 32, 48, be);
    put32(sh + 40, 3, be);         /* sh_link -> .dynstr */
    put64(sh + 56, 24, be);
    /* [6] .shstrtab */
    sh += 64;
    put32(sh + 0, 40, be);
    put32(sh + 4, 3, be);          /* SHT_STRTAB */
    put64(sh + 24, 0x360, be);
    put64(sh + 32, 0x40, be);
}

static void test_elf64_le_and_be_full(void) {
    for (int be = 0; be <= 1; ++be) {
        uint8_t buf[2048];
        make_elf64(buf, be);
        executableInfo info = {0};
        executable_parse(memory_source(buf, sizeof(buf)), &info);
        ASSERT_EQ(info.status, EXE_OK);
        ASSERT_STR_EQ(info.format, "ELF64");

        const executableRow *hdr = find_label(&info, EXE_HEADER, be ? "ELF64 BE EXEC PPC64" : "ELF64 LE EXEC x86-64");
        ASSERT(hdr != NULL);
        ASSERT_EQ(hdr->offset, (size_t)0);

        ASSERT(find_label(&info, EXE_REGION, "PT_LOAD") != NULL);
        ASSERT(find_label(&info, EXE_REGION, "PT_DYNAMIC") != NULL);
        ASSERT(find_label(&info, EXE_REGION, "PT_GNU_STACK") != NULL);

        const executableRow *text = find_label(&info, EXE_REGION, "Section .text SHT_PROGBITS");
        ASSERT(text != NULL);
        ASSERT_EQ(text->offset, (size_t)0x200);
        ASSERT_EQ(text->length, (size_t)0x40);

        const executableRow *needed = find_label(&info, EXE_MODULE, "Needed libc.so.6");
        ASSERT(needed != NULL);
        ASSERT_EQ(needed->editable, 0);

        const executableRow *sym_printf = find_label(&info, EXE_IMPORT, "[dynsym] printf (GLOBAL FUNC UND)");
        ASSERT(sym_printf != NULL);
        ASSERT_EQ(sym_printf->offset, (size_t)(0x2c0 + 24));
        ASSERT_EQ(sym_printf->editable, 0);

        const executableRow *sym_main = find_label(&info, EXE_IMPORT, "[dynsym] main (GLOBAL FUNC val=400200)");
        ASSERT(sym_main != NULL);
        ASSERT_EQ(sym_main->offset, (size_t)0x200);
        ASSERT_EQ(sym_main->editable, 0);

        const executableRow *sym_helper = find_label(&info, EXE_IMPORT, "[symtab] helper_fn (LOCAL FUNC val=400210)");
        ASSERT(sym_helper != NULL);
        ASSERT_EQ(sym_helper->offset, (size_t)0x210);
        ASSERT_EQ(sym_helper->editable, 0);

        executable_free(&info);
    }
}

static void test_elf32_zero_phdr_object(void) {
    uint8_t buf[512];
    memset(buf, 0, sizeof(buf));
    memcpy(buf, "\x7f" "ELF", 4);
    buf[4] = 1; /* ELF32 */
    buf[5] = 1; /* LE */
    buf[6] = 1;
    put16(buf + 16, 1, 0);  /* ET_REL */
    put16(buf + 18, 3, 0);  /* x86 */
    put32(buf + 20, 1, 0);
    put32(buf + 32, 0x100, 0); /* e_shoff */
    put16(buf + 40, 52, 0);    /* e_ehsize */
    put16(buf + 46, 40, 0);    /* e_shentsize */
    put16(buf + 48, 3, 0);     /* e_shnum */
    put16(buf + 50, 2, 0);     /* e_shstrndx */

    /* .text at 0x60 (16 bytes) */
    memcpy(buf + 0x81, ".text", 6);
    memcpy(buf + 0x87, ".shstrtab", 10);

    uint8_t *sh = buf + 0x100 + 40;
    put32(sh + 0, 1, 0);
    put32(sh + 4, 1, 0);       /* SHT_PROGBITS */
    put32(sh + 8, 6, 0);       /* AX */
    put32(sh + 16, 0x60, 0);
    put32(sh + 20, 16, 0);

    sh += 40;
    put32(sh + 0, 7, 0);
    put32(sh + 4, 3, 0);       /* SHT_STRTAB */
    put32(sh + 16, 0x80, 0);
    put32(sh + 20, 32, 0);

    executableInfo info = {0};
    executable_parse(memory_source(buf, sizeof(buf)), &info);
    ASSERT_EQ(info.status, EXE_OK);
    ASSERT_STR_EQ(info.format, "ELF32");
    ASSERT(find_label(&info, EXE_HEADER, "ELF32 LE REL x86 entry=0 phdrs=0 shdrs=3") != NULL);
    const executableRow *text = find_label(&info, EXE_REGION, "Section .text SHT_PROGBITS");
    ASSERT(text != NULL);
    ASSERT_EQ(text->offset, (size_t)0x60);
    executable_free(&info);
}

static void test_elf_malformed_bounds(void) {
    uint8_t tiny[10] = {0x7f, 'E', 'L', 'F', 2, 1, 1, 0, 0, 0};
    executableInfo info = {0};
    executable_parse(memory_source(tiny, sizeof(tiny)), &info);
    ASSERT_EQ(info.status, EXE_MALFORMED);
    executable_free(&info);

    uint8_t bad[2048];
    make_elf64(bad, 0);
    /* Corrupt PT_LOAD filesz past EOF */
    put64(bad + 64 + 32, 0x999999, 0);
    executable_parse(memory_source(bad, sizeof(bad)), &info);
    ASSERT_EQ(info.status, EXE_MALFORMED);
    executable_free(&info);
}

static void test_macho64_and_macho32(void) {
    for (int wide = 0; wide <= 1; ++wide) {
        for (int be = 0; be <= 1; ++be) {
            uint8_t buf[1024];
            memset(buf, 0, sizeof(buf));
            uint32_t magic = wide ? (be ? 0xcffaedfeu : 0xfeedfacfu)
                                  : (be ? 0xcefaedfeu : 0xfeedfaceu);
            put32(buf, magic, 0); /* Magic stored in wire LE order matching binary.c */
            put32(buf + 4, wide ? 0x01000007u : 7u, be);
            put32(buf + 12, 2u, be); /* MH_EXECUTE */
            put32(buf + 16, 4u, be); /* ncmds: SEGMENT, LC_MAIN, LC_LOAD_DYLIB, LC_SYMTAB */

            size_t hdr_sz = wide ? 32 : 28;
            size_t seg_fixed = wide ? 72 : 56;
            size_t sect_sz = wide ? 80 : 68;
            size_t seg_cmd_sz = seg_fixed + sect_sz;
            size_t main_cmd_sz = 24;
            size_t dylib_cmd_sz = 56;
            size_t symtab_cmd_sz = 24;
            size_t sizeofcmds = seg_cmd_sz + main_cmd_sz + dylib_cmd_sz + symtab_cmd_sz;
            put32(buf + 20, (uint32_t)sizeofcmds, be);

            size_t off = hdr_sz;
            /* 1. LC_SEGMENT / LC_SEGMENT_64 */
            put32(buf + off, wide ? 0x19u : 0x1u, be);
            put32(buf + off + 4, (uint32_t)seg_cmd_sz, be);
            memcpy(buf + off + 8, "__TEXT", 6);
            if (wide) {
                put64(buf + off + 24, 0x100000000ULL, be);
                put64(buf + off + 32, 0x400, be);
                put64(buf + off + 40, 0x200, be);
                put64(buf + off + 48, 0x100, be);
                put32(buf + off + 64, 1, be);
            } else {
                put32(buf + off + 24, 0x1000, be);
                put32(buf + off + 28, 0x400, be);
                put32(buf + off + 32, 0x200, be);
                put32(buf + off + 36, 0x100, be);
                put32(buf + off + 48, 1, be);
            }
            /* Section __text */
            uint8_t *sect = buf + off + seg_fixed;
            memcpy(sect, "__text", 6);
            memcpy(sect + 16, "__TEXT", 6);
            if (wide) {
                put64(sect + 32, 0x100000010ULL, be);
                put64(sect + 40, 0x20, be);
                put32(sect + 48, 0x210, be);
            } else {
                put32(sect + 32, 0x1010, be);
                put32(sect + 36, 0x20, be);
                put32(sect + 40, 0x210, be);
            }
            off += seg_cmd_sz;

            /* 2. LC_MAIN */
            put32(buf + off, 0x80000028u, be);
            put32(buf + off + 4, (uint32_t)main_cmd_sz, be);
            put64(buf + off + 8, 0x10, be);
            off += main_cmd_sz;

            /* 3. LC_LOAD_DYLIB */
            put32(buf + off, 0x0cu, be);
            put32(buf + off + 4, (uint32_t)dylib_cmd_sz, be);
            put32(buf + off + 8, 24, be);
            memcpy(buf + off + 24, "/usr/lib/libSystem.B.dylib", 27);
            off += dylib_cmd_sz;

            /* 4. LC_SYMTAB */
            put32(buf + off, 0x2u, be);
            put32(buf + off + 4, (uint32_t)symtab_cmd_sz, be);
            put32(buf + off + 8, 0x300, be); /* symoff */
            put32(buf + off + 12, 2, be);    /* nsyms */
            put32(buf + off + 16, 0x340, be);/* stroff */
            put32(buf + off + 20, 0x40, be); /* strsize */

            /* String table at 0x340 */
            memcpy(buf + 0x341, "_main", 6);
            memcpy(buf + 0x347, "_puts", 6);

            /* Symbols at 0x300 */
            size_t nlist_sz = wide ? 16 : 12;
            uint8_t *sym = buf + 0x300;
            put32(sym, 1, be); /* _main */
            sym[4] = 0x0fu;    /* N_SECT | N_EXT */
            if (wide) put64(sym + 8, 0x100000010ULL, be);
            else put32(sym + 8, 0x1010u, be);

            sym += nlist_sz;
            put32(sym, 7, be); /* _puts */
            sym[4] = 0x01u;    /* N_UNDF | N_EXT */

            executableInfo info = {0};
            executable_parse(memory_source(buf, sizeof(buf)), &info);
            ASSERT_EQ(info.status, EXE_OK);
            ASSERT_STR_EQ(info.format, wide ? "Mach-O 64" : "Mach-O 32");
            ASSERT(find_label(&info, EXE_HEADER, "LC_MAIN") != NULL);
            ASSERT(find_label(&info, EXE_HEADER, "LC_SYMTAB") != NULL);
            ASSERT(find_label(&info, EXE_REGION, "Segment __TEXT") != NULL);
            ASSERT(find_label(&info, EXE_REGION, "Section __TEXT,__text") != NULL);
            const executableRow *dylib = find_label(&info, EXE_MODULE, "Dylib /usr/lib/libSystem.B.dylib");
            ASSERT(dylib != NULL && dylib->editable);

            const executableRow *ft = find_label(&info, EXE_HEADER, "Field filetype=");
            const executableRow *hflags = find_label(&info, EXE_HEADER, "Field flags=");
            const executableRow *seg_vm = find_label(&info, EXE_HEADER, "Field Segment __TEXT vmaddr=");
            const executableRow *seg_fsz = find_label(&info, EXE_HEADER, "Field Segment __TEXT filesize=");
            const executableRow *sec_off = find_label(&info, EXE_HEADER, "Field Section __TEXT,__text offset=");
            const executableRow *main_ep = find_label(&info, EXE_HEADER, "Field LC_MAIN entryoff=");
            ASSERT(ft && hflags && seg_vm && seg_fsz && sec_off && main_ep);
            ASSERT(ft->editable && ft->big_endian_field == be);
            ASSERT(seg_vm->editable && seg_vm->big_endian_field == be);
            ASSERT_EQ(seg_vm->ordinal_width, wide ? 8u : 4u);
            ASSERT_EQ(main_ep->ordinal_width, 8u);

            const executableRow *smain = find_label(&info, EXE_IMPORT, "[symtab] _main");
            ASSERT(smain != NULL);
            ASSERT_EQ(smain->offset, (size_t)0x210);
            ASSERT_EQ(smain->editable, 0);

            const executableRow *sputs = find_label(&info, EXE_IMPORT, "[symtab] _puts");
            ASSERT(sputs != NULL);
            ASSERT_EQ(sputs->offset, (size_t)(0x300 + nlist_sz));
            /* Calls take the name in a program, and in an object file (MH_OBJECT) if no
               relocation says that they are placeholders. */
            ASSERT(smain->has_address);

            /* Edit Mach-O header, segment, LC_MAIN and dylib in LE and BE byte order;
               also confirm invalid segment/section spans are rejected. */
            executableEdit edit;
            ASSERT(executable_encode_edit(seg_fsz, "0x999999", 8, &edit));
            ASSERT(!executable_validate_edit_source(memory_source(buf, sizeof(buf)), 0, 0, &edit));
            ASSERT(executable_encode_edit(sec_off, "0x999999", 8, &edit));
            ASSERT(!executable_validate_edit_source(memory_source(buf, sizeof(buf)), 0, 0, &edit));

            ASSERT(executable_encode_edit(hflags, "0x00200085", 10, &edit));
            ASSERT(executable_validate_edit_source(memory_source(buf, sizeof(buf)), 0, 0, &edit));
            memcpy(buf + edit.patches[0].offset, edit.patches[0].bytes, edit.patches[0].length);

            ASSERT(executable_encode_edit(main_ep, "0x20", 4, &edit));
            ASSERT(executable_validate_edit_source(memory_source(buf, sizeof(buf)), 0, 0, &edit));
            memcpy(buf + edit.patches[0].offset, edit.patches[0].bytes, edit.patches[0].length);

            ASSERT(executable_encode_edit(dylib, "/usr/lib/libCustom.B.dylib", 26, &edit));
            ASSERT(executable_validate_edit_source(memory_source(buf, sizeof(buf)), 0, 0, &edit));
            memcpy(buf + edit.patches[0].offset, edit.patches[0].bytes, edit.patches[0].length);

            ASSERT(executable_encode_edit(ft, "0x1", 3, &edit));
            ASSERT(executable_validate_edit_source(memory_source(buf, sizeof(buf)), 0, 0, &edit));
            memcpy(buf + edit.patches[0].offset, edit.patches[0].bytes, edit.patches[0].length);

            executable_parse(memory_source(buf, sizeof(buf)), &info);
            ASSERT_EQ(info.status, EXE_OK);
            hflags = find_label(&info, EXE_HEADER, "Field flags=");
            main_ep = find_label(&info, EXE_HEADER, "Field LC_MAIN entryoff=");
            ASSERT(hflags && hflags->field_value == UINT64_C(0x00200085));
            ASSERT(main_ep && main_ep->field_value == UINT64_C(0x20));
            ASSERT(find_label(&info, EXE_MODULE, "Dylib /usr/lib/libCustom.B.dylib") != NULL);
            smain = find_label(&info, EXE_IMPORT, "[symtab] _main");
            ASSERT(smain != NULL);
            ASSERT(smain->has_address);
            executable_free(&info);
        }
    }
}

static void test_te_and_mz(void) {
    /* TE image with 1 section */
    uint8_t te[128];
    memset(te, 0, sizeof(te));
    memcpy(te, "VZ", 2);
    put16(te + 2, 0x8664, 0);
    te[4] = 1; /* 1 section */
    put16(te + 6, 40 + 0x20, 0); /* stripped_size -> effective 0x20 */
    put32(te + 8, 0x1000, 0);
    put64(te + 16, 0x140000000ULL, 0);
    memcpy(te + 40, ".text", 5);
    put32(te + 40 + 12, 0x1000, 0);
    put32(te + 40 + 16, 0x20, 0);
    put32(te + 40 + 20, 0x50 + 0x20, 0); /* raw_off - stripped = 0x50 */
    put32(te + 40 + 36, 0x60000020u, 0);

    executableInfo info = {0};
    executable_parse(memory_source(te, sizeof(te)), &info);
    ASSERT_EQ(info.status, EXE_OK);
    ASSERT_STR_EQ(info.format, "TE");
    ASSERT(find_label(&info, EXE_HEADER, "TE machine=8664 sections=1 stripped=32") != NULL);
    const executableRow *sec = find_label(&info, EXE_REGION, "Section .text RVA=00001000");
    ASSERT(sec != NULL);
    ASSERT_EQ(sec->offset, (size_t)0x50);
    ASSERT_EQ(sec->length, (size_t)0x20);
    executable_free(&info);

    /* Plain DOS MZ (< 64 bytes) */
    uint8_t mz[48];
    memset(mz, 0, sizeof(mz));
    memcpy(mz, "MZ", 2);
    put16(mz + 2, 48, 0); /* last_page */
    put16(mz + 4, 1, 0);  /* pages */
    put16(mz + 6, 0, 0);  /* relocs */
    put16(mz + 8, 2, 0);  /* 2 paragraphs = 32 bytes header */
    put16(mz + 14, 0x0010, 0); /* SS */
    put16(mz + 16, 0x0100, 0); /* SP */
    put16(mz + 20, 0x0004, 0); /* IP */
    put16(mz + 22, 0x0000, 0); /* CS */
    executable_parse(memory_source(mz, sizeof(mz)), &info);
    ASSERT_EQ(info.status, EXE_OK);
    ASSERT_STR_EQ(info.format, "MZ");
    ASSERT(find_label(&info, EXE_HEADER, "MZ CS:IP=0000:0004 SS:SP=0010:0100 pages=1 relocs=0 hdr_paras=2") != NULL);
    const executableRow *code = find_label(&info, EXE_REGION, "Code image off=20 size=10");
    ASSERT(code != NULL);
    ASSERT_EQ(code->offset, (size_t)32);
    ASSERT_EQ(code->length, (size_t)16);
    executable_free(&info);
}

static void test_wildcard_filter_matching(void) {
    executableRow mod = {0};
    mod.kind = EXE_MODULE;
    snprintf(mod.label, sizeof(mod.label), "Module KERNEL32.dll");

    executableRow imp = {0};
    imp.kind = EXE_IMPORT;
    snprintf(imp.label, sizeof(imp.label), "ADVAPI32.dll!RegOpenKeyExA");

    executableRow sym = {0};
    sym.kind = EXE_IMPORT;
    snprintf(sym.label, sizeof(sym.label), "[dynsym] printf (GLOBAL FUNC UND)");

    ASSERT(executable_row_matches_filter(&imp, "reg*key*", 8));
    ASSERT(!executable_row_matches_filter(&mod, "reg*key*", 8));
    ASSERT(!executable_row_matches_filter(&mod, "!*.dll", 6));
    ASSERT(executable_row_matches_filter(&imp, "!*.dll", 6));
    ASSERT(executable_row_matches_filter(&sym, "print?", 6));
    ASSERT(!executable_row_matches_filter(&sym, "!print?", 7));
    ASSERT(executable_row_matches_filter(&sym, "", 0));
}

static void build_thin_macho64(uint8_t buf[1024], uint32_t cpu, const char *dylib_name,
                               const char *sym_name) {
    memset(buf, 0, 1024);
    put32(buf, 0xfeedfacfu, 0);
    put32(buf + 4, cpu, 0);
    put32(buf + 12, 2u, 0); /* MH_EXECUTE */
    put32(buf + 16, 4u, 0); /* ncmds */
    size_t hdr_sz = 32;
    size_t seg_cmd_sz = 72 + 80;
    size_t main_cmd_sz = 24;
    size_t dylib_cmd_sz = 56;
    size_t symtab_cmd_sz = 24;
    put32(buf + 20, (uint32_t)(seg_cmd_sz + main_cmd_sz + dylib_cmd_sz + symtab_cmd_sz), 0);

    size_t off = hdr_sz;
    put32(buf + off, 0x19u, 0);
    put32(buf + off + 4, (uint32_t)seg_cmd_sz, 0);
    memcpy(buf + off + 8, "__TEXT", 6);
    put64(buf + off + 24, 0x100000000ULL, 0);
    put64(buf + off + 32, 0x400, 0);
    put64(buf + off + 40, 0x200, 0);
    put64(buf + off + 48, 0x100, 0);
    put32(buf + off + 64, 1, 0);

    uint8_t *sect = buf + off + 72;
    memcpy(sect, "__text", 6);
    memcpy(sect + 16, "__TEXT", 6);
    put64(sect + 32, 0x100000010ULL, 0);
    put64(sect + 40, 0x20, 0);
    put32(sect + 48, 0x210, 0);
    off += seg_cmd_sz;

    put32(buf + off, 0x80000028u, 0);
    put32(buf + off + 4, (uint32_t)main_cmd_sz, 0);
    put64(buf + off + 8, 0x10, 0);
    off += main_cmd_sz;

    put32(buf + off, 0x0cu, 0);
    put32(buf + off + 4, (uint32_t)dylib_cmd_sz, 0);
    put32(buf + off + 8, 24, 0);
    memcpy(buf + off + 24, dylib_name, strlen(dylib_name) + 1);
    off += dylib_cmd_sz;

    put32(buf + off, 0x2u, 0);
    put32(buf + off + 4, (uint32_t)symtab_cmd_sz, 0);
    put32(buf + off + 8, 0x300, 0);
    put32(buf + off + 12, 1, 0);
    put32(buf + off + 16, 0x340, 0);
    put32(buf + off + 20, 0x40, 0);

    memcpy(buf + 0x341, sym_name, strlen(sym_name) + 1);
    put32(buf + 0x300, 1, 0);
    buf[0x304] = 0x0fu;
    put64(buf + 0x308, 0x100000010ULL, 0);
}

static void test_macho_fat_executable_slices_and_java_rejection(void) {
    /* 32-bit and 64-bit universal Mach-O with x86-64 and ARM64 slices. */
    for (int wide = 0; wide <= 1; ++wide) {
        uint8_t fat[4096];
        uint8_t s0[1024], s1[1024];
        memset(fat, 0, sizeof(fat));
        build_thin_macho64(s0, 0x01000007u, "/usr/lib/libSystem.B.dylib", "_x64_main");
        build_thin_macho64(s1, 0x0100000cu, "/usr/lib/libobjc.A.dylib", "_arm64_main");

        put32(fat, wide ? 0xcafebabfu : 0xcafebabeu, 1);
        put32(fat + 4, 2, 1);
        size_t stride = wide ? 32 : 20;
        put32(fat + 8 + 0, 0x01000007u, 1);
        put32(fat + 8 + 4, 3, 1);
        if (wide) {
            put64(fat + 8 + 8, 0x400, 1);
            put64(fat + 8 + 16, sizeof(s0), 1);
            put32(fat + 8 + 24, 10, 1);
        } else {
            put32(fat + 8 + 8, 0x400, 1);
            put32(fat + 8 + 12, (uint32_t)sizeof(s0), 1);
            put32(fat + 8 + 16, 10, 1);
        }
        uint8_t *e1 = fat + 8 + stride;
        put32(e1 + 0, 0x0100000cu, 1);
        put32(e1 + 4, 0, 1);
        if (wide) {
            put64(e1 + 8, 0x800, 1);
            put64(e1 + 16, sizeof(s1), 1);
            put32(e1 + 24, 10, 1);
        } else {
            put32(e1 + 8, 0x800, 1);
            put32(e1 + 12, (uint32_t)sizeof(s1), 1);
            put32(e1 + 16, 10, 1);
        }
        memcpy(fat + 0x400, s0, sizeof(s0));
        memcpy(fat + 0x800, s1, sizeof(s1));

        executableInfo info = {0};
        executable_parse(memory_source(fat, sizeof(fat)), &info);
        ASSERT_EQ(info.status, EXE_OK);
        ASSERT_STR_EQ(info.format, wide ? "Mach-O Fat64" : "Mach-O Fat");
        ASSERT(find_label(&info, EXE_HEADER,
                          wide ? "Mach-O universal (64-bit BE) slices=2"
                               : "Mach-O universal (32-bit BE) slices=2") != NULL);

        const executableRow *r0 = find_label(&info, EXE_REGION, "Slice #0 x86-64");
        const executableRow *r1 = find_label(&info, EXE_REGION, "Slice #1 ARM64");
        ASSERT(r0 && r1);
        ASSERT(r0->is_slice && r0->slice_index == 0);
        ASSERT_EQ(r0->offset, (size_t)0x400);
        ASSERT_EQ(r0->length, sizeof(s0));
        ASSERT(r1->is_slice && r1->slice_index == 1);
        ASSERT_EQ(r1->offset, (size_t)0x800);
        ASSERT_EQ(r1->length, sizeof(s1));

        /* Parse Slice 0 directly: offsets must be rebased by 0x400. */
        executable_parse_slice(memory_source(fat, sizeof(fat)), 0, &info);
        ASSERT_EQ(info.status, EXE_OK);
        ASSERT_STR_EQ(info.format, "Mach-O 64");
        const executableRow *hdr0 = find_label(&info, EXE_HEADER, "Mach-O 64 LE x86-64");
        ASSERT(hdr0 != NULL);
        ASSERT_EQ(hdr0->offset, (size_t)0x400);
        ASSERT(find_label(&info, EXE_MODULE, "Dylib /usr/lib/libSystem.B.dylib") != NULL);
        const executableRow *sym0 = find_label(&info, EXE_IMPORT, "[symtab] _x64_main");
        ASSERT(sym0 != NULL);
        ASSERT_EQ(sym0->offset, (size_t)(0x400 + 0x210));

        /* Parse Slice 1 directly: offsets must be rebased by 0x800. */
        executable_parse_slice(memory_source(fat, sizeof(fat)), 1, &info);
        ASSERT_EQ(info.status, EXE_OK);
        const executableRow *hdr1 = find_label(&info, EXE_HEADER, "Mach-O 64 LE ARM64");
        ASSERT(hdr1 != NULL);
        ASSERT_EQ(hdr1->offset, (size_t)0x800);
        ASSERT(find_label(&info, EXE_MODULE, "Dylib /usr/lib/libobjc.A.dylib") != NULL);
        const executableRow *sym1 = find_label(&info, EXE_IMPORT, "[symtab] _arm64_main");
        ASSERT(sym1 != NULL);
        ASSERT_EQ(sym1->offset, (size_t)(0x800 + 0x210));

        /* Out-of-range slice index rejected. */
        executable_parse_slice(memory_source(fat, sizeof(fat)), 2, &info);
        ASSERT_EQ(info.status, EXE_UNSUPPORTED);
        ASSERT(strstr(info.message, "out of range") != NULL);
        executable_free(&info);
    }

    /* Java class file (0xCAFEBABE, major_version=65) rejected cleanly. */
    uint8_t java[128];
    memset(java, 0, sizeof(java));
    put32(java, 0xcafebabeu, 1);
    put16(java + 4, 0, 1);
    put16(java + 6, 65, 1);
    executableInfo info = {0};
    executable_parse(memory_source(java, sizeof(java)), &info);
    ASSERT_EQ(info.status, EXE_UNSUPPORTED);
    ASSERT(strstr(info.message, "Java") != NULL);
    executable_parse_slice(memory_source(java, sizeof(java)), 0, &info);
    ASSERT_EQ(info.status, EXE_UNSUPPORTED);
    executable_free(&info);
}

static void test_hybrid_pe_arm64ec_and_arm64x_headers(void) {
    uint8_t pe[4096];
    memset(pe, 0, sizeof(pe));
    memcpy(pe, "MZ", 2);
    put32(pe + 60, 0x80, 0);
    memcpy(pe + 0x80, "PE\0\0", 4);
    put16(pe + 0x84, 0xa641, 0); /* IMAGE_FILE_MACHINE_ARM64EC */
    put16(pe + 0x86, 1, 0);
    size_t opt = 0x98;
    put16(pe + 0x94, 240, 0);
    put16(pe + opt, 0x20b, 0);
    put32(pe + opt + 16, 0x1000, 0);
    put64(pe + opt + 24, 0x140000000ULL, 0);
    put32(pe + opt + 60, 0x200, 0);
    size_t dirs = opt + 112;
    put32(pe + dirs - 4, 16, 0);
    /* Directory 10: Load Configuration at RVA 0x1200 (file 0x400), size 0x100. */
    put32(pe + dirs + 10 * 8, 0x1200, 0);
    put32(pe + dirs + 10 * 8 + 4, 0x100, 0);

    size_t sec = opt + 240;
    memcpy(pe + sec, ".text", 5);
    put32(pe + sec + 8, 0xe00, 0);
    put32(pe + sec + 12, 0x1000, 0);
    put32(pe + sec + 16, 0xe00, 0);
    put32(pe + sec + 20, 0x200, 0);
    put32(pe + sec + 36, 0x60000020u, 0);

    /* LoadConfig at file 0x400 */
    put32(pe + 0x400 + 0x00, 0x100, 0);
    put64(pe + 0x400 + 0xc8, 0x140001400ULL, 0); /* CHPEMetadataPointer -> file 0x600 */

    /* CHPE Metadata v1 at file 0x600 (RVA 0x1400) */
    put32(pe + 0x600 + 0x00, 1, 0);      /* Version */
    put32(pe + 0x600 + 0x04, 0x1500, 0); /* CodeMap RVA -> file 0x700 */
    put32(pe + 0x600 + 0x08, 3, 0);      /* CodeMapCount = 3 */
    put32(pe + 0x600 + 0x0c, 0x1540, 0); /* CodeRangesToEntryPoints RVA */
    put32(pe + 0x600 + 0x10, 0x1560, 0); /* RedirectionMetadata RVA */
    put32(pe + 0x600 + 0x28, 0x1080, 0); /* AlternateEntryPoint RVA -> file 0x280 */
    put32(pe + 0x600 + 0x2c, 0x1100, 0); /* AuxiliaryIAT RVA */
    put32(pe + 0x600 + 0x30, 1, 0);      /* CodeRangesToEntryPointsCount */
    put32(pe + 0x600 + 0x34, 2, 0);      /* RedirectionMetadataCount */
    put32(pe + 0x600 + 0x40, 0x1580, 0); /* ExtraRFETable RVA */
    put32(pe + 0x600 + 0x44, 24, 0);     /* ExtraRFETableSize */

    /* CodeMap at file 0x700: ARM64 (0), ARM64EC (1), AMD64/x64 (2) */
    put32(pe + 0x700 + 0,  0x1000u | 0u, 0); put32(pe + 0x700 + 4,  0x40, 0);
    put32(pe + 0x700 + 8,  0x1040u | 1u, 0); put32(pe + 0x700 + 12, 0x40, 0);
    put32(pe + 0x700 + 16, 0x1080u | 2u, 0); put32(pe + 0x700 + 20, 0x60, 0);

    executableInfo info = {0};
    executable_parse(memory_source(pe, sizeof(pe)), &info);
    ASSERT_EQ(info.status, EXE_OK);
    ASSERT_STR_EQ(info.format, "PE32+ (ARM64EC)");
    ASSERT(find_label(&info, EXE_HEADER, "machine=a641 (ARM64EC)") != NULL);
    ASSERT(find_label(&info, EXE_HEADER, "LoadConfig size=0x100") != NULL);
    ASSERT(find_label(&info, EXE_HEADER, "CHPE/ARM64EC Metadata v1 CodeMap=3") != NULL);
    const executableRow *alt = find_label(&info, EXE_HEADER, "CHPE AlternateEntryPoint RVA=00001080");
    ASSERT(alt != NULL);
    ASSERT_EQ(alt->offset, (size_t)0x280);
    const executableRow *r_arm64 = find_label(&info, EXE_REGION, "CHPE CodeRange [ARM64] RVA=00001000..00001040");
    const executableRow *r_ec = find_label(&info, EXE_REGION, "CHPE CodeRange [ARM64EC] RVA=00001040..00001080");
    const executableRow *r_x64 = find_label(&info, EXE_REGION, "CHPE CodeRange [AMD64/x64] RVA=00001080..000010e0");
    ASSERT(r_arm64 && r_ec && r_x64);
    ASSERT_EQ(r_arm64->offset, (size_t)0x200);
    ASSERT_EQ(r_arm64->length, (size_t)0x40);
    ASSERT_EQ(r_ec->offset, (size_t)0x240);
    ASSERT_EQ(r_x64->offset, (size_t)0x280);
    ASSERT_EQ(r_x64->length, (size_t)0x60);
    ASSERT(find_label(&info, EXE_HEADER, "CHPE RedirectionMetadata RVA=00001560 count=2") != NULL);
    ASSERT(find_label(&info, EXE_HEADER, "CHPE ExtraRFETable RVA=00001580 size=0x18") != NULL);
    ASSERT(find_label(&info, EXE_HEADER, "CHPE CodeRangesToEntryPoints RVA=00001540 count=1") != NULL);

    /* Now turn it into ARM64X (machine 0xAA64 + DVRT symbol 6). */
    put16(pe + 0x84, 0xaa64, 0);
    put32(pe + 0x400 + 0xe0, 0x600, 0); /* sec 1 + 0x600 -> file 0x800 */
    put16(pe + 0x400 + 0xe4, 1, 0);
    put32(pe + 0x800 + 0, 1, 0);        /* DVRT v1 */
    put32(pe + 0x800 + 4, 20, 0);       /* 12 hdr + 8 payload */
    put64(pe + 0x800 + 8, 6, 0);        /* IMAGE_DYNAMIC_RELOCATION_ARM64X */
    put32(pe + 0x800 + 16, 8, 0);

    executable_parse(memory_source(pe, sizeof(pe)), &info);
    ASSERT_EQ(info.status, EXE_OK);
    ASSERT_STR_EQ(info.format, "PE32+ (ARM64X)");
    ASSERT(find_label(&info, EXE_HEADER, "DVRT v1 size=0x14 entries=1 [ARM64X]") != NULL);
    const executableRow *ax = find_label(&info, EXE_REGION, "ARM64X Dynamic Relocation (symbol=6)");
    ASSERT(ax != NULL);
    ASSERT_EQ(ax->offset, (size_t)0x808);
    ASSERT_EQ(ax->length, (size_t)20);

    /* A malformed DVRT section index is a problem of the headers tab only. */
    put16(pe + 0x400 + 0xe4, 99, 0);
    executable_parse(memory_source(pe, sizeof(pe)), &info);
    ASSERT_EQ(info.status, EXE_OK);
    ASSERT_EQ(info.problems[EXE_HEADER].status, EXE_MALFORMED);
    ASSERT(strstr(info.problems[EXE_HEADER].message, "DVRT") != NULL);
    executable_free(&info);
}

int main(void) {
    RUN_TEST(test_elf64_le_and_be_full);
    RUN_TEST(test_elf32_zero_phdr_object);
    RUN_TEST(test_elf_malformed_bounds);
    RUN_TEST(test_macho64_and_macho32);
    RUN_TEST(test_macho_fat_executable_slices_and_java_rejection);
    RUN_TEST(test_hybrid_pe_arm64ec_and_arm64x_headers);
    RUN_TEST(test_te_and_mz);
    RUN_TEST(test_wildcard_filter_matching);
    TEST_REPORT();
}
