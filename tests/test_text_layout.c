#include "lhiew/types.h"
#include "test_harness.h"
#include "lhiew/append_buffer.h"
#include "lhiew/block_ops.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/input.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"
#include "lhiew/text_layout.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

TEST_PATH(TMP_TEXT);
TEST_PATH(TMP_PRINT);

static int open_text(const void *bytes, size_t size, size_t rows, size_t columns) {
    FILE *file = fopen(TMP_TEXT, "wb");
    if (!file || fwrite(bytes, 1, size, file) != size || fclose(file) != 0)
        return 0;
    init_editor(rows + 2, columns);
    return open_file(TMP_TEXT);
}

static void close_text(void) {
    if (global_cfg.fp)
        fclose(global_cfg.fp);
    free(global_cfg.filename);
    free(global_cfg.disassembler_buffer);
    RESET_GLOBAL_CFG();
    unlink(TMP_TEXT);
}

/* The rows on screen, one per line, without escape sequences. */
static char *screen_rows(void) {
    static char text[8192];
    append_buffer ab = ABUF_INIT;
    size_t length = 0;
    switch_mode();
    editor_scroll();
    editor_draw_rows(&ab);
    for (size_t i = 0; i < ab.len && length + 1 < sizeof(text); ++i) {
        if (ab.buffer[i] == '\x1b') {
            while (i < ab.len && ab.buffer[i] != 'K' && ab.buffer[i] != 'm')
                ++i;
        } else if (ab.buffer[i] != '\r') {
            text[length++] = ab.buffer[i];
        }
    }
    text[length] = '\0';
    free_append_buffer(&ab);
    return text;
}

static void press(int key, size_t times) {
    while (times--)
        editor_move_cursor(key);
}

/* Text with short and long lines, both line endings, tabs, characters of every length
   and width, damaged UTF-8, and stretches of over 40 KiB without a line ending. */
static size_t random_text(uint8_t *bytes, size_t size, uint32_t *seed) {
    static const char *const pieces[] = {
        "a", "word ", "\t", "\xd0\x96", "\xe2\x82\xac", "\xe4\xb8\xad", "\xf0\x9f\x98\x80",
        "e\xcc\x81", "\xff", "\xd0", "\xe4\xb8", "\r", "\xe2\x80\xae",
    };
    size_t length = 0, quiet = 0;
    while (length < size) {
        *seed = *seed * 1103515245u + 12345u;
        uint32_t pick = *seed >> 16;
        const char *piece = pieces[pick % (sizeof(pieces) / sizeof(pieces[0]))];
        if (!quiet && pick % 9 == 0)
            piece = pick & 1024 ? "\n" : "\r\n";
        if (!quiet && pick % 4001 == 0)
            quiet = 45000;
        size_t count = strlen(piece);
        if (count > size - length)
            count = size - length;
        memcpy(bytes + length, piece, count);
        length += count;
        quiet -= quiet < count ? quiet : count;
    }
    return length;
}

/* Rows found by jumping to an offset must be those found by walking from the start. */
static void test_rows_do_not_depend_on_how_they_are_reached(void) {
    enum { SIZE = 150000 };
    uint8_t *bytes = malloc(SIZE);
    size_t *starts = malloc((SIZE + 2) * sizeof(*starts));
    ASSERT(bytes && starts);
    uint32_t seed = 7;
    for (int variant = 0; variant < 8; ++variant) {
        ASSERT_EQ(random_text(bytes, SIZE, &seed), (size_t)SIZE);
        ASSERT(open_text(bytes, SIZE, 20, variant & 4 ? 37 : 80));
        static const textRowMode modes[] = {TEXT_ROWS_FIXED, TEXT_ROWS_WRAPPED, TEXT_ROWS_LINES,
                                            TEXT_ROWS_WRAPPED};
        global_cfg.text_rows = modes[variant & 3];
        global_cfg.text_utf8 = (variant & 3) != 3;
        switch_mode();
        ASSERT(text_rows_vary());

        size_t count = 0, next = 0;
        do {
            ASSERT(count <= SIZE);
            starts[count++] = next;
        } while (text_next_row(next, &next));
        ASSERT_EQ(next, (size_t)SIZE);
        ASSERT(count > 100);

        for (size_t trial = 0; trial < 3000; ++trial) {
            seed = seed * 1103515245u + 12345u;
            size_t row = (seed >> 8) % count;
            size_t end = row + 1 < count ? starts[row + 1] : SIZE + 1;
            seed = seed * 1103515245u + 12345u;
            size_t offset = trial == 0 ? SIZE : starts[row];
            if (trial && end > starts[row] + 1)
                offset += (seed >> 8) % (end - starts[row]);
            size_t expected = trial == 0 ? starts[count - 1] : starts[row];
            ASSERT_EQ(text_row_start(offset), expected);
            size_t character = text_character_start(offset);
            ASSERT(character <= offset && offset - character < 4);
            if (!text_rows_scroll())
                ASSERT(text_column(expected, offset) <= global_cfg.screencols);
        }
        close_text();
    }
    free(starts);
    free(bytes);
}

