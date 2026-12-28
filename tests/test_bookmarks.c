#include "lhiew/types.h"
#include "test_harness.h"
#include "lhiew/append_buffer.h"
#include "lhiew/bookmarks.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/input.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"

#include <unistd.h>

static void setup_mode(editorMode mode, size_t num_bytes, size_t rows, size_t cols) {
    RESET_GLOBAL_CFG();
    global_cfg.num_bytes = num_bytes;
    global_cfg.mode = mode;
    editor_resize(rows, cols);
}

static void teardown_buffer(void) {
    free(global_cfg.disassembler_buffer);
    global_cfg.disassembler_buffer = NULL;
    if (global_cfg.fp) {
        fclose(global_cfg.fp);
        global_cfg.fp = NULL;
    }
    free(global_cfg.filename);
    global_cfg.filename = NULL;
}

static void test_initial_empty_and_format(void) {
    setup_mode(TEXT_MODE, 1024, 24, 80);
    char buf[BOOKMARK_COUNT + 1];
    bookmarks_format(buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "--------");
    ASSERT(!bookmarks_restore(1));
    ASSERT(!bookmarks_restore(0));
    ASSERT(!bookmarks_restore(BOOKMARK_COUNT + 1));
    ASSERT(!bookmarks_restore_current());
    ASSERT(!bookmarks_delete_current());
    teardown_buffer();
}

static void test_push_all_slots_and_full_limit(void) {
    setup_mode(TEXT_MODE, 4096, 24, 80);
    char buf[BOOKMARK_COUNT + 1];
    const char *expected[] = {
        "*-------",
        "1*------",
        "12*-----",
        "123*----",
        "1234*---",
        "12345*--",
        "123456*-",
        "1234567*",
    };

    for (size_t i = 0; i < BOOKMARK_COUNT; ++i) {
        global_cfg.cur_byte = (i + 1) * 100;
        global_cfg.rowoff = i;
        ASSERT_EQ(bookmarks_push(), i + 1);
        bookmarks_format(buf, sizeof(buf));
        ASSERT_STR_EQ(buf, expected[i]);
    }

    /* 9th push must fail and leave existing bookmarks intact. */
    global_cfg.cur_byte = 2000;
    ASSERT_EQ(bookmarks_push(), (size_t)0);
    ASSERT(strstr(global_cfg.statusmsg, "full") != NULL);
    bookmarks_format(buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "1234567*");
    ASSERT_EQ(global_cfg.bookmarks[TEXT_MODE].slots[0].cur_byte, (size_t)100);
    ASSERT_EQ(global_cfg.bookmarks[TEXT_MODE].slots[7].cur_byte, (size_t)800);
    teardown_buffer();
}

static void test_restore_slot_and_current_and_clamping(void) {
    setup_mode(HEX_MODE, 1024, 24, 80);
    global_cfg.cur_byte = 0x120;
    global_cfg.rowoff = 4;
    switch_mode();
    ASSERT_EQ(bookmarks_push(), (size_t)1);

    global_cfg.cur_byte = 0x350;
    global_cfg.rowoff = 10;
    switch_mode();
    ASSERT_EQ(bookmarks_push(), (size_t)2);

    /* Move elsewhere, then restore slot 1. */
    global_cfg.cur_byte = 0;
    global_cfg.rowoff = 0;
    switch_mode();
    ASSERT(bookmarks_restore(1));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x120);
    ASSERT_EQ(global_cfg.rowoff, (size_t)4);
    ASSERT_EQ(global_cfg.cy, (size_t)0x120 / global_cfg.cur_screencols);
    ASSERT_EQ(global_cfg.cx, (size_t)0x120 % global_cfg.cur_screencols);

    char buf[BOOKMARK_COUNT + 1];
    bookmarks_format(buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "*2------");

    /* Move away and use '-' (restore current -> slot 1). */
    global_cfg.cur_byte = 0x40;
    switch_mode();
    ASSERT(bookmarks_restore_current());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x120);

    /* File shrank below saved offset: restoring slot 2 must clamp to num_bytes. */
    global_cfg.num_bytes = 0x200;
    ASSERT(bookmarks_restore(2));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x200);
    bookmarks_format(buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "1*------");

    /* Empty slot fails without moving cursor. */
    ASSERT(!bookmarks_restore(3));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x200);
    teardown_buffer();
}

static void test_delete_current_and_slot_reuse(void) {
    setup_mode(TEXT_MODE, 1024, 24, 80);
    char buf[BOOKMARK_COUNT + 1];

    global_cfg.cur_byte = 10;
    ASSERT_EQ(bookmarks_push(), (size_t)1);
    global_cfg.cur_byte = 20;
    ASSERT_EQ(bookmarks_push(), (size_t)2);
    global_cfg.cur_byte = 30;
    ASSERT_EQ(bookmarks_push(), (size_t)3);
    bookmarks_format(buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "12*-----");

    /* Delete slot 3 -> active falls back to slot 2. */
    ASSERT(bookmarks_delete_current());
    bookmarks_format(buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "1*------");

    /* Restore slot 1, then delete slot 1 -> active moves to slot 2. */
    ASSERT(bookmarks_restore(1));
    ASSERT(bookmarks_delete_current());
    bookmarks_format(buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "-*------");

    /* Next push reuses lowest free slot (slot 1). */
    global_cfg.cur_byte = 99;
    ASSERT_EQ(bookmarks_push(), (size_t)1);
    bookmarks_format(buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "*2------");

    /* Delete remaining two slots. */
    ASSERT(bookmarks_delete_current());
    bookmarks_format(buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "-*------");
    ASSERT(bookmarks_delete_current());
    bookmarks_format(buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "--------");
    ASSERT(!bookmarks_delete_current());
    teardown_buffer();
}

