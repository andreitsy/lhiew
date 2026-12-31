#include "lhiew/types.h"
#include "test_harness.h"
#include "test_bytes.h"
#include "lhiew/addressing.h"
#include "lhiew/analysis.h"
#include "lhiew/append_buffer.h"
#include "lhiew/architecture.h"
#include "lhiew/disassembler.h"
#include "lhiew/editor.h"
#include "lhiew/input.h"
#include "lhiew/names.h"
#include "lhiew/search.h"
#include "lhiew/terminal.h"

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

static void put16_be(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put32_be(uint8_t *p, uint32_t v) {
    for (size_t i = 0; i < 4; ++i)
        p[3 - i] = (uint8_t)(v >> (8 * i));
}

static void setup_bytes(const uint8_t *data, size_t size) {
    RESET_GLOBAL_CFG();
    init_editor(24, 80);
    view_bytes(data, size);
    architecture_detect_file();
    switch_mode();
}

/* Build a minimal ELF64 x86-64 with two PT_LOAD segments:
   - Segment 0 (R|X): file 0x100..0x180 -> VA 0x401000..0x401080 (entry 0x401000)
   - Segment 1 (R|W): file 0x180..0x200 -> VA 0x402000..0x402080 */
static void make_elf64_code_and_data(uint8_t data[512]) {
    memset(data, 0, 512);
    memcpy(data, "\x7f" "ELF", 4);
    data[4] = 2; /* ELFCLASS64 */
    data[5] = 1; /* ELFDATA2LSB */
    data[6] = 1; /* EV_CURRENT */
    put16_le(data + 16, 2);   /* ET_EXEC */
    put16_le(data + 18, 62);  /* EM_X86_64 */
    put32_le(data + 20, 1);
    put64_le(data + 24, 0x401000); /* e_entry */
    put64_le(data + 32, 64);       /* e_phoff */
    put16_le(data + 52, 64);       /* e_ehsize */
    put16_le(data + 54, 56);       /* e_phentsize */
    put16_le(data + 56, 2);        /* e_phnum */

    /* PT_LOAD 0: code */
    put32_le(data + 64, 1);
    put32_le(data + 68, 5);        /* PF_R | PF_X */
    put64_le(data + 72, 0x100);    /* p_offset */
    put64_le(data + 80, 0x401000); /* p_vaddr */
    put64_le(data + 96, 0x80);     /* p_filesz */
    put64_le(data + 104, 0x80);    /* p_memsz */

    /* PT_LOAD 1: data */
    size_t ph1 = 64 + 56;
    put32_le(data + ph1 + 0, 1);
    put32_le(data + ph1 + 4, 6);        /* PF_R | PF_W */
    put64_le(data + ph1 + 8, 0x180);    /* p_offset */
    put64_le(data + ph1 + 16, 0x402000);/* p_vaddr */
    put64_le(data + ph1 + 32, 0x80);    /* p_filesz */
    put64_le(data + ph1 + 40, 0x80);    /* p_memsz */

    memset(data + 0x100, 0x90, 0x80);
}

/* Minimal ELF32 big-endian (PPC32 BE) with one PT_LOAD:
   file 0x80..0xc0 -> VA 0x10000080..0x100000c0. */
static void make_elf32_be(uint8_t data[256]) {
    memset(data, 0, 256);
    memcpy(data, "\x7f" "ELF", 4);
    data[4] = 1; /* ELFCLASS32 */
    data[5] = 2; /* ELFDATA2MSB */
    data[6] = 1;
    put16_be(data + 16, 2);          /* ET_EXEC */
    put16_be(data + 18, 20);         /* EM_PPC */
    put32_be(data + 20, 1);
    put32_be(data + 24, 0x10000080); /* e_entry */
    put32_be(data + 28, 52);         /* e_phoff */
    put16_be(data + 40, 52);         /* e_ehsize */
    put16_be(data + 42, 32);         /* e_phentsize */
    put16_be(data + 44, 1);          /* e_phnum */

    /* PT_LOAD */
    put32_be(data + 52 + 0, 1);
    put32_be(data + 52 + 4, 0x80);
    put32_be(data + 52 + 8, 0x10000080);
    put32_be(data + 52 + 16, 0x40);
    put32_be(data + 52 + 20, 0x40);
    put32_be(data + 52 + 24, 5);
}

/* Minimal PE32 x86: ImageBase 0x400000, SectionAlignment 0x1000,
   .text raw 0x200..0x300 -> VA 0x401000, .data raw 0x300..0x380 -> VA 0x402000. */
static void make_pe32(uint8_t data[1024]) {
    memset(data, 0, 1024);
    data[0] = 'M';
    data[1] = 'Z';
    put32_le(data + 60, 0x80);
    data[0x80] = 'P';
    data[0x81] = 'E';
    put16_le(data + 0x84, 0x14c); /* i386 */
    put16_le(data + 0x86, 2);
    put16_le(data + 0x94, 96);
    put16_le(data + 0x98, 0x10b);
    put32_le(data + 0x98 + 16, 0x1000);
    put32_le(data + 0x98 + 28, 0x400000);
    put32_le(data + 0x98 + 32, 0x1000);
    put32_le(data + 0x98 + 36, 0x200);
    put32_le(data + 0x98 + 92, 0);

    size_t sec0 = 0x98 + 96;
    memcpy(data + sec0, ".text", 5);
    put32_le(data + sec0 + 8, 0x100);
    put32_le(data + sec0 + 12, 0x1000);
    put32_le(data + sec0 + 16, 0x100);
    put32_le(data + sec0 + 20, 0x200);
    put32_le(data + sec0 + 36, 0x60000020);

    size_t sec1 = sec0 + 40;
    memcpy(data + sec1, ".data", 5);
    put32_le(data + sec1 + 8, 0x80);
    put32_le(data + sec1 + 12, 0x2000);
    put32_le(data + sec1 + 16, 0x80);
    put32_le(data + sec1 + 20, 0x300);
    put32_le(data + sec1 + 36, 0xc0000040);
    memset(data + 0x200, 0x90, 0x100);
}

/* --- Feature 1: GoCurs --- */

static void test_go_cursor_raw_32bit_le(void) {
    uint8_t raw[128];
    memset(raw, 0, sizeof(raw));
    /* Offset 0x08 holds 32-bit LE pointer 0x00000040, followed by garbage high 32 bits
       to verify raw files default to 32-bit LE even in x86-64 mode (Hiew 8.74). */
    put32_le(raw + 0x08, 0x40);
    put32_le(raw + 0x0c, 0xdeadbeef);
    /* Offset 0x40 holds out-of-range pointer 0x00001000. */
    put32_le(raw + 0x40, 0x1000);

    setup_bytes(raw, sizeof(raw));
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_64;
    global_cfg.mode = HEX_MODE;
    global_cfg.cur_byte = 0x08;
    switch_mode();

    ASSERT(analysis_go_cursor());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x40);
    ASSERT_EQ(global_cfg.jump_stack_count, (size_t)1);
    ASSERT_EQ(global_cfg.jump_stack[0], (size_t)0x08);

    /* Out-of-range pointer fails cleanly without moving or pushing jump_stack. */
    ASSERT(!analysis_go_cursor());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x40);
    ASSERT_EQ(global_cfg.jump_stack_count, (size_t)1);

    /* Return via jump_stack restores 0x08. */
    ASSERT(addressing_jump_pop());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x08);

    /* Too close to EOF (< 4 bytes available) fails cleanly. */
    global_cfg.cur_byte = sizeof(raw) - 2;
    ASSERT(!analysis_go_cursor());
    ASSERT_EQ(global_cfg.cur_byte, sizeof(raw) - 2);
    free_disassembler_buffer();
}

