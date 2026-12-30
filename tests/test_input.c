#include "lhiew/types.h"
#include "test_harness.h"
#include "test_bytes.h"
#include "lhiew/append_buffer.h"
#include "lhiew/clipboard.h"
#include "lhiew/input.h"
#include "lhiew/disassembler.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"

#include <fcntl.h>

static void setup_text_mode(size_t nbytes, size_t cols) {
    RESET_GLOBAL_CFG();
    global_cfg.num_bytes = nbytes;
    global_cfg.screencols = cols;
    global_cfg.screenrows = 24;
    switch_mode();
}

static void test_move_right(void) {
    setup_text_mode(256, 16);
    editor_move_cursor(ARROW_RIGHT);
    ASSERT_EQ(global_cfg.cx, (size_t)1);
    ASSERT_EQ(global_cfg.cy, (size_t)0);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)1);
}

static void test_move_left_at_origin(void) {
    setup_text_mode(256, 16);
    editor_move_cursor(ARROW_LEFT);
    /* Should stay at 0 */
    ASSERT_EQ(global_cfg.cx, (size_t)0);
    ASSERT_EQ(global_cfg.cy, (size_t)0);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);
}

static void test_move_down(void) {
    setup_text_mode(256, 16);
    editor_move_cursor(ARROW_DOWN);
    ASSERT_EQ(global_cfg.cy, (size_t)1);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)16);
}

static void test_move_up_from_row1(void) {
    setup_text_mode(256, 16);
    global_cfg.cy = 1;
    global_cfg.cur_byte = 16;
    editor_move_cursor(ARROW_UP);
    ASSERT_EQ(global_cfg.cy, (size_t)0);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);
}

static void test_vim_keys(void) {
    setup_text_mode(256, 16);
    editor_move_cursor('l');
    ASSERT_EQ(global_cfg.cur_byte, (size_t)1);
    editor_move_cursor('j');
    ASSERT_EQ(global_cfg.cur_byte, (size_t)17);
    editor_move_cursor('h');
    ASSERT_EQ(global_cfg.cur_byte, (size_t)16);
    editor_move_cursor('k');
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);
}

static void test_move_right_wraps_row(void) {
    setup_text_mode(256, 4);
    global_cfg.cx = 3;
    global_cfg.cy = 0;
    global_cfg.cur_byte = 3;
    editor_move_cursor(ARROW_RIGHT);
    /* Should wrap to next row */
    ASSERT_EQ(global_cfg.cy, (size_t)1);
    ASSERT_EQ(global_cfg.cx, (size_t)0);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)4);
}

static void test_hex_mode_cursor(void) {
    setup_text_mode(256, 80);
    global_cfg.mode = HEX_MODE;
    switch_mode();
    /* At 80 columns the adaptive hex layout fits sixteen bytes per row. */
    ASSERT_EQ(global_cfg.cur_screencols, (size_t)16);

    editor_move_cursor(ARROW_RIGHT);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)1);
    ASSERT_EQ(global_cfg.cx, (size_t)1);

    editor_move_cursor(ARROW_DOWN);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)17);
    ASSERT_EQ(global_cfg.cy, (size_t)1);

}

static void test_ctrl_key_macro(void) {
    ASSERT_EQ(CTRL_KEY('q'), 17);
    ASSERT_EQ(CTRL_KEY('m'), 13);
    ASSERT_EQ(CTRL_KEY('a'), 1);
}

static void test_partial_row_navigation_after_resize(void) {
    setup_text_mode(101, 80);
    global_cfg.cur_byte = 99;
    editor_resize(5, 24);
    editor_move_cursor(ARROW_DOWN);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)101);
    editor_move_cursor(ARROW_RIGHT);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)101);
    editor_move_cursor(ARROW_LEFT);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)100);
    global_cfg.cur_byte = 96;
    switch_mode();
    editor_move_cursor(ARROW_LEFT);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)95);
    ASSERT_EQ(global_cfg.cx, (size_t)23);
    ASSERT_EQ(global_cfg.cy, (size_t)3);
    free(global_cfg.disassembler_buffer);
}

