#include "lhiew/types.h"
#include "test_harness.h"
#include "lhiew/append_buffer.h"
#include "lhiew/config.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"
#include "lhiew/input.h"
#include "lhiew/macros.h"
#include "lhiew/render.h"
#include "lhiew/search.h"
#include "lhiew/terminal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char tmp_bin[128];
static char tmp_mac[128];

static void cleanup(void) {
    if (global_cfg.editing)
        hex_edit_cancel();
    if (global_cfg.fp) {
        fclose(global_cfg.fp);
        global_cfg.fp = NULL;
    }
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    free(global_cfg.disassembler_buffer);
    global_cfg.disassembler_buffer = NULL;
    if (tmp_bin[0]) {
        char backup[160];
        snprintf(backup, sizeof(backup), "%s.backup", tmp_bin);
        unlink(backup);
        unlink(tmp_bin);
        tmp_bin[0] = '\0';
    }
    if (tmp_mac[0]) {
        unlink(tmp_mac);
        tmp_mac[0] = '\0';
    }
    macros_reset();
    RESET_GLOBAL_CFG();
}

static int make_temp_file(char *path_buf, size_t buf_size, const char *tmpl,
                          const void *data, size_t len) {
    if (path_buf[0])
        unlink(path_buf);
    snprintf(path_buf, buf_size, "%s", tmpl);
    int fd = mkstemp(path_buf);
    if (fd < 0)
        return 0;
    size_t written = 0;
    const uint8_t *bytes = data;
    while (written < len) {
        ssize_t n = write(fd, bytes + written, len - written);
        if (n <= 0) {
            close(fd);
            unlink(path_buf);
            path_buf[0] = '\0';
            return 0;
        }
        written += (size_t)n;
    }
    close(fd);
    return 1;
}

static int setup_with_data(const void *data, size_t len) {
    cleanup();
    init_editor(24, 80);
    if (!make_temp_file(tmp_bin, sizeof(tmp_bin), "/tmp/lhiew-macro-bin-XXXXXX", data, len))
        return 0;
    return open_file(tmp_bin);
}

static char *plain_output(const append_buffer *ab) {
    char *plain = malloc(ab->len + 1);
    size_t out = 0;
    for (size_t i = 0; i < ab->len; ++i) {
        if (ab->buffer[i] == '\x1b' && i + 1 < ab->len && ab->buffer[i + 1] == '[') {
            i += 2;
            while (i < ab->len && !(ab->buffer[i] >= '@' && ab->buffer[i] <= '~'))
                ++i;
        } else {
            plain[out++] = ab->buffer[i];
        }
    }
    plain[out] = '\0';
    return plain;
}

static int frame_fits(const append_buffer *ab, size_t rows, size_t cols) {
    size_t row = 0, col = 0;
    for (size_t i = 0; i < ab->len; ++i) {
        unsigned char byte = (unsigned char)ab->buffer[i];
        if (byte == '\x1b') {
            if (++i >= ab->len || ab->buffer[i] != '[')
                return 0;
            size_t start = ++i;
            while (i < ab->len && !(ab->buffer[i] >= '@' && ab->buffer[i] <= '~'))
                ++i;
            if (i == ab->len)
                return 0;
            if (ab->buffer[i] == 'K' && col == cols)
                return 0;
            if (ab->buffer[i] == 'H') {
                char parameters[64] = {0};
                size_t length = i - start;
                if (length >= sizeof(parameters))
                    return 0;
                memcpy(parameters, ab->buffer + start, length);
                size_t terminal_row = 1, terminal_col = 1;
                if (length && sscanf(parameters, "%zu;%zu", &terminal_row, &terminal_col) != 2)
                    return 0;
                if (!terminal_row || !terminal_col || terminal_row > rows || terminal_col > cols)
                    return 0;
                row = terminal_row - 1;
                col = terminal_col - 1;
            }
        } else if (byte == '\r') {
            col = 0;
        } else if (byte == '\n') {
            if (++row >= rows)
                return 0;
        } else {
            if (byte < 32 || byte >= 127 || row >= rows || col >= cols)
                return 0;
            ++col;
        }
    }
    return 1;
}

static void type_string_to_manager(const char *s) {
    for (size_t i = 0; s[i]; ++i)
        macros_keypress((unsigned char)s[i]);
}