static void test_go_cursor_elf64_pe32_and_be(void) {
    /* ELF64: 64-bit VA pointer in .data -> .text offset + raw fallback. */
    uint8_t elf[512];
    make_elf64_code_and_data(elf);
    put64_le(elf + 0x180, 0x401024); /* VA -> file offset 0x124 */
    put64_le(elf + 0x188, 0x140);    /* unmapped VA -> falls back to raw offset 0x140 */
    put64_le(elf + 0x190, 0x999999); /* completely out of range */
    setup_bytes(elf, sizeof(elf));

    global_cfg.cur_byte = 0x180;
    ASSERT(analysis_go_cursor());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x124);
    ASSERT_EQ(global_cfg.jump_stack_count, (size_t)1);
    ASSERT_EQ(global_cfg.jump_stack[0], (size_t)0x180);

    global_cfg.cur_byte = 0x188;
    ASSERT(analysis_go_cursor());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x140);

    global_cfg.cur_byte = 0x190;
    ASSERT(!analysis_go_cursor());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x190);
    free_disassembler_buffer();

    /* PE32: 32-bit VA and RVA pointers. */
    uint8_t pe[1024];
    make_pe32(pe);
    put32_le(pe + 0x300, 0x401030); /* VA -> 0x230 */
    put32_le(pe + 0x304, 0x2010);   /* RVA -> 0x310 */
    setup_bytes(pe, sizeof(pe));

    global_cfg.cur_byte = 0x300;
    ASSERT(analysis_go_cursor());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x230);

    global_cfg.cur_byte = 0x304;
    ASSERT(analysis_go_cursor());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x310);
    free_disassembler_buffer();

    /* ELF32 BE: 32-bit big-endian VA pointer. */
    uint8_t elf_be[256];
    make_elf32_be(elf_be);
    put32_be(elf_be + 0x80, 0x100000a0); /* VA -> 0xa0 */
    setup_bytes(elf_be, sizeof(elf_be));

    global_cfg.cur_byte = 0x80;
    ASSERT(analysis_go_cursor());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0xa0);
    free_disassembler_buffer();
}

/* --- Feature 2: Cross-references (Refer) --- */

