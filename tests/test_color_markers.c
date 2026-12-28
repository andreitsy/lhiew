#include "lhiew/types.h"
#include "test_harness.h"
#include "lhiew/append_buffer.h"
#include "lhiew/block.h"
#include "lhiew/color_markers.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

TEST_PATH(TMP_FILE_A);
TEST_PATH(TMP_FILE_A_CM);
TEST_PATH(TMP_FILE_B);
TEST_PATH(TMP_CM_DIRECT);

static void teardown(void) {
    color_markers_clear();
    free(global_cfg.disassembler_buffer);
    global_cfg.disassembler_buffer = NULL;
    if (global_cfg.fp) {
        fclose(global_cfg.fp);
        global_cfg.fp = NULL;
    }
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    unlink(TMP_FILE_A);
    unlink(TMP_FILE_A_CM);
    unlink(TMP_FILE_B);
    unlink(TMP_CM_DIRECT);
}

static int write_file_bytes(const char *path, const void *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f)
        return 0;
    size_t written = len ? fwrite(data, 1, len, f) : 0;
    int closed = fclose(f);
    return written == len && closed == 0;
}

static size_t read_file_bytes(const char *path, uint8_t *buf, size_t cap) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    size_t n = fread(buf, 1, cap, f);
    fclose(f);
    return n;
}

static void setup_hex_state(size_t nbytes) {
    RESET_GLOBAL_CFG();
    color_markers_clear();
    global_cfg.num_bytes = nbytes;
    global_cfg.mode = HEX_MODE;
    editor_resize(10, 80);
}

static void test_add_query_remove_and_overlap(void) {
    setup_hex_state(256);

    /* Reject zero length or zero color */
    ASSERT(!color_markers_add(0, 0, 0x0Cu));
    ASSERT(!color_markers_add(0, 10, 0x00u));
    ASSERT_EQ(color_markers_count(), (size_t)0);

    /* Insert out of order -> stored sorted */
    ASSERT(color_markers_add(40, 10, 0x0Au));
    ASSERT(color_markers_add(10, 10, 0x0Cu));
    ASSERT_EQ(color_markers_count(), (size_t)2);
    ASSERT_EQ(color_markers_get(0)->offset, (uint64_t)10);
    ASSERT_EQ(color_markers_get(0)->length, (uint64_t)10);
    ASSERT_EQ(color_markers_get(0)->color, (uint8_t)0x0Cu);
    ASSERT_EQ(color_markers_get(1)->offset, (uint64_t)40);

    /* Exact boundary queries */
    ASSERT_EQ(color_markers_color_at(9), (uint8_t)0);
    ASSERT_EQ(color_markers_color_at(10), (uint8_t)0x0Cu);
    ASSERT_EQ(color_markers_color_at(19), (uint8_t)0x0Cu);
    ASSERT_EQ(color_markers_color_at(20), (uint8_t)0);
    ASSERT_EQ(color_markers_color_range(5, 10), (uint8_t)0);
    ASSERT_EQ(color_markers_color_range(5, 11), (uint8_t)0x0Cu);
    ASSERT_EQ(color_markers_color_range(19, 25), (uint8_t)0x0Cu);
    ASSERT_EQ(color_markers_color_range(20, 40), (uint8_t)0);

    /* Split interior of [10, 20) with [13, 17) color 0x4F */
    ASSERT(color_markers_add(13, 4, 0x4Fu));
    ASSERT_EQ(color_markers_count(), (size_t)4);
    ASSERT_EQ(color_markers_get(0)->offset, (uint64_t)10);
    ASSERT_EQ(color_markers_get(0)->length, (uint64_t)3);
    ASSERT_EQ(color_markers_get(0)->color, (uint8_t)0x0Cu);
    ASSERT_EQ(color_markers_get(1)->offset, (uint64_t)13);
    ASSERT_EQ(color_markers_get(1)->length, (uint64_t)4);
    ASSERT_EQ(color_markers_get(1)->color, (uint8_t)0x4Fu);
    ASSERT_EQ(color_markers_get(2)->offset, (uint64_t)17);
    ASSERT_EQ(color_markers_get(2)->length, (uint64_t)3);
    ASSERT_EQ(color_markers_get(2)->color, (uint8_t)0x0Cu);

    /* Coalesce adjacent same-color range [20, 25) with [17, 20) */
    ASSERT(color_markers_add(20, 5, 0x0Cu));
    ASSERT_EQ(color_markers_count(), (size_t)4);
    ASSERT_EQ(color_markers_get(2)->offset, (uint64_t)17);
    ASSERT_EQ(color_markers_get(2)->length, (uint64_t)8);

    /* Overwrite across multiple ranges [12, 42) with 0x1F */
    ASSERT(color_markers_add(12, 30, 0x1Fu));
    ASSERT_EQ(color_markers_count(), (size_t)3);
    ASSERT_EQ(color_markers_get(0)->offset, (uint64_t)10);
    ASSERT_EQ(color_markers_get(0)->length, (uint64_t)2);
    ASSERT_EQ(color_markers_get(1)->offset, (uint64_t)12);
    ASSERT_EQ(color_markers_get(1)->length, (uint64_t)30);
    ASSERT_EQ(color_markers_get(1)->color, (uint8_t)0x1Fu);
    ASSERT_EQ(color_markers_get(2)->offset, (uint64_t)42);
    ASSERT_EQ(color_markers_get(2)->length, (uint64_t)8);
    ASSERT_EQ(color_markers_get(2)->color, (uint8_t)0x0Au);

    /* Remove at interior offset */
    ASSERT(!color_markers_remove_at(5));
    ASSERT(color_markers_remove_at(25));
    ASSERT_EQ(color_markers_count(), (size_t)2);
    ASSERT_EQ(color_markers_color_at(25), (uint8_t)0);
    ASSERT_EQ(color_markers_color_at(11), (uint8_t)0x0Cu);
    ASSERT_EQ(color_markers_color_at(45), (uint8_t)0x0Au);

    teardown();
}