static void test_record_and_stop_to_macro0(void) {
    uint8_t data[64];
    memset(data, 'A', sizeof(data));
    ASSERT(setup_with_data(data, sizeof(data)));

    ASSERT(!macros_is_recording());
    ASSERT_EQ(macros_status_indicator(), '\0');

    /* Ctrl-. starts recording into Macro0 without recording Ctrl-. itself. */
    editor_dispatch_key(CTRL_DOT);
    ASSERT(macros_is_recording());
    ASSERT_EQ(macros_status_indicator(), 'R');

    editor_dispatch_key(ARROW_RIGHT);
    editor_dispatch_key(ARROW_RIGHT);
    editor_dispatch_key('m'); /* Text -> Hex */
    editor_dispatch_key(ARROW_RIGHT);

    /* Ctrl-. stops recording and is not included in Macro0. */
    editor_dispatch_key(CTRL_DOT);
    ASSERT(!macros_is_recording());
    ASSERT_EQ(macros_status_indicator(), '\0');

    const editorMacro *m0 = macros_get(0);
    ASSERT(m0 != NULL);
    ASSERT_EQ(m0->count, 4u);
    ASSERT_EQ(m0->keys[0], ARROW_RIGHT);
    ASSERT_EQ(m0->keys[1], ARROW_RIGHT);
    ASSERT_EQ(m0->keys[2], 'm');
    ASSERT_EQ(m0->keys[3], ARROW_RIGHT);
    ASSERT_EQ(global_cfg.cur_byte, 3u);
    ASSERT_EQ(global_cfg.mode, HEX_MODE);

    /* Recording stops automatically when reaching MACRO_MAX_KEYS. */
    macros_record_start();
    for (size_t i = 0; i < MACRO_MAX_KEYS; ++i)
        ASSERT(macros_record_key(ARROW_RIGHT));
    ASSERT(!macros_is_recording());
    ASSERT_EQ(macros_get(0)->count, (size_t)MACRO_MAX_KEYS);
    ASSERT(!macros_record_key(ARROW_LEFT));
    ASSERT_EQ(macros_get(0)->count, (size_t)MACRO_MAX_KEYS);

    cleanup();
}

static void test_replay_queue_and_status_bar(void) {
    const char data[] = "0123456789abcdef0123456789abcdef";
    ASSERT(setup_with_data(data, sizeof(data) - 1));

    /* Record 3 rights + goto prompt "0x10" + Enter into Macro0. */
    editor_dispatch_key(CTRL_DOT);
    editor_dispatch_key(ARROW_RIGHT);
    editor_dispatch_key(ARROW_RIGHT);
    editor_dispatch_key(F5_KEY);
    editor_dispatch_key('0');
    editor_dispatch_key('x');
    editor_dispatch_key('1');
    editor_dispatch_key('0');
    editor_dispatch_key('\r');
    editor_dispatch_key(CTRL_DOT);
    ASSERT_EQ(global_cfg.cur_byte, 0x10u);

    /* Status bar shows [R] while recording. */
    macros_record_start();
    append_buffer ab = ABUF_INIT;
    editor_draw_status_bar(&ab);
    char *plain = plain_output(&ab);
    ASSERT(strstr(plain, "[R]") != NULL);
    free(plain);
    free_append_buffer(&ab);
    macros_record_stop();

    /* Restore Macro0 for replay after record_start cleared it. */
    const int seq[] = {ARROW_RIGHT, ARROW_RIGHT, F5_KEY, '1', '0', '\r'};
    ASSERT(macros_set_keys(0, seq, sizeof(seq) / sizeof(seq[0])));
    ASSERT(macros_copy_from_zero(3));

    /* Reset cursor and start Macro3 via Ctrl-3. */
    global_cfg.cur_byte = 0;
    switch_mode();
    editor_dispatch_key(CTRL_3);
    ASSERT(macros_is_playing());
    ASSERT_EQ(macros_active_slot(), 3u);
    ASSERT_EQ(macros_status_indicator(), '3');

    /* Status bar shows [3] while replaying Macro3. */
    editor_draw_status_bar(&ab);
    plain = plain_output(&ab);
    ASSERT(strstr(plain, "[3]") != NULL);
    free(plain);
    free_append_buffer(&ab);

    /* Step through all 6 keys and verify final cursor offset and clean completion. */
    size_t executed = macros_run_all();
    ASSERT_EQ(executed, 6u);
    ASSERT(!macros_is_playing());
    ASSERT_EQ(macros_status_indicator(), '\0');
    ASSERT_EQ(global_cfg.cur_byte, 0x10u);

    cleanup();
}

