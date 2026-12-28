#include "lhiew/types.h"
#include "test_harness.h"
#include "lhiew/append_buffer.h"
#include "lhiew/block.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/render.h"

#include <limits.h>
#include <stdint.h>
#include <unistd.h>

TEST_PATH(TMP_FILE_A);
TEST_PATH(TMP_FILE_B);

static void teardown(void) {
    free(global_cfg.disassembler_buffer);
    global_cfg.disassembler_buffer = NULL;
    if (global_cfg.fp) {
        fclose(global_cfg.fp);
        global_cfg.fp = NULL;
    }
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    unlink(TMP_FILE_A);
    unlink(TMP_FILE_B);
}

static int write_temp_file(const char *path, const void *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f)
        return 0;
    size_t written = len ? fwrite(data, 1, len, f) : 0;
    int closed = fclose(f);
    return written == len && closed == 0;
}

static void setup_hex_state(size_t nbytes) {
    RESET_GLOBAL_CFG();
    global_cfg.num_bytes = nbytes;
    global_cfg.mode = HEX_MODE;
    editor_resize(10, 80);
}

static void test_empty_file_operations_fail_safely(void) {
    setup_hex_state(0);
    size_t s = 99, e = 99;
    ASSERT(!block_has_selection());
    ASSERT(!block_bounds(&s, &e));
    ASSERT_EQ(s, (size_t)99);
    ASSERT_EQ(e, (size_t)99);
    ASSERT(!block_contains(0));
    ASSERT(!block_toggle_mark());
    ASSERT(!block_has_selection());
    ASSERT(!block_select_all());
    ASSERT(!block_resize_to_cursor());
    ASSERT(!block_goto_start());
    ASSERT(!block_goto_end());
    ASSERT(!block_shift(16));
    ASSERT(!block_shift(-16));
    teardown();
}

static void test_toggle_mark_forward_backward_and_clear(void) {
    setup_hex_state(64);
    size_t s = 0, e = 0;

    /* 1st toggle: anchor at 10 */
    global_cfg.cur_byte = 10;
    ASSERT(block_toggle_mark());
    ASSERT(block_has_selection());
    ASSERT(block_bounds(&s, &e));
    ASSERT_EQ(s, (size_t)10);
    ASSERT_EQ(e, (size_t)10);
    ASSERT(block_contains(10));
    ASSERT(!block_contains(9));
    ASSERT(!block_contains(11));

    /* 2nd toggle: close at 25 */
    global_cfg.cur_byte = 25;
    ASSERT(block_toggle_mark());
    ASSERT(block_bounds(&s, &e));
    ASSERT_EQ(s, (size_t)10);
    ASSERT_EQ(e, (size_t)25);
    ASSERT(block_contains(10));
    ASSERT(block_contains(18));
    ASSERT(block_contains(25));
    ASSERT(!block_contains(26));

    /* 3rd toggle: clear */
    ASSERT(block_toggle_mark());
    ASSERT(!block_has_selection());
    ASSERT(!block_bounds(&s, &e));
    ASSERT(!block_contains(15));

    /* Reverse order: anchor at 30, close at 12 */
    global_cfg.cur_byte = 30;
    ASSERT(block_toggle_mark());
    global_cfg.cur_byte = 12;
    ASSERT(block_toggle_mark());
    ASSERT(block_bounds(&s, &e));
    ASSERT_EQ(s, (size_t)12);
    ASSERT_EQ(e, (size_t)30);

    /* Clear, then test EOF clamping (cur_byte == num_bytes) */
    block_clear();
    global_cfg.cur_byte = 64;
    ASSERT(block_toggle_mark());
    ASSERT(block_bounds(&s, &e));
    ASSERT_EQ(s, (size_t)63);
    ASSERT_EQ(e, (size_t)63);
    teardown();
}

static void test_select_all_and_clear(void) {
    setup_hex_state(40);
    size_t s = 0, e = 0;
    ASSERT(block_select_all());
    ASSERT(block_bounds(&s, &e));
    ASSERT_EQ(s, (size_t)0);
    ASSERT_EQ(e, (size_t)39);
    ASSERT(block_contains(0));
    ASSERT(block_contains(39));
    ASSERT(!block_contains(40));

    /* Next toggle clears a full-file selection */
    ASSERT(block_toggle_mark());
    ASSERT(!block_has_selection());
    teardown();
}

