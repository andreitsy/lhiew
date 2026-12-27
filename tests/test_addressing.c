#include "lhiew/types.h"
#include "test_harness.h"
#include "test_bytes.h"
#include "lhiew/addressing.h"
#include "lhiew/architecture.h"
#include "lhiew/disassembler.h"
#include "lhiew/editor.h"
#include "lhiew/input.h"

#include <string.h>

static void put16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32_le(uint8_t *p, uint32_t v) {
    for (size_t i = 0; i < 4; ++i)
        p[i] = (uint8_t)(v >> (8 * i));
}

static void put64_le(uint8_t *p, uint64_t v) {
    for (size_t i = 0; i < 8; ++i)
        p[i] = (uint8_t)(v >> (8 * i));
}

static void setup_bytes(const uint8_t *data, size_t size) {
    RESET_GLOBAL_CFG();
    init_editor(24, 80);
    view_bytes(data, size);
    architecture_detect_file();
    switch_mode();
}

/* Minimal ELF64 x86-64 with one PT_LOAD at offset 0x100 -> VA 0x401000, size 0x40, entry 0x401004. */
static void make_elf64(uint8_t data[512]) {
    memset(data, 0, 512);
    memcpy(data, "\x7f" "ELF", 4);
    data[4] = 2; /* ELFCLASS64 */
    data[5] = 1; /* ELFDATA2LSB */
    data[6] = 1; /* EV_CURRENT */
    put16_le(data + 16, 2);   /* ET_EXEC */
    put16_le(data + 18, 62);  /* EM_X86_64 */
    put32_le(data + 20, 1);
    put64_le(data + 24, 0x401004); /* e_entry */
    put64_le(data + 32, 64);       /* e_phoff */
    put16_le(data + 52, 64);       /* e_ehsize */
    put16_le(data + 54, 56);       /* e_phentsize */
    put16_le(data + 56, 1);        /* e_phnum */
    /* PT_LOAD */
    put32_le(data + 64, 1);
    put32_le(data + 68, 5);        /* PF_R | PF_X */
    put64_le(data + 72, 0x100);    /* p_offset */
    put64_le(data + 80, 0x401000); /* p_vaddr */
    put64_le(data + 96, 0x40);     /* p_filesz */
    put64_le(data + 104, 0x40);    /* p_memsz */
    memset(data + 0x100, 0x90, 0x40);
}

/* Minimal PE32 x86 with ImageBase 0x400000, SectionAlignment 0x1000,
   .text at RVA 0x1000 (VA 0x401000, raw 0x200, size 0x100),
   .data at RVA 0x2000 (VA 0x402000, raw 0x300, size 0x80),
   entry RVA 0x1010. */
static void make_pe32(uint8_t data[1024]) {
    memset(data, 0, 1024);
    data[0] = 'M';
    data[1] = 'Z';
    put32_le(data + 60, 0x80); /* e_lfanew */
    /* PE\0\0 */
    data[0x80] = 'P';
    data[0x81] = 'E';
    /* COFF header at 0x84 */
    put16_le(data + 0x84, 0x14c); /* i386 */
    put16_le(data + 0x86, 2);     /* 2 sections */
    put16_le(data + 0x94, 96);    /* SizeOfOptionalHeader */
    /* Optional header at 0x98 */
    put16_le(data + 0x98, 0x10b);    /* PE32 */
    put32_le(data + 0x98 + 16, 0x1010);   /* AddressOfEntryPoint */
    put32_le(data + 0x98 + 28, 0x400000); /* ImageBase */
    put32_le(data + 0x98 + 32, 0x1000);   /* SectionAlignment */
    put32_le(data + 0x98 + 36, 0x200);    /* FileAlignment */
    put32_le(data + 0x98 + 92, 0);        /* NumberOfRvaAndSizes */
    /* Section 0: .text at 0x98 + 96 = 0xf8 */
    size_t sec0 = 0x98 + 96;
    memcpy(data + sec0, ".text", 5);
    put32_le(data + sec0 + 8, 0x100);  /* VirtualSize */
    put32_le(data + sec0 + 12, 0x1000); /* VirtualAddress */
    put32_le(data + sec0 + 16, 0x100); /* SizeOfRawData */
    put32_le(data + sec0 + 20, 0x200); /* PointerToRawData */
    put32_le(data + sec0 + 36, 0x60000020); /* CODE | EXECUTE | READ */
    /* Section 1: .data at sec0 + 40 */
    size_t sec1 = sec0 + 40;
    memcpy(data + sec1, ".data", 5);
    put32_le(data + sec1 + 8, 0x80);
    put32_le(data + sec1 + 12, 0x2000);
    put32_le(data + sec1 + 16, 0x80);
    put32_le(data + sec1 + 20, 0x300);
    put32_le(data + sec1 + 36, 0xc0000040);
    memset(data + 0x200, 0x90, 0x100);
}