static void test_macro_manager_operations_and_rendering(void) {
    uint8_t data[64];
    memset(data, 0x90, sizeof(data));
    ASSERT(setup_with_data(data, sizeof(data)));

    const int seq0[] = {ARROW_RIGHT, ARROW_RIGHT, ARROW_RIGHT};
    ASSERT(macros_set_keys(0, seq0, 3));
    ASSERT(macros_rename(0, "Step3"));

    /* Open Macro Manager via Ctrl-Minus. */
    editor_dispatch_key(CTRL_MINUS);
    ASSERT_EQ(global_cfg.macro_manager, 1);
    ASSERT_EQ(global_cfg.macro_choice, 0u);

    /* F2 on slot 0 refuses to copy Macro0 onto itself. */
    editor_dispatch_key(F2_KEY);
    ASSERT(strstr(global_cfg.statusmsg, "Macro1..Macro8") != NULL);

    /* Move down to Macro2 and copy Macro0 via F2. */
    editor_dispatch_key(ARROW_DOWN);
    editor_dispatch_key(ARROW_DOWN);
    ASSERT_EQ(global_cfg.macro_choice, 2u);
    editor_dispatch_key(F2_KEY);
    ASSERT_EQ(macros_get(2)->count, 3u);
    ASSERT_STR_EQ(macros_get(2)->name, "Step3");

    /* F5 renames Macro2 to "JumpRight". */
    editor_dispatch_key(F5_KEY);
    ASSERT_NE(global_cfg.macro_prompt, 0);
    editor_dispatch_key(CTRL_KEY('u'));
    type_string_to_manager("JumpRight");
    editor_dispatch_key('\r');
    ASSERT_EQ(global_cfg.macro_prompt, 0);
    ASSERT_STR_EQ(macros_get(2)->name, "JumpRight");

    /* F4 opens delay prompt; F4 cycles preset and Enter applies explicit delay. */
    editor_dispatch_key(F4_KEY);
    ASSERT_NE(global_cfg.macro_prompt, 0);
    editor_dispatch_key(F4_KEY); /* 0 -> 10 */
    ASSERT_EQ(macros_get(2)->delay_ms, 10u);
    editor_dispatch_key(CTRL_KEY('u'));
    type_string_to_manager("250");
    editor_dispatch_key('\r');
    ASSERT_EQ(global_cfg.macro_prompt, 0);
    ASSERT_EQ(macros_get(2)->delay_ms, 250u);

    /* Alt-F1 toggles Loop; Alt-F2 toggles FailSr. */
    editor_dispatch_key(ALT_F1);
    ASSERT_EQ(macros_get(2)->loop_enabled, 1);
    editor_dispatch_key(ALT_F2);
    ASSERT_EQ(macros_get(2)->stop_on_fail_search, 1);

    /* Reorder up with F11 (slot 2 -> slot 1) and down with F12 (slot 1 -> slot 2). */
    editor_dispatch_key(F11_KEY);
    ASSERT_EQ(global_cfg.macro_choice, 1u);
    ASSERT_STR_EQ(macros_get(1)->name, "JumpRight");
    ASSERT_EQ(macros_get(1)->delay_ms, 250u);
    ASSERT_EQ(macros_get(1)->loop_enabled, 1);
    ASSERT_EQ(macros_get(1)->stop_on_fail_search, 1);
    ASSERT_EQ(macros_get(2)->count, 0u);

    editor_dispatch_key(F12_KEY);
    ASSERT_EQ(global_cfg.macro_choice, 2u);
    ASSERT_STR_EQ(macros_get(2)->name, "JumpRight");

    /* K / Shift-Up also move up; J / Shift-Down move down. */
    editor_dispatch_key('K');
    ASSERT_EQ(global_cfg.macro_choice, 1u);
    ASSERT_STR_EQ(macros_get(1)->name, "JumpRight");
    editor_dispatch_key(SHIFT_DOWN);
    ASSERT_EQ(global_cfg.macro_choice, 2u);
    ASSERT_STR_EQ(macros_get(2)->name, "JumpRight");

    /* Render Macro Manager across supported screen sizes and verify frame_fits. */
    const size_t sizes[][2] = {{5, 24}, {8, 40}, {24, 80}, {24, 120}};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        editor_resize(sizes[i][0], sizes[i][1]);
        append_buffer ab = ABUF_INIT;
        editor_draw_screen(&ab);
        ASSERT(frame_fits(&ab, sizes[i][0], sizes[i][1]));
        char *plain = plain_output(&ab);
        if (sizes[i][1] >= 40) {
            ASSERT(strstr(plain, "Macro Manager") != NULL);
            ASSERT(strstr(plain, "JumpRight") != NULL);
            ASSERT(strstr(plain, "[LF]") != NULL);
        }
        free(plain);
        free_append_buffer(&ab);
    }

    /* F8 unloads selected macro. */
    editor_dispatch_key(F8_KEY);
    ASSERT_EQ(macros_get(2)->count, 0u);
    ASSERT_STR_EQ(macros_get(2)->name, "");
    ASSERT_EQ(macros_get(2)->delay_ms, 0u);
    ASSERT_EQ(macros_get(2)->loop_enabled, 0);
    ASSERT_EQ(macros_get(2)->stop_on_fail_search, 0);

    /* Enter on empty slot stays in manager; Enter on Macro0 replays and closes. */
    editor_dispatch_key('\r');
    ASSERT_EQ(global_cfg.macro_manager, 1);
    editor_dispatch_key(HOME_KEY);
    ASSERT_EQ(global_cfg.macro_choice, 0u);
    editor_dispatch_key('\r');
    ASSERT_EQ(global_cfg.macro_manager, 0);
    ASSERT(macros_is_playing());
    ASSERT_EQ(macros_run_all(), 3u);
    ASSERT_EQ(global_cfg.cur_byte, 3u);

    /* Esc closes manager cleanly. */
    editor_dispatch_key(CTRL_MINUS);
    ASSERT_EQ(global_cfg.macro_manager, 1);
    editor_dispatch_key('\x1b');
    ASSERT_EQ(global_cfg.macro_manager, 0);

    cleanup();
}

