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
static void check_jumps_against_walking(size_t *starts, size_t trials, uint32_t *seed) {
    size_t size = global_cfg.num_bytes, count = 0, next = 0;
    do {
        ASSERT(count <= size);
        starts[count++] = next;
    } while (text_next_row(next, &next));
    ASSERT_EQ(next, size);
    ASSERT(count > 5);

    for (size_t trial = 0; trial < trials; ++trial) {
        *seed = *seed * 1103515245u + 12345u;
        size_t row = (*seed >> 8) % count;
        size_t end = row + 1 < count ? starts[row + 1] : size + 1;
        *seed = *seed * 1103515245u + 12345u;
        size_t offset = trial == 0 ? size : starts[row];
        if (trial && end > starts[row] + 1)
            offset += (*seed >> 8) % (end - starts[row]);
        size_t expected = trial == 0 ? starts[count - 1] : starts[row];
        ASSERT_EQ(text_row_start(offset), expected);
        size_t character = text_character_start(offset);
        ASSERT(character <= offset && offset - character < 4);
        if (!text_rows_scroll())
            ASSERT(text_column(expected, offset) <= global_cfg.screencols);
    }
}

static void test_rows_do_not_depend_on_how_they_are_reached(void) {
    enum { SIZE = 150000 };
    uint8_t *bytes = malloc(SIZE);
    size_t *starts = malloc((SIZE + 2) * sizeof(*starts));
    ASSERT(bytes && starts);
    uint32_t seed = 7;
    static const textRowMode modes[] = {TEXT_ROWS_FIXED, TEXT_ROWS_WRAPPED, TEXT_ROWS_LINES,
                                        TEXT_ROWS_WRAPPED};
    for (int ending = TEXT_ENDING_AUTO; ending <= TEXT_ENDING_NONE; ++ending) {
        for (int variant = 0; variant < 8; ++variant) {
            ASSERT_EQ(random_text(bytes, SIZE, &seed), (size_t)SIZE);
            /* The long stretches have CR but not LF: give CR such stretches too. */
            for (size_t i = 0; ending == TEXT_ENDING_CR && i < SIZE; ++i)
                bytes[i] = bytes[i] == '\r' ? '\n' : bytes[i] == '\n' ? '\r' : bytes[i];
            ASSERT(open_text(bytes, SIZE, 20, variant & 4 ? 37 : 80));
            global_cfg.text_ending = (textLineEnding)ending;
            global_cfg.text_rows = modes[variant & 3];
            global_cfg.text_utf8 = (variant & 3) != 3;
            switch_mode();
            if (text_rows_vary())
                check_jumps_against_walking(starts, 400, &seed);
            else
                ASSERT_EQ(ending, TEXT_ENDING_NONE);
            close_text();
        }
    }
    free(starts);
    free(bytes);
}

/* The rule for line endings, applied to the whole file at once. */
static int line_ends_at(const uint8_t *bytes, size_t at, textLineEnding ending) {
    return ending == TEXT_ENDING_CR ? bytes[at] == '\r'
        : ending == TEXT_ENDING_CRLF ? at && bytes[at] == '\n' && bytes[at - 1] == '\r'
        : ending != TEXT_ENDING_NONE && bytes[at] == '\n';
}

