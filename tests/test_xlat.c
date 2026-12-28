#include "lhiew/types.h"
#include "lhiew/xlat.h"
#include "lhiew/append_buffer.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/render.h"
#include "test_harness.h"
#include "lhiew/input.h"
#include "lhiew/hex_edit.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

TEST_PATH(TMP_XLT_FILE);
TEST_PATH(TMP_TXT_FILE);

static void build_xlt_header(uint8_t header[XLAT_HEADER_SIZE],
                             uint8_t major, uint8_t minor) {
    memset(header, 0, XLAT_HEADER_SIZE);
    memcpy(header, "HiewXlat", 9);
    header[14] = major;
    header[15] = minor;
}

static void build_xlt_record(uint8_t record[XLAT_TABLE_RECORD_SIZE],
                             const char *title, uint8_t xor_mask) {
    memset(record, 0, XLAT_TABLE_RECORD_SIZE);
    size_t len = strlen(title);
    if (len > XLAT_TITLE_SIZE)
        len = XLAT_TITLE_SIZE;
    memcpy(record, title, len);
    for (size_t i = 0; i < 256; ++i) {
        record[XLAT_TITLE_SIZE + i] = (uint8_t)(i ^ xor_mask);
        record[XLAT_TITLE_SIZE + 256 + i] = (uint8_t)(i ^ xor_mask);
        record[XLAT_TITLE_SIZE + 512 + i] = (i >= 'a' && i <= 'z')
            ? (uint8_t)(i - 32) : (uint8_t)i;
    }
}

static int setup_text_file(const void *data, size_t len, size_t cols) {
    FILE *f = fopen(TMP_TXT_FILE, "wb");
    if (!f)
        return 0;
    size_t written = fwrite(data, 1, len, f);
    if (fclose(f) != 0 || written != len)
        return 0;

    RESET_GLOBAL_CFG();
    xlat_reset();
    global_cfg.fp = fopen(TMP_TXT_FILE, "rb");
    global_cfg.filename = strdup(TMP_TXT_FILE);
    if (!global_cfg.fp || !global_cfg.filename || !reload_file_in_editor())
        return 0;
    global_cfg.mode = TEXT_MODE;
    global_cfg.text_tab_size = TEXT_TAB_SIZE_DEFAULT;
    editor_resize(8, cols);
    return 1;
}

static void teardown_text_file(void) {
    free(global_cfg.disassembler_buffer);
    global_cfg.disassembler_buffer = NULL;
    if (global_cfg.fp) {
        fclose(global_cfg.fp);
        global_cfg.fp = NULL;
    }
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    unlink(TMP_TXT_FILE);
    unlink(TMP_XLT_FILE);
    xlat_reset();
}

static void test_builtin_tables_and_selection(void) {
    RESET_GLOBAL_CFG();
    xlat_reset();

    ASSERT_EQ(xlat_count(), (size_t)XLAT_BUILTIN_COUNT);
    ASSERT_EQ(global_cfg.xlat_table, (size_t)0);
    ASSERT_STR_EQ(xlat_current_name(), "As Is");
    ASSERT_STR_EQ(xlat_name(XLAT_LATIN1), "Latin-1");
    ASSERT_STR_EQ(xlat_name(XLAT_CP437), "CP437");
    ASSERT_STR_EQ(xlat_name(XLAT_CP866), "CP866");
    ASSERT_STR_EQ(xlat_name(XLAT_CP1251), "Windows-1251");
    ASSERT_STR_EQ(xlat_name(XLAT_KOI8R), "KOI8-R");
    ASSERT_STR_EQ(xlat_name(XLAT_EBCDIC), "EBCDIC");

    /* Out-of-bounds select fails and leaves current table intact. */
    ASSERT(!xlat_select(99));
    ASSERT_EQ(global_cfg.xlat_table, (size_t)0);

    /* Cycling advances through all built-ins and updates statusmsg. */
    xlat_cycle();
    ASSERT_EQ(global_cfg.xlat_table, (size_t)XLAT_LATIN1);
    ASSERT_STR_EQ(global_cfg.statusmsg, "XLT: Latin-1");

    for (size_t i = 1; i < xlat_count(); ++i)
        xlat_cycle();
    ASSERT_EQ(global_cfg.xlat_table, (size_t)0);
    ASSERT_STR_EQ(global_cfg.statusmsg, "XLT: As Is");
}