static void test_loop_and_failsr_halt_on_failed_search(void) {
    /* "hit" at offsets 0, 10, 20. */
    const char data[] = "hit.......hit.......hit.......";
    ASSERT(setup_with_data(data, sizeof(data) - 1));

    /* Compile search pattern "hit" and start at offset 0. */
    global_cfg.search_ascii = 1;
    ASSERT(search_set_pattern("hit", 3, 1));
    global_cfg.search_backward = 0;
    global_cfg.cur_byte = 0;
    switch_mode();

    /* Macro1: Shift-F7 (repeat search forward), then move right 1 byte.
       With Loop=1 and FailSr=1:
       - Pass 1: Shift-F7 finds offset 10, ARROW_RIGHT -> 11.
       - Pass 2: Shift-F7 finds offset 20, ARROW_RIGHT -> 21.
       - Pass 3: Shift-F7 fails -> FailSr halts IMMEDIATELY before ARROW_RIGHT! */
    const int keys[] = {SHIFT_F7, ARROW_RIGHT};
    ASSERT(macros_set_keys(1, keys, 2));
    ASSERT_EQ(macros_toggle_loop(1), 1);
    ASSERT_EQ(macros_toggle_fail_search(1), 1);

    ASSERT(macros_play(1));
    size_t steps = macros_run_all();
    ASSERT_EQ(steps, 5u);
    ASSERT(!macros_is_playing());
    ASSERT_EQ(global_cfg.cur_byte, 21u);
    ASSERT(strstr(global_cfg.statusmsg, "search failed") != NULL);

    /* Nested FailSr: Macro2 (Loop=1, FailSr=1) calls Macro3 (FailSr=0, [SHIFT_F7]). */
    const int caller_keys[] = {CTRL_3};
    const int callee_keys[] = {SHIFT_F7};
    ASSERT(macros_set_keys(2, caller_keys, 1));
    ASSERT(macros_set_keys(3, callee_keys, 1));
    ASSERT_EQ(macros_toggle_loop(2), 1);
    ASSERT_EQ(macros_toggle_fail_search(2), 1);

    global_cfg.cur_byte = 0;
    switch_mode();
    ASSERT(macros_play(2));
    macros_run_all();
    ASSERT(!macros_is_playing());
    ASSERT_EQ(global_cfg.cur_byte, 20u);

    /* Loop=1 without FailSr stops cleanly at runaway step guard MACRO_MAX_STEPS. */
    const int loop_only[] = {ARROW_LEFT};
    ASSERT(macros_set_keys(4, loop_only, 1));
    ASSERT_EQ(macros_toggle_loop(4), 1);
    ASSERT(macros_play(4));
    size_t bounded = macros_run_all();
    ASSERT_EQ(bounded, (size_t)MACRO_MAX_STEPS);
    ASSERT(!macros_is_playing());
    ASSERT(strstr(global_cfg.statusmsg, "step limit") != NULL);

    cleanup();
}

