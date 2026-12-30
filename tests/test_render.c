#include "lhiew/types.h"
#include "test_harness.h"
#include "lhiew/append_buffer.h"
#include "lhiew/architecture.h"
#include "lhiew/editor.h"
#include "lhiew/executable.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"
#include "lhiew/render.h"
#include "lhiew/text_layout.h"
#include "lhiew/xlat.h"

#include <unistd.h>

TEST_PATH(TMP_FILE);
TEST_PATH(TMP_BACKUP);

static void teardown(void);

static int setup_file_data(const void *data, size_t len) {
    /* Write a temporary file and view it. */
    FILE *f = fopen(TMP_FILE, "wb");
    if (!f)
        return 0;
    size_t written = fwrite(data, 1, len, f);
    int closed = fclose(f);
    if (written != len || closed != 0)
        return 0;

    RESET_GLOBAL_CFG();
    global_cfg.fp = fopen(TMP_FILE, "rb");
    global_cfg.filename = strdup(TMP_FILE);
    global_cfg.cur_screencols = 80;
    global_cfg.screencols = 80;

    if (!global_cfg.fp || !global_cfg.filename || !reload_file_in_editor()) {
        teardown();
        return 0;
    }
    global_cfg.numrows = global_cfg.num_bytes / global_cfg.cur_screencols + 1;
    global_cfg.screenrows = 24;
    return 1;
}

static void teardown(void) {
    free(global_cfg.disassembler_buffer);
    global_cfg.disassembler_buffer = NULL;
    if (global_cfg.fp) { fclose(global_cfg.fp); global_cfg.fp = NULL; }
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    unlink(TMP_FILE);
    unlink(TMP_BACKUP);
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

/* Check actual terminal cells, including explicit positioning in tiny windows. */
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
            /* EL at a pending wrap erases the last cell just written. */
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
        } else if (byte >= 0x80) {
            uint32_t cp = 0;
            size_t seq_len = 0;
            if (!xlat_decode_utf8((const uint8_t *)ab->buffer + i, ab->len - i, &cp, &seq_len))
                return 0;
            size_t w = text_character_columns(cp);
            if (!w || row >= rows || col + w > cols)
                return 0;
            col += w;
            i += seq_len - 1;
        } else {
            if (byte < 32 || byte >= 127 || row >= rows || col >= cols)
                return 0;
            ++col;
        }
    }
    return 1;
}

static void test_draw_row_text_printable(void) {
    const char data[] = "ABCDEFGHIJ";
    ASSERT(setup_file_data(data, 10));
    global_cfg.cur_screencols = 10;
    global_cfg.numrows = 1;
    global_cfg.cy = 0;

    append_buffer ab = ABUF_INIT;
    draw_row_text(0, &ab);

    ASSERT_EQ(ab.len, (size_t)10);
    ASSERT(memcmp(ab.buffer, "ABCDEFGHIJ", 10) == 0);

    free_append_buffer(&ab);
    teardown();
}

static void test_draw_row_text_control_chars(void) {
    /* Control chars (0x01-0x1a) should render as '.' */
    const uint8_t data[] = {0x01, 0x02, 0x0A, 0x41};
    ASSERT(setup_file_data(data, 4));
    global_cfg.cur_screencols = 4;
    global_cfg.numrows = 1;
    global_cfg.cy = 0;

    append_buffer ab = ABUF_INIT;
    draw_row_text(0, &ab);

    ASSERT_EQ(ab.len, (size_t)4);
    ASSERT_EQ(ab.buffer[0], '.');
    ASSERT_EQ(ab.buffer[1], '.');
    ASSERT_EQ(ab.buffer[2], '.');
    ASSERT_EQ(ab.buffer[3], 'A');

    free_append_buffer(&ab);
    teardown();
}

static void test_draw_row_text_high_bytes(void) {
    /* Non-printable, non-control bytes should render as '?' */
    const uint8_t data[] = {0x80, 0xFF};
    ASSERT(setup_file_data(data, 2));
    global_cfg.cur_screencols = 2;
    global_cfg.numrows = 1;
    global_cfg.cy = 0;

    append_buffer ab = ABUF_INIT;
    draw_row_text(0, &ab);

    ASSERT_EQ(ab.len, (size_t)2);
    ASSERT_EQ(ab.buffer[0], '?');
    ASSERT_EQ(ab.buffer[1], '?');

    free_append_buffer(&ab);
    teardown();
}

static void test_editor_scroll_down(void) {
    RESET_GLOBAL_CFG();
    global_cfg.screenrows = 24;
    global_cfg.cur_screencols = 80;
    global_cfg.numrows = 100;
    global_cfg.rowoff = 0;
    global_cfg.cy = 30;
    global_cfg.cx = 5;

    editor_scroll();

    /* cy(30) >= rowoff(0) + screenrows(24), so rowoff = 30-24+1 = 7 */
    ASSERT_EQ(global_cfg.rowoff, (size_t)7);
}