static void test_xrefs_elf64_call_jmp_rip_and_ptr(void) {
    uint8_t elf[512];
    make_elf64_code_and_data(elf);

    /* Target function at offset 0x130 (VA 0x401030): ret (0xc3). */
    elf[0x130] = 0xc3;

    /* At 0x100 (VA 0x401000): call 0x401030 -> e8 2b 00 00 00 (next = 0x105, disp = 0x2b) */
    elf[0x100] = 0xe8;
    put32_le(elf + 0x101, 0x2b);

    /* At 0x108 (VA 0x401008): jmp 0x401030 -> eb 26 (next = 0x10a, disp = 0x26) */
    elf[0x108] = 0xeb;
    elf[0x109] = 0x26;

    /* At 0x110 (VA 0x401010): lea 0x19(%rip), %rax -> 48 8d 05 19 00 00 00 (next = 0x117, +0x19 = 0x130) */
    const uint8_t lea_rip[] = {0x48, 0x8d, 0x05, 0x19, 0x00, 0x00, 0x00};
    memcpy(elf + 0x110, lea_rip, sizeof(lea_rip));

    /* At 0x188 in .data (VA 0x402008): 64-bit LE pointer 0x401030. */
    put64_le(elf + 0x188, 0x401030);

    setup_bytes(elf, sizeof(elf));
    ASSERT(names_set_symbol(0x188, "g_handler"));

    xrefList list = {0};
    ASSERT(analysis_find_xrefs(0x401030, 0x130, &list, 0, NULL, NULL));
    ASSERT_EQ(list.aborted, 0);
    ASSERT_EQ(list.truncated, 0);
    ASSERT_EQ(list.count, (size_t)4);

    ASSERT_EQ(list.items[0].offset, (size_t)0x100);
    ASSERT_EQ(list.items[0].kind, XREF_CALL);
    ASSERT(strstr(list.items[0].context, "call") != NULL);

    ASSERT_EQ(list.items[1].offset, (size_t)0x108);
    ASSERT_EQ(list.items[1].kind, XREF_JMP);
    ASSERT(strstr(list.items[1].context, "jmp") != NULL);

    ASSERT_EQ(list.items[2].offset, (size_t)0x110);
    ASSERT_EQ(list.items[2].kind, XREF_PTR);
    ASSERT(strstr(list.items[2].context, "lea") != NULL);

    ASSERT_EQ(list.items[3].offset, (size_t)0x188);
    ASSERT_EQ(list.items[3].kind, XREF_PTR);
    ASSERT(strstr(list.items[3].context, "g_handler") != NULL);
    analysis_xref_list_free(&list);

    /* max_results caps output and marks truncated. */
    ASSERT(analysis_find_xrefs(0x401030, 0x130, &list, 2, NULL, NULL));
    ASSERT_EQ(list.count, (size_t)2);
    ASSERT_EQ(list.truncated, 1);
    analysis_xref_list_free(&list);

    /* Interactive Refer menu + Enter + Ctrl-F6 next xref + Esc. */
    global_cfg.cur_byte = 0x130;
    analysis_refer_open();
    ASSERT_EQ(global_cfg.refer_browser, 1);

    append_buffer ab = ABUF_INIT;
    analysis_refer_draw(&ab);
    ASSERT(ab.buffer != NULL);
    ASSERT(memmem(ab.buffer, ab.len, "CALL", 4) != NULL);
    ASSERT(memmem(ab.buffer, ab.len, "JMP", 3) != NULL);
    ASSERT(memmem(ab.buffer, ab.len, "PTR", 3) != NULL);
    free_append_buffer(&ab);

    /* Select second xref (0x108 JMP) and press Enter. */
    analysis_refer_keypress(ARROW_DOWN);
    ASSERT_EQ(global_cfg.refer_choice, (size_t)1);
    analysis_refer_keypress('\r');
    ASSERT_EQ(global_cfg.refer_browser, 0);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x108);
    ASSERT_EQ(global_cfg.jump_stack_count, (size_t)1);
    ASSERT_EQ(global_cfg.jump_stack[0], (size_t)0x130);

    /* Ctrl-F6 advances to the next xref (0x110 PTR), then 0x188 PTR, then wraps to 0x100 CALL. */
    ASSERT(analysis_refer_next());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x110);
    ASSERT(analysis_refer_next());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x188);
    ASSERT(analysis_refer_next());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x100);

    /* Reopen and close with Esc. */
    global_cfg.cur_byte = 0x130;
    analysis_refer_open();
    ASSERT_EQ(global_cfg.refer_browser, 1);
    analysis_refer_keypress('\x1b');
    ASSERT_EQ(global_cfg.refer_browser, 0);
    free_disassembler_buffer();
}

static void test_xrefs_raw_file(void) {
    uint8_t raw[128];
    memset(raw, 0x90, sizeof(raw));
    /* Target at offset 0x20: ret */
    raw[0x20] = 0xc3;
    /* 0x00: call 0x20 -> e8 1b 00 00 00 */
    raw[0x00] = 0xe8;
    put32_le(raw + 0x01, 0x1b);
    /* 0x08: je 0x20 -> 74 16 (next 0x0a, +0x16 = 0x20) */
    raw[0x08] = 0x74;
    raw[0x09] = 0x16;
    /* 0x40: 32-bit LE pointer to 0x20 */
    put32_le(raw + 0x40, 0x20);

    setup_bytes(raw, sizeof(raw));
    xrefList list = {0};
    ASSERT(analysis_find_xrefs(0x20, 0x20, &list, 0, NULL, NULL));
    ASSERT_EQ(list.count, (size_t)3);
    ASSERT_EQ(list.items[0].offset, (size_t)0x00);
    ASSERT_EQ(list.items[0].kind, XREF_CALL);
    ASSERT_EQ(list.items[1].offset, (size_t)0x08);
    ASSERT_EQ(list.items[1].kind, XREF_JMP);
    ASSERT_EQ(list.items[2].offset, (size_t)0x40);
    ASSERT_EQ(list.items[2].kind, XREF_PTR);
    analysis_xref_list_free(&list);
    free_disassembler_buffer();
}