static void test_recursion_depth_guard(void) {
    uint8_t data[64];
    memset(data, 'x', sizeof(data));
    ASSERT(setup_with_data(data, sizeof(data)));

    /* Legitimate nested call: Macro1 = [ARROW_RIGHT, CTRL_2, ARROW_RIGHT], Macro2 = [ARROW_RIGHT, ARROW_RIGHT]. */
    const int m1[] = {ARROW_RIGHT, CTRL_2, ARROW_RIGHT};
    const int m2[] = {ARROW_RIGHT, ARROW_RIGHT};
    ASSERT(macros_set_keys(1, m1, 3));
    ASSERT(macros_set_keys(2, m2, 2));
    ASSERT(macros_play(1));
    ASSERT_EQ(macros_run_all(), 5u);
    ASSERT(!macros_is_playing());
    ASSERT_EQ(global_cfg.cur_byte, 4u);

    /* Direct self-recursion: Macro5 calls itself -> halted at MACRO_MAX_DEPTH. */
    const int self_rec[] = {ARROW_RIGHT, CTRL_5};
    ASSERT(macros_set_keys(5, self_rec, 2));
    global_cfg.cur_byte = 0;
    switch_mode();
    ASSERT(macros_play(5));
    macros_run_all();
    ASSERT(!macros_is_playing());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)MACRO_MAX_DEPTH);
    ASSERT(strstr(global_cfg.statusmsg, "recursion limit") != NULL);

    /* Mutual recursion: Macro6 -> Macro7 -> Macro6 -> halted cleanly. */
    const int rec6[] = {CTRL_7};
    const int rec7[] = {CTRL_6};
    ASSERT(macros_set_keys(6, rec6, 1));
    ASSERT(macros_set_keys(7, rec7, 1));
    ASSERT(macros_play(6));
    macros_run_all();
    ASSERT(!macros_is_playing());
    ASSERT(strstr(global_cfg.statusmsg, "recursion limit") != NULL);

    cleanup();
}