static void test_editor_scroll_up(void) {
    RESET_GLOBAL_CFG();
    global_cfg.screenrows = 24;
    global_cfg.cur_screencols = 80;
    global_cfg.numrows = 100;
    global_cfg.rowoff = 20;
    global_cfg.cy = 10;
    global_cfg.cx = 0;

    editor_scroll();

    /* cy(10) < rowoff(20), so rowoff = cy = 10 */
    ASSERT_EQ(global_cfg.rowoff, (size_t)10);
}

static void test_set_status_message(void) {
    RESET_GLOBAL_CFG();
    editor_set_status_message("test %d", 42);
    ASSERT_STR_EQ(global_cfg.statusmsg, "test 42");
    ASSERT_GT(global_cfg.statusmsg_time, (time_t)0);
}

static void test_text_rows_use_displayed_row_length(void) {
    const char data[] = "ABCDEFGHIJKLM";
    ASSERT(setup_file_data(data, sizeof(data) - 1));
    global_cfg.cur_screencols = 5;
    global_cfg.cy = 2;
    append_buffer ab = ABUF_INIT;
    draw_row_text(0, &ab);
    ASSERT_EQ(ab.len, (size_t)5);
    ASSERT(memcmp(ab.buffer, "ABCDE", 5) == 0);
    free_append_buffer(&ab);

    global_cfg.cy = 0;
    global_cfg.rowoff = 1;
    draw_row_text(1, &ab);
    ASSERT_EQ(ab.len, (size_t)3);
    ASSERT(memcmp(ab.buffer, "KLM", 3) == 0);
    free_append_buffer(&ab);
    draw_row_text(2, &ab);
    ASSERT_EQ(ab.len, (size_t)0);
    free_append_buffer(&ab);
    teardown();
}

static void test_hex_partial_and_missing_rows(void) {
    const char data[] = "ABCDEFGHIJKLMNOPQR";
    ASSERT(setup_file_data(data, sizeof(data) - 1));
    global_cfg.mode = HEX_MODE;
    global_cfg.cur_byte = 17;
    editor_resize(5, 80);
    append_buffer ab = ABUF_INIT;
    draw_row_hex(0, &ab);
    char *plain = plain_output(&ab);
    ASSERT_EQ(strlen(plain), (size_t)77);
    ASSERT(strstr(plain, "00000000  41 42 43 44") != NULL);
    ASSERT(strstr(plain, "|ABCDEFGHIJKLMNOP|") != NULL);
    free(plain);
    free_append_buffer(&ab);

    global_cfg.rowoff = 1;
    draw_row_hex(0, &ab);
    plain = plain_output(&ab);
    ASSERT_EQ(strlen(plain), (size_t)77);
    ASSERT(strstr(plain, "00000010  51 52 ") != NULL);
    ASSERT(strstr(plain, "|QR              |") != NULL);
    ASSERT_EQ(memchr(ab.buffer, '\0', ab.len), NULL);
    ASSERT_GT(ab.len, strlen(plain));
    free(plain);
    free_append_buffer(&ab);
    draw_row_hex(1, &ab);
    ASSERT_EQ(ab.len, (size_t)1);
    ASSERT_EQ(ab.buffer[0], '~');
    free_append_buffer(&ab);
    teardown();
}

static void test_disassembler_compact_and_wide_rows(void) {
    const uint8_t data[] = {0x90};
    ASSERT(setup_file_data(data, sizeof(data)));
    global_cfg.mode = DISASSEMBLER_MODE;
    const size_t widths[] = {24, 40, 80, 120};
    for (size_t i = 0; i < sizeof(widths) / sizeof(widths[0]); ++i) {
        editor_resize(5, widths[i]);
        global_cfg.disassembler_buffer[0].start_byte = 0;
        global_cfg.disassembler_buffer[0].end_byte = 1;
        strcpy(global_cfg.disassembler_buffer[0].diss_str,
               "mov %very_long_source_operand, %very_long_destination_operand");
        append_buffer ab = ABUF_INIT;
        draw_row_disassembler(0, &ab);
        char *plain = plain_output(&ab);
        ASSERT(strlen(plain) <= widths[i]);
        ASSERT(strstr(plain, "00000000  ") != NULL);
        ASSERT(strstr(plain, "mov ") != NULL);
        if (widths[i] < 80) {
            ASSERT(strstr(plain, "90") == NULL);
            ASSERT_EQ(plain[strlen(plain) - 1], '~');
        } else {
            ASSERT(strstr(plain, "90") != NULL);
        }
        ASSERT_GT(ab.len, strlen(plain));
        ASSERT_EQ(memchr(ab.buffer, '\0', ab.len), NULL);
        free(plain);
        free_append_buffer(&ab);
    }
    teardown();
}