/* Pairs that a block or a read cuts in two must end lines like any other. */
static void test_line_endings_across_blocks(void) {
    enum { BLOCK = 16384, SIZE = 5 * BLOCK };
    uint8_t *bytes = malloc(SIZE);
    size_t *starts = malloc((SIZE + 2) * sizeof(*starts));
    ASSERT(bytes && starts);
    uint32_t seed = 11;
    for (int variant = 0; variant < 3 * 5; ++variant) {
        textLineEnding ending = (textLineEnding)(variant % 5);
        memset(bytes, 'x', SIZE);
        /* Around 4 KiB reads and 16 KiB blocks: a pair, or its halves on their own. */
        for (size_t at = 4096; at < SIZE; at += variant < 5 ? 4096 : BLOCK) {
            if (variant < 10 || at % (2 * BLOCK)) {
                bytes[at - 1] = '\r';
                bytes[at] = '\n';
            } else {
                bytes[at - 2] = '\r';
                bytes[at + 1] = '\n';
            }
        }
        if (variant >= 5)
            memset(bytes + 4000, 'x', 200);
        ASSERT(open_text(bytes, SIZE, 20, 80));
        global_cfg.text_rows = TEXT_ROWS_LINES;
        global_cfg.text_ending = ending;
        switch_mode();

        size_t row = 0, last_end = 0;              /* last_end: after the last ending. */
        for (size_t at = 1; at <= SIZE; ++at) {
            int ended = line_ends_at(bytes, at - 1, ending);
            if (ended)
                last_end = at;
            /* This can start an empty row at the end of the file, as a line ending can. */
            int block = at % BLOCK == 0 && (!last_end || at - last_end >= BLOCK);
            if (at < SIZE && !ended && !block)
                continue;
            size_t next;
            ASSERT_EQ(text_next_row(row, &next), ended || block);
            ASSERT_EQ(next, at);
            ASSERT_EQ(text_row_start(at - 1), row);
            row = at;
        }
        check_jumps_against_walking(starts, 100, &seed);
        close_text();
    }
    free(starts);
    free(bytes);
}