/* Minimal Mach-O 64-bit LE x86-64 with __TEXT at offset 0x100 -> VA 0x100000100, size 0x40. */
static void make_macho64(uint8_t data[512]) {
    memset(data, 0, 512);
    put32_le(data + 0, 0xfeedfacf); /* MH_MAGIC_64 */
    put32_le(data + 4, 0x01000007); /* CPU_TYPE_X86_64 */
    put32_le(data + 16, 1);         /* ncmds */
    put32_le(data + 20, 72);        /* sizeofcmds */
    /* LC_SEGMENT_64 at offset 32 */
    size_t cmd = 32;
    put32_le(data + cmd + 0, 0x19);
    put32_le(data + cmd + 4, 72);
    memcpy(data + cmd + 8, "__TEXT", 6);
    put64_le(data + cmd + 24, UINT64_C(0x100000100)); /* vmaddr */
    put64_le(data + cmd + 32, 0x40);                  /* vmsize */
    put64_le(data + cmd + 40, 0x100);                 /* fileoff */
    put64_le(data + cmd + 48, 0x40);                  /* filesize */
    put32_le(data + cmd + 60, 5);                     /* initprot: R|X */
    memset(data + 0x100, 0x90, 0x40);
}

static void test_elf_va_roundtrip_and_unmapped(void) {
    uint8_t data[512];
    make_elf64(data);
    setup_bytes(data, sizeof(data));

    uint64_t local = 0;
    size_t off = 0;
    ASSERT(addressing_offset_to_local(0x104, &local));
    ASSERT_EQ(local, UINT64_C(0x401004));
    ASSERT(addressing_local_to_offset(0x401004, &off));
    ASSERT_EQ(off, (size_t)0x104);

    ASSERT(addressing_local_to_offset(0x40103f, &off));
    ASSERT_EQ(off, (size_t)0x13f);
    ASSERT(!addressing_local_to_offset(0x401040, &off));
    ASSERT(!addressing_local_to_offset(0x300000, &off));

    ASSERT(editor_goto(".401010", 7));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x110);
    ASSERT(editor_goto(".0x401020", 9));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x120);

    ASSERT(!editor_goto(".999999", 7));
    ASSERT_STR_EQ(global_cfg.statusmsg, "Incorrect jump calculation");
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x120);
    free_disassembler_buffer();
}

static void test_pe_va_rva_and_current_section_short_offset(void) {
    uint8_t data[1024];
    make_pe32(data);
    setup_bytes(data, sizeof(data));

    uint64_t local = 0;
    size_t off = 0;
    ASSERT(addressing_offset_to_local(0x210, &local));
    ASSERT_EQ(local, UINT64_C(0x401010));
    ASSERT(addressing_local_to_offset(0x401010, &off));
    ASSERT_EQ(off, (size_t)0x210);
    /* RVA also maps to file offset. */
    ASSERT(addressing_local_to_offset(0x2010, &off));
    ASSERT_EQ(off, (size_t)0x310);

    /* Move into .text (offset 0x200..0x2ff) and jump with short local .23. */
    ASSERT(editor_goto(".401010", 7));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x210);
    ASSERT(editor_goto(".23", 3));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x223);

    /* Short local offset past current section size fails cleanly. */
    ASSERT(!editor_goto(".200", 4));
    ASSERT_STR_EQ(global_cfg.statusmsg, "Incorrect jump calculation");

    /* Move into .data (offset 0x300..0x37f) and jump with short local .15. */
    ASSERT(editor_goto(".402000", 7));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x300);
    ASSERT(editor_goto(".15", 3));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x315);

    /* Unmapped VA fails with Incorrect jump calculation. */
    ASSERT(!editor_goto(".500000", 7));
    ASSERT_STR_EQ(global_cfg.statusmsg, "Incorrect jump calculation");
    free_disassembler_buffer();
}