/* --- Feature 3: Pointer Table View (OffTbl) --- */

static void test_offtbl_raw_and_elf64_resolves_names_and_strings(void) {
    /* Raw 32-bit LE pointer table. */
    uint8_t raw[128];
    memset(raw, 0, sizeof(raw));
    put32_le(raw + 0x00, 0x20);       /* named symbol */
    put32_le(raw + 0x04, 0x30);       /* ASCII string */
    put32_le(raw + 0x08, 0x50);       /* UTF-16LE string */
    put32_le(raw + 0x0c, 0xdeadbeef); /* unmapped */

    raw[0x20] = 0xc3;
    memcpy(raw + 0x30, "Hello, OffTbl!", 15);
    const uint8_t wide[] = {'W', 0, 'i', 0, 'd', 0, 'e', 0, 0, 0};
    memcpy(raw + 0x50, wide, sizeof(wide));

    setup_bytes(raw, sizeof(raw));
    ASSERT(names_set_symbol(0x20, "dispatch_fn"));

    offTblList tbl = {0};
    ASSERT(analysis_inspect_offtbl(0x00, 4, &tbl));
    ASSERT_EQ(tbl.pointer_size, (size_t)4);
    ASSERT_EQ(tbl.count, (size_t)4);

    ASSERT_EQ(tbl.items[0].mapped, 1);
    ASSERT_EQ(tbl.items[0].target_offset, (size_t)0x20);
    ASSERT_EQ(tbl.items[0].kind, OFFTBL_NAME);
    ASSERT_STR_EQ(tbl.items[0].label, "dispatch_fn");

    ASSERT_EQ(tbl.items[1].mapped, 1);
    ASSERT_EQ(tbl.items[1].target_offset, (size_t)0x30);
    ASSERT_EQ(tbl.items[1].kind, OFFTBL_STRING);
    ASSERT_STR_EQ(tbl.items[1].label, "\"Hello, OffTbl!\"");

    ASSERT_EQ(tbl.items[2].mapped, 1);
    ASSERT_EQ(tbl.items[2].target_offset, (size_t)0x50);
    ASSERT_EQ(tbl.items[2].kind, OFFTBL_STRING);
    ASSERT_STR_EQ(tbl.items[2].label, "L\"Wide\"");

    ASSERT_EQ(tbl.items[3].mapped, 0);
    ASSERT_EQ(tbl.items[3].kind, OFFTBL_UNMAPPED);
    analysis_offtbl_list_free(&tbl);
    free_disassembler_buffer();

    /* ELF64 64-bit pointer table in .data. */
    uint8_t elf[512];
    make_elf64_code_and_data(elf);
    put64_le(elf + 0x180, 0x401010); /* named symbol in .text */
    put64_le(elf + 0x188, 0x402040); /* ASCII string in .data */
    put64_le(elf + 0x190, 0x0);      /* NULL pointer -> unmapped */
    memcpy(elf + 0x1c0, "ConfigPath", 11);

    setup_bytes(elf, sizeof(elf));
    ASSERT(names_set_symbol(0x110, "init_subsystem"));

    ASSERT(analysis_inspect_offtbl(0x180, 3, &tbl));
    ASSERT_EQ(tbl.pointer_size, (size_t)8);
    ASSERT_EQ(tbl.count, (size_t)3);

    ASSERT_EQ(tbl.items[0].mapped, 1);
    ASSERT_EQ(tbl.items[0].target_offset, (size_t)0x110);
    ASSERT_EQ(tbl.items[0].kind, OFFTBL_NAME);
    ASSERT_STR_EQ(tbl.items[0].label, "init_subsystem");

    ASSERT_EQ(tbl.items[1].mapped, 1);
    ASSERT_EQ(tbl.items[1].target_offset, (size_t)0x1c0);
    ASSERT_EQ(tbl.items[1].kind, OFFTBL_STRING);
    ASSERT_STR_EQ(tbl.items[1].label, "\"ConfigPath\"");

    ASSERT_EQ(tbl.items[2].mapped, 0);
    ASSERT_EQ(tbl.items[2].kind, OFFTBL_UNMAPPED);
    analysis_offtbl_list_free(&tbl);
    free_disassembler_buffer();
}

/* --- Feature 4: Multi-Instruction Wildcard Sequence Search --- */