static void test_next_and_prev_navigation(void) {
    setup_hex_state(128);
    ASSERT(color_markers_add(16, 4, 0x0Cu));
    ASSERT(color_markers_add(48, 8, 0x0Au));
    ASSERT(color_markers_add(96, 4, 0x0Eu));

    global_cfg.cur_byte = 0;
    switch_mode();

    ASSERT(!color_markers_prev());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);

    ASSERT(color_markers_next());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)16);
    ASSERT_EQ(global_cfg.cy, (size_t)(16 / global_cfg.cur_screencols));

    ASSERT(color_markers_next());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)48);

    ASSERT(color_markers_next());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)96);

    ASSERT(!color_markers_next());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)96);

    /* Step backward */
    ASSERT(color_markers_prev());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)48);

    ASSERT(color_markers_prev());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)16);

    ASSERT(!color_markers_prev());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)16);

    teardown();
}

static void test_cmarkers_roundtrip_and_splitting(void) {
    setup_hex_state(256);

    /* Include a 64-bit offset and a range longer than 24-bit max (0xFFFFFF) */
    uint64_t big_off = 0x0000000100001234ULL;
    uint64_t long_len = (uint64_t)COLOR_MARKER_MAX_LEN + 16u;
    ASSERT(color_markers_add(0x20u, 0x15u, 0x4Fu));
    ASSERT(color_markers_add(big_off, long_len, 0x1Eu));

    ASSERT(color_markers_save(TMP_CM_DIRECT));

    /* Inspect exact binary format on disk: 16-byte header + 3 * 12-byte records */
    uint8_t raw[128];
    size_t n = read_file_bytes(TMP_CM_DIRECT, raw, sizeof(raw));
    ASSERT_EQ(n, (size_t)(16 + 3 * 12));

    /* Header: "HiewCMarkers\0", 0x00, 0x08, 0x32 */
    ASSERT_EQ(memcmp(raw, "HiewCMarkers\0", 13), 0);
    ASSERT_EQ(raw[13], (uint8_t)0x00u);
    ASSERT_EQ(raw[14], (uint8_t)0x08u);
    ASSERT_EQ(raw[15], (uint8_t)0x32u);

    /* Record 0: offset 0x20, color 0x4F, len 0x15 */
    ASSERT_EQ(raw[16], (uint8_t)0x20u);
    ASSERT_EQ(raw[24], (uint8_t)0x4Fu);
    ASSERT_EQ(raw[25], (uint8_t)0x15u);
    ASSERT_EQ(raw[26], (uint8_t)0x00u);
    ASSERT_EQ(raw[27], (uint8_t)0x00u);

    /* Record 1: first chunk of big_off (len 0xFFFFFF) */
    ASSERT_EQ(raw[28], (uint8_t)0x34u);
    ASSERT_EQ(raw[29], (uint8_t)0x12u);
    ASSERT_EQ(raw[32], (uint8_t)0x01u);
    ASSERT_EQ(raw[36], (uint8_t)0x1Eu);
    ASSERT_EQ(raw[37], (uint8_t)0xFFu);
    ASSERT_EQ(raw[38], (uint8_t)0xFFu);
    ASSERT_EQ(raw[39], (uint8_t)0xFFu);

    /* Record 2: remainder chunk (len 16) */
    ASSERT_EQ(raw[48], (uint8_t)0x1Eu);
    ASSERT_EQ(raw[49], (uint8_t)16u);
    ASSERT_EQ(raw[50], (uint8_t)0u);
    ASSERT_EQ(raw[51], (uint8_t)0u);

    /* Clear and reload -> split chunks coalesce back into 2 ranges */
    color_markers_clear();
    ASSERT_EQ(color_markers_count(), (size_t)0);
    ASSERT(color_markers_load(TMP_CM_DIRECT));
    ASSERT_EQ(color_markers_count(), (size_t)2);
    ASSERT_EQ(color_markers_get(0)->offset, (uint64_t)0x20u);
    ASSERT_EQ(color_markers_get(0)->length, (uint64_t)0x15u);
    ASSERT_EQ(color_markers_get(0)->color, (uint8_t)0x4Fu);
    ASSERT_EQ(color_markers_get(1)->offset, big_off);
    ASSERT_EQ(color_markers_get(1)->length, long_len);
    ASSERT_EQ(color_markers_get(1)->color, (uint8_t)0x1Eu);

    teardown();
}