static void test_frames_fit_supported_sizes_in_all_modes(void) {
    uint8_t data[257];
    memset(data, 0x90, sizeof(data));
    ASSERT(setup_file_data(data, sizeof(data)));
    const size_t widths[] = {24, 25, 31, 40, 63, 65, 66, 76, 77, 79, 80, 81, 120};
    const size_t heights[] = {5, 6, 8, 24};
    for (int mode = TEXT_MODE; mode <= DISASSEMBLER_MODE; ++mode) {
        global_cfg.mode = (editorMode)mode;
        for (size_t w = 0; w < sizeof(widths) / sizeof(widths[0]); ++w) {
            for (size_t h = 0; h < sizeof(heights) / sizeof(heights[0]); ++h) {
                global_cfg.cur_byte = sizeof(data) - 1;
                editor_resize(heights[h], widths[w]);
                append_buffer ab = ABUF_INIT;
                editor_draw_screen(&ab);
                ASSERT(frame_fits(&ab, heights[h], widths[w]));
                char *plain = plain_output(&ab);
                ASSERT(strstr(plain, "256:257") != NULL);
                ASSERT(strstr(plain, "quit") != NULL);
                if (mode == DISASSEMBLER_MODE)
                    ASSERT(strstr(plain, "nop") != NULL);
                free(plain);
                free_append_buffer(&ab);
            }
        }
    }
    teardown();
}

static void test_tiny_window_message_and_recovery(void) {
    const char data[] = "ABC";
    ASSERT(setup_file_data(data, sizeof(data) - 1));
    const size_t sizes[][2] = {{1, 1}, {1, 24}, {2, 40}, {4, 80}, {8, 12}, {5, 23}};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        editor_resize(sizes[i][0], sizes[i][1]);
        append_buffer ab = ABUF_INIT;
        editor_draw_screen(&ab);
        ASSERT(frame_fits(&ab, sizes[i][0], sizes[i][1]));
        char *plain = plain_output(&ab);
        if (sizes[i][1] >= 12)
            ASSERT(strstr(plain, "24x5") != NULL);
        if (sizes[i][1] >= 24)
            ASSERT(strstr(plain, "quit") != NULL);
        free(plain);
        free_append_buffer(&ab);
    }

    editor_resize(5, 24);
    append_buffer ab = ABUF_INIT;
    editor_draw_screen(&ab);
    ASSERT(frame_fits(&ab, 5, 24));
    char *plain = plain_output(&ab);
    ASSERT(strstr(plain, "ABC") != NULL);
    ASSERT(strstr(plain, "TEXT") != NULL);
    ASSERT(strstr(plain, "small") == NULL);
    free(plain);
    free_append_buffer(&ab);
    teardown();
}

static void test_empty_and_eof_frames_fit(void) {
    const char data[] = "ABCDEFGHIJKLMNOPQRSTUVWX";
    ASSERT(setup_file_data(data, sizeof(data) - 1));
    global_cfg.cur_byte = global_cfg.num_bytes;
    for (int mode = TEXT_MODE; mode <= DISASSEMBLER_MODE; ++mode) {
        global_cfg.mode = (editorMode)mode;
        editor_resize(5, 24);
        append_buffer ab = ABUF_INIT;
        editor_draw_screen(&ab);
        ASSERT(frame_fits(&ab, 5, 24));
        free_append_buffer(&ab);
    }
    teardown();
    RESET_GLOBAL_CFG();
    for (int mode = TEXT_MODE; mode <= DISASSEMBLER_MODE; ++mode) {
        global_cfg.mode = (editorMode)mode;
        editor_resize(5, 24);
        append_buffer ab = ABUF_INIT;
        editor_draw_screen(&ab);
        ASSERT(frame_fits(&ab, 5, 24));
        free_append_buffer(&ab);
    }
    free(global_cfg.disassembler_buffer);
    global_cfg.disassembler_buffer = NULL;
}

static void test_status_and_messages_sanitize_control_bytes(void) {
    const char data[] = "ABC";
    ASSERT(setup_file_data(data, sizeof(data) - 1));
    free(global_cfg.filename);
    global_cfg.filename = strdup("/tmp/bad\x1b[2J\nname");
    editor_resize(5, 40);
    editor_set_status_message("bad\x1b[2J\tmessage");
    append_buffer ab = ABUF_INIT;
    editor_draw_screen(&ab);
    ASSERT(frame_fits(&ab, 5, 40));
    char *plain = plain_output(&ab);
    ASSERT(strstr(plain, "bad@[2J.name") != NULL);
    ASSERT(strstr(plain, "bad@[2J.message") != NULL);
    free(plain);
    free_append_buffer(&ab);
    teardown();
}