static void test_insn_comment_stripping_and_wildcard_matching(void) {
    char clean[DISASSEMBLED_BUFFER_SIZE];
    ASSERT_EQ(analysis_strip_comment("call 0x401020 ; helper_fn", clean, sizeof(clean)),
              (size_t)13);
    ASSERT_STR_EQ(clean, "call 0x401020");

    ASSERT(analysis_match_instruction_text("call *20", "call 0x401020 ; helper_fn"));
    ASSERT(analysis_match_instruction_text("PUSH *", "push %rbp ; prologue"));
    ASSERT(!analysis_match_instruction_text("call *helper*", "call 0x401020 ; helper_fn"));
}

static void test_insn_matching_ignores_spacing_and_number_spelling(void) {
    static const struct {
        const char *pattern, *text;
        int matches;
    } cases[] = {
        {"xor ecx,ecx", "xor ecx, ecx", 1},
        {"XOR  ecx ,  ecx", "xor ecx, ecx", 1},
        {"sub rsp,28", "sub rsp, 0x28", 1},
        {"sub rsp,0028h", "sub rsp, 0x28", 1},
        {"sub rsp,40t", "sub rsp, 0x28", 1},
        {"sub rsp,40", "sub rsp, 0x28", 0},
        {"sub rsp,0", "sub rsp, 0x00", 1},
        {"sub rsp,0t", "sub rsp, 0x00", 1},
        {"sub rsp,2", "sub rsp, 0x28", 0},
        {"mov *,0C9", "mov eax, 0xC9", 1},
        {"mov *,c9", "mov eax, 0xC9", 0},
        {"mov [ rsp + 8 ],rbx", "mov [rsp+0x08], rbx", 1},
        {"mov rsi,[14000D810]", "mov rsi, [0x000000014000D810]", 1},
        {"call .401000", "call 0x0000000000401000", 1},
        {"sub $28,%rsp", "sub $0x28, %rsp", 1},
        {"add byte ptr [rax+rcx*8],al", "add byte ptr [rax+rcx*8], al", 1},
        /* Patterns that already worked. */
        {"mov eax, 0x*", "mov eax, 0x1234", 1},
        {"mov eax, 0x*", "mov eax, ebx", 0},
        {"mov eax,0x1?", "mov eax, 0x12", 1},
        {"mov *8]", "mov eax, [rsp+0x18]", 1},
        {"mov e{a-d}x, *", "mov ecx, 0x01", 1},
        {"mov e{a-d}x, *", "mov esi, 0x01", 0},
        {"mov xmm{1-9}*", "mov xmm3, xmm0", 1},
        {"!mov *", "mov eax, ebx", 0},
        {"!mov eax,5", "mov eax, 0x05", 0},
        {"!mov *", "xor eax, eax", 1},
        {"mov r8,st0", "mov r8, st0", 1},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        int matches = analysis_match_instruction_text(cases[i].pattern, cases[i].text);
        if (!!matches != cases[i].matches)
            fprintf(stderr, "  \"%s\" on \"%s\"\n", cases[i].pattern, cases[i].text);
        ASSERT_EQ(!!matches, cases[i].matches);
    }

    /* Capstone writes small ARM numbers in decimal, so those stay as they are. */
    global_cfg.architecture = ARCH_ARM;
    ASSERT(analysis_match_instruction_text("add sp,sp,#0x10", "add sp, sp, #0x10"));
    ASSERT(!analysis_match_instruction_text("add sp,sp,#10", "add sp, sp, #0x10"));
    global_cfg.architecture = ARCH_X86;
}