static void test_builtin_codepage_mappings(void) {
    RESET_GLOBAL_CFG();
    xlat_reset();

    /* As Is */
    ASSERT(xlat_select(XLAT_AS_IS));
    ASSERT_EQ(xlat_map_out('A'), (uint8_t)'A');
    ASSERT_EQ(xlat_map_in('z'), (uint8_t)'z');
    ASSERT_EQ(xlat_upper('a'), (uint8_t)'A');
    ASSERT_EQ(xlat_upper(0xE0), (uint8_t)0xE0);

    /* Latin-1 */
    ASSERT(xlat_select(XLAT_LATIN1));
    ASSERT_EQ(xlat_to_unicode(0xE9), (uint32_t)0x00E9);
    ASSERT_EQ(xlat_upper(0xE9), (uint8_t)0xC9);

    /* CP437 */
    ASSERT(xlat_select(XLAT_CP437));
    ASSERT_EQ(xlat_to_unicode(0x82), (uint32_t)0x00E9); /* é */
    ASSERT_EQ(xlat_to_unicode(0xDB), (uint32_t)0x2588); /* █ */
    ASSERT_EQ(xlat_upper(0x82), (uint8_t)0x90);         /* é -> É */

    /* CP866 */
    ASSERT(xlat_select(XLAT_CP866));
    ASSERT_EQ(xlat_to_unicode(0x80), (uint32_t)0x0410); /* А */
    ASSERT_EQ(xlat_to_unicode(0xA0), (uint32_t)0x0430); /* а */
    ASSERT_EQ(xlat_to_unicode(0xE0), (uint32_t)0x0440); /* р */
    ASSERT_EQ(xlat_to_unicode(0xF0), (uint32_t)0x0401); /* Ё */
    ASSERT_EQ(xlat_to_unicode(0xF1), (uint32_t)0x0451); /* ё */
    ASSERT_EQ(xlat_upper(0xA0), (uint8_t)0x80);         /* а -> А */
    ASSERT_EQ(xlat_upper(0xE0), (uint8_t)0x90);         /* р -> Р */
    ASSERT_EQ(xlat_upper(0xF1), (uint8_t)0xF0);         /* ё -> Ё */

    /* Windows-1251 */
    ASSERT(xlat_select(XLAT_CP1251));
    ASSERT_EQ(xlat_to_unicode(0xC0), (uint32_t)0x0410); /* А */
    ASSERT_EQ(xlat_to_unicode(0xE0), (uint32_t)0x0430); /* а */
    ASSERT_EQ(xlat_to_unicode(0xFF), (uint32_t)0x044F); /* я */
    ASSERT_EQ(xlat_to_unicode(0xA8), (uint32_t)0x0401); /* Ё */
    ASSERT_EQ(xlat_to_unicode(0xB8), (uint32_t)0x0451); /* ё */
    ASSERT_EQ(xlat_upper(0xE0), (uint8_t)0xC0);         /* а -> А */
    ASSERT_EQ(xlat_upper(0xFF), (uint8_t)0xDF);         /* я -> Я */
    ASSERT_EQ(xlat_upper(0xB8), (uint8_t)0xA8);         /* ё -> Ё */

    /* KOI8-R */
    ASSERT(xlat_select(XLAT_KOI8R));
    ASSERT_EQ(xlat_to_unicode(0xE1), (uint32_t)0x0410); /* А */
    ASSERT_EQ(xlat_to_unicode(0xC1), (uint32_t)0x0430); /* а */
    ASSERT_EQ(xlat_to_unicode(0xA3), (uint32_t)0x0451); /* ё */
    ASSERT_EQ(xlat_to_unicode(0xB3), (uint32_t)0x0401); /* Ё */
    ASSERT_EQ(xlat_upper(0xC1), (uint8_t)0xE1);         /* а -> А */
    ASSERT_EQ(xlat_upper(0xA3), (uint8_t)0xB3);         /* ё -> Ё */

    /* EBCDIC (CP037) */
    ASSERT(xlat_select(XLAT_EBCDIC));
    ASSERT_EQ(xlat_map_out(0x40), (uint8_t)' ');
    ASSERT_EQ(xlat_map_out(0xC1), (uint8_t)'A');
    ASSERT_EQ(xlat_map_out(0x81), (uint8_t)'a');
    ASSERT_EQ(xlat_map_out(0xF0), (uint8_t)'0');
    ASSERT_EQ(xlat_map_out(0xF9), (uint8_t)'9');
    ASSERT_EQ(xlat_map_in('A'), (uint8_t)0xC1);
    ASSERT_EQ(xlat_map_in('a'), (uint8_t)0x81);
    ASSERT_EQ(xlat_map_in('0'), (uint8_t)0xF0);
    ASSERT_EQ(xlat_upper(0x81), (uint8_t)0xC1);
    ASSERT_EQ(xlat_upper(0x91), (uint8_t)0xD1);
    ASSERT_EQ(xlat_upper(0xA9), (uint8_t)0xE9);

    xlat_reset();
}