static void test_navigation_pauses_while_too_small(void) {
    setup_text_mode(256, 80);
    global_cfg.cur_byte = 45;
    editor_resize(2, 10);
    editor_move_cursor(ARROW_DOWN);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)45);
    editor_resize(8, 40);
    editor_move_cursor(ARROW_RIGHT);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)46);
    free(global_cfg.disassembler_buffer);
}

static void test_disassembler_navigation_after_resize_and_eof(void) {
    /* push %rbp; mov %rsp, %rbp; nop; ret */
    uint8_t code[] = {0x55, 0x48, 0x89, 0xe5, 0x90, 0xc3};
    RESET_GLOBAL_CFG();
    view_bytes(code, sizeof(code));
    global_cfg.mode = DISASSEMBLER_MODE;
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_64;
    editor_resize(24, 80);
    editor_move_cursor(ARROW_DOWN);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)1);
    editor_move_cursor(ARROW_RIGHT);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)2);
    editor_resize(5, 24);
    editor_move_cursor(ARROW_DOWN);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)4);
    editor_move_cursor(ARROW_DOWN);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)5);
    editor_move_cursor(ARROW_DOWN);
    ASSERT_EQ(global_cfg.cur_byte, sizeof(code));
    editor_move_cursor(ARROW_RIGHT);
    editor_move_cursor(ARROW_DOWN);
    ASSERT_EQ(global_cfg.cur_byte, sizeof(code));
    editor_move_cursor(ARROW_LEFT);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)5);
    editor_move_cursor(ARROW_UP);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)4);
    free(global_cfg.disassembler_buffer);
}

static void setup_disassembler_mode(uint8_t *code, size_t length, size_t rows) {
    RESET_GLOBAL_CFG();
    view_bytes(code, length);
    global_cfg.mode = DISASSEMBLER_MODE;
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_64;
    editor_resize(rows + 2, 80);
}

static void test_disassembler_pages_from_centered_selection(void) {
    uint8_t code[100];
    memset(code, 0x90, sizeof(code));
    setup_disassembler_mode(code, sizeof(code), 10);
    global_cfg.cur_byte = 50;

    editor_move_cursor(PAGE_DOWN);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)60);
    ASSERT_EQ(global_cfg.disassembler_buffer[5].start_byte, (size_t)60);
    editor_move_cursor(PAGE_UP);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)50);
    ASSERT_EQ(global_cfg.disassembler_buffer[5].start_byte, (size_t)50);

    editor_resize(7, 80);
    editor_move_cursor(PAGE_DOWN);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)55);
    ASSERT_EQ(global_cfg.disassembler_buffer[2].start_byte, (size_t)55);
    editor_move_cursor(PAGE_UP);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)50);
    free_disassembler_buffer();
}

static void test_disassembler_pages_count_variable_length_instructions(void) {
    /* mov $0x12345678, %eax; add $1, %eax; xor %ebx, %ebx; nop */
    const uint8_t sequence[] = {
        0xB8, 0x78, 0x56, 0x34, 0x12, 0x83, 0xC0, 0x01, 0x31, 0xDB, 0x90
    };
    uint8_t code[sizeof(sequence) * 8];
    for (size_t i = 0; i < 8; ++i)
        memcpy(code + i * sizeof(sequence), sequence, sizeof(sequence));
    setup_disassembler_mode(code, sizeof(code), 5);

    /* Instruction 9, byte 1 -> instruction 14, byte 1, and back. */
    global_cfg.cur_byte = 28;
    editor_move_cursor(PAGE_DOWN);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)42);
    ASSERT_EQ(global_cfg.disassembler_buffer[2].start_byte, (size_t)41);
    editor_move_cursor(PAGE_UP);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)28);

    /* Clamp an offset inside a long instruction to the shorter destination. */
    global_cfg.cur_byte = 26;
    editor_move_cursor(PAGE_DOWN);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)40);
    ASSERT_EQ(global_cfg.disassembler_buffer[2].start_byte, (size_t)38);
    free_disassembler_buffer();
}