static void test_macho_va_roundtrip(void) {
    uint8_t data[512];
    make_macho64(data);
    setup_bytes(data, sizeof(data));

    uint64_t local = 0;
    size_t off = 0;
    ASSERT(addressing_offset_to_local(0x110, &local));
    ASSERT_EQ(local, UINT64_C(0x100000110));
    ASSERT(addressing_local_to_offset(UINT64_C(0x100000110), &off));
    ASSERT_EQ(off, (size_t)0x110);
    ASSERT(editor_goto(".100000120", 10));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x120);
    ASSERT(!addressing_local_to_offset(UINT64_C(0x100000200), &off));
    free_disassembler_buffer();
}

static void test_rich_goto_expressions(void) {
    uint8_t data[512];
    make_elf64(data);
    setup_bytes(data, sizeof(data));

    /* Leading/trailing spaces, hex with/without 0x, decimal with 't'. */
    ASSERT(editor_goto("  0x20  ", 8));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x20);
    ASSERT(editor_goto("256t", 4));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)256);

    /* Relative offsets: +, -, -1, +Nt, -Nt, and overflow-safe clamping. */
    ASSERT(editor_goto("+10", 3));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x110);
    ASSERT(editor_goto("-20", 3));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0xf0);
    ASSERT(editor_goto("-1", 2));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0xef);
    ASSERT(editor_goto("+16t", 4));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0xff);
    ASSERT(editor_goto("-8t", 3));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0xf7);
    ASSERT(editor_goto("-ffff", 5));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);
    ASSERT(editor_goto("+ffffffff", 9));
    ASSERT_EQ(global_cfg.cur_byte, sizeof(data));

    /* Special tokens: OEP / entry / END (case-insensitive). */
    ASSERT(editor_goto("OEP", 3));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x104);
    ASSERT(editor_goto("entry", 5));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x104);
    ASSERT(editor_goto("END", 3));
    ASSERT_EQ(global_cfg.cur_byte, sizeof(data) - 1);
    ASSERT(editor_goto("end", 3));
    ASSERT_EQ(global_cfg.cur_byte, sizeof(data) - 1);
    free_disassembler_buffer();
}