static void test_xlt_file_loader_valid_and_max_tables(void) {
    RESET_GLOBAL_CFG();
    xlat_reset();

    /* Load a 2-table .xlt file from disk. */
    uint8_t two_tables[XLAT_HEADER_SIZE + 2 * XLAT_TABLE_RECORD_SIZE];
    build_xlt_header(two_tables, XLAT_VERSION_MAJOR, XLAT_VERSION_MINOR);
    build_xlt_record(two_tables + XLAT_HEADER_SIZE, "CustomXOR1", 0x01);
    build_xlt_record(two_tables + XLAT_HEADER_SIZE + XLAT_TABLE_RECORD_SIZE, "CustomXOR2", 0x20);

    FILE *f = fopen(TMP_XLT_FILE, "wb");
    ASSERT(f != NULL);
    ASSERT_EQ(fwrite(two_tables, 1, sizeof(two_tables), f), sizeof(two_tables));
    ASSERT_EQ(fclose(f), 0);

    ASSERT(xlat_load_file(TMP_XLT_FILE));
    ASSERT_EQ(xlat_count(), (size_t)3); /* As Is + 2 custom tables */
    ASSERT_STR_EQ(xlat_name(0), "As Is");
    ASSERT_STR_EQ(xlat_name(1), "CustomXOR1");
    ASSERT_STR_EQ(xlat_name(2), "CustomXOR2");

    ASSERT(xlat_select(1));
    ASSERT_STR_EQ(xlat_current_name(), "CustomXOR1");
    ASSERT_EQ(xlat_map_out('A'), (uint8_t)('A' ^ 0x01));
    ASSERT_EQ(xlat_map_in('B'), (uint8_t)('B' ^ 0x01));
    ASSERT_EQ(xlat_upper('z'), (uint8_t)'Z');

    /* A table gives the character to display in code page 866. */
    ASSERT_EQ(xlat_map_out(0x81), (uint8_t)0x80);
    ASSERT_EQ(xlat_to_unicode(0x81), 0x0410u);
    ASSERT_EQ(xlat_to_unicode('A'), (uint32_t)('A' ^ 0x01));

    ASSERT(xlat_select(2));
    ASSERT_EQ(xlat_map_out('A'), (uint8_t)('A' ^ 0x20));

    /* Load maximum 15 tables via xlat_load_bytes. */
    size_t max_size = XLAT_HEADER_SIZE + XLAT_MAX_TABLES * XLAT_TABLE_RECORD_SIZE;
    uint8_t *max_buf = malloc(max_size);
    ASSERT(max_buf != NULL);
    build_xlt_header(max_buf, XLAT_VERSION_MAJOR, XLAT_VERSION_MINOR);
    for (size_t i = 0; i < XLAT_MAX_TABLES; ++i) {
        char name[16];
        snprintf(name, sizeof(name), "T%02zu", i + 1);
        build_xlt_record(max_buf + XLAT_HEADER_SIZE + i * XLAT_TABLE_RECORD_SIZE,
                         name, (uint8_t)(i + 1));
    }
    ASSERT(xlat_load_bytes(max_buf, max_size));
    ASSERT_EQ(xlat_count(), (size_t)(XLAT_MAX_TABLES + 1));
    ASSERT_STR_EQ(xlat_name(15), "T15");
    ASSERT(xlat_select(15));
    ASSERT_EQ(xlat_map_out(0x40), (uint8_t)(0x40 ^ 15));

    free(max_buf);
    unlink(TMP_XLT_FILE);
    xlat_reset();
}