static void test_disassembler_pages_clamp_at_file_boundaries(void) {
    uint8_t code[25];
    memset(code, 0x90, sizeof(code));
    setup_disassembler_mode(code, sizeof(code), 10);

    editor_move_cursor(PAGE_UP);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);
    global_cfg.cur_byte = 4;
    editor_move_cursor(PAGE_UP);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);
    global_cfg.cur_byte = 20;
    editor_move_cursor(PAGE_DOWN);
    ASSERT_EQ(global_cfg.cur_byte, sizeof(code));
    editor_move_cursor(PAGE_DOWN);
    ASSERT_EQ(global_cfg.cur_byte, sizeof(code));
    editor_move_cursor(PAGE_UP);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)15);
    editor_move_cursor(PAGE_UP);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)5);
    editor_move_cursor(PAGE_UP);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);
    free_disassembler_buffer();
}

static void test_disassembler_pages_with_invalid_bytes_and_empty_file(void) {
    uint8_t code[] = {0x06, 0x90, 0xE8};
    setup_disassembler_mode(code, sizeof(code), 3);
    editor_move_cursor(PAGE_DOWN);
    ASSERT_EQ(global_cfg.cur_byte, sizeof(code));
    editor_move_cursor(PAGE_UP);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);
    free_disassembler_buffer();

    setup_disassembler_mode(NULL, 0, 3);
    editor_move_cursor(PAGE_DOWN);
    editor_move_cursor(PAGE_UP);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);
    free_disassembler_buffer();
}

static void test_disassembler_pages_pause_while_too_small(void) {
    uint8_t code[50];
    memset(code, 0x90, sizeof(code));
    setup_disassembler_mode(code, sizeof(code), 5);
    global_cfg.cur_byte = 20;
    editor_resize(2, 10);
    editor_move_cursor(PAGE_DOWN);
    editor_move_cursor(PAGE_UP);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)20);
    editor_resize(5, 24);
    editor_move_cursor(PAGE_DOWN);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)23);
    free_disassembler_buffer();
}

static void test_text_and_hex_pages_preserve_existing_distances(void) {
    setup_text_mode(1000, 80);
    editor_resize(7, 80);
    editor_move_cursor(PAGE_DOWN);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)400);
    editor_move_cursor(PAGE_UP);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);
    global_cfg.mode = HEX_MODE;
    switch_mode();
    editor_move_cursor(PAGE_DOWN);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)80);
    editor_move_cursor(PAGE_UP);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);
    free_disassembler_buffer();
}

static void test_prompt_editing_respects_capacity_and_controls(void) {
    char text[4] = "";
    size_t length = 0;
    ASSERT_EQ(editor_prompt_key(text, &length, sizeof(text), 127), 1);
    ASSERT_EQ(length, (size_t)0);
    for (int key = 'a'; key <= 'c'; ++key)
        ASSERT_EQ(editor_prompt_key(text, &length, sizeof(text), key), 1);
    ASSERT_EQ(editor_prompt_key(text, &length, sizeof(text), 'd'), -1);
    ASSERT_EQ(length, (size_t)3);
    ASSERT_STR_EQ(text, "abc");
    ASSERT_EQ(editor_prompt_key(text, &length, sizeof(text), '\x1b'), 0);
    ASSERT_EQ(editor_prompt_key(text, &length, sizeof(text), ARROW_LEFT), 0);
    ASSERT_EQ(editor_prompt_key(text, &length, sizeof(text), 0xff), 0);
    ASSERT_STR_EQ(text, "abc");
    ASSERT_EQ(editor_prompt_key(text, &length, sizeof(text), CTRL_KEY('h')), 1);
    ASSERT_STR_EQ(text, "ab");
    ASSERT_EQ(editor_prompt_key(text, &length, sizeof(text), CTRL_KEY('u')), 1);
    ASSERT_EQ(length, (size_t)0);
    ASSERT_STR_EQ(text, "");
    ASSERT_EQ(editor_prompt_key(text, &length, 1, 'x'), -1);
    ASSERT_EQ(editor_prompt_key(NULL, &length, 0, CTRL_KEY('u')), 0);
}