static void test_edit_cursor_and_prompts_fit_after_resize(void) {
    const char data[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    ASSERT(setup_file_data(data, sizeof(data) - 1));
    global_cfg.mode = HEX_MODE;
    ASSERT(hex_edit_begin());
    const size_t widths[] = {24, 31, 40, 80, 120};
    for (size_t i = 0; i < sizeof(widths) / sizeof(widths[0]); ++i) {
        global_cfg.cur_byte = sizeof(data) - 2;
        editor_resize(5, widths[i]);
        for (int pane = 0; pane < 3; ++pane) {
            global_cfg.edit_ascii = pane == 2;
            global_cfg.edit_nibble = pane == 1;
            append_buffer frame = ABUF_INIT;
            editor_draw_screen(&frame);
            ASSERT(frame_fits(&frame, 5, widths[i]));
            free_append_buffer(&frame);
        }
        /* Prompts must fit even the minimum supported screen and a full
           machine-width offset must remain visible while being entered. */
        global_cfg.goto_prompt = 1;
        snprintf(global_cfg.goto_input, sizeof(global_cfg.goto_input), "0x%zx", SIZE_MAX);
        global_cfg.goto_length = strlen(global_cfg.goto_input);
        append_buffer ab = ABUF_INIT;
        editor_draw_screen(&ab);
        ASSERT(frame_fits(&ab, 5, widths[i]));
        char *plain = plain_output(&ab);
        ASSERT(strstr(plain, global_cfg.goto_input) != NULL);
        free(plain);
        free_append_buffer(&ab);
        global_cfg.goto_prompt = 0;
        global_cfg.edit_exit_prompt = 1;
        editor_draw_screen(&ab);
        ASSERT(frame_fits(&ab, 5, widths[i]));
        plain = plain_output(&ab);
        ASSERT(strstr(plain, "Unsaved changes") != NULL);
        ASSERT(strstr(plain, "s save d discard") != NULL ||
               strstr(plain, "s save | d discard") != NULL);
        free(plain);
        free_append_buffer(&ab);
        global_cfg.edit_exit_prompt = 0;
    }
    hex_edit_cancel();
    teardown();
}

static void test_long_prompts_scroll_and_sanitize_input(void) {
    RESET_GLOBAL_CFG();
    editor_resize(5, 24);
    global_cfg.search_prompt = 1;
    global_cfg.search_input_length = sizeof(global_cfg.search_input) - 1;
    memset(global_cfg.search_input, 'a', global_cfg.search_input_length);
    global_cfg.search_input[global_cfg.search_input_length] = '\0';
    append_buffer ab = ABUF_INIT;
    editor_draw_screen(&ab);
    ASSERT(frame_fits(&ab, 5, 24));
    char *plain = plain_output(&ab);
    ASSERT(strstr(plain, "< aaaaaaaaaaaaaaaaaaaaa") != NULL);
    free(plain);
    free_append_buffer(&ab);

    global_cfg.search_prompt = 0;
    global_cfg.executable_browser = 1;
    global_cfg.executable_prompt = 1;
    global_cfg.executable_input_length = sizeof(global_cfg.executable_input) - 1;
    memset(global_cfg.executable_input, 'b', global_cfg.executable_input_length);
    memcpy(global_cfg.executable_input + global_cfg.executable_input_length - 3, "\x1b\n\xff", 4);
    editor_draw_screen(&ab);
    ASSERT(frame_fits(&ab, 5, 24));
    plain = plain_output(&ab);
    ASSERT(strstr(plain, "< bbbbbbbbbbbbbbbbbb@.?") != NULL);
    free(plain);
    free_append_buffer(&ab);
    free(global_cfg.disassembler_buffer);
}

static void test_rows_highlight_only_the_given_cursor(void) {
    const uint8_t data[] = "0123456789abcdef";
    ASSERT(setup_file_data(data, 16));
    global_cfg.cur_screencols = 8;
    /* The view's own cursor must not leak into a row drawn without one. */
    global_cfg.cur_byte = 5;
    const disassemblerRow instruction = {.start_byte = 5, .end_byte = 7, .address = 5, .diss_str = "nop"};
    append_buffer ab = ABUF_INIT;
    draw_hex_at(&ab, 5, 3, NO_CURSOR);
    draw_instruction(&ab, &instruction, NO_CURSOR);
    draw_text_at(&ab, 5, 3);
    append_to_buffer(&ab, "", 1);
    ASSERT_STR_EQ(ab.buffer,
                  "00000005  35 36 37                 |567     |"
                  "00000005  3536                            nop567");
    free_append_buffer(&ab);

    draw_hex_at(&ab, 5, 3, 6);
    append_to_buffer(&ab, "", 1);
    ASSERT_STR_EQ(ab.buffer, "00000005  35 \x1b[7m36\x1b[m 37 "
                             "                |5\x1b[7m6\x1b[m7     |");
    free_append_buffer(&ab);
    draw_instruction(&ab, &instruction, 6);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "\x1b[7mnop\x1b[m") != NULL);
    free_append_buffer(&ab);
    teardown();
}