static void test_save_load_roundtrip_and_malformed_rejection(void) {
    uint8_t data[32];
    memset(data, 0, sizeof(data));
    ASSERT(setup_with_data(data, sizeof(data)));

    const int rich_keys[] = {
        'a', 'Z', ' ', '#', ';', '*', '\r', '\n', '\t', '\x1b', 127,
        CTRL_KEY('u'), CTRL_KEY('r'),
        ARROW_LEFT, ARROW_RIGHT, ARROW_UP, ARROW_DOWN,
        PAGE_UP, PAGE_DOWN, HOME_KEY, END_KEY, CTRL_HOME, CTRL_END,
        SHIFT_F1, ALT_F1, F2_KEY, SHIFT_F2, CTRL_F2, ALT_F2,
        F3_KEY, SHIFT_F3, F4_KEY, SHIFT_F4,
        F5_KEY, SHIFT_F5, CTRL_F5, F6_KEY, SHIFT_F6, INS_KEY,
        F7_KEY, SHIFT_F7, CTRL_F7,
        F8_KEY, F9_KEY, F10_KEY, CTRL_F10, F11_KEY, F12_KEY, SHIFT_F12,
        CTRL_DOT, CTRL_MINUS, CTRL_0, CTRL_8, ALT_0, ALT_8,
        ALT_M, SHIFT_ALT_M, ALT_N, SHIFT_ALT_N, ALT_S, SHIFT_ALT_S,
        ALT_I, ALT_QUESTION,
    };
    size_t rich_count = sizeof(rich_keys) / sizeof(rich_keys[0]);

    ASSERT(macros_set_keys(1, rich_keys, rich_count));
    ASSERT(macros_rename(1, "Full Key Roundtrip"));
    ASSERT(macros_set_delay(1, 75));
    ASSERT_EQ(macros_toggle_loop(1), 1);
    ASSERT_EQ(macros_toggle_fail_search(1), 1);

    ASSERT(make_temp_file(tmp_mac, sizeof(tmp_mac), "/tmp/lhiew-macro-file-XXXXXX", "", 0));
    ASSERT(macros_save_file(1, tmp_mac));

    /* Verify saved file starts with [HiewMacro 1.0]. */
    FILE *fp = fopen(tmp_mac, "r");
    ASSERT(fp != NULL);
    char first_line[64] = {0};
    ASSERT(fgets(first_line, sizeof(first_line), fp) != NULL);
    fclose(fp);
    ASSERT_STR_EQ(first_line, "[HiewMacro 1.0]\n");

    /* Load into Macro4 and verify exact round-trip. */
    ASSERT(macros_load_file(4, tmp_mac));
    const editorMacro *m4 = macros_get(4);
    ASSERT_STR_EQ(m4->name, "Full Key Roundtrip");
    ASSERT_EQ(m4->delay_ms, 75u);
    ASSERT_EQ(m4->loop_enabled, 1);
    ASSERT_EQ(m4->stop_on_fail_search, 1);
    ASSERT_EQ(m4->count, rich_count);
    for (size_t i = 0; i < rich_count; ++i)
        ASSERT_EQ(m4->keys[i], rich_keys[i]);

    /* Test malformed files do not clobber existing Macro4. */
    static const char *const malformed[] = {
        "",
        "NotAHeader\nKeys:\na\n",
        "[HiewMacro 2.0]\nKeys:\na\n",
        "[HiewMacro 1.0]\nName = NoKeysSection\nDelay = 10\n",
        "[HiewMacro 1.0]\nKeys:\n",
        "[HiewMacro 1.0]\nUnknownField = 1\nKeys:\na\n",
        "[HiewMacro 1.0]\nBadMetadataLine\nKeys:\na\n",
        "[HiewMacro 1.0]\nDelay = -5\nKeys:\na\n",
        "[HiewMacro 1.0]\nDelay = 99999\nKeys:\na\n",
        "[HiewMacro 1.0]\nLoop = maybe\nKeys:\na\n",
        "[HiewMacro 1.0]\nFailSr = 2\nKeys:\na\n",
        "[HiewMacro 1.0]\nKeys:\nBogusKeyName\n",
    };
    for (size_t i = 0; i < sizeof(malformed) / sizeof(malformed[0]); ++i) {
        unlink(tmp_mac);
        ASSERT(make_temp_file(tmp_mac, sizeof(tmp_mac), "/tmp/lhiew-macro-bad-XXXXXX",
                              malformed[i], strlen(malformed[i])));
        ASSERT(!macros_load_file(4, tmp_mac));
        ASSERT_EQ(macros_get(4)->count, rich_count);
        ASSERT_STR_EQ(macros_get(4)->name, "Full Key Roundtrip");
    }

    /* Binary / embedded NUL file is rejected. */
    const uint8_t bin_garbage[] = "[HiewMacro 1.0]\nKeys:\n\0a\n";
    unlink(tmp_mac);
    ASSERT(make_temp_file(tmp_mac, sizeof(tmp_mac), "/tmp/lhiew-macro-nul-XXXXXX",
                          bin_garbage, sizeof(bin_garbage)));
    ASSERT(!macros_load_file(4, tmp_mac));
    ASSERT_EQ(macros_get(4)->count, rich_count);

    /* Missing file is rejected. */
    ASSERT(!macros_load_file(4, "/tmp/lhiew-nonexistent-macro-999999.mac"));
    ASSERT_EQ(macros_get(4)->count, rich_count);

    /* Interactive F9 save and F10 load through Macro Manager prompts. */
    unlink(tmp_mac);
    ASSERT(make_temp_file(tmp_mac, sizeof(tmp_mac), "/tmp/lhiew-macro-ui-XXXXXX", "", 0));
    editor_dispatch_key(CTRL_MINUS);
    global_cfg.macro_choice = 1;
    editor_dispatch_key(F9_KEY);
    editor_dispatch_key(CTRL_KEY('u'));
    type_string_to_manager(tmp_mac);
    editor_dispatch_key('\r');
    ASSERT_EQ(global_cfg.macro_prompt, 0);

    global_cfg.macro_choice = 8;
    editor_dispatch_key(F10_KEY);
    editor_dispatch_key(CTRL_KEY('u'));
    type_string_to_manager(tmp_mac);
    editor_dispatch_key('\r');
    ASSERT_EQ(global_cfg.macro_prompt, 0);
    ASSERT_EQ(macros_get(8)->count, rich_count);
    ASSERT_STR_EQ(macros_get(8)->name, "Full Key Roundtrip");
    editor_dispatch_key('\x1b');

    cleanup();
}