static void test_xlt_loader_rejects_malformed_and_truncated(void) {
    RESET_GLOBAL_CFG();
    xlat_reset();
    size_t initial_count = xlat_count();

    /* Empty / short header */
    uint8_t short_buf[10] = {0};
    ASSERT(!xlat_load_bytes(short_buf, sizeof(short_buf)));

    /* Header only (0 tables) */
    uint8_t header_only[XLAT_HEADER_SIZE];
    build_xlt_header(header_only, XLAT_VERSION_MAJOR, XLAT_VERSION_MINOR);
    ASSERT(!xlat_load_bytes(header_only, sizeof(header_only)));

    /* Bad magic */
    uint8_t bad[XLAT_HEADER_SIZE + XLAT_TABLE_RECORD_SIZE];
    build_xlt_header(bad, XLAT_VERSION_MAJOR, XLAT_VERSION_MINOR);
    build_xlt_record(bad + XLAT_HEADER_SIZE, "Bad", 0);
    bad[0] = 'X';
    ASSERT(!xlat_load_bytes(bad, sizeof(bad)));

    /* Wrong major version */
    build_xlt_header(bad, 0x06, XLAT_VERSION_MINOR);
    ASSERT(!xlat_load_bytes(bad, sizeof(bad)));

    /* Wrong minor version */
    build_xlt_header(bad, XLAT_VERSION_MAJOR, 0x39);
    ASSERT(!xlat_load_bytes(bad, sizeof(bad)));

    /* Truncated table record (missing 1 byte) */
    build_xlt_header(bad, XLAT_VERSION_MAJOR, XLAT_VERSION_MINOR);
    ASSERT(!xlat_load_bytes(bad, sizeof(bad) - 1));

    /* Too many tables (16 > XLAT_MAX_TABLES) */
    size_t over_size = XLAT_HEADER_SIZE + (XLAT_MAX_TABLES + 1) * XLAT_TABLE_RECORD_SIZE;
    uint8_t *over_buf = malloc(over_size);
    ASSERT(over_buf != NULL);
    build_xlt_header(over_buf, XLAT_VERSION_MAJOR, XLAT_VERSION_MINOR);
    for (size_t i = 0; i < XLAT_MAX_TABLES + 1; ++i)
        build_xlt_record(over_buf + XLAT_HEADER_SIZE + i * XLAT_TABLE_RECORD_SIZE, "Over", 0);
    ASSERT(!xlat_load_bytes(over_buf, over_size));
    free(over_buf);

    /* Missing file */
    ASSERT(!xlat_load_file("/tmp/lhiew_nonexistent_xlat_file_12345.xlt"));

    /* Existing tables remained intact after all failures. */
    ASSERT_EQ(xlat_count(), initial_count);
    ASSERT_STR_EQ(xlat_current_name(), "As Is");
}