static void test_offset_formatting_up_to_four_gib_unchanged(void) {
    char buf[24];
    RESET_GLOBAL_CFG();
    global_cfg.num_bytes = 256;
    global_cfg.screencols = 120;
    ASSERT_EQ(editor_offset_width(), (size_t)8);
    ASSERT_EQ(editor_format_offset(buf, sizeof(buf), 0x10, 0), (size_t)8);
    ASSERT_STR_EQ(buf, "00000010");
    ASSERT_EQ(editor_format_offset(buf, sizeof(buf), 0x10, 1), (size_t)8);
    ASSERT_STR_EQ(buf, "00000010");

    /* Exact 4 GiB - 1 boundary still uses 8-digit 32-bit offsets. */
    global_cfg.num_bytes = (size_t)UINT32_MAX;
    global_cfg.cur_byte = (size_t)UINT32_MAX;
    global_cfg.screencols = 120;
    ASSERT_EQ(editor_offset_width(), (size_t)8);
    ASSERT_EQ(editor_format_offset(buf, sizeof(buf), (size_t)UINT32_MAX, 0), (size_t)8);
    ASSERT_STR_EQ(buf, "ffffffff");
    ASSERT_EQ(editor_format_offset(buf, sizeof(buf), (size_t)UINT32_MAX, 1), (size_t)8);
    ASSERT_STR_EQ(buf, "ffffffff");

    append_buffer ab = ABUF_INIT;
    editor_draw_status_bar(&ab);
    char *plain = plain_output(&ab);
    ASSERT(strstr(plain, "4294967295:4294967295") != NULL);
    ASSERT(strchr(plain, '\'') == NULL);
    free(plain);
    free_append_buffer(&ab);
}