static void test_startup_macro_flags(void) {
    const char data[] = "0123456789abcdef";
    ASSERT(setup_with_data(data, sizeof(data) - 1));

    ASSERT(config_is_viewer_flag("--macro"));
    ASSERT(config_is_viewer_flag("--macro=test.mac"));
    ASSERT(config_is_viewer_flag("/MACRO0=test.mac"));
    ASSERT(config_is_viewer_flag("/macro0=test.mac"));

    const char *macro_text =
        "[HiewMacro 1.0]\n"
        "Name = StartupMove\n"
        "Delay = 0\n"
        "Loop = 0\n"
        "FailSr = 0\n"
        "Keys:\n"
        "Right\n"
        "Right\n"
        "Right\n"
        "Right\n";
    ASSERT(make_temp_file(tmp_mac, sizeof(tmp_mac), "/tmp/lhiew-startup-mac-XXXXXX",
                          macro_text, strlen(macro_text)));

    /* --macro PATH */
    viewerStartupOptions opts;
    char error[128] = {0};
    char arg0[] = "lhiew";
    char arg1[] = "--macro";
    char *argv1[] = {arg0, arg1, tmp_mac, tmp_bin, NULL};
    ASSERT(config_parse_viewer_args(4, argv1, &opts, error, sizeof(error)));
    ASSERT(opts.macro_path != NULL);
    ASSERT_STR_EQ(opts.macro_path, tmp_mac);
    ASSERT(config_apply_startup(&opts, error, sizeof(error)));
    ASSERT(macros_is_playing());
    ASSERT_EQ(macros_active_slot(), 0u);
    ASSERT_EQ(macros_run_all(), 4u);
    ASSERT_EQ(global_cfg.cur_byte, 4u);

    /* /MACRO0=PATH */
    macros_reset();
    global_cfg.cur_byte = 0;
    switch_mode();
    char hiew_macro_arg[160];
    snprintf(hiew_macro_arg, sizeof(hiew_macro_arg), "/MACRO0=%s", tmp_mac);
    char *argv2[] = {arg0, hiew_macro_arg, tmp_bin, NULL};
    ASSERT(config_parse_viewer_args(3, argv2, &opts, error, sizeof(error)));
    ASSERT(opts.macro_path != NULL);
    ASSERT_STR_EQ(opts.macro_path, tmp_mac);
    ASSERT(config_apply_startup(&opts, error, sizeof(error)));
    ASSERT(macros_is_playing());
    ASSERT_EQ(macros_run_all(), 4u);
    ASSERT_EQ(global_cfg.cur_byte, 4u);

    /* Missing values are rejected cleanly. */
    char empty_hiew[] = "/MACRO0=";
    char *argv3[] = {arg0, empty_hiew, tmp_bin, NULL};
    ASSERT(!config_parse_viewer_args(3, argv3, &opts, error, sizeof(error)));
    ASSERT(error[0] != '\0');

    char *argv4[] = {arg0, arg1, NULL};
    ASSERT(!config_parse_viewer_args(2, argv4, &opts, error, sizeof(error)));

    cleanup();
}

