#include "lhiew/types.h"
#include "test_harness.h"
#include "test_bytes.h"
#include "lhiew/addressing.h"
#include "lhiew/append_buffer.h"
#include "lhiew/architecture.h"
#include "lhiew/disassembler.h"
#include "lhiew/editor.h"
#include "lhiew/input.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"

static void test_switch_mode_text(void) {
    RESET_GLOBAL_CFG();
    global_cfg.screencols = 80;
    global_cfg.cur_screencols = 80;
    global_cfg.num_bytes = 320;
    global_cfg.cur_byte = 85;
    global_cfg.mode = TEXT_MODE;

    switch_mode();

    ASSERT_EQ(global_cfg.cur_screencols, (size_t)80);
    ASSERT_EQ(global_cfg.cy, (size_t)1);   /* 85/80 = 1 */
    ASSERT_EQ(global_cfg.cx, (size_t)5);   /* 85%80 = 5 */
    ASSERT_EQ(global_cfg.numrows, (size_t)5); /* 320/80+1 = 5 */
}

static void test_switch_mode_hex(void) {
    RESET_GLOBAL_CFG();
    global_cfg.screencols = 80;
    global_cfg.cur_screencols = 80;
    global_cfg.num_bytes = 256;
    global_cfg.cur_byte = 33;
    global_cfg.mode = HEX_MODE;

    switch_mode();

    /* An 80-column terminal fits sixteen hex bytes, offsets and ASCII. */
    ASSERT_EQ(global_cfg.cur_screencols, (size_t)16);
    ASSERT_EQ(global_cfg.cy, (size_t)2);   /* 33/16 = 2 */
    ASSERT_EQ(global_cfg.cx, (size_t)1);   /* 33%16 = 1 */
    ASSERT_EQ(global_cfg.numrows, (size_t)17); /* 256/16+1 = 17 */
}

static void test_switch_mode_disassembler(void) {
    RESET_GLOBAL_CFG();
    global_cfg.screencols = 80;
    global_cfg.cur_screencols = 16;
    global_cfg.num_bytes = 100;
    global_cfg.cur_byte = 10;
    global_cfg.mode = DISASSEMBLER_MODE;

    switch_mode();

    ASSERT_EQ(global_cfg.cur_screencols, (size_t)80);
    ASSERT_EQ(global_cfg.cy, (size_t)0);   /* 10/80 = 0 */
    ASSERT_EQ(global_cfg.cx, (size_t)10);  /* 10%80 = 10 */
}

static void test_switch_mode_preserves_cur_byte(void) {
    RESET_GLOBAL_CFG();
    global_cfg.screencols = 80;
    global_cfg.num_bytes = 1000;
    global_cfg.cur_byte = 500;

    global_cfg.mode = TEXT_MODE;
    switch_mode();
    size_t reconstructed = global_cfg.cy * global_cfg.cur_screencols + global_cfg.cx;
    ASSERT_EQ(reconstructed, (size_t)500);

    global_cfg.mode = HEX_MODE;
    switch_mode();
    reconstructed = global_cfg.cy * global_cfg.cur_screencols + global_cfg.cx;
    ASSERT_EQ(reconstructed, (size_t)500);
}

static void test_resize_preserves_position_and_reflows(void) {
    RESET_GLOBAL_CFG();
    global_cfg.num_bytes = 1000;
    global_cfg.cur_byte = 517;
    editor_resize(24, 80);
    ASSERT_EQ(global_cfg.screenrows, (size_t)22);
    ASSERT_EQ(global_cfg.cur_screencols, (size_t)80);
    ASSERT_EQ(global_cfg.window_too_small, 0);

    editor_resize(8, 31);
    ASSERT_EQ(global_cfg.terminal_rows, (size_t)8);
    ASSERT_EQ(global_cfg.screenrows, (size_t)6);
    ASSERT_EQ(global_cfg.screencols, (size_t)31);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)517);
    ASSERT_EQ(global_cfg.cy, (size_t)16);
    ASSERT_EQ(global_cfg.cx, (size_t)21);

    editor_resize(50, 160);
    ASSERT_EQ(global_cfg.screenrows, (size_t)48);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)517);
    ASSERT_EQ(global_cfg.cy, (size_t)3);
    ASSERT_EQ(global_cfg.cx, (size_t)37);
    /* Rows added after shrinking must not contain old decoded instructions. */
    ASSERT_EQ(global_cfg.disassembler_buffer[47].end_byte, (size_t)0);
    free(global_cfg.disassembler_buffer);
}