static void test_offset_formatting_above_four_gib(void) {
    if (SIZE_MAX <= UINT32_MAX) {
        printf("  SKIP 64-bit offsets on 32-bit size_t\n");
        return;
    }
    char buf[24];
    const size_t large_offset = (size_t)(UINT64_C(0x100000000) + 0x70);
    const size_t large_size = (size_t)(UINT64_C(0x100000000) + 0x80);

    /* Create a sparse > 4 GiB file with a few bytes at large_offset. */
    FILE *f = fopen(TMP_FILE, "wb");
    ASSERT(f != NULL);
    ASSERT_EQ(ftruncate(fileno(f), (off_t)large_size), 0);
    ASSERT_EQ(fseeko(f, (off_t)large_offset, SEEK_SET), 0);
    const uint8_t bytes[16] = {0x90, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47,
                               0x48, 0x49, 0x4a, 0x4b, 0x4c, 0x4d, 0x4e, 0x4f};
    ASSERT_EQ(fwrite(bytes, 1, sizeof(bytes), f), sizeof(bytes));
    ASSERT_EQ(fclose(f), 0);

    RESET_GLOBAL_CFG();
    global_cfg.fp = fopen(TMP_FILE, "rb");
    global_cfg.filename = strdup(TMP_FILE);
    ASSERT(global_cfg.fp != NULL && global_cfg.filename != NULL);
    ASSERT(reload_file_in_editor());
    ASSERT_EQ(global_cfg.num_bytes, large_size);
    global_cfg.cur_byte = large_offset;

    /* Wide screen (> 89 cols): high'low32 in gutter AND status bar. */
    global_cfg.mode = HEX_MODE;
    editor_resize(8, 90);
    ASSERT_EQ(editor_offset_width(), (size_t)10);
    ASSERT_EQ(editor_format_offset(buf, sizeof(buf), large_offset, 0), (size_t)10);
    ASSERT_STR_EQ(buf, "1'00000070");
    ASSERT_EQ(editor_format_offset(buf, sizeof(buf), 0, 0), (size_t)10);
    ASSERT_STR_EQ(buf, "0'00000000");

    append_buffer ab = ABUF_INIT;
    draw_hex_at(&ab, large_offset, 16, large_offset);
    char *plain = plain_output(&ab);
    ASSERT(strncmp(plain, "1'00000070  90 41 42", 20) == 0);
    ASSERT_EQ(strlen(plain), editor_offset_width() + 5 + global_cfg.cur_screencols * 4);
    ASSERT(strlen(plain) <= global_cfg.screencols);
    free(plain);
    free_append_buffer(&ab);

    const disassemblerRow row = {
        .start_byte = large_offset,
        .end_byte = large_offset + 1,
        .address = (uint64_t)large_offset,
        .diss_str = "nop",
    };
    draw_instruction(&ab, &row, large_offset);
    plain = plain_output(&ab);
    ASSERT(strncmp(plain, "1'00000070  ", 12) == 0);
    ASSERT(strstr(plain, "nop") != NULL);
    free(plain);
    free_append_buffer(&ab);

    editor_draw_status_bar(&ab);
    plain = plain_output(&ab);
    ASSERT(strstr(plain, "1'00000070:1'00000080") != NULL);
    free(plain);
    free_append_buffer(&ab);

    editor_draw_screen(&ab);
    ASSERT(frame_fits(&ab, 8, 90));
    free_append_buffer(&ab);

    /* Narrow screen (<= 79 cols): low 32 bits in gutter, full high'low32 in status bar. */
    editor_resize(8, 79);
    ASSERT_EQ(editor_offset_width(), (size_t)8);
    ASSERT_EQ(editor_format_offset(buf, sizeof(buf), large_offset, 0), (size_t)8);
    ASSERT_STR_EQ(buf, "00000070");
    ASSERT_EQ(editor_format_offset(buf, sizeof(buf), large_offset, 1), (size_t)10);
    ASSERT_STR_EQ(buf, "1'00000070");

    draw_hex_at(&ab, large_offset, 16, large_offset);
    plain = plain_output(&ab);
    ASSERT(strncmp(plain, "00000070  90 41 42", 18) == 0);
    ASSERT(strchr(plain, '\'') == NULL);
    ASSERT_EQ(strlen(plain), editor_offset_width() + 5 + global_cfg.cur_screencols * 4);
    ASSERT(strlen(plain) <= global_cfg.screencols);
    free(plain);
    free_append_buffer(&ab);

    draw_instruction(&ab, &row, large_offset);
    plain = plain_output(&ab);
    ASSERT(strncmp(plain, "00000070  ", 10) == 0);
    ASSERT(strchr(plain, '\'') == NULL);
    free(plain);
    free_append_buffer(&ab);

    editor_draw_status_bar(&ab);
    plain = plain_output(&ab);
    ASSERT(strstr(plain, "1'00000070:1'00000080") != NULL);
    free(plain);
    free_append_buffer(&ab);

    editor_draw_screen(&ab);
    ASSERT(frame_fits(&ab, 8, 79));
    free_append_buffer(&ab);

    /* Commands have no status bar and print the offset in full. */
    global_cfg.full_offsets = 1;
    ASSERT_EQ(editor_offset_width(), (size_t)10);
    ASSERT_EQ(editor_format_offset(buf, sizeof(buf), large_offset, 0), (size_t)10);
    global_cfg.full_offsets = 0;

    /* Very narrow screen (24 cols): status bar falls back to @high'low32 and still fits. */
    editor_resize(5, 24);
    ASSERT_EQ(editor_offset_width(), (size_t)8);
    editor_draw_status_bar(&ab);
    plain = plain_output(&ab);
    ASSERT(strstr(plain, "@1'00000070") != NULL);
    free(plain);
    free_append_buffer(&ab);

    editor_draw_screen(&ab);
    ASSERT(frame_fits(&ab, 5, 24));
    free_append_buffer(&ab);

    /* Hex mode column layout stays consistent across widths for > 4 GiB files. */
    const size_t widths[] = {24, 40, 79, 80, 90, 100, 120};
    for (size_t i = 0; i < sizeof(widths) / sizeof(widths[0]); ++i) {
        editor_resize(8, widths[i]);
        ASSERT_EQ(editor_offset_width(), widths[i] > 79 ? (size_t)10 : (size_t)8);
        ASSERT(global_cfg.cur_screencols * 4 + editor_offset_width() + 5 <= widths[i]);
        draw_hex_at(&ab, large_offset, global_cfg.cur_screencols, large_offset);
        plain = plain_output(&ab);
        ASSERT_EQ(strlen(plain), global_cfg.cur_screencols * 4 + editor_offset_width() + 5);
        ASSERT(strlen(plain) <= widths[i]);
        free(plain);
        free_append_buffer(&ab);
    }

    /* Multi-digit upper 32-bit offsets pad cleanly to the file's upper width. */
    global_cfg.num_bytes = (size_t)UINT64_C(0x123400000000);
    global_cfg.screencols = 120;
    ASSERT_EQ(editor_offset_width(), (size_t)13);
    ASSERT_EQ(editor_format_offset(buf, sizeof(buf), (size_t)UINT64_C(0x5600000010), 0), (size_t)13);
    ASSERT_STR_EQ(buf, "0056'00000010");
    global_cfg.screencols = 79;
    ASSERT_EQ(editor_offset_width(), (size_t)8);
    ASSERT_EQ(editor_format_offset(buf, sizeof(buf), (size_t)UINT64_C(0x5600000010), 0), (size_t)8);
    ASSERT_STR_EQ(buf, "00000010");
    ASSERT_EQ(editor_format_offset(buf, sizeof(buf), (size_t)UINT64_C(0x5600000010), 1), (size_t)13);
    ASSERT_STR_EQ(buf, "0056'00000010");

    /* Full 64-bit SIZE_MAX width is 8 + 1 + 8 = 17 on wide screens. */
    global_cfg.num_bytes = SIZE_MAX;
    global_cfg.screencols = 120;
    ASSERT_EQ(editor_offset_width(), (size_t)17);
    ASSERT_EQ(editor_format_offset(buf, sizeof(buf), SIZE_MAX, 0), (size_t)17);
    ASSERT_STR_EQ(buf, "ffffffff'ffffffff");

    teardown();
}