static int read_sequence_from_pipe(const char *seq, size_t len) {
    int fds[2];
    if (pipe(fds) != 0)
        return -1;
    int saved_stdin = dup(STDIN_FILENO);
    if (saved_stdin < 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    ssize_t w = write(fds[1], seq, len);
    close(fds[1]);
    if (w != (ssize_t)len || dup2(fds[0], STDIN_FILENO) < 0) {
        close(fds[0]);
        close(saved_stdin);
        return -1;
    }
    close(fds[0]);
    int key = editor_read_key();
    dup2(saved_stdin, STDIN_FILENO);
    close(saved_stdin);
    return key;
}

static void test_terminal_key_decoding_and_playback_interrupt(void) {
    cleanup();
    init_editor(24, 80);

    /* Ctrl-. (modifyOtherKeys and CSI u) */
    ASSERT_EQ(read_sequence_from_pipe("\x1b[27;5;46~", 10), CTRL_DOT);
    ASSERT_EQ(read_sequence_from_pipe("\x1b[46;5u", 7), CTRL_DOT);

    /* Ctrl-- (modifyOtherKeys, CSI u, and legacy 0x1f) */
    ASSERT_EQ(read_sequence_from_pipe("\x1b[27;5;45~", 10), CTRL_MINUS);
    ASSERT_EQ(read_sequence_from_pipe("\x1b[45;5u", 7), CTRL_MINUS);
    ASSERT_EQ(read_sequence_from_pipe("\x1f", 1), CTRL_MINUS);

    /* Ctrl-0..Ctrl-8 (modifyOtherKeys and CSI u) */
    for (int digit = 0; digit <= 8; ++digit) {
        char mok[16];
        char csiu[16];
        int code = 48 + digit;
        int n1 = snprintf(mok, sizeof(mok), "\x1b[27;5;%d~", code);
        int n2 = snprintf(csiu, sizeof(csiu), "\x1b[%d;5u", code);
        ASSERT_EQ(read_sequence_from_pipe(mok, (size_t)n1), CTRL_0 + digit);
        ASSERT_EQ(read_sequence_from_pipe(csiu, (size_t)n2), CTRL_0 + digit);
    }

    /* Alt-F1 */
    ASSERT_EQ(read_sequence_from_pipe("\x1b[1;3P", 6), ALT_F1);
    ASSERT_EQ(read_sequence_from_pipe("\x1b[11;3~", 7), ALT_F1);
    ASSERT_EQ(read_sequence_from_pipe("\x1bO3P", 5), ALT_F1);

    /* F11 (23~ and 23;1~) while preserving Shift-F1 (1;2P / 11;2~ / O2P) */
    ASSERT_EQ(read_sequence_from_pipe("\x1b[23;1~", 7), F11_KEY);
    ASSERT_EQ(read_sequence_from_pipe("\x1b[23~", 5), F11_KEY);
    ASSERT_EQ(read_sequence_from_pipe("\x1b[1;2P", 6), SHIFT_F1);

    /* Playback reads queued keys through editor_read_key() when stdin has no interrupt. */
    const int keys[] = {ARROW_RIGHT, ARROW_DOWN};
    ASSERT(macros_set_keys(0, keys, 2));
    ASSERT(macros_play(0));
    ASSERT_EQ(read_sequence_from_pipe("", 0), ARROW_RIGHT);
    ASSERT(macros_consume_playback_flag());
    ASSERT_EQ(read_sequence_from_pipe("", 0), ARROW_DOWN);
    ASSERT(macros_consume_playback_flag());
    macros_finish_step();
    ASSERT(!macros_is_playing());

    /* Interrupt with Esc from pipe. */
    ASSERT(macros_play(0));
    ASSERT_EQ(read_sequence_from_pipe("\x1b", 1), 0);
    ASSERT(!macros_is_playing());
    ASSERT(strstr(global_cfg.statusmsg, "interrupted") != NULL);

    /* Interrupt with Ctrl-Q stops playback and returns Ctrl-Q to caller. */
    ASSERT(macros_play(0));
    ASSERT_EQ(read_sequence_from_pipe("\x11", 1), CTRL_KEY('q'));
    ASSERT(!macros_is_playing());

    cleanup();
}

static void test_every_key_can_be_saved_and_a_failed_save_keeps_the_file(void) {
    char name[32];
    for (int key = ARROW_LEFT; key < MOUSE_EVENT; ++key) {
        int parsed = 0;
        ASSERT(macros_format_key(key, name, sizeof(name)));
        ASSERT(macros_parse_key(name, &parsed));
        ASSERT_EQ(parsed, key);
    }
    ASSERT(make_temp_file(tmp_mac, sizeof(tmp_mac), "/tmp/lhiew-macro-file-XXXXXX", "old", 3));
    const int unnamed[] = {'a', 0x7fffff};
    ASSERT(macros_set_keys(1, unnamed, 2));
    ASSERT(!macros_save_file(1, tmp_mac));
    char kept[8] = "";
    FILE *fp = fopen(tmp_mac, "r");
    ASSERT(fp != NULL);
    ASSERT_EQ(fread(kept, 1, sizeof(kept), fp), 3u);
    fclose(fp);
    ASSERT_STR_EQ(kept, "old");
    cleanup();
}

static void test_only_a_lone_escape_interrupts_playback(void) {
    const int keys[] = {ARROW_RIGHT, ARROW_DOWN};
    ASSERT(macros_set_keys(0, keys, 2));
    ASSERT(macros_play(0));
    ASSERT_EQ(read_sequence_from_pipe("\x1b[A", 3), ARROW_RIGHT);
    ASSERT(macros_is_playing());
    ASSERT_EQ(read_sequence_from_pipe("\x1b[<64;5;5M", 10), ARROW_DOWN);
    macros_finish_step();
    ASSERT(macros_play(0));
    ASSERT_EQ(read_sequence_from_pipe("\x1b", 1), 0);
    ASSERT(!macros_is_playing());
    cleanup();
}

int main(void) {
    printf("test_macros:\n");
    RUN_TEST(test_record_and_stop_to_macro0);
    RUN_TEST(test_replay_queue_and_status_bar);
    RUN_TEST(test_macro_manager_operations_and_rendering);
    RUN_TEST(test_loop_and_failsr_halt_on_failed_search);
    RUN_TEST(test_recursion_depth_guard);
    RUN_TEST(test_save_load_roundtrip_and_malformed_rejection);
    RUN_TEST(test_startup_macro_flags);
    RUN_TEST(test_terminal_key_decoding_and_playback_interrupt);
    RUN_TEST(test_every_key_can_be_saved_and_a_failed_save_keeps_the_file);
    RUN_TEST(test_only_a_lone_escape_interrupts_playback);
    TEST_REPORT();
}