static void test_resize_too_small_and_recovery(void) {
    RESET_GLOBAL_CFG();
    global_cfg.num_bytes = 100;
    global_cfg.cur_byte = 91;
    editor_resize(5, 24);
    ASSERT_EQ(global_cfg.window_too_small, 0);
    ASSERT_EQ(global_cfg.screenrows, (size_t)3);
    editor_resize(4, 24);
    ASSERT_EQ(global_cfg.window_too_small, 1);
    editor_resize(5, 23);
    ASSERT_EQ(global_cfg.window_too_small, 1);
    editor_resize(1, 1);
    ASSERT_EQ(global_cfg.screenrows, (size_t)0);
    ASSERT_EQ(global_cfg.disassembler_buffer, NULL);
    editor_resize(0, 0);
    ASSERT_EQ(global_cfg.window_too_small, 1);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)91);
    ASSERT_GT(global_cfg.cur_screencols, (size_t)0);
    editor_resize(5, 24);
    ASSERT_EQ(global_cfg.window_too_small, 0);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)91);
    ASSERT_EQ(global_cfg.cy * global_cfg.cur_screencols + global_cfg.cx, (size_t)91);
    free(global_cfg.disassembler_buffer);
}

static void test_hex_width_fits_terminal(void) {
    const size_t widths[] = {24, 31, 40, 60, 80, 120, 256};
    RESET_GLOBAL_CFG();
    global_cfg.mode = HEX_MODE;
    global_cfg.num_bytes = 1000;
    global_cfg.cur_byte = 99;
    for (size_t i = 0; i < sizeof(widths) / sizeof(widths[0]); i++) {
        editor_resize(12, widths[i]);
        ASSERT(global_cfg.cur_screencols * 4 + editor_offset_width() + 5 <= widths[i]);
        ASSERT_EQ(global_cfg.cur_byte, (size_t)99);
        ASSERT_EQ(global_cfg.cy * global_cfg.cur_screencols + global_cfg.cx, (size_t)99);
    }
    ASSERT_GT(global_cfg.cur_screencols, (size_t)16);
    free(global_cfg.disassembler_buffer);
}

static void test_switch_mode_clamps_cursor_and_scroll_without_overflow(void) {
    RESET_GLOBAL_CFG();
    global_cfg.num_bytes = 100;
    global_cfg.cur_byte = SIZE_MAX;
    global_cfg.rowoff = SIZE_MAX;
    global_cfg.cur_screencols = 80;
    global_cfg.screencols = 24;
    switch_mode();
    ASSERT_EQ(global_cfg.cur_byte, (size_t)100);
    ASSERT_EQ(global_cfg.cy, (size_t)4);
    ASSERT_EQ(global_cfg.cx, (size_t)4);
    ASSERT_EQ(global_cfg.rowoff, (size_t)4);

    global_cfg.num_bytes = SIZE_MAX;
    global_cfg.cur_byte = SIZE_MAX;
    global_cfg.screencols = 0;
    switch_mode();
    ASSERT_EQ(global_cfg.cur_screencols, (size_t)1);
    ASSERT_EQ(global_cfg.numrows, SIZE_MAX);
    ASSERT_EQ(global_cfg.cy, SIZE_MAX);
    ASSERT_EQ(global_cfg.cx, (size_t)0);

    global_cfg.num_bytes = 0;
    switch_mode();
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);
    ASSERT_EQ(global_cfg.numrows, (size_t)0);
    ASSERT_EQ(global_cfg.cy, (size_t)0);
    ASSERT_EQ(global_cfg.cx, (size_t)0);
}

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