static void test_disasm_sequence_search_matches_gaps_and_validation(void) {
    uint8_t elf[512];
    make_elf64_code_and_data(elf);

    /* Sequence 1 at 0x100 (non-matching gap: push %rbp; nop; call +0; add $0x10, %rsp). */
    const uint8_t with_gap[] = {
        0x55,                         /* push %rbp */
        0x90,                         /* nop (breaks sequence!) */
        0xe8, 0x00, 0x00, 0x00, 0x00, /* call next */
        0x48, 0x83, 0xc4, 0x10,       /* add $0x10, %rsp */
    };
    memcpy(elf + 0x100, with_gap, sizeof(with_gap));

    /* Sequence 2 at 0x120 (overlapping prefix + real match at 0x121):
       push %rbx; push %rbp; call +0; add $0x10, %rsp */
    const uint8_t with_prefix[] = {
        0x53,                         /* push %rbx (0x120) */
        0x55,                         /* push %rbp (0x121) -> match starts here! */
        0xe8, 0x00, 0x00, 0x00, 0x00, /* call next (0x122) */
        0x48, 0x83, 0xc4, 0x10,       /* add $0x10, %rsp (0x127) */
        0xc3,                         /* ret */
    };
    memcpy(elf + 0x120, with_prefix, sizeof(with_prefix));

    /* Put the same bytes inside non-executable .data at 0x180: must NOT be matched! */
    memcpy(elf + 0x180, with_prefix + 1, sizeof(with_prefix) - 1);

    setup_bytes(elf, sizeof(elf));
    /* Inline user comments must not interfere with matching. */
    ASSERT(names_set_comment(0x121, "save frame pointer"));
    ASSERT(names_set_comment(0x122, "invoke target"));

    /* AT&T syntax search. */
    insnMatchList matches = {0};
    ASSERT(analysis_search_instructions(0, "push * / call * / add *", 0, &matches, NULL, NULL));
    ASSERT_EQ(matches.count, (size_t)1);
    ASSERT_EQ(matches.items[0].offset, (size_t)0x121);
    ASSERT_EQ(matches.items[0].end_offset, (size_t)0x12b);
    ASSERT_EQ(matches.items[0].address, UINT64_C(0x401021));
    ASSERT_EQ(matches.items[0].insn_count, (size_t)3);
    ASSERT(strstr(matches.items[0].text, "push") != NULL);
    ASSERT(strstr(matches.items[0].text, " / ") != NULL);
    analysis_insn_match_list_free(&matches);

    /* Intel syntax search matches Intel operand order too. */
    global_cfg.intel_syntax = 1;
    ASSERT(analysis_search_instructions(0, "push rbp / call * / add rsp, *", 0,
                                        &matches, NULL, NULL));
    ASSERT_EQ(matches.count, (size_t)1);
    ASSERT_EQ(matches.items[0].offset, (size_t)0x121);
    analysis_insn_match_list_free(&matches);
    global_cfg.intel_syntax = 0;

    /* pack_nops enabled still allows matching consecutive nop / nop. */
    global_cfg.pack_nops = 1;
    ASSERT(analysis_search_instructions(0x130, "nop / nop", 2, &matches, NULL, NULL));
    ASSERT_EQ(matches.count, (size_t)2);
    ASSERT_EQ(matches.truncated, 1);
    ASSERT_EQ(matches.items[0].offset, (size_t)0x130);
    ASSERT_EQ(matches.items[1].offset, (size_t)0x131);
    ASSERT_EQ(global_cfg.pack_nops, 1);
    analysis_insn_match_list_free(&matches);

    /* Reject malformed patterns and >16 parts. */
    ASSERT(!analysis_search_instructions(0, NULL, 0, &matches, NULL, NULL));
    ASSERT(!analysis_search_instructions(0, "", 0, &matches, NULL, NULL));
    ASSERT(!analysis_search_instructions(0, "/", 0, &matches, NULL, NULL));
    ASSERT(!analysis_search_instructions(0, "push * / ", 0, &matches, NULL, NULL));
    ASSERT(!analysis_search_instructions(0, "push * // call *", 0, &matches, NULL, NULL));
    ASSERT(!analysis_search_instructions(
        0, "nop/nop/nop/nop/nop/nop/nop/nop/nop/nop/nop/nop/nop/nop/nop/nop/nop",
        0, &matches, NULL, NULL));
    /* Exactly 16 parts succeeds. */
    ASSERT(analysis_search_instructions(
        0x130, "nop/nop/nop/nop/nop/nop/nop/nop/nop/nop/nop/nop/nop/nop/nop/nop",
        1, &matches, NULL, NULL));
    ASSERT_EQ(matches.count, (size_t)1);
    ASSERT_EQ(matches.items[0].insn_count, (size_t)16);
    analysis_insn_match_list_free(&matches);

    /* Interactive F7-F7 run + repeat. */
    global_cfg.cur_byte = 0x100;
    global_cfg.search_disasm = 1;
    strcpy(global_cfg.search_input, "push * / call *");
    global_cfg.search_input_length = strlen(global_cfg.search_input);
    ASSERT(analysis_run_insn_search(global_cfg.cur_byte, global_cfg.search_input));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x121);
    ASSERT(!analysis_repeat_insn_search());
    free_disassembler_buffer();
}

/* --- Feature 5: Interruptible Progress & F7-F10 Last Break --- */

typedef struct abortAfterCtx {
    size_t limit_offset;
    size_t calls;
} abortAfterCtx;

static int abort_at_offset(size_t current_offset, size_t total, void *ctx) {
    abortAfterCtx *st = ctx;
    (void)total;
    st->calls++;
    return current_offset < st->limit_offset;
}