static void test_resize_nearest_bound(void) {
    setup_hex_state(100);
    size_t s = 0, e = 0;

    /* Establish [20, 40] */
    global_cfg.cur_byte = 20;
    ASSERT(block_toggle_mark());
    global_cfg.cur_byte = 40;
    ASSERT(block_toggle_mark());

    /* Cursor before start -> extends start */
    global_cfg.cur_byte = 10;
    ASSERT(block_resize_to_cursor());
    ASSERT(block_bounds(&s, &e));
    ASSERT_EQ(s, (size_t)10);
    ASSERT_EQ(e, (size_t)40);

    /* Cursor after end -> extends end */
    global_cfg.cur_byte = 50;
    ASSERT(block_resize_to_cursor());
    ASSERT(block_bounds(&s, &e));
    ASSERT_EQ(s, (size_t)10);
    ASSERT_EQ(e, (size_t)50);

    /* Cursor inside closer to start -> shrinks start */
    global_cfg.cur_byte = 18;
    ASSERT(block_resize_to_cursor());
    ASSERT(block_bounds(&s, &e));
    ASSERT_EQ(s, (size_t)18);
    ASSERT_EQ(e, (size_t)50);

    /* Cursor inside closer to end -> shrinks end */
    global_cfg.cur_byte = 44;
    ASSERT(block_resize_to_cursor());
    ASSERT(block_bounds(&s, &e));
    ASSERT_EQ(s, (size_t)18);
    ASSERT_EQ(e, (size_t)44);

    /* Exact midpoint tie (31 is 13 from 18 and 13 from 44) -> moves start */
    global_cfg.cur_byte = 31;
    ASSERT(block_resize_to_cursor());
    ASSERT(block_bounds(&s, &e));
    ASSERT_EQ(s, (size_t)31);
    ASSERT_EQ(e, (size_t)44);

    /* Cursor at EOF clamps to num_bytes - 1 */
    global_cfg.cur_byte = 100;
    ASSERT(block_resize_to_cursor());
    ASSERT(block_bounds(&s, &e));
    ASSERT_EQ(s, (size_t)31);
    ASSERT_EQ(e, (size_t)99);
    teardown();
}

static void test_goto_start_and_end(void) {
    setup_hex_state(64);
    global_cfg.cur_byte = 5;
    ASSERT(block_toggle_mark());
    global_cfg.cur_byte = 35;
    ASSERT(block_toggle_mark());

    global_cfg.cur_byte = 0;
    switch_mode();
    ASSERT(block_goto_end());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)35);
    ASSERT_EQ(global_cfg.cy, (size_t)(35 / global_cfg.cur_screencols));
    ASSERT_EQ(global_cfg.cx, (size_t)(35 % global_cfg.cur_screencols));

    ASSERT(block_goto_start());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)5);
    ASSERT_EQ(global_cfg.cy, (size_t)0);
    ASSERT_EQ(global_cfg.cx, (size_t)5);
    teardown();
}

static void test_shift_clamps_and_preserves_length(void) {
    setup_hex_state(48);
    size_t s = 0, e = 0;

    /* Mark [16, 23] (8 bytes) */
    global_cfg.cur_byte = 16;
    ASSERT(block_toggle_mark());
    global_cfg.cur_byte = 23;
    ASSERT(block_toggle_mark());

    /* Shift forward by one row (16) -> [32, 39] */
    ASSERT(block_shift(16));
    ASSERT(block_bounds(&s, &e));
    ASSERT_EQ(s, (size_t)32);
    ASSERT_EQ(e, (size_t)39);

    /* Shift forward by 16 again -> clamps to [40, 47] (length still 8) */
    ASSERT(block_shift(16));
    ASSERT(block_bounds(&s, &e));
    ASSERT_EQ(s, (size_t)40);
    ASSERT_EQ(e, (size_t)47);

    /* Shift backward by 32 -> [8, 15] */
    ASSERT(block_shift(-32));
    ASSERT(block_bounds(&s, &e));
    ASSERT_EQ(s, (size_t)8);
    ASSERT_EQ(e, (size_t)15);

    /* Shift backward by 16 -> clamps to [0, 7] (length still 8) */
    ASSERT(block_shift(-16));
    ASSERT(block_bounds(&s, &e));
    ASSERT_EQ(s, (size_t)0);
    ASSERT_EQ(e, (size_t)7);

    /* Extreme deltas do not overflow or underflow */
    ASSERT(block_shift(PTRDIFF_MAX));
    ASSERT(block_bounds(&s, &e));
    ASSERT_EQ(s, (size_t)40);
    ASSERT_EQ(e, (size_t)47);

    ASSERT(block_shift(PTRDIFF_MIN));
    ASSERT(block_bounds(&s, &e));
    ASSERT_EQ(s, (size_t)0);
    ASSERT_EQ(e, (size_t)7);
    teardown();
}