static void test_utf8_decode_and_encode(void) {
    uint32_t cp = 0;
    size_t len = 0;

    /* 1-byte ASCII */
    const uint8_t b1[] = {'A'};
    ASSERT(xlat_decode_utf8(b1, sizeof(b1), &cp, &len));
    ASSERT_EQ(cp, (uint32_t)'A');
    ASSERT_EQ(len, (size_t)1);

    /* 2-byte Cyrillic 'А' (U+0410) */
    const uint8_t b2[] = {0xD0, 0x90};
    ASSERT(xlat_decode_utf8(b2, sizeof(b2), &cp, &len));
    ASSERT_EQ(cp, (uint32_t)0x0410);
    ASSERT_EQ(len, (size_t)2);

    /* 3-byte Euro sign '€' (U+20AC) */
    const uint8_t b3[] = {0xE2, 0x82, 0xAC};
    ASSERT(xlat_decode_utf8(b3, sizeof(b3), &cp, &len));
    ASSERT_EQ(cp, (uint32_t)0x20AC);
    ASSERT_EQ(len, (size_t)3);

    /* 4-byte Emoji '😀' (U+1F600) and max scalar U+10FFFF */
    const uint8_t b4[] = {0xF0, 0x9F, 0x98, 0x80};
    ASSERT(xlat_decode_utf8(b4, sizeof(b4), &cp, &len));
    ASSERT_EQ(cp, (uint32_t)0x1F600);
    ASSERT_EQ(len, (size_t)4);

    const uint8_t bmax[] = {0xF4, 0x8F, 0xBF, 0xBF};
    ASSERT(xlat_decode_utf8(bmax, sizeof(bmax), &cp, &len));
    ASSERT_EQ(cp, (uint32_t)0x10FFFF);
    ASSERT_EQ(len, (size_t)4);

    /* Invalid / overlong / surrogate / out-of-range / truncated sequences */
    ASSERT(!xlat_decode_utf8(NULL, 0, &cp, &len));
    ASSERT_EQ(len, (size_t)0);

    const uint8_t lone_cont[] = {0x80};
    ASSERT(!xlat_decode_utf8(lone_cont, 1, &cp, &len));
    ASSERT_EQ(cp, (uint32_t)0xFFFD);
    ASSERT_EQ(len, (size_t)1);

    const uint8_t overlong2[] = {0xC0, 0x80};
    ASSERT(!xlat_decode_utf8(overlong2, 2, &cp, &len));
    ASSERT_EQ(len, (size_t)1);

    const uint8_t overlong3[] = {0xE0, 0x80, 0x80};
    ASSERT(!xlat_decode_utf8(overlong3, 3, &cp, &len));
    ASSERT_EQ(len, (size_t)1);

    const uint8_t overlong4[] = {0xF0, 0x80, 0x80, 0x80};
    ASSERT(!xlat_decode_utf8(overlong4, 4, &cp, &len));
    ASSERT_EQ(len, (size_t)1);

    const uint8_t surrogate_lo[] = {0xED, 0xA0, 0x80}; /* U+D800 */
    ASSERT(!xlat_decode_utf8(surrogate_lo, 3, &cp, &len));
    ASSERT_EQ(len, (size_t)1);

    const uint8_t surrogate_hi[] = {0xED, 0xBF, 0xBF}; /* U+DFFF */
    ASSERT(!xlat_decode_utf8(surrogate_hi, 3, &cp, &len));
    ASSERT_EQ(len, (size_t)1);

    const uint8_t above_max[] = {0xF4, 0x90, 0x80, 0x80}; /* U+110000 */
    ASSERT(!xlat_decode_utf8(above_max, 4, &cp, &len));
    ASSERT_EQ(len, (size_t)1);

    /* Truncated 3-byte sequence */
    ASSERT(!xlat_decode_utf8(b3, 2, &cp, &len));
    ASSERT_EQ(len, (size_t)1);

    /* Encode round-trip and invalid codepoint rejection */
    char out[4];
    ASSERT_EQ(xlat_encode_utf8(0x41, out), (size_t)1);
    ASSERT_EQ(out[0], 'A');
    ASSERT_EQ(xlat_encode_utf8(0x0410, out), (size_t)2);
    ASSERT_EQ(memcmp(out, b2, 2), 0);
    ASSERT_EQ(xlat_encode_utf8(0x20AC, out), (size_t)3);
    ASSERT_EQ(memcmp(out, b3, 3), 0);
    ASSERT_EQ(xlat_encode_utf8(0x1F600, out), (size_t)4);
    ASSERT_EQ(memcmp(out, b4, 4), 0);
    ASSERT_EQ(xlat_encode_utf8(0xD800, out), (size_t)0);
    ASSERT_EQ(xlat_encode_utf8(0x110000, out), (size_t)0);
}

static void test_text_mode_horizontal_scroll_and_status_bar(void) {
    const char data[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    ASSERT(setup_text_file(data, sizeof(data) - 1, 40));

    /* Default col_offset = 0: no COL: in status bar. */
    append_buffer ab = ABUF_INIT;
    editor_draw_status_bar(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "COL:") == NULL);
    free_append_buffer(&ab);

    /* Scroll right by 8 columns. */
    global_cfg.text_col_offset = 8;
    global_cfg.screencols = 10;
    global_cfg.cur_screencols = 10;
    draw_row_text(0, &ab);
    ASSERT_EQ(ab.len, (size_t)10);
    ASSERT_EQ(memcmp(ab.buffer, "89ABCDEFGH", 10), 0);
    free_append_buffer(&ab);

    /* Status bar shows COL:8 when nonzero. */
    global_cfg.screencols = 64;
    editor_draw_status_bar(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "COL:8") != NULL);
    free_append_buffer(&ab);

    teardown_text_file();
}