static void test_wrap_settings_shape_the_rows(void) {
    const char text[] = "one\ttab\r\n\n" "0123456789012345678901234567890123\n" "last";
    ASSERT(open_text(text, sizeof(text) - 1, 6, 24));
    ASSERT(global_cfg.text_plain);
    ASSERT(!text_rows_vary());
    ASSERT_STR_EQ(screen_rows(), "one.tab...01234567890123\n45678901234567890123.las\nt\n~\n~\n~\n");

    global_cfg.text_rows = TEXT_ROWS_WRAPPED;
    ASSERT_STR_EQ(screen_rows(), "one     tab\n\n012345678901234567890123\n4567890123\nlast\n~\n");
    ASSERT(!text_rows_scroll());
    global_cfg.text_tabs = TEXT_TABS_OFF;
    ASSERT(!strncmp(screen_rows(), "one.tab\n\n", 9));

    global_cfg.text_rows = TEXT_ROWS_LINES;
    global_cfg.text_tabs = TEXT_TABS_ON;
    global_cfg.text_tab_size = 4;
    ASSERT_STR_EQ(screen_rows(), "one tab\n\n012345678901234567890123\nlast\n~\n~\n");
    global_cfg.text_col_offset = 24;
    ASSERT_STR_EQ(screen_rows(), "\n\n4567890123\n\n~\n~\n");

    /* Auto follows the file: lines for text, fixed rows for anything else. */
    global_cfg.text_col_offset = 0;
    global_cfg.text_rows = TEXT_ROWS_AUTO;
    ASSERT(text_rows_vary());
    close_text();
    ASSERT(open_text("a\0b\n", 4, 6, 24));
    global_cfg.text_rows = TEXT_ROWS_AUTO;
    ASSERT(!text_rows_vary());
    close_text();
}

/* This used to repeat the second half of each row at the start of the next. */
static void test_utf8_rows_show_each_character_once(void) {
    char text[400];
    size_t length = 0;
    for (int i = 0; i < 100; ++i) {
        text[length++] = (char)0xd0;
        text[length++] = (char)(0x90 + i % 32);
    }
    ASSERT(open_text(text, length, 6, 40));
    global_cfg.text_utf8 = 1;
    const char *rows = screen_rows();
    ASSERT_EQ(strlen(rows), length + 3 + 6);     /* Three rows, three '~', six line ends. */
    ASSERT_EQ(memcmp(rows, text, 80), 0);
    ASSERT_EQ(memcmp(rows + 81, text + 80, 80), 0);
    ASSERT_EQ(memcmp(rows + 162, text + 160, 40), 0);
    close_text();
}

static void test_wide_and_unsafe_characters_keep_their_cells(void) {
    /* 23 columns, then a wide character that does not fit in the last one. */
    const char text[] = "01234567890123456789012\xe4\xb8\xad!\n"
                        "a\xe2\x80\xae" "b\xcc\x81" "c\xc2\x9b" "d\n";
    ASSERT(open_text(text, sizeof(text) - 1, 5, 24));
    global_cfg.text_utf8 = 1;
    global_cfg.text_rows = TEXT_ROWS_WRAPPED;
    /* A direction mark, a joining accent and a C1 control show as '?'. */
    ASSERT_STR_EQ(screen_rows(), "01234567890123456789012\n\xe4\xb8\xad!\na?b?c?d\n\n~\n");
    ASSERT_EQ(text_column(23, 26), (size_t)2);
    ASSERT_EQ(text_offset_at(23, 1), (size_t)23);
    /* The edge of the screen cuts the wide character: draw neither half. */
    global_cfg.text_rows = TEXT_ROWS_LINES;
    global_cfg.text_col_offset = 24;
    ASSERT(!strncmp(screen_rows(), " !\n", 3));
    close_text();
}