static void test_fixup_highlighting_in_hex_and_disasm(void) {
    uint8_t mz[512];
    memset(mz, 0x90, sizeof(mz));
    memcpy(mz, "MZ", 2);
    mz[2] = 0; mz[3] = 0;      /* last page = 512 */
    mz[4] = 1; mz[5] = 0;      /* 1 page */
    mz[6] = 1; mz[7] = 0;      /* 1 relocation */
    mz[8] = 4; mz[9] = 0;      /* 4 paragraphs = 0x40 header bytes */
    mz[24] = 0x1c; mz[25] = 0; /* e_lfarlc = 0x1c */
    mz[0x1c] = 0; mz[0x1d] = 0;/* off = 0 */
    mz[0x1e] = 0; mz[0x1f] = 0;/* seg = 0 -> file offset 0x40..0x41 */

    ASSERT(setup_file_data(mz, sizeof(mz)));
    ASSERT(executable_is_fixup(0x40));
    ASSERT(executable_is_fixup(0x41));
    ASSERT(!executable_is_fixup(0x42));

    global_cfg.mode = HEX_MODE;
    editor_resize(8, 80);

    /* With cursor != NO_CURSOR, relocated bytes 0x40..0x41 get ANSI fixup color. */
    append_buffer ab = ABUF_INIT;
    draw_hex_at(&ab, 0x40, 4, 0x43);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "\x1b[33m90\x1b[m") != NULL);
    ASSERT(strstr(ab.buffer, "\x1b[7m90\x1b[m") != NULL);
    free_append_buffer(&ab);

    /* With NO_CURSOR (CLI output), zero ANSI escapes are emitted. */
    draw_hex_at(&ab, 0x40, 4, NO_CURSOR);
    ASSERT(memchr(ab.buffer, '\x1b', ab.len) == NULL);
    free_append_buffer(&ab);

    /* Disassembly row overlapping fixup gets highlighted when cursor != NO_CURSOR. */
    const disassemblerRow row = {
        .start_byte = 0x40, .end_byte = 0x42, .address = 0x40, .diss_str = "mov $0x90, %ax"
    };
    draw_instruction(&ab, &row, 0x43);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "\x1b[33mmov $0x90, %ax\x1b[m") != NULL);
    free_append_buffer(&ab);

    draw_instruction(&ab, &row, NO_CURSOR);
    ASSERT(memchr(ab.buffer, '\x1b', ab.len) == NULL);
    free_append_buffer(&ab);

    executable_fixups_clear();
    teardown();
}

static void test_menus_mark_the_last_item_for_a_choice_past_the_end(void) {
    ASSERT(setup_file_data("ABC", 3));
    editor_resize(60, 80);
    for (int architecture = 0; architecture < 2; ++architecture) {
        global_cfg.view_menu = !architecture;
        global_cfg.architecture_menu = architecture;
        global_cfg.view_choice = global_cfg.architecture_choice = 1000;
        append_buffer ab = ABUF_INIT;
        editor_draw_screen(&ab);
        char *plain = plain_output(&ab);
        size_t count = architecture ? architecture_profile_count() : EDITOR_MODE_COUNT;
        char title[64], item[64];
        snprintf(title, sizeof(title), "Architecture %zu/%zu ", count, count);
        snprintf(item, sizeof(item), "\r\n>  %s\r\n",
                 architecture ? architecture_profile(count - 1)->name : "3 Assembly");
        ASSERT(!strncmp(plain, architecture ? title : "View\r\n", architecture ? strlen(title) : 6));
        ASSERT(strstr(plain, item) != NULL);
        free(plain);
        free_append_buffer(&ab);
    }
    teardown();
}