static void test_text_mode_utf8_xlat_and_tabs(void) {
    /* UTF-8 text: "A\t" + Cyrillic "Б" (0xD0 0x91) + invalid 0xFF + "Z" */
    const uint8_t utf8_data[] = {'A', '\t', 0xD0, 0x91, 0xFF, 'Z'};
    ASSERT(setup_text_file(utf8_data, sizeof(utf8_data), 40));

    global_cfg.text_utf8 = 1;
    global_cfg.text_rows = TEXT_ROWS_WRAPPED;
    global_cfg.text_tabs = TEXT_TABS_ON;
    global_cfg.text_tab_size = 4;

    append_buffer ab = ABUF_INIT;
    draw_text_at(&ab, 0, sizeof(utf8_data));
    append_to_buffer(&ab, "", 1);
    /* 'A' (col 0) + 3 spaces (cols 1..3) + "Б" (col 4) + '?' (col 5) + 'Z' (col 6) */
    const uint8_t expected[] = {'A', ' ', ' ', ' ', 0xD0, 0x91, '?', 'Z', '\0'};
    ASSERT_STR_EQ(ab.buffer, (const char *)expected);
    free_append_buffer(&ab);
    teardown_text_file();

    /* EBCDIC "HELLO" rendered in Text mode. */
    const uint8_t ebcdic_hello[] = {0xC8, 0xC5, 0xD3, 0xD3, 0xD6};
    ASSERT(setup_text_file(ebcdic_hello, sizeof(ebcdic_hello), 64));
    ASSERT(xlat_select(XLAT_EBCDIC));

    draw_row_text(0, &ab);
    append_to_buffer(&ab, "", 1);
    ASSERT_STR_EQ(ab.buffer, "HELLO");
    free_append_buffer(&ab);

    /* Status bar reports XLT:EBCDIC when active. */
    editor_draw_status_bar(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "XLT:EBCDIC") != NULL);
    free_append_buffer(&ab);

    teardown_text_file();
}

static void test_text_cursor_follows_scrolling_tabs_and_utf8(void) {
    const uint8_t data[] = {'A', '\t', 0xD0, 0x91, 'Z', '1', '2', '3', '4', '5', '6', '7'};
    ASSERT(setup_text_file(data, sizeof(data), 40));
    append_buffer ab = ABUF_INIT;
    global_cfg.cur_byte = 10;
    global_cfg.text_col_offset = 8;
    switch_mode();
    editor_draw_screen(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "\x1b[1;3H\x1b[?25h") != NULL);
    free_append_buffer(&ab);
    /* A cursor left of the visible columns is not shown somewhere else. */
    global_cfg.cur_byte = 4;
    switch_mode();
    editor_draw_screen(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "\x1b[?25h") == NULL);
    free_append_buffer(&ab);
    /* A, a tab to column 4, one two-byte letter, Z. */
    global_cfg.text_col_offset = 0;
    global_cfg.text_utf8 = 1;
    global_cfg.text_rows = TEXT_ROWS_WRAPPED;
    global_cfg.text_tabs = TEXT_TABS_ON;
    global_cfg.text_tab_size = 4;
    switch_mode();
    editor_draw_screen(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "\x1b[1;6H\x1b[?25h") != NULL);
    free_append_buffer(&ab);
    teardown_text_file();
}

static void test_typed_text_uses_the_character_table(void) {
    const uint8_t data[4] = {0};
    ASSERT(setup_text_file(data, sizeof(data), 80));
    global_cfg.mode = HEX_MODE;
    switch_mode();
    ASSERT(hex_edit_begin());
    global_cfg.edit_ascii = 1;
    editor_dispatch_key('A');
    ASSERT_EQ(file_byte(0), 0x41);
    ASSERT(xlat_select(XLAT_EBCDIC));
    editor_dispatch_key('A');
    ASSERT_EQ(file_byte(1), 0xC1);
    ASSERT_EQ(global_cfg.cur_byte, 2u);
    hex_edit_cancel();
    char backup[128];
    snprintf(backup, sizeof(backup), "%s.backup", global_cfg.filename);
    unlink(backup);
    teardown_text_file();
}

int main(void) {
    test_path(TMP_XLT_FILE, "xlat.xlt");
    test_path(TMP_TXT_FILE, "xlat.bin");
    printf("test_xlat:\n");
    RUN_TEST(test_builtin_tables_and_selection);
    RUN_TEST(test_builtin_codepage_mappings);
    RUN_TEST(test_xlt_file_loader_valid_and_max_tables);
    RUN_TEST(test_xlt_loader_rejects_malformed_and_truncated);
    RUN_TEST(test_utf8_decode_and_encode);
    RUN_TEST(test_text_mode_horizontal_scroll_and_status_bar);
    RUN_WIDTH_TEST(test_text_mode_utf8_xlat_and_tabs);
    RUN_TEST(test_text_cursor_follows_scrolling_tabs_and_utf8);
    RUN_TEST(test_typed_text_uses_the_character_table);
    TEST_REPORT();
}