static void make_elf64_va(uint8_t data[256]) {
    memset(data, 0, 256);
    memcpy(data, "\x7f" "ELF", 4);
    data[4] = 2; /* ELFCLASS64 */
    data[5] = 1; /* ELFDATA2LSB */
    data[6] = 1; /* EV_CURRENT */
    put16_le(data + 16, 2);   /* ET_EXEC */
    put16_le(data + 18, 62);  /* EM_X86_64 */
    put32_le(data + 20, 1);
    put64_le(data + 24, 0x400078); /* e_entry */
    put64_le(data + 32, 64);       /* e_phoff */
    put16_le(data + 52, 64);       /* e_ehsize */
    put16_le(data + 54, 56);       /* e_phentsize */
    put16_le(data + 56, 1);        /* e_phnum */
    /* PT_LOAD at offset 0x78 -> VA 0x400078, size 0x40 */
    put32_le(data + 64, 1);
    put32_le(data + 68, 5);        /* PF_R | PF_X */
    put64_le(data + 72, 0x78);     /* p_offset */
    put64_le(data + 80, 0x400078); /* p_vaddr */
    put64_le(data + 96, 0x40);     /* p_filesz */
    put64_le(data + 104, 0x40);    /* p_memsz */
    memset(data + 0x78, 0x90, 0x40);
}

static void test_virtual_addresses_toggle_and_reset(void) {
    init_editor(24, 80);
    ASSERT_EQ(editor_virtual_addresses(), 0);

    editor_dispatch_key(ALT_F1);
    ASSERT_EQ(editor_virtual_addresses(), 1);
    ASSERT_STR_EQ(global_cfg.statusmsg, "Gutter: virtual addresses");

    editor_dispatch_key(ALT_F1);
    ASSERT_EQ(editor_virtual_addresses(), 0);
    ASSERT_STR_EQ(global_cfg.statusmsg, "Gutter: file offsets");

    /* Alt-F1 also toggles while in edit mode. */
    global_cfg.editing = 1;
    editor_dispatch_key(ALT_F1);
    ASSERT_EQ(editor_virtual_addresses(), 1);
    ASSERT_STR_EQ(global_cfg.statusmsg, "Gutter: virtual addresses");
    editor_dispatch_key(ALT_F1);
    ASSERT_EQ(editor_virtual_addresses(), 0);
    global_cfg.editing = 0;

    editor_set_virtual_addresses(1);
    ASSERT_EQ(editor_virtual_addresses(), 1);
    free_disassembler_buffer();
    init_editor(24, 80);
    ASSERT_EQ(editor_virtual_addresses(), 0);
    free_disassembler_buffer();
}

static void test_virtual_address_gutter_mapped_elf(void) {
    uint8_t elf[256];
    make_elf64_va(elf);

    init_editor(24, 80);
    view_bytes(elf, sizeof(elf));
    architecture_detect_file();
    global_cfg.cur_byte = 0x78;
    global_cfg.mode = HEX_MODE;
    switch_mode();

    disassemble_block(0x78);
    const disassemblerRow *row = NULL;
    for (size_t i = 0; i < global_cfg.screenrows; ++i) {
        if (global_cfg.disassembler_buffer[i].start_byte == 0x78 &&
            global_cfg.disassembler_buffer[i].end_byte > 0x78) {
            row = &global_cfg.disassembler_buffer[i];
            break;
        }
    }
    ASSERT(row != NULL);

    append_buffer ab = ABUF_INIT;
    draw_hex_at(&ab, 0x78, 16, NO_CURSOR);
    ASSERT(ab.len >= 10 && memcmp(ab.buffer, "00000078  ", 10) == 0);
    free_append_buffer(&ab);

    draw_instruction(&ab, row, NO_CURSOR);
    ASSERT(ab.len >= 10 && memcmp(ab.buffer, "00000078  ", 10) == 0);
    free_append_buffer(&ab);

    editor_dispatch_key(ALT_F1);
    ASSERT_EQ(editor_virtual_addresses(), 1);

    /* editor_format_offset still formats file offsets unchanged. */
    char off_buf[24];
    editor_format_offset(off_buf, sizeof(off_buf), 0x78, 0);
    ASSERT_STR_EQ(off_buf, "00000078");

    draw_hex_at(&ab, 0x78, 16, NO_CURSOR);
    ASSERT(ab.len >= 10 && memcmp(ab.buffer, "00400078  ", 10) == 0);
    free_append_buffer(&ab);

    draw_instruction(&ab, row, NO_CURSOR);
    ASSERT(ab.len >= 10 && memcmp(ab.buffer, "00400078  ", 10) == 0);
    free_append_buffer(&ab);

    editor_dispatch_key(ALT_F1);
    ASSERT_EQ(editor_virtual_addresses(), 0);

    draw_hex_at(&ab, 0x78, 16, NO_CURSOR);
    ASSERT(ab.len >= 10 && memcmp(ab.buffer, "00000078  ", 10) == 0);
    free_append_buffer(&ab);

    free_disassembler_buffer();
    init_editor(24, 80);
    free_disassembler_buffer();
}