static void test_manual_rebase_and_disasm_address(void) {
    /* jmp +2 (eb 02); nop; nop; nop */
    uint8_t raw[64];
    memset(raw, 0x90, sizeof(raw));
    raw[0] = 0xeb;
    raw[1] = 0x02;
    raw[0x10] = 0xeb;
    raw[0x11] = 0x02;
    setup_bytes(raw, sizeof(raw));

    /* Explicit base 0x8000 at offset 0. */
    ASSERT(addressing_rebase("8000", 4));
    ASSERT(global_cfg.has_rebase);
    uint64_t local = 0;
    size_t off = 0;
    ASSERT(addressing_offset_to_local(0, &local));
    ASSERT_EQ(local, UINT64_C(0x8000));
    ASSERT(addressing_offset_to_local(0x10, &local));
    ASSERT_EQ(local, UINT64_C(0x8010));
    ASSERT(addressing_local_to_offset(0x8010, &off));
    ASSERT_EQ(off, (size_t)0x10);
    ASSERT(!addressing_local_to_offset(0x7fff, &off));

    /* Disassembler uses rebased address. */
    disassemble_block(0);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].address, UINT64_C(0x8000));
    ASSERT(strstr(global_cfg.disassembler_buffer[0].diss_str, "8004") != NULL);

    /* *XX rebases cur_byte to XX. */
    ASSERT(editor_goto("10", 2));
    ASSERT(addressing_rebase("*1000", 5));
    ASSERT(addressing_offset_to_local(0x10, &local));
    ASSERT_EQ(local, UINT64_C(0x1000));
    ASSERT(addressing_offset_to_local(0x14, &local));
    ASSERT_EQ(local, UINT64_C(0x1004));
    ASSERT(addressing_local_to_offset(0x1004, &off));
    ASSERT_EQ(off, (size_t)0x14);

    /* Empty / *0 rebases cur_byte to 0. */
    ASSERT(addressing_rebase("", 0));
    ASSERT(addressing_offset_to_local(0x10, &local));
    ASSERT_EQ(local, UINT64_C(0));
    ASSERT(addressing_offset_to_local(0x18, &local));
    ASSERT_EQ(local, UINT64_C(8));
    ASSERT(addressing_local_to_offset(8, &off));
    ASSERT_EQ(off, (size_t)0x18);

    /* Base 0 clears rebase on raw file. */
    ASSERT(addressing_rebase("0", 1));
    ASSERT(!global_cfg.has_rebase);
    ASSERT(addressing_offset_to_local(0x10, &local));
    ASSERT_EQ(local, UINT64_C(0x10));

    /* Invalid rebase rejected. */
    ASSERT(!addressing_rebase("zzz", 3));
    ASSERT(!addressing_rebase("*zzz", 4));
    free_disassembler_buffer();
}

static void test_goto_history_and_jump_return_stack(void) {
    uint8_t raw[256];
    memset(raw, 0x90, sizeof(raw));
    setup_bytes(raw, sizeof(raw));

    ASSERT(addressing_history_last() == NULL);
    ASSERT(!addressing_jump_pop());

    ASSERT(editor_goto("10", 2));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x10);
    ASSERT_STR_EQ(addressing_history_last(), "10");

    ASSERT(editor_goto("20", 2));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x20);
    ASSERT_STR_EQ(addressing_history_last(), "20");

    ASSERT(editor_goto("+10", 3));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x30);
    ASSERT_STR_EQ(addressing_history_last(), "+10");

    /* Backspace pops jump return stack in LIFO order. */
    ASSERT(addressing_jump_pop());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x20);
    ASSERT(addressing_jump_pop());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x10);
    ASSERT(addressing_jump_pop());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x0);
    ASSERT(!addressing_jump_pop());
    ASSERT_STR_EQ(global_cfg.statusmsg, "Jump history is empty");

    /* History caps at GOTO_HISTORY_MAX and deduplicates consecutive identical entries. */
    for (size_t i = 0; i < GOTO_HISTORY_MAX + 5; ++i) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%zx", i + 1);
        addressing_history_push(buf, strlen(buf));
        addressing_history_push(buf, strlen(buf));
    }
    ASSERT_EQ(global_cfg.goto_history_count, (size_t)GOTO_HISTORY_MAX);
    ASSERT_STR_EQ(addressing_history_last(), "15");

    /* Jump stack caps at JUMP_STACK_MAX. */
    for (size_t i = 0; i < JUMP_STACK_MAX + 10; ++i)
        addressing_jump_push(i);
    ASSERT_EQ(global_cfg.jump_stack_count, (size_t)JUMP_STACK_MAX);
    ASSERT(addressing_jump_pop());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)(JUMP_STACK_MAX + 9));
    free_disassembler_buffer();
}

int main(void) {
    printf("test_addressing:\n");
    RUN_TEST(test_elf_va_roundtrip_and_unmapped);
    RUN_TEST(test_pe_va_rva_and_current_section_short_offset);
    RUN_TEST(test_macho_va_roundtrip);
    RUN_TEST(test_rich_goto_expressions);
    RUN_TEST(test_manual_rebase_and_disasm_address);
    RUN_TEST(test_goto_history_and_jump_return_stack);
    TEST_REPORT();
}