static void test_cmarkers_malformed_and_truncated_rejected(void) {
    setup_hex_state(64);
    ASSERT(color_markers_add(4, 4, 0x0Cu));

    /* 1. Truncated header (< 16 bytes) */
    const uint8_t short_hdr[] = "HiewCMarkers";
    ASSERT(write_file_bytes(TMP_CM_DIRECT, short_hdr, sizeof(short_hdr) - 1));
    ASSERT(!color_markers_load(TMP_CM_DIRECT));
    ASSERT_EQ(color_markers_count(), (size_t)1);

    /* 2. Bad magic */
    uint8_t bad_magic[16] = {
        'X','i','e','w','C','M','a','r','k','e','r','s',0,0,0x08,0x32
    };
    ASSERT(write_file_bytes(TMP_CM_DIRECT, bad_magic, sizeof(bad_magic)));
    ASSERT(!color_markers_load(TMP_CM_DIRECT));
    ASSERT_EQ(color_markers_count(), (size_t)1);

    /* 3. Bad version */
    uint8_t bad_ver[16] = {
        'H','i','e','w','C','M','a','r','k','e','r','s',0,0,0x09,0x00
    };
    ASSERT(write_file_bytes(TMP_CM_DIRECT, bad_ver, sizeof(bad_ver)));
    ASSERT(!color_markers_load(TMP_CM_DIRECT));

    /* 4. Truncated trailing record (16 + 7 bytes) */
    uint8_t trunc_rec[23] = {
        'H','i','e','w','C','M','a','r','k','e','r','s',0,0,0x08,0x32,
        1,2,3,4,5,6,7
    };
    ASSERT(write_file_bytes(TMP_CM_DIRECT, trunc_rec, sizeof(trunc_rec)));
    ASSERT(!color_markers_load(TMP_CM_DIRECT));

    /* 5. Zero-length record */
    uint8_t zero_len[28] = {
        'H','i','e','w','C','M','a','r','k','e','r','s',0,0,0x08,0x32,
        0,0,0,0,0,0,0,0, 0x0C, 0,0,0
    };
    ASSERT(write_file_bytes(TMP_CM_DIRECT, zero_len, sizeof(zero_len)));
    ASSERT(!color_markers_load(TMP_CM_DIRECT));

    /* 6. Zero-color record */
    uint8_t zero_col[28] = {
        'H','i','e','w','C','M','a','r','k','e','r','s',0,0,0x08,0x32,
        0,0,0,0,0,0,0,0, 0x00, 4,0,0
    };
    ASSERT(write_file_bytes(TMP_CM_DIRECT, zero_col, sizeof(zero_col)));
    ASSERT(!color_markers_load(TMP_CM_DIRECT));

    /* Existing marker was preserved through all failed loads */
    ASSERT_EQ(color_markers_count(), (size_t)1);
    ASSERT_EQ(color_markers_color_at(5), (uint8_t)0x0Cu);

    teardown();
}