static void test_virtual_address_gutter_rebased_64bit_width(void) {
    uint8_t raw[256];
    memset(raw, 0x41, sizeof(raw));

    init_editor(24, 80);
    view_bytes(raw, sizeof(raw));
    architecture_detect_file();
    global_cfg.mode = HEX_MODE;
    switch_mode();

    ASSERT(addressing_rebase("0x140000000", strlen("0x140000000")));
    ASSERT_EQ(editor_offset_width(), (size_t)8);

    char buf[24];
    editor_format_gutter(buf, sizeof(buf), 0);
    ASSERT_STR_EQ(buf, "00000000");

    editor_set_virtual_addresses(1);
    ASSERT_EQ(editor_offset_width(), (size_t)10);
    editor_format_gutter(buf, sizeof(buf), 0);
    ASSERT_STR_EQ(buf, "1'40000000");
    editor_format_gutter(buf, sizeof(buf), 0x10);
    ASSERT_STR_EQ(buf, "1'40000010");
    ASSERT(global_cfg.cur_screencols * 4 + editor_offset_width() + 5 <= global_cfg.screencols);

    /* Narrow terminal (< 80 cols) keeps 8-column gutter unless full_offsets is set. */
    editor_resize(24, 72);
    ASSERT_EQ(editor_offset_width(), (size_t)8);
    editor_format_gutter(buf, sizeof(buf), 0);
    ASSERT_STR_EQ(buf, "40000000");
    ASSERT(global_cfg.cur_screencols * 4 + editor_offset_width() + 5 <= global_cfg.screencols);

    global_cfg.full_offsets = 1;
    switch_mode();
    ASSERT_EQ(editor_offset_width(), (size_t)10);
    editor_format_gutter(buf, sizeof(buf), 0);
    ASSERT_STR_EQ(buf, "1'40000000");
    ASSERT(global_cfg.cur_screencols * 4 + editor_offset_width() + 5 <= global_cfg.screencols);

    free_disassembler_buffer();
    init_editor(24, 80);
    free_disassembler_buffer();
}

int main(void) {
    printf("test_editor:\n");
    RUN_TEST(test_switch_mode_text);
    RUN_TEST(test_switch_mode_hex);
    RUN_TEST(test_switch_mode_disassembler);
    RUN_TEST(test_switch_mode_preserves_cur_byte);
    RUN_TEST(test_resize_preserves_position_and_reflows);
    RUN_TEST(test_resize_too_small_and_recovery);
    RUN_TEST(test_hex_width_fits_terminal);
    RUN_TEST(test_switch_mode_clamps_cursor_and_scroll_without_overflow);
    RUN_TEST(test_virtual_addresses_toggle_and_reset);
    RUN_TEST(test_virtual_address_gutter_mapped_elf);
    RUN_TEST(test_virtual_address_gutter_rebased_64bit_width);
    TEST_REPORT();
}