static void test_cursor_moves_by_character_and_row(void) {
    const char text[] = "\xd0\x90\xd0\x91\xd0\x92\xd0\x93\n" "xy\r\n" "012345\n";
    ASSERT(open_text(text, sizeof(text) - 1, 5, 24));
    global_cfg.text_utf8 = 1;
    global_cfg.text_rows = TEXT_ROWS_WRAPPED;
    switch_mode();
    press(ARROW_RIGHT, 3);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)6);
    press(ARROW_DOWN, 1);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)11);   /* Past "xy": on its line ending. */
    press(ARROW_UP, 1);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)4);
    press(ARROW_LEFT, 1);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)2);
    press(END_KEY, 1);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)8);
    press(HOME_KEY, 1);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);
    press(PAGE_DOWN, 1);
    ASSERT_EQ(global_cfg.cur_byte, sizeof(text) - 1);
    press(PAGE_UP, 1);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);

    /* Every offset is reachable backwards and forwards without getting stuck. */
    size_t steps = 0;
    while (global_cfg.cur_byte < global_cfg.num_bytes && steps < 100) {
        press(ARROW_RIGHT, 1);
        steps++;
    }
    ASSERT_EQ(steps, (size_t)16);
    press(ARROW_LEFT, steps);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);

    /* A click lands on the character drawn there. */
    global_cfg.last_mouse_button = 0;
    global_cfg.last_mouse_release = 0;
    global_cfg.last_mouse_row = 1;
    global_cfg.last_mouse_col = 3;
    editor_dispatch_key(MOUSE_EVENT);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)4);
    global_cfg.last_mouse_row = 3;
    global_cfg.last_mouse_col = 20;
    editor_dispatch_key(MOUSE_EVENT);
    ASSERT_EQ(global_cfg.cur_byte, sizeof(text) - 2);
    close_text();
}

static size_t rows_above_cursor(void) {
    size_t rows = 0, row = global_cfg.rowoff;
    while (row < text_row_start(global_cfg.cur_byte)) {
        text_next_row(row, &row);
        rows++;
    }
    return rows;
}

static void test_screen_follows_the_cursor(void) {
    char text[3000];
    size_t length = 0;
    for (int i = 0; i < 300; ++i)
        length += (size_t)snprintf(text + length, sizeof(text) - length, "line %03d\n", i);
    ASSERT(open_text(text, length, 10, 24));
    global_cfg.text_rows = TEXT_ROWS_LINES;
    switch_mode();
    press(ARROW_DOWN, 9);
    editor_scroll();
    ASSERT_EQ(global_cfg.rowoff, (size_t)0);
    press(ARROW_DOWN, 1);
    editor_scroll();
    ASSERT_EQ(global_cfg.rowoff, (size_t)9);
    press(CTRL_END, 1);
    editor_scroll();
    ASSERT_EQ(rows_above_cursor(), (size_t)9);
    ASSERT_EQ(global_cfg.rowoff, (size_t)(290 * 9));
    press(ARROW_UP, 9);
    editor_scroll();
    ASSERT_EQ(rows_above_cursor(), (size_t)0);
    press(ARROW_UP, 1);
    editor_scroll();
    ASSERT_EQ(global_cfg.rowoff, (size_t)(289 * 9));

    /* The same bytes stay on screen through a change of view and back. */
    global_cfg.mode = HEX_MODE;
    switch_mode();
    editor_scroll();
    size_t first = global_cfg.rowoff * global_cfg.cur_screencols;
    ASSERT(first <= 289 * 9 && 289 * 9 - first < global_cfg.cur_screencols);
    global_cfg.mode = TEXT_MODE;
    switch_mode();
    editor_scroll();
    ASSERT_EQ(rows_above_cursor() < 10, 1);
    close_text();
}

static void test_printing_keeps_whole_rows(void) {
    const char text[] = "a line that is longer than the screen is wide\nsecond\n";
    ASSERT(open_text(text, sizeof(text) - 1, 5, 24));
    global_cfg.text_rows = TEXT_ROWS_LINES;
    global_cfg.text_col_offset = 8;
    ASSERT(block_ops_export_formatted(0, sizeof(text) - 2, TEXT_MODE, TMP_PRINT));
    char printed[128] = "";
    FILE *file = fopen(TMP_PRINT, "rb");
    ASSERT(file != NULL);
    ASSERT_EQ(fread(printed, 1, sizeof(printed) - 1, file), sizeof(text) - 1);
    fclose(file);
    ASSERT_STR_EQ(printed, text);
    ASSERT_EQ(global_cfg.text_col_offset, (size_t)8);
    unlink(TMP_PRINT);
    close_text();
}

int main(void) {
    test_path(TMP_TEXT, "layout.txt");
    test_path(TMP_PRINT, "layout.prn");
    RUN_TEST(test_rows_do_not_depend_on_how_they_are_reached);
    RUN_TEST(test_wrap_settings_shape_the_rows);
    RUN_TEST(test_utf8_rows_show_each_character_once);
    RUN_TEST(test_wide_and_unsafe_characters_keep_their_cells);
    RUN_TEST(test_cursor_moves_by_character_and_row);
    RUN_TEST(test_screen_follows_the_cursor);
    RUN_TEST(test_printing_keeps_whole_rows);
    TEST_REPORT();
}