static void test_progress_early_abort_and_last_break_f7_f10(void) {
    uint8_t raw[128];
    memset(raw, 0x90, sizeof(raw));
    /* Place a target call past the abort threshold (0x50) so abort skips it. */
    raw[0x70] = 0xc3;
    raw[0x60] = 0xe8;
    put32_le(raw + 0x61, 0x0b); /* calls 0x70 */

    setup_bytes(raw, sizeof(raw));
    /* Without any break recorded, analysis_goto_last_break fails cleanly. */
    ASSERT(!global_cfg.has_last_break);
    ASSERT(!analysis_goto_last_break());

    /* Abort xref scan at offset >= 0x30. */
    abortAfterCtx actx = {.limit_offset = 0x30, .calls = 0};
    xrefList xrefs = {0};
    ASSERT(analysis_find_xrefs(0x70, 0x70, &xrefs, 0, abort_at_offset, &actx));
    ASSERT_EQ(xrefs.aborted, 1);
    ASSERT_EQ(xrefs.break_offset, (size_t)0x30);
    ASSERT_EQ(xrefs.count, (size_t)0);
    ASSERT_GT(actx.calls, (size_t)0);
    ASSERT_EQ(global_cfg.has_last_break, 1);
    ASSERT_EQ(global_cfg.last_break_offset, (size_t)0x30);
    analysis_xref_list_free(&xrefs);

    /* Abort instruction sequence search at offset >= 0x45. */
    actx = (abortAfterCtx){.limit_offset = 0x45, .calls = 0};
    insnMatchList insns = {0};
    ASSERT(analysis_search_instructions(0, "ret", 0, &insns, abort_at_offset, &actx));
    ASSERT_EQ(insns.aborted, 1);
    ASSERT_EQ(insns.break_offset, (size_t)0x45);
    ASSERT_EQ(insns.count, (size_t)0);
    ASSERT_EQ(global_cfg.has_last_break, 1);
    ASSERT_EQ(global_cfg.last_break_offset, (size_t)0x45);
    analysis_insn_match_list_free(&insns);

    /* F7-F10 via search prompt jumps directly to last_break_offset and pushes jump_stack. */
    global_cfg.cur_byte = 0x05;
    switch_mode();
    search_open_prompt();
    ASSERT_EQ(global_cfg.search_prompt, 1);
    search_keypress(F10_KEY);
    ASSERT_EQ(global_cfg.search_prompt, 0);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x45);
    ASSERT_EQ(global_cfg.jump_stack_count, (size_t)1);
    ASSERT_EQ(global_cfg.jump_stack[0], (size_t)0x05);

    /* Direct analysis_goto_last_break from another position also works. */
    global_cfg.cur_byte = 0x10;
    ASSERT(analysis_goto_last_break());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x45);
    free_disassembler_buffer();
}

static void test_repeat_continues_after_the_matched_instruction(void) {
    /* mov $0xb8, %eax; nop x4; ret. Its operand would decode as another mov. */
    const uint8_t code[] = {0xb8, 0xb8, 0x00, 0x00, 0x00, 0x90, 0x90, 0x90, 0x90, 0xc3};
    setup_bytes(code, sizeof(code));
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_32;
    global_cfg.search_disasm = 1;
    strcpy(global_cfg.search_input, "mov *");
    global_cfg.search_input_length = 5;
    ASSERT(analysis_run_insn_search(0, "mov *"));
    ASSERT_EQ(global_cfg.cur_byte, 0u);
    ASSERT(!analysis_repeat_insn_search());
    strcpy(global_cfg.search_input, "nop / nop");
    global_cfg.search_input_length = 9;
    /* Sequences may overlap: a repeat starts after the first instruction. */
    for (size_t expected = 5; expected < 8; ++expected) {
        ASSERT(analysis_repeat_insn_search());
        ASSERT_EQ(global_cfg.cur_byte, expected);
    }
    ASSERT(!analysis_repeat_insn_search());
    free_disassembler_buffer();
}

/* --- Feature 6: Data step (Alt-F9) --- */

static void test_data_step_toggle_and_reset(void) {
    const uint8_t raw[16] = {0x90};
    setup_bytes(raw, sizeof(raw));

    ASSERT_EQ(analysis_get_byte_step(), 0);
    analysis_toggle_byte_step();
    ASSERT_EQ(analysis_get_byte_step(), 1);
    ASSERT_STR_EQ(global_cfg.statusmsg, "Search step: 1 byte (data step)");

    analysis_toggle_byte_step();
    ASSERT_EQ(analysis_get_byte_step(), 0);
    ASSERT_STR_EQ(global_cfg.statusmsg, "Search step: 1 instruction");

    /* Alt-F9 in viewer mode toggles data step. */
    editor_dispatch_key(ALT_F9);
    ASSERT_EQ(analysis_get_byte_step(), 1);
    ASSERT_STR_EQ(global_cfg.statusmsg, "Search step: 1 byte (data step)");

    /* Alt-F9 inside F7 search prompt toggles data step without closing prompt. */
    search_open_prompt();
    ASSERT_EQ(global_cfg.search_prompt, 1);
    editor_dispatch_key(ALT_F9);
    ASSERT_EQ(global_cfg.search_prompt, 1);
    ASSERT_EQ(analysis_get_byte_step(), 0);
    ASSERT_STR_EQ(global_cfg.statusmsg, "Search step: 1 instruction");
    editor_dispatch_key(ALT_F9);
    ASSERT_EQ(global_cfg.search_prompt, 1);
    ASSERT_EQ(analysis_get_byte_step(), 1);
    search_keypress('\x1b');
    ASSERT_EQ(global_cfg.search_prompt, 0);

    /* File-state reset returns to instruction-step mode. */
    analysis_reset_file_state();
    ASSERT_EQ(analysis_get_byte_step(), 0);
    free_disassembler_buffer();
}