static void test_per_mode_independence_and_clear_mode(void) {
    setup_mode(TEXT_MODE, 2048, 24, 80);
    char buf[BOOKMARK_COUNT + 1];

    /* Save in TEXT_MODE. */
    global_cfg.cur_byte = 111;
    ASSERT_EQ(bookmarks_push(), (size_t)1);

    /* Switch to HEX_MODE: bookmarks must be independent (empty). */
    global_cfg.mode = HEX_MODE;
    switch_mode();
    bookmarks_format(buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "--------");
    global_cfg.cur_byte = 222;
    ASSERT_EQ(bookmarks_push(), (size_t)1);
    global_cfg.cur_byte = 333;
    ASSERT_EQ(bookmarks_push(), (size_t)2);
    bookmarks_format(buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "1*------");

    /* Switch to DISASSEMBLER_MODE: independent (empty). */
    global_cfg.mode = DISASSEMBLER_MODE;
    switch_mode();
    bookmarks_format(buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "--------");
    global_cfg.cur_byte = 444;
    ASSERT_EQ(bookmarks_push(), (size_t)1);
    bookmarks_format(buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "*-------");

    /* Clear HEX_MODE only: TEXT_MODE and DISASSEMBLER_MODE remain intact. */
    global_cfg.mode = HEX_MODE;
    bookmarks_clear_mode();
    bookmarks_format(buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "--------");

    global_cfg.mode = TEXT_MODE;
    switch_mode();
    bookmarks_format(buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "*-------");
    ASSERT(bookmarks_restore(1));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)111);

    global_cfg.mode = DISASSEMBLER_MODE;
    switch_mode();
    bookmarks_format(buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "*-------");
    ASSERT(bookmarks_restore(1));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)444);

    /* bookmarks_clear_all clears every mode. */
    bookmarks_clear_all();
    for (int m = TEXT_MODE; m <= DISASSEMBLER_MODE; ++m) {
        global_cfg.mode = (editorMode)m;
        bookmarks_format(buf, sizeof(buf));
        ASSERT_STR_EQ(buf, "--------");
    }
    teardown_buffer();
}

static void test_open_file_and_init_editor_clear_bookmarks(void) {
    const char *tmp = "/tmp/lhiew_test_bookmarks.bin";
    FILE *f = fopen(tmp, "wb");
    ASSERT(f != NULL);
    const char payload[] = "0123456789abcdef";
    ASSERT_EQ(fwrite(payload, 1, sizeof(payload) - 1, f), sizeof(payload) - 1);
    ASSERT_EQ(fclose(f), 0);

    init_editor(24, 80);
    ASSERT(open_file(tmp));
    global_cfg.cur_byte = 5;
    ASSERT_EQ(bookmarks_push(), (size_t)1);
    global_cfg.mode = HEX_MODE;
    global_cfg.cur_byte = 10;
    ASSERT_EQ(bookmarks_push(), (size_t)1);

    /* Opening a file again clears bookmarks in all modes. */
    ASSERT(open_file(tmp));
    char buf[BOOKMARK_COUNT + 1];
    for (int m = TEXT_MODE; m <= DISASSEMBLER_MODE; ++m) {
        global_cfg.mode = (editorMode)m;
        bookmarks_format(buf, sizeof(buf));
        ASSERT_STR_EQ(buf, "--------");
    }

    /* init_editor also starts with empty bookmarks. */
    global_cfg.mode = TEXT_MODE;
    global_cfg.cur_byte = 3;
    ASSERT_EQ(bookmarks_push(), (size_t)1);
    if (global_cfg.fp) {
        fclose(global_cfg.fp);
        global_cfg.fp = NULL;
    }
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    free(global_cfg.disassembler_buffer);
    global_cfg.disassembler_buffer = NULL;
    init_editor(24, 80);
    bookmarks_format(buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "--------");

    teardown_buffer();
    unlink(tmp);
}

static void test_status_bar_displays_indicator_when_space_permits(void) {
    setup_mode(TEXT_MODE, 256, 24, 80);
    global_cfg.filename = strdup("sample.bin");
    global_cfg.cur_byte = 10;
    ASSERT_EQ(bookmarks_push(), (size_t)1);
    global_cfg.cur_byte = 20;
    ASSERT_EQ(bookmarks_push(), (size_t)2);

    append_buffer ab = ABUF_INIT;
    editor_draw_status_bar(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "1*------") != NULL);
    free_append_buffer(&ab);

    /* At minimum width (24 cols), indicator is omitted so mode/offset still fit. */
    editor_resize(5, 24);
    editor_draw_status_bar(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "1*------") == NULL);
    free_append_buffer(&ab);
    teardown_buffer();
}