static void test_open_file_autoloads_and_clears(void) {
    const uint8_t data[] = "0123456789abcdef";
    ASSERT(write_file_bytes(TMP_FILE_A, data, sizeof(data) - 1));
    ASSERT(write_file_bytes(TMP_FILE_B, data, sizeof(data) - 1));

    setup_hex_state(16);
    ASSERT(color_markers_add(2, 5, 0x2Fu));
    ASSERT(color_markers_save(TMP_FILE_A_CM));
    color_markers_clear();
    ASSERT_EQ(color_markers_count(), (size_t)0);

    /* open_file(TMP_FILE_A) auto-loads TMP_FILE_A.cmarkers */
    ASSERT(open_file(TMP_FILE_A));
    ASSERT_EQ(color_markers_count(), (size_t)1);
    ASSERT_EQ(color_markers_color_at(4), (uint8_t)0x2Fu);

    /* open_file(TMP_FILE_B) clears markers when no .cmarkers exists */
    ASSERT(open_file(TMP_FILE_B));
    ASSERT_EQ(color_markers_count(), (size_t)0);

    teardown();
}

static void test_render_hex_disasm_and_no_cursor(void) {
    const uint8_t data[] = {0x90, 0x90, 0x90, 0x90, 0x41, 0x42, 0x43, 0x44};
    ASSERT(write_file_bytes(TMP_FILE_A, data, sizeof(data)));

    RESET_GLOBAL_CFG();
    color_markers_clear();
    editor_resize(10, 80);
    ASSERT(open_file(TMP_FILE_A));
    global_cfg.mode = HEX_MODE;
    switch_mode();

    /* Mark [2, 6) with 0x0C (Bright Red -> \x1b[91m) */
    ASSERT(color_markers_add(2, 4, 0x0Cu));
    char expected_sgr[24];
    ASSERT_GT(color_markers_ansi(0x0Cu, expected_sgr, sizeof(expected_sgr)), (size_t)0);
    ASSERT_STR_EQ(expected_sgr, "\x1b[91m");

    /* Hex row with cursor at 3: byte 2 gets \x1b[91m, byte 3 gets cursor \x1b[7m */
    append_buffer ab = ABUF_INIT;
    draw_hex_at(&ab, 0, 8, 3);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "\x1b[91m90\x1b[m") != NULL);
    ASSERT(strstr(ab.buffer, "\x1b[7m90\x1b[m") != NULL);
    ASSERT(strstr(ab.buffer, "\x1b[91mA\x1b[m") != NULL);
    free_append_buffer(&ab);

    /* Active block overrides color marker */
    global_cfg.cur_byte = 2;
    ASSERT(block_toggle_mark());
    global_cfg.cur_byte = 2;
    ASSERT(block_toggle_mark());
    draw_hex_at(&ab, 0, 8, 0);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "\x1b[44;97m90\x1b[m") != NULL);
    free_append_buffer(&ab);
    block_clear();

    /* NO_CURSOR must emit zero ANSI escapes (CLI stays plain) */
    draw_hex_at(&ab, 0, 8, NO_CURSOR);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "\x1b[") == NULL);
    free_append_buffer(&ab);

    /* Disassembler row overlapping [2, 6) gets \x1b[91m when not cursor */
    const disassemblerRow insn_marked = { .start_byte = 2, .end_byte = 3, .address = 2, .diss_str = "nop" };
    const disassemblerRow insn_plain  = { .start_byte = 0, .end_byte = 1, .address = 0, .diss_str = "nop" };
    draw_instruction(&ab, &insn_marked, 0);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "\x1b[91mnop\x1b[m") != NULL);
    free_append_buffer(&ab);

    /* Cursor takes precedence over color marker in disassembly */
    draw_instruction(&ab, &insn_marked, 2);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "\x1b[7mnop\x1b[m") != NULL);
    ASSERT(strstr(ab.buffer, "\x1b[91m") == NULL);
    free_append_buffer(&ab);

    /* Unmarked instruction has no marker color */
    draw_instruction(&ab, &insn_plain, 5);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "\x1b[") == NULL);
    free_append_buffer(&ab);

    /* NO_CURSOR in disassembly emits no ANSI escapes */
    draw_instruction(&ab, &insn_marked, NO_CURSOR);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "\x1b[") == NULL);
    free_append_buffer(&ab);

    teardown();
}