static void test_menu_navigation_clamps_empty_stale_and_huge_choices(void) {
    RESET_GLOBAL_CFG();
    global_cfg.screenrows = 5;
    ASSERT_EQ(editor_menu_choice(SIZE_MAX, 0, PAGE_DOWN), (size_t)0);
    ASSERT_EQ(editor_menu_choice(SIZE_MAX, 10, ARROW_DOWN), (size_t)9);
    ASSERT_EQ(editor_menu_choice(0, 10, ARROW_UP), (size_t)0);
    ASSERT_EQ(editor_menu_choice(2, 10, PAGE_UP), (size_t)0);
    ASSERT_EQ(editor_menu_choice(2, 10, PAGE_DOWN), (size_t)6);
    ASSERT_EQ(editor_menu_choice(8, 10, PAGE_DOWN), (size_t)9);
    ASSERT_EQ(editor_menu_choice(5, 10, HOME_KEY), (size_t)0);
    ASSERT_EQ(editor_menu_choice(5, 10, END_KEY), (size_t)9);
    global_cfg.screenrows = SIZE_MAX;
    ASSERT_EQ(editor_menu_choice(SIZE_MAX - 2, SIZE_MAX, PAGE_DOWN), SIZE_MAX - 1);
    ASSERT_EQ(editor_menu_choice(SIZE_MAX, SIZE_MAX, ARROW_DOWN), SIZE_MAX - 1);
    global_cfg.screenrows = 0;
    ASSERT_EQ(editor_menu_choice(1, 10, PAGE_UP), (size_t)0);
    ASSERT_EQ(editor_menu_choice(1, 10, PAGE_DOWN), (size_t)2);
}

static void test_pages_and_row_boundaries_clamp_without_overflow(void) {
    setup_text_mode(101, 24);
    global_cfg.cur_byte = 99;
    switch_mode();
    editor_move_cursor(END_KEY);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)100);
    editor_move_cursor(HOME_KEY);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)96);
    global_cfg.screenrows = SIZE_MAX;
    editor_move_cursor(PAGE_DOWN);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)101);
    editor_move_cursor(END_KEY);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)101);
    editor_move_cursor(PAGE_UP);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);
    editor_move_cursor(CTRL_END);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)100);
    editor_move_cursor(CTRL_HOME);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);
}

static void test_hex_pairs_respect_separators_and_capacity(void) {
    uint8_t bytes[3] = {0};
    size_t count = 9;
    ASSERT(editor_parse_hex(" de AD\tbe ", 10, bytes, sizeof(bytes), &count));
    ASSERT_EQ(count, (size_t)3);
    ASSERT_EQ(bytes[0], 0xde);
    ASSERT_EQ(bytes[1], 0xad);
    ASSERT_EQ(bytes[2], 0xbe);
    static const char *const invalid[] = {"deadbeef", "d e", "dea", "0xde", "zz"};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        count = 9;
        ASSERT(!editor_parse_hex(invalid[i], strlen(invalid[i]), bytes, sizeof(bytes), &count));
        ASSERT_EQ(count, (size_t)0);
    }
    ASSERT(editor_parse_hex("", 0, bytes, 0, &count));
    ASSERT_EQ(count, (size_t)0);
}

static void test_goto_moves_only_to_offsets_in_the_file(void) {
    setup_text_mode(0x120, 16);
    ASSERT(editor_goto("0x11F", 5));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x11f);
    ASSERT_EQ(global_cfg.cy, (size_t)0x11);
    ASSERT_EQ(global_cfg.cx, (size_t)0xf);
    /* One past the last byte is a valid cursor. */
    ASSERT(editor_goto("120", 3));
    static const char *const invalid[] = {"", "0x", "x1", "1g", "121", "10000000000000000"};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        ASSERT(!editor_goto(invalid[i], strlen(invalid[i])));
        ASSERT_STR_EQ(global_cfg.statusmsg, "Invalid offset; enter hex from 0 to 120");
        ASSERT_EQ(global_cfg.cur_byte, (size_t)0x120);
    }
    /* Relative -1 moves back by one byte. */
    ASSERT(editor_goto("-1", 2));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x11f);
    ASSERT(!editor_goto_entry());
    ASSERT_STR_EQ(global_cfg.statusmsg, "No entry point in this file");
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x11f);
}