static int read_key_from_bytes(const char *bytes, size_t len) {
    int pipefd[2];
    if (pipe(pipefd) != 0)
        return -1;
    int saved_stdin = dup(STDIN_FILENO);
    if (saved_stdin < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }
    ssize_t written = write(pipefd[1], bytes, len);
    close(pipefd[1]);
    if (written != (ssize_t)len || dup2(pipefd[0], STDIN_FILENO) < 0) {
        close(pipefd[0]);
        close(saved_stdin);
        return -1;
    }
    close(pipefd[0]);
    int key = editor_read_key();
    dup2(saved_stdin, STDIN_FILENO);
    close(saved_stdin);
    return key;
}

static void test_terminal_alt_key_decoding(void) {
    /* Plain Escape must still return '\x1b'. */
    ASSERT_EQ(read_key_from_bytes("\x1b", 1), '\x1b');

    /* Alt-0..Alt-8. */
    for (int d = 0; d <= 8; ++d) {
        char seq[2] = {'\x1b', (char)('0' + d)};
        ASSERT_EQ(read_key_from_bytes(seq, 2), ALT_0 + d);
    }

    /* Alt-- */
    ASSERT_EQ(read_key_from_bytes("\x1b-", 2), ALT_MINUS);

    /* Unknown Alt key returns 0, CSI arrow keys remain intact. */
    ASSERT_EQ(read_key_from_bytes("\x1b" "9", 2), 0);
    ASSERT_EQ(read_key_from_bytes("\x1b[A", 3), ARROW_UP);
    ASSERT_EQ(read_key_from_bytes("\x1b[15~", 5), F5_KEY);
}

static void test_keypress_dispatch_and_prompt_isolation(void) {
    setup_mode(TEXT_MODE, 512, 24, 80);
    global_cfg.cur_byte = 42;
    switch_mode();

    /* View mode '+' pushes slot 1. */
    int pipefd[2];
    ASSERT_EQ(pipe(pipefd), 0);
    int saved_stdin = dup(STDIN_FILENO);
    ASSERT(saved_stdin >= 0);

    const char seq[] = "+\x1b" "1";
    ASSERT_EQ(write(pipefd[1], seq, 1), (ssize_t)1);
    close(pipefd[1]);
    ASSERT(dup2(pipefd[0], STDIN_FILENO) >= 0);
    close(pipefd[0]);
    editor_process_keypress();
    dup2(saved_stdin, STDIN_FILENO);
    close(saved_stdin);

    char buf[BOOKMARK_COUNT + 1];
    bookmarks_format(buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "*-------");

    /* While search_prompt is active, '+' and '-' must go to the prompt, not bookmarks. */
    global_cfg.search_prompt = 1;
    global_cfg.search_ascii = 1;
    global_cfg.search_input_length = 0;
    global_cfg.search_input[0] = '\0';
    global_cfg.cur_byte = 100;
    ASSERT_EQ(pipe(pipefd), 0);
    saved_stdin = dup(STDIN_FILENO);
    ASSERT(saved_stdin >= 0);
    ASSERT_EQ(write(pipefd[1], "+-", 2), (ssize_t)2);
    close(pipefd[1]);
    ASSERT(dup2(pipefd[0], STDIN_FILENO) >= 0);
    close(pipefd[0]);
    editor_process_keypress();
    editor_process_keypress();
    dup2(saved_stdin, STDIN_FILENO);
    close(saved_stdin);

    ASSERT_STR_EQ(global_cfg.search_input, "+-");
    ASSERT_EQ(global_cfg.cur_byte, (size_t)100);
    bookmarks_format(buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "*-------");

    /* Leave prompt and restore via Alt-1. */
    global_cfg.search_prompt = 0;
    ASSERT_EQ(pipe(pipefd), 0);
    saved_stdin = dup(STDIN_FILENO);
    ASSERT(saved_stdin >= 0);
    ASSERT_EQ(write(pipefd[1], seq + 1, 2), (ssize_t)2);
    close(pipefd[1]);
    ASSERT(dup2(pipefd[0], STDIN_FILENO) >= 0);
    close(pipefd[0]);
    editor_process_keypress();
    dup2(saved_stdin, STDIN_FILENO);
    close(saved_stdin);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)42);

    teardown_buffer();
}

int main(void) {
    printf("test_bookmarks:\n");
    RUN_TEST(test_initial_empty_and_format);
    RUN_TEST(test_push_all_slots_and_full_limit);
    RUN_TEST(test_restore_slot_and_current_and_clamping);
    RUN_TEST(test_delete_current_and_slot_reuse);
    RUN_TEST(test_per_mode_independence_and_clear_mode);
    RUN_TEST(test_open_file_and_init_editor_clear_bookmarks);
    RUN_TEST(test_status_bar_displays_indicator_when_space_permits);
    RUN_TEST(test_terminal_alt_key_decoding);
    RUN_TEST(test_keypress_dispatch_and_prompt_isolation);
    TEST_REPORT();
}