static void test_picker_and_interactive_actions(void) {
    setup_hex_state(64);

    /* Mark block [4, 7] and open picker via Alt-M handler */
    global_cfg.cur_byte = 4;
    ASSERT(block_toggle_mark());
    global_cfg.cur_byte = 7;
    ASSERT(block_toggle_mark());

    color_markers_toggle_or_pick();
    ASSERT(global_cfg.color_picker);
    ASSERT_EQ(global_cfg.color_picker_choice, (size_t)0);

    /* Navigate with arrows and draw picker at normal & minimal terminal size */
    color_picker_keypress(ARROW_DOWN);
    ASSERT_EQ(global_cfg.color_picker_choice, (size_t)1);
    color_picker_keypress(ARROW_RIGHT);
    ASSERT_EQ(global_cfg.color_picker_choice, (size_t)2);
    color_picker_keypress(ARROW_LEFT);
    ASSERT_EQ(global_cfg.color_picker_choice, (size_t)1);

    append_buffer ab = ABUF_INIT;
    color_picker_draw(&ab);
    ASSERT_GT(ab.len, (size_t)0);
    free_append_buffer(&ab);

    editor_resize(SCREENROWS_MIN, SCREENCOLS_MIN);
    color_picker_draw(&ab);
    ASSERT_GT(ab.len, (size_t)0);
    free_append_buffer(&ab);
    editor_resize(10, 80);

    /* Enter applies color and clears block */
    color_picker_keypress('\r');
    ASSERT(!global_cfg.color_picker);
    ASSERT(!block_has_selection());
    ASSERT_EQ(color_markers_count(), (size_t)1);
    ASSERT_NE(color_markers_color_at(5), (uint8_t)0);

    /* Alt-M on marked byte with no active block removes the marker */
    global_cfg.cur_byte = 5;
    color_markers_toggle_or_pick();
    ASSERT(!global_cfg.color_picker);
    ASSERT_EQ(color_markers_count(), (size_t)0);

    /* Shift-Alt-M assigns rotating colors immediately */
    global_cfg.cur_byte = 10;
    ASSERT(block_toggle_mark());
    global_cfg.cur_byte = 12;
    ASSERT(block_toggle_mark());
    color_markers_assign_random();
    uint8_t first_color = color_markers_color_at(10);
    ASSERT_NE(first_color, (uint8_t)0);
    ASSERT(!block_has_selection());

    global_cfg.cur_byte = 20;
    ASSERT(block_toggle_mark());
    global_cfg.cur_byte = 22;
    ASSERT(block_toggle_mark());
    color_markers_assign_random();
    uint8_t second_color = color_markers_color_at(20);
    ASSERT_NE(second_color, (uint8_t)0);
    ASSERT_NE(second_color, first_color);

    teardown();
}

static void test_damaged_sidecar_is_reported_and_kept(void) {
    const char damaged[] = "HiewCMarkers but not really";
    ASSERT(write_file_bytes(TMP_FILE_A, "0123456789", 10));
    ASSERT(write_file_bytes(TMP_FILE_A_CM, damaged, sizeof(damaged)));
    RESET_GLOBAL_CFG();
    editor_resize(10, 80);
    ASSERT(open_file(TMP_FILE_A));
    ASSERT(strstr(global_cfg.statusmsg, "Cannot read color markers") != NULL);
    ASSERT(color_markers_add(2, 1, 0x0C));
    global_cfg.cur_byte = 2;
    ASSERT(!color_markers_save(NULL));
    color_markers_toggle_or_pick();
    ASSERT_EQ(color_markers_count(), 0u);
    ASSERT(strstr(global_cfg.statusmsg, "not saved") != NULL);
    char kept[sizeof(damaged)];
    FILE *f = fopen(TMP_FILE_A_CM, "rb");
    ASSERT(f != NULL);
    ASSERT_EQ(fread(kept, 1, sizeof(kept), f), sizeof(kept));
    fclose(f);
    ASSERT_EQ(memcmp(kept, damaged, sizeof(kept)), 0);
    teardown();
}

int main(void) {
    test_path(TMP_FILE_A, "cm-a.bin");
    test_path(TMP_FILE_A_CM, "cm-a.bin.cmarkers");
    test_path(TMP_FILE_B, "cm-b.bin");
    test_path(TMP_CM_DIRECT, "cm-direct.cmarkers");
    printf("test_color_markers:\n");
    RUN_TEST(test_add_query_remove_and_overlap);
    RUN_TEST(test_next_and_prev_navigation);
    RUN_TEST(test_cmarkers_roundtrip_and_splitting);
    RUN_TEST(test_cmarkers_malformed_and_truncated_rejected);
    RUN_TEST(test_open_file_autoloads_and_clears);
    RUN_TEST(test_render_hex_disasm_and_no_cursor);
    RUN_TEST(test_picker_and_interactive_actions);
    RUN_TEST(test_damaged_sidecar_is_reported_and_kept);
    TEST_REPORT();
}