static void test_info_panel_open_render_and_close(void) {
    char path[] = "/tmp/lhiew-info-XXXXXX";
    int fd = mkstemp(path);
    ASSERT(fd >= 0);
    const char payload[] = "Hello Info Panel!";
    ASSERT_EQ(write(fd, payload, sizeof(payload) - 1), (ssize_t)(sizeof(payload) - 1));
    close(fd);

    RESET_GLOBAL_CFG();
    info_panel_close();
    screenshot_prompt_close();
    editor_set_beep(0);
    ASSERT(open_file(path));
    editor_resize(24, 80);
    editor_set_status_message("Simulated last error");

    editor_dispatch_key(ALT_I);
    ASSERT(info_panel_is_open());

    append_buffer ab = ABUF_INIT;
    editor_draw_screen(&ab);
    ASSERT(ab.buffer != NULL);
    ASSERT(strstr(ab.buffer, "File & System Information") != NULL);
    ASSERT(strstr(ab.buffer, "17 bytes") != NULL);
    ASSERT(strstr(ab.buffer, "Format:") != NULL);
    ASSERT(strstr(ab.buffer, "Free memory:") != NULL);
    ASSERT(strstr(ab.buffer, "Simulated last error") != NULL);
    ASSERT(strstr(ab.buffer, "lhiew-info-") != NULL);
    free_append_buffer(&ab);

    editor_dispatch_key('\x1b');
    ASSERT(!info_panel_is_open());

    editor_dispatch_key('?');
    ASSERT(info_panel_is_open());
    editor_resize(5, 24);
    append_buffer small_ab = ABUF_INIT;
    editor_draw_screen(&small_ab);
    ASSERT(small_ab.buffer != NULL);
    ASSERT(strstr(small_ab.buffer, "File & System Informati~") != NULL);
    free_append_buffer(&small_ab);

    editor_dispatch_key('?');
    ASSERT(!info_panel_is_open());

    free_disassembler_buffer();
    if (global_cfg.fp) {
        fclose(global_cfg.fp);
        global_cfg.fp = NULL;
    }
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    unlink(path);
}

static void test_screenshot_prompt_file_and_clipboard(void) {
    char open_path[] = "/tmp/lhiew-shot-src-XXXXXX";
    char out_path[] = "/tmp/lhiew-shot-out-XXXXXX";
    int src_fd = mkstemp(open_path);
    ASSERT(src_fd >= 0);
    const char payload[] = "Screenshot test payload";
    ASSERT_EQ(write(src_fd, payload, sizeof(payload) - 1), (ssize_t)(sizeof(payload) - 1));
    close(src_fd);

    int out_fd = mkstemp(out_path);
    ASSERT(out_fd >= 0);
    close(out_fd);

    RESET_GLOBAL_CFG();
    info_panel_close();
    screenshot_prompt_close();
    ASSERT(open_file(open_path));
    editor_resize(12, 80);

    append_buffer plain = ABUF_INIT;
    ASSERT(screenshot_capture_plain(&plain));
    ASSERT(plain.len > 0);
    ASSERT(memchr(plain.buffer, '\x1b', plain.len) == NULL);
    ASSERT(strstr(plain.buffer, "Screenshot test payload") != NULL);
    ASSERT_EQ(plain.buffer[plain.len - 1], '\n');
    free_append_buffer(&plain);

    /* Refuses to overwrite the open file. */
    ASSERT(!screenshot_save_to_file(open_path));
    ASSERT(strstr(global_cfg.statusmsg, "is the open file") != NULL);

    /* Interactive Alt-P to save to out_path. */
    editor_dispatch_key(ALT_P);
    ASSERT(screenshot_prompt_is_open());
    append_buffer prompt_ab = ABUF_INIT;
    editor_draw_screen(&prompt_ab);
    ASSERT(prompt_ab.buffer != NULL);
    ASSERT(strstr(prompt_ab.buffer, "Save text screenshot") != NULL);
    free_append_buffer(&prompt_ab);

    for (size_t i = 0; out_path[i]; ++i)
        editor_dispatch_key((unsigned char)out_path[i]);
    editor_dispatch_key('\r');
    ASSERT(!screenshot_prompt_is_open());
    ASSERT(strstr(global_cfg.statusmsg, "Saved screenshot") != NULL);

    FILE *fp = fopen(out_path, "rb");
    ASSERT(fp != NULL);
    char saved[4096];
    size_t nread = fread(saved, 1, sizeof(saved) - 1, fp);
    fclose(fp);
    saved[nread] = '\0';
    ASSERT(nread > 0);
    ASSERT(memchr(saved, '\x1b', nread) == NULL);
    ASSERT(strstr(saved, "Screenshot test payload") != NULL);

    /* Interactive Alt-P with '*' copies to clipboard (redirect stdout to /dev/null). */
    int saved_stdout = dup(STDOUT_FILENO);
    ASSERT(saved_stdout >= 0);
    int devnull = open("/dev/null", O_WRONLY);
    ASSERT(devnull >= 0);
    ASSERT(dup2(devnull, STDOUT_FILENO) >= 0);
    close(devnull);

    editor_dispatch_key(ALT_P);
    ASSERT(screenshot_prompt_is_open());
    editor_dispatch_key('*');
    editor_dispatch_key('\r');

    ASSERT(dup2(saved_stdout, STDOUT_FILENO) >= 0);
    close(saved_stdout);

    ASSERT(!screenshot_prompt_is_open());
    ASSERT(strstr(global_cfg.statusmsg, "Copied screenshot") != NULL);

    /* Esc cancels the screenshot prompt. */
    editor_dispatch_key(ALT_P);
    ASSERT(screenshot_prompt_is_open());
    editor_dispatch_key('\x1b');
    ASSERT(!screenshot_prompt_is_open());
    ASSERT_STR_EQ(global_cfg.statusmsg, "Screenshot cancelled");

    free_disassembler_buffer();
    if (global_cfg.fp) {
        fclose(global_cfg.fp);
        global_cfg.fp = NULL;
    }
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    unlink(open_path);
    unlink(out_path);
}