static void test_open_file_and_init_editor_clear_block(void) {
    const uint8_t data_a[] = "0123456789abcdef";
    const uint8_t data_b[] = "ABCDEFGHIJKLMNOP";
    ASSERT(write_temp_file(TMP_FILE_A, data_a, sizeof(data_a) - 1));
    ASSERT(write_temp_file(TMP_FILE_B, data_b, sizeof(data_b) - 1));

    RESET_GLOBAL_CFG();
    editor_resize(10, 80);
    ASSERT(open_file(TMP_FILE_A));
    global_cfg.cur_byte = 2;
    ASSERT(block_toggle_mark());
    global_cfg.cur_byte = 6;
    ASSERT(block_toggle_mark());
    ASSERT(block_has_selection());

    /* Opening a new file clears block state */
    ASSERT(open_file(TMP_FILE_B));
    ASSERT(!block_has_selection());

    /* init_editor() clears block state */
    ASSERT(block_select_all());
    ASSERT(block_has_selection());
    teardown();
    init_editor(10, 80);
    ASSERT(!block_has_selection());
    teardown();
}

static void test_render_hex_disasm_and_status_bar(void) {
    const uint8_t data[] = {0x90, 0x90, 0x90, 0x90, 0x41, 0x42, 0x43, 0x44};
    ASSERT(write_temp_file(TMP_FILE_A, data, sizeof(data)));

    RESET_GLOBAL_CFG();
    editor_resize(10, 80);
    ASSERT(open_file(TMP_FILE_A));
    global_cfg.mode = HEX_MODE;
    switch_mode();

    /* Mark [2, 5] and place cursor at 3 (inside block) */
    global_cfg.cur_byte = 2;
    ASSERT(block_toggle_mark());
    global_cfg.cur_byte = 5;
    ASSERT(block_toggle_mark());
    global_cfg.cur_byte = 3;
    switch_mode();

    /* Hex row: block-only bytes use \x1b[44;97m, cursor-in-block uses \x1b[1;7;36m */
    append_buffer ab = ABUF_INIT;
    draw_hex_at(&ab, 0, 8, 3);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "\x1b[44;97m90\x1b[m") != NULL);
    ASSERT(strstr(ab.buffer, "\x1b[1;7;36m90\x1b[m") != NULL);
    ASSERT(strstr(ab.buffer, "\x1b[44;97mA\x1b[m") != NULL);
    free_append_buffer(&ab);

    /* NO_CURSOR must not emit block styling (keeps CLI output plain) */
    draw_hex_at(&ab, 0, 8, NO_CURSOR);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "\x1b[") == NULL);
    free_append_buffer(&ab);

    /* Disassembler row: overlapping instruction is highlighted */
    const disassemblerRow insn_in = {.start_byte = 2, .end_byte = 3, .address = 2, .diss_str = "nop"};
    const disassemblerRow insn_out = {.start_byte = 0, .end_byte = 1, .address = 0, .diss_str = "nop"};
    draw_instruction(&ab, &insn_in, 0);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "\x1b[44;97mnop\x1b[m") != NULL);
    free_append_buffer(&ab);

    draw_instruction(&ab, &insn_in, 2);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "\x1b[1;7;36mnop\x1b[m") != NULL);
    free_append_buffer(&ab);

    draw_instruction(&ab, &insn_out, 0);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "\x1b[7mnop\x1b[m") != NULL);
    ASSERT(strstr(ab.buffer, "\x1b[44;97m") == NULL);
    free_append_buffer(&ab);

    /* Status bar includes BLK:4 */
    editor_draw_status_bar(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "BLK:4") != NULL);
    free_append_buffer(&ab);

    teardown();
}

int main(void) {
    test_path(TMP_FILE_A, "block-a.bin");
    test_path(TMP_FILE_B, "block-b.bin");
    printf("test_block:\n");
    RUN_TEST(test_empty_file_operations_fail_safely);
    RUN_TEST(test_toggle_mark_forward_backward_and_clear);
    RUN_TEST(test_select_all_and_clear);
    RUN_TEST(test_resize_nearest_bound);
    RUN_TEST(test_goto_start_and_end);
    RUN_TEST(test_shift_clamps_and_preserves_length);
    RUN_TEST(test_open_file_and_init_editor_clear_block);
    RUN_TEST(test_render_hex_disasm_and_status_bar);
    TEST_REPORT();
}