static void test_data_step_embedded_instruction_search(void) {
    /* mov $0xc3909090, %eax (5 bytes) hides nop / nop / nop / ret starting at offset 1. */
    const uint8_t code[] = {0xb8, 0x90, 0x90, 0x90, 0xc3};
    setup_bytes(code, sizeof(code));
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_64;

    /* Instruction-step mode skips the embedded sequence inside mov's immediate. */
    ASSERT_EQ(analysis_get_byte_step(), 0);
    insnMatchList matches = {0};
    ASSERT(analysis_search_instructions(0, "nop / nop / nop / ret", 0, &matches, NULL, NULL));
    ASSERT_EQ(matches.count, (size_t)0);
    analysis_insn_match_list_free(&matches);

    /* Byte-step mode finds the embedded sequence at offset 1 with next_offset == 2. */
    analysis_set_byte_step(1);
    ASSERT(analysis_search_instructions(0, "nop / nop / nop / ret", 0, &matches, NULL, NULL));
    ASSERT_EQ(matches.count, (size_t)1);
    ASSERT_EQ(matches.items[0].offset, (size_t)1);
    ASSERT_EQ(matches.items[0].end_offset, (size_t)5);
    ASSERT_EQ(matches.items[0].next_offset, (size_t)2);
    ASSERT_EQ(matches.items[0].insn_count, (size_t)4);
    analysis_insn_match_list_free(&matches);

    /* Repeat advances by 1 byte in byte-step mode, finding overlapping embedded matches. */
    global_cfg.search_disasm = 1;
    strcpy(global_cfg.search_input, "nop / nop");
    global_cfg.search_input_length = strlen(global_cfg.search_input);
    ASSERT(analysis_run_insn_search(0, global_cfg.search_input));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)1);
    ASSERT(analysis_repeat_insn_search());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)2);
    ASSERT(!analysis_repeat_insn_search());

    /* Progress callback aborts byte-step instruction search cleanly. */
    abortAfterCtx actx = {.limit_offset = 1, .calls = 0};
    ASSERT(analysis_search_instructions(0, "nop / nop / nop / ret", 0, &matches,
                                        abort_at_offset, &actx));
    ASSERT_EQ(matches.aborted, 1);
    ASSERT_EQ(matches.break_offset, (size_t)1);
    ASSERT_EQ(matches.count, (size_t)0);
    analysis_insn_match_list_free(&matches);

    analysis_set_byte_step(0);
    free_disassembler_buffer();
}

static void test_data_step_embedded_xref(void) {
    /* 0x00..0x04: mov $0x000004e8, %eax (b8 e8 04 00 00) followed by 0x00;
       0x01..0x05: call 0x0a (e8 04 00 00 00, next = 0x06, +0x04 = 0x0a). */
    uint8_t raw[16];
    memset(raw, 0x90, sizeof(raw));
    raw[0x00] = 0xb8;
    raw[0x01] = 0xe8;
    put32_le(raw + 0x02, 0x04);
    raw[0x0a] = 0xc3;

    setup_bytes(raw, sizeof(raw));
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_64;

    /* Instruction-step mode does not see the embedded CALL at offset 1. */
    ASSERT_EQ(analysis_get_byte_step(), 0);
    xrefList list = {0};
    ASSERT(analysis_find_xrefs(0x0a, 0x0a, &list, 0, NULL, NULL));
    for (size_t i = 0; i < list.count; ++i)
        ASSERT(!(list.items[i].offset == 1 && list.items[i].kind == XREF_CALL));
    analysis_xref_list_free(&list);

    /* Byte-step mode finds the embedded XREF_CALL at offset 1. */
    analysis_set_byte_step(1);
    ASSERT(analysis_find_xrefs(0x0a, 0x0a, &list, 0, NULL, NULL));
    int found_embedded_call = 0;
    for (size_t i = 0; i < list.count; ++i) {
        if (list.items[i].offset == 1 && list.items[i].kind == XREF_CALL)
            found_embedded_call = 1;
    }
    ASSERT(found_embedded_call);
    analysis_xref_list_free(&list);

    /* Progress callback aborts byte-step xref scan cleanly. */
    abortAfterCtx actx = {.limit_offset = 1, .calls = 0};
    ASSERT(analysis_find_xrefs(0x0a, 0x0a, &list, 0, abort_at_offset, &actx));
    ASSERT_EQ(list.aborted, 1);
    ASSERT_EQ(list.break_offset, (size_t)1);
    analysis_xref_list_free(&list);

    analysis_set_byte_step(0);
    free_disassembler_buffer();
}

int main(void) {
    printf("test_analysis:\n");
    RUN_TEST(test_go_cursor_raw_32bit_le);
    RUN_TEST(test_go_cursor_elf64_pe32_and_be);
    RUN_TEST(test_xrefs_elf64_call_jmp_rip_and_ptr);
    RUN_TEST(test_xrefs_raw_file);
    RUN_TEST(test_offtbl_raw_and_elf64_resolves_names_and_strings);
    RUN_TEST(test_insn_comment_stripping_and_wildcard_matching);
    RUN_TEST(test_insn_matching_ignores_spacing_and_number_spelling);
    RUN_TEST(test_disasm_sequence_search_matches_gaps_and_validation);
    RUN_TEST(test_progress_early_abort_and_last_break_f7_f10);
    RUN_TEST(test_repeat_continues_after_the_matched_instruction);
    RUN_TEST(test_data_step_toggle_and_reset);
    RUN_TEST(test_data_step_embedded_instruction_search);
    RUN_TEST(test_data_step_embedded_xref);
    TEST_REPORT();
}