static void test_beep_toggle_key(void) {
    setup_text_mode(32, 80);
    editor_set_beep(0);
    ASSERT_EQ(editor_beep_enabled(), 0);
    editor_dispatch_key(ALT_B);
    ASSERT_EQ(editor_beep_enabled(), 1);
    ASSERT_STR_EQ(global_cfg.statusmsg, "Beeps: on");
    editor_dispatch_key(ALT_B);
    ASSERT_EQ(editor_beep_enabled(), 0);
    ASSERT_STR_EQ(global_cfg.statusmsg, "Beeps: off");
}

int main(void) {
    printf("test_input:\n");
    RUN_TEST(test_move_right);
    RUN_TEST(test_move_left_at_origin);
    RUN_TEST(test_move_down);
    RUN_TEST(test_move_up_from_row1);
    RUN_TEST(test_vim_keys);
    RUN_TEST(test_move_right_wraps_row);
    RUN_TEST(test_hex_mode_cursor);
    RUN_TEST(test_ctrl_key_macro);
    RUN_TEST(test_partial_row_navigation_after_resize);
    RUN_TEST(test_navigation_pauses_while_too_small);
    RUN_TEST(test_disassembler_navigation_after_resize_and_eof);
    RUN_TEST(test_disassembler_pages_from_centered_selection);
    RUN_TEST(test_disassembler_pages_count_variable_length_instructions);
    RUN_TEST(test_disassembler_pages_clamp_at_file_boundaries);
    RUN_TEST(test_disassembler_pages_with_invalid_bytes_and_empty_file);
    RUN_TEST(test_disassembler_pages_pause_while_too_small);
    RUN_TEST(test_text_and_hex_pages_preserve_existing_distances);
    RUN_TEST(test_prompt_editing_respects_capacity_and_controls);
    RUN_TEST(test_menu_navigation_clamps_empty_stale_and_huge_choices);
    RUN_TEST(test_pages_and_row_boundaries_clamp_without_overflow);
    RUN_TEST(test_hex_pairs_respect_separators_and_capacity);
    RUN_TEST(test_goto_moves_only_to_offsets_in_the_file);
    RUN_TEST(test_info_panel_open_render_and_close);
    RUN_TEST(test_screenshot_prompt_file_and_clipboard);
    RUN_TEST(test_beep_toggle_key);
    TEST_REPORT();
}