static void test_line_ending_rules(void) {
    const char text[] = "a\r\nb\nc\rd\r\n";
    static const struct { textLineEnding ending; const char *rows; } cases[] = {
        {TEXT_ENDING_AUTO, "a\nb\nc.d\n\n"},
        {TEXT_ENDING_CRLF, "a\nb.c.d\n\n~\n"},
        {TEXT_ENDING_LF, "a.\nb\nc.d.\n\n"},
        {TEXT_ENDING_CR, "a\n.b.c\nd\n.\n"},
        {TEXT_ENDING_NONE, "a..b.c.d..\n~\n~\n~\n"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        ASSERT(open_text(text, sizeof(text) - 1, 4, 24));
        global_cfg.text_ending = cases[i].ending;
        global_cfg.text_rows = TEXT_ROWS_WRAPPED;
        ASSERT_STR_EQ(screen_rows(), cases[i].rows);
        global_cfg.text_rows = TEXT_ROWS_LINES;
        ASSERT_STR_EQ(screen_rows(), cases[i].rows);
        /* An ending that was chosen counts without Wrap too; Auto does not. */
        global_cfg.text_rows = TEXT_ROWS_FIXED;
        ASSERT_STR_EQ(screen_rows(), i ? cases[i].rows : cases[TEXT_ENDING_NONE].rows);
        close_text();
    }

    /* A pair takes no column wherever the reader, which holds 256 bytes, runs out. */
    for (size_t length = 240; length < 270; ++length) {
        char line[280];
        memset(line, 'x', sizeof(line));
        line[length] = '\r';
        line[length + 1] = '\n';
        ASSERT(open_text(line, sizeof(line), 4, 24));
        global_cfg.text_ending = TEXT_ENDING_CRLF;
        global_cfg.text_rows = TEXT_ROWS_LINES;
        ASSERT_EQ(text_column(0, length + 2), length);
        close_text();
    }

    /* Auto: a file with CR alone, a pair that the sample cuts, and a file that is no text. */
    ASSERT(open_text("one\rtwo\r", 8, 4, 24));
    ASSERT(global_cfg.text_plain && global_cfg.text_plain_cr);
    global_cfg.text_rows = TEXT_ROWS_AUTO;
    ASSERT_STR_EQ(screen_rows(), "one\ntwo\n\n~\n");
    close_text();
    char longer[4100];
    memset(longer, 'x', sizeof(longer));
    longer[4095] = '\r';
    longer[4096] = '\n';
    ASSERT(open_text(longer, sizeof(longer), 4, 24));
    ASSERT(!global_cfg.text_plain_cr);
    close_text();
    ASSERT(open_text("a\0\r", 3, 4, 24));
    ASSERT(!global_cfg.text_plain && !global_cfg.text_plain_cr);
    close_text();
}

/* What is left of a row is only its ending exactly where no column of it is left. */
static void test_endings_that_a_cut_leaves(void) {
    static const char text[] = "ab\r\n\r\n\nc\rd\n012345678901234567890123\r\n\n\r\r\nend";
    size_t size = sizeof(text) - 1, found = 0;
    ASSERT(open_text(text, size, 8, 24));
    for (int ending = TEXT_ENDING_AUTO; ending <= TEXT_ENDING_NONE; ++ending) {
        for (int wrapped = 0; wrapped < 2; ++wrapped) {
            global_cfg.text_ending = (textLineEnding)ending;
            global_cfg.text_rows = wrapped ? TEXT_ROWS_WRAPPED : TEXT_ROWS_LINES;
            for (size_t offset = 0; offset < size; ++offset) {
                size_t start = text_row_start(offset), next;
                text_next_row(start, &next);
                int left = offset > start && strchr("\r\n", text[offset]) &&
                           ending != TEXT_ENDING_NONE &&
                           text_column(start, offset) == text_column(start, next);
                ASSERT_EQ(text_ending_at(offset), left ? next - offset : 0);
                found += left != 0;
            }
        }
    }
    ASSERT(found > 40);
    close_text();
}

static void test_text_view_keys(void) {
    const char text[] = "a\tb\r\n" "0123456789012345678901234567890123\n" "last";
    const char fixed[] = "a.b..0123456789012345678\n901234567890123.last\n~\n~\n";
    const char wrapped[] = "a       b\n012345678901234567890123\n4567890123\nlast\n";
    const char lines[] = "a       b\n012345678901234567890123\nlast\n~\n";
    ASSERT(open_text(text, sizeof(text) - 1, 4, 24));
    ASSERT_STR_EQ(screen_rows(), fixed);

    /* F2: wrapping goes back to lines in a text file, and drops the scrolling. */
    global_cfg.text_col_offset = 8;
    editor_dispatch_key(F2_KEY);
    ASSERT_STR_EQ(global_cfg.statusmsg, "Wrap: on");
    ASSERT_EQ(global_cfg.text_col_offset, 0u);
    ASSERT_STR_EQ(screen_rows(), wrapped);
    editor_dispatch_key(F2_KEY);
    ASSERT(!strncmp(global_cfg.statusmsg, "Wrap: off", 9));
    ASSERT_STR_EQ(screen_rows(), lines);
    ASSERT_EQ(global_cfg.block_ops_prompt, 0);

    /* Ctrl-F6: tabs. */
    editor_dispatch_key(CTRL_F6);
    ASSERT_STR_EQ(global_cfg.statusmsg, "Tabs: one column");
    ASSERT(!strncmp(screen_rows(), "a.b\n", 4));
    editor_dispatch_key(CTRL_F6);
    ASSERT_STR_EQ(screen_rows(), lines);

    /* F6 goes through every rule and back, keeping the cursor. */
    global_cfg.cur_byte = 20;
    static const char *const names[] = {"CR LF", "LF", "CR", "none", "auto (LF or CR LF)"};
    for (int i = 0; i < 5; ++i) {
        char expected[64];
        snprintf(expected, sizeof(expected), "Line ending: %s", names[i]);
        editor_dispatch_key(F6_KEY);
        ASSERT_STR_EQ(global_cfg.statusmsg, expected);
        ASSERT_EQ(global_cfg.text_ending, (textLineEnding)((i + 1) % 5));
        ASSERT_EQ(global_cfg.cur_byte, 20u);
        editor_scroll();
        ASSERT(global_cfg.rowoff <= 20);
    }
    ASSERT_EQ(global_cfg.refer_browser, 0);
    global_cfg.cur_byte = 0;
    ASSERT_STR_EQ(screen_rows(), lines);

    /* Without line endings, F2 chooses between the screen edge and long rows. */
    global_cfg.text_ending = TEXT_ENDING_NONE;
    editor_dispatch_key(F2_KEY);
    ASSERT_STR_EQ(screen_rows(), fixed);
    editor_dispatch_key(F2_KEY);
    ASSERT_STR_EQ(screen_rows(), "a.b..0123456789012345678\n~\n~\n~\n");
    close_text();

    /* A file that is no text goes back to the rows it had. */
    ASSERT(open_text("a\0b\ncd", 6, 3, 24));
    ASSERT_STR_EQ(screen_rows(), "a.b.cd\n~\n~\n");
    editor_dispatch_key(F2_KEY);
    ASSERT_STR_EQ(screen_rows(), "a.b\ncd\n~\n");
    editor_dispatch_key(F2_KEY);
    ASSERT_STR_EQ(screen_rows(), "a.b.cd\n~\n~\n");
    global_cfg.text_rows = TEXT_ROWS_LINES;
    editor_dispatch_key(F2_KEY);
    editor_dispatch_key(F2_KEY);
    ASSERT_EQ(global_cfg.text_rows, TEXT_ROWS_LINES);

    /* The other views keep their keys. */
    editor_change_mode(HEX_MODE);
    editor_dispatch_key(F2_KEY);
    ASSERT_STR_EQ(global_cfg.statusmsg, "No block marked");
    ASSERT_EQ(global_cfg.text_rows, TEXT_ROWS_LINES);
    editor_dispatch_key(F6_KEY);
    editor_dispatch_key(CTRL_F6);
    ASSERT_EQ(global_cfg.text_ending, TEXT_ENDING_AUTO);
    ASSERT_EQ(global_cfg.text_tabs, TEXT_TABS_AUTO);
    close_text();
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

    /* A change of view puts the cursor in the middle row. */
    global_cfg.mode = HEX_MODE;
    switch_mode();
    editor_scroll();
    ASSERT_EQ(global_cfg.cy - global_cfg.rowoff, (size_t)5);
    global_cfg.mode = TEXT_MODE;
    switch_mode();
    editor_scroll();
    ASSERT_EQ(rows_above_cursor(), (size_t)5);
    ASSERT_EQ(global_cfg.rowoff, (size_t)(284 * 9));

    /* Above the middle row there is only the start of the file to show. */
    global_cfg.mode = HEX_MODE;
    global_cfg.cur_byte = 3 * 9 + 2;
    switch_mode();
    global_cfg.mode = TEXT_MODE;
    switch_mode();
    editor_scroll();
    ASSERT_EQ(rows_above_cursor(), (size_t)3);
    ASSERT_EQ(global_cfg.rowoff, (size_t)0);
    ASSERT_EQ(text_row_above(7 * 9, 0), (size_t)(7 * 9));
    ASSERT_EQ(text_row_above(7 * 9, 7), (size_t)0);
    ASSERT_EQ(text_row_above(7 * 9, SIZE_MAX), (size_t)0);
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
    RUN_TEST(test_line_endings_across_blocks);
    RUN_TEST(test_line_ending_rules);
    RUN_TEST(test_endings_that_a_cut_leaves);
    RUN_TEST(test_text_view_keys);
    RUN_TEST(test_wrap_settings_shape_the_rows);
    RUN_TEST(test_utf8_rows_show_each_character_once);
    RUN_TEST(test_wide_and_unsafe_characters_keep_their_cells);
    RUN_TEST(test_cursor_moves_by_character_and_row);
    RUN_TEST(test_screen_follows_the_cursor);
    RUN_TEST(test_printing_keeps_whole_rows);
    TEST_REPORT();
}