static void test_status_bar_utf8_filename(void) {
    const char data[] = "ABC";
    ASSERT(setup_file_data(data, sizeof(data) - 1));

    /* Cyrillic and accented Latin filenames render intact and fit across widths. */
    free(global_cfg.filename);
    global_cfg.filename = strdup("/tmp/\xd0\xbe\xd1\x82\xd1\x87\xd1\x91\xd1\x82_caf\xc3\xa9.bin");
    ASSERT(global_cfg.filename != NULL);
    for (size_t w = 24; w <= 80; ++w) {
        editor_resize(5, w);
        append_buffer ab = ABUF_INIT;
        editor_draw_screen(&ab);
        ASSERT(frame_fits(&ab, 5, w));
        if (w == 80) {
            char *plain = plain_output(&ab);
            ASSERT(strstr(plain, "\xd0\xbe\xd1\x82\xd1\x87\xd1\x91\xd1\x82_caf\xc3\xa9.bin") != NULL);
            ASSERT(strchr(plain, '?') == NULL);
            free(plain);
        }
        free_append_buffer(&ab);
    }

    /* Double-width CJK filenames fit intact when wide and truncate cleanly with '~'
       at both odd and even column budgets without splitting UTF-8 sequences. */
    free(global_cfg.filename);
    global_cfg.filename = strdup("/tmp/\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x83\x87\xe3\x83\xbc\xe3\x82\xbf.bin");
    ASSERT(global_cfg.filename != NULL);
    {
        editor_resize(5, 80);
        append_buffer ab = ABUF_INIT;
        editor_draw_screen(&ab);
        ASSERT(frame_fits(&ab, 5, 80));
        char *plain = plain_output(&ab);
        ASSERT(strstr(plain, "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x83\x87\xe3\x83\xbc\xe3\x82\xbf.bin") != NULL);
        free(plain);
        free_append_buffer(&ab);
    }
    int saw_odd_trunc = 0, saw_even_trunc = 0;
    for (size_t w = 24; w <= 60; ++w) {
        editor_resize(5, w);
        append_buffer ab = ABUF_INIT;
        editor_draw_screen(&ab);
        ASSERT(frame_fits(&ab, 5, w));
        free_append_buffer(&ab);

        append_buffer sb = ABUF_INIT;
        editor_draw_status_bar(&sb);
        ASSERT(frame_fits(&sb, 2, w));
        char *plain = plain_output(&sb);
        if (strstr(plain, "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x83\x87\xe3\x83\xbc\xe3\x82\xbf.bin") == NULL) {
            ASSERT(strchr(plain, '~') != NULL);
            if (w % 2)
                saw_odd_trunc = 1;
            else
                saw_even_trunc = 1;
        }
        free(plain);
        free_append_buffer(&sb);
    }
    ASSERT(saw_odd_trunc && saw_even_trunc);

    /* Very tight budgets (including 0, 1, 2, 3 columns) in disassembly mode also fit. */
    global_cfg.mode = DISASSEMBLER_MODE;
    for (size_t w = 24; w <= 45; ++w) {
        editor_resize(5, w);
        append_buffer ab = ABUF_INIT;
        editor_draw_screen(&ab);
        ASSERT(frame_fits(&ab, 5, w));
        free_append_buffer(&ab);
    }
    global_cfg.mode = TEXT_MODE;

    /* Invalid UTF-8, C1 controls, soft hyphen, and combining marks fall back to '?'. */
    const struct {
        const char *path;
        const char *expected;
    } unsafe_cases[] = {
        {"/tmp/bad_\xff\xfe.bin", "bad_??.bin"},
        {"/tmp/c1_\xc2\x85.bin", "c1_?.bin"},
        {"/tmp/shy_\xc2\xad.bin", "shy_?.bin"},
        {"/tmp/comb_e\xcc\x81.bin", "comb_e?.bin"},
    };
    editor_resize(5, 80);
    for (size_t i = 0; i < sizeof(unsafe_cases) / sizeof(unsafe_cases[0]); ++i) {
        free(global_cfg.filename);
        global_cfg.filename = strdup(unsafe_cases[i].path);
        ASSERT(global_cfg.filename != NULL);
        append_buffer ab = ABUF_INIT;
        editor_draw_screen(&ab);
        ASSERT(frame_fits(&ab, 5, 80));
        char *plain = plain_output(&ab);
        ASSERT(strstr(plain, unsafe_cases[i].expected) != NULL);
        free(plain);
        free_append_buffer(&ab);
    }

    teardown();
}

int main(void) {
    test_path(TMP_FILE, "render.bin");
    test_path(TMP_BACKUP, "render.bin.backup");
    printf("test_render:\n");
    RUN_TEST(test_draw_row_text_printable);
    RUN_TEST(test_draw_row_text_control_chars);
    RUN_TEST(test_draw_row_text_high_bytes);
    RUN_TEST(test_editor_scroll_down);
    RUN_TEST(test_editor_scroll_up);
    RUN_TEST(test_set_status_message);
    RUN_TEST(test_text_rows_use_displayed_row_length);
    RUN_TEST(test_hex_partial_and_missing_rows);
    RUN_TEST(test_disassembler_compact_and_wide_rows);
    RUN_TEST(test_frames_fit_supported_sizes_in_all_modes);
    RUN_TEST(test_tiny_window_message_and_recovery);
    RUN_TEST(test_empty_and_eof_frames_fit);
    RUN_TEST(test_status_and_messages_sanitize_control_bytes);
    RUN_TEST(test_edit_cursor_and_prompts_fit_after_resize);
    RUN_TEST(test_long_prompts_scroll_and_sanitize_input);
    RUN_TEST(test_rows_highlight_only_the_given_cursor);
    RUN_TEST(test_offset_formatting_up_to_four_gib_unchanged);
    RUN_TEST(test_offset_formatting_above_four_gib);
    RUN_TEST(test_fixup_highlighting_in_hex_and_disasm);
    RUN_TEST(test_menus_mark_the_last_item_for_a_choice_past_the_end);
    RUN_TEST(test_status_bar_utf8_filename);
    TEST_REPORT();
}
