#include "lhiew/types.h"
#include "lhiew/strings.h"
#include "lhiew/append_buffer.h"
#include "lhiew/block.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/terminal.h"
#include "test_harness.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const uint8_t *mem_data;
static size_t mem_size;

static int mem_read(size_t offset, void *bytes, size_t length) {
    if (offset > mem_size || length > mem_size - offset)
        return 0;
    memcpy(bytes, mem_data + offset, length);
    return 1;
}

static byteSource make_mem_source(const void *data, size_t size) {
    mem_data = (const uint8_t *)data;
    mem_size = size;
    return (byteSource){.size = size, .read = mem_read, .failed = 0};
}

static void test_ascii_extraction(void) {
    const uint8_t data[] = {
        0x00, 0x1f, ' ', '!', '~', 'A', 0x7f, 0x80,
        'a', 'b', 'c', 0x00,
        'H', 'e', 'l', 'l', 'o', ' ', 'W', 'o', 'r', 'l', 'd', 0x00
    };
    byteSource src = make_mem_source(data, sizeof(data));
    stringList list = {0};

    ASSERT(strings_scan(&src, 0, src.size, 4, 0, NULL, 0, &list));
    ASSERT_EQ(list.count, 2u);
    ASSERT_EQ(list.truncated, 0);

    ASSERT_EQ(list.items[0].offset, 2u);
    ASSERT_EQ(list.items[0].byte_length, 4u);
    ASSERT_EQ(list.items[0].char_length, 4u);
    ASSERT_EQ(list.items[0].encoding, STRING_ENC_ASCII);
    ASSERT_STR_EQ(list.items[0].text, " !~A");

    ASSERT_EQ(list.items[1].offset, 12u);
    ASSERT_EQ(list.items[1].byte_length, 11u);
    ASSERT_EQ(list.items[1].char_length, 11u);
    ASSERT_EQ(list.items[1].encoding, STRING_ENC_ASCII);
    ASSERT_STR_EQ(list.items[1].text, "Hello World");

    strings_list_free(&list);
    ASSERT_EQ(list.count, 0u);
    ASSERT(list.items == NULL);
}

static void test_utf16le_extraction(void) {
    /* Even-aligned "Wide", ASCII noise "ASCII", then odd-aligned "Odd!" */
    const uint8_t data[] = {
        'W', 0x00, 'i', 0x00, 'd', 0x00, 'e', 0x00,
        'A', 'S', 'C', 'I', 'I',
        'O', 0x00, 'd', 0x00, 'd', 0x00, '!', 0x00, 0xff
    };
    byteSource src = make_mem_source(data, sizeof(data));
    stringList list = {0};

    ASSERT(strings_scan(&src, 0, src.size, 4, 1, NULL, 0, &list));
    ASSERT_EQ(list.count, 2u);

    ASSERT_EQ(list.items[0].offset, 0u);
    ASSERT_EQ(list.items[0].byte_length, 8u);
    ASSERT_EQ(list.items[0].char_length, 4u);
    ASSERT_EQ(list.items[0].encoding, STRING_ENC_UTF16LE);
    ASSERT_STR_EQ(list.items[0].text, "Wide");

    ASSERT_EQ(list.items[1].offset, 13u);
    ASSERT_EQ(list.items[1].byte_length, 8u);
    ASSERT_EQ(list.items[1].char_length, 4u);
    ASSERT_EQ(list.items[1].encoding, STRING_ENC_UTF16LE);
    ASSERT_STR_EQ(list.items[1].text, "Odd!");

    strings_list_free(&list);
}

static void test_min_length_clamping(void) {
    const char data[] = "a\0ab\0abc\0abcd\0abcdef\0";
    byteSource src = make_mem_source(data, sizeof(data) - 1);
    stringList list = {0};

    /* Values < 4 must clamp to 4 per Hiew 7.10+ spec. */
    for (size_t req = 0; req < 4; ++req) {
        ASSERT(strings_scan(&src, 0, src.size, req, 0, NULL, 0, &list));
        ASSERT_EQ(list.count, 2u);
        ASSERT_STR_EQ(list.items[0].text, "abcd");
        ASSERT_STR_EQ(list.items[1].text, "abcdef");
        strings_list_free(&list);
    }

    /* min_len = 6 excludes "abcd" and keeps "abcdef". */
    ASSERT(strings_scan(&src, 0, src.size, 6, 0, NULL, 0, &list));
    ASSERT_EQ(list.count, 1u);
    ASSERT_STR_EQ(list.items[0].text, "abcdef");
    strings_list_free(&list);
}

static void test_range_bounds(void) {
    const char data[] = "FIRST\0SECOND\0THIRD\0";
    byteSource src = make_mem_source(data, sizeof(data) - 1);
    stringList list = {0};

    /* Only [6, 12) contains "SECOND". */
    ASSERT(strings_scan(&src, 6, 12, 4, 0, NULL, 0, &list));
    ASSERT_EQ(list.count, 1u);
    ASSERT_EQ(list.items[0].offset, 6u);
    ASSERT_STR_EQ(list.items[0].text, "SECOND");
    strings_list_free(&list);

    /* Partial clip of "SECOND" to 4 chars: [7, 11) -> "ECON". */
    ASSERT(strings_scan(&src, 7, 11, 4, 0, NULL, 0, &list));
    ASSERT_EQ(list.count, 1u);
    ASSERT_EQ(list.items[0].offset, 7u);
    ASSERT_STR_EQ(list.items[0].text, "ECON");
    strings_list_free(&list);

    /* Empty / inverted range returns 0 items cleanly. */
    ASSERT(strings_scan(&src, 10, 10, 4, 0, NULL, 0, &list));
    ASSERT_EQ(list.count, 0u);
    strings_list_free(&list);
    ASSERT(strings_scan(&src, 12, 5, 4, 0, NULL, 0, &list));
    ASSERT_EQ(list.count, 0u);
    strings_list_free(&list);
}

static void test_wildcard_filtering(void) {
    const char data[] = "Kernel32.dll\0User32.dll\0secret_key\0ItemA1\0ItemZ9\0";
    byteSource src = make_mem_source(data, sizeof(data) - 1);
    stringList list = {0};

    /* Case-insensitive wildcard '*32.DLL'. */
    ASSERT(strings_scan(&src, 0, src.size, 4, 0, "*32.DLL", 0, &list));
    ASSERT_EQ(list.count, 2u);
    ASSERT_STR_EQ(list.items[0].text, "Kernel32.dll");
    ASSERT_STR_EQ(list.items[1].text, "User32.dll");
    strings_list_free(&list);

    /* Leading '!' negation excludes matching strings. */
    ASSERT(strings_scan(&src, 0, src.size, 4, 0, "!*dll", 0, &list));
    ASSERT_EQ(list.count, 3u);
    ASSERT_STR_EQ(list.items[0].text, "secret_key");
    ASSERT_STR_EQ(list.items[1].text, "ItemA1");
    ASSERT_STR_EQ(list.items[2].text, "ItemZ9");
    strings_list_free(&list);

    /* Character class '{a-f}' and '{!0-5}'. */
    ASSERT(strings_scan(&src, 0, src.size, 4, 0, "item{a-f}?", 0, &list));
    ASSERT_EQ(list.count, 1u);
    ASSERT_STR_EQ(list.items[0].text, "ItemA1");
    strings_list_free(&list);

    ASSERT(strings_scan(&src, 0, src.size, 4, 0, "item?{!0-5}", 0, &list));
    ASSERT_EQ(list.count, 1u);
    ASSERT_STR_EQ(list.items[0].text, "ItemZ9");
    strings_list_free(&list);
}

static void test_long_string_1000_char_cap(void) {
    /* 1500 printable chars + NUL + "TAIL" */
    size_t total = 1500 + 1 + 4;
    uint8_t *buf = malloc(total);
    ASSERT(buf != NULL);
    memset(buf, 'A', 1500);
    memcpy(buf + 980, "NEAR", 4);
    memcpy(buf + 1050, "FAR!", 4);
    buf[1500] = 0x00;
    memcpy(buf + 1501, "TAIL", 4);

    byteSource src = make_mem_source(buf, total);
    stringList list = {0};

    ASSERT(strings_scan(&src, 0, src.size, 4, 0, NULL, 0, &list));
    ASSERT_EQ(list.count, 2u);
    ASSERT_EQ(list.items[0].offset, 0u);
    ASSERT_EQ(list.items[0].char_length, 1500u);
    ASSERT_EQ(list.items[0].byte_length, 1500u);
    ASSERT_EQ(strlen(list.items[0].text), (size_t)STRINGS_MAX_MATCH_CHARS);
    ASSERT_EQ(list.items[1].offset, 1501u);
    ASSERT_STR_EQ(list.items[1].text, "TAIL");
    strings_list_free(&list);

    /* Filter matches within first 1000 chars ("*NEAR*")... */
    ASSERT(strings_scan(&src, 0, src.size, 4, 0, "*NEAR*", 0, &list));
    ASSERT_EQ(list.count, 1u);
    ASSERT_EQ(list.items[0].offset, 0u);
    strings_list_free(&list);

    /* ...but not beyond the first 1000 chars ("*FAR!*"). */
    ASSERT(strings_scan(&src, 0, src.size, 4, 0, "*FAR!*", 0, &list));
    ASSERT_EQ(list.count, 0u);
    strings_list_free(&list);

    free(buf);
}

static void test_empty_and_binary_files(void) {
    byteSource empty = make_mem_source("", 0);
    stringList list = {0};
    ASSERT(strings_scan(&empty, 0, 0, 4, 0, NULL, 0, &list));
    ASSERT_EQ(list.count, 0u);
    strings_list_free(&list);

    const uint8_t bin[] = {0x00, 0x01, 0x7f, 0x80, 0xff, 'a', 'b', 'c', 0x00, 0xfe};
    byteSource bsrc = make_mem_source(bin, sizeof(bin));
    ASSERT(strings_scan(&bsrc, 0, bsrc.size, 4, 0, NULL, 0, &list));
    ASSERT_EQ(list.count, 0u);
    strings_list_free(&list);
    ASSERT(strings_scan(&bsrc, 0, bsrc.size, 4, 1, NULL, 0, &list));
    ASSERT_EQ(list.count, 0u);
    strings_list_free(&list);
}

static void test_max_results_and_chunk_boundary(void) {
    /* Place an ASCII string and a UTF-16LE string straddling 65536 bytes. */
    size_t size = 70000;
    uint8_t *buf = calloc(1, size);
    ASSERT(buf != NULL);

    memcpy(buf + 10, "ALPHA", 5);
    memcpy(buf + 30, "BRAVO", 5);
    memcpy(buf + 65532, "CROSSING", 8); /* spans 65532..65540 */

    byteSource src = make_mem_source(buf, size);
    stringList list = {0};

    ASSERT(strings_scan(&src, 0, src.size, 4, 0, NULL, 2, &list));
    ASSERT_EQ(list.count, 2u);
    ASSERT_EQ(list.truncated, 1);
    ASSERT_EQ(list.next_offset, 35u);
    ASSERT_STR_EQ(list.items[0].text, "ALPHA");
    ASSERT_STR_EQ(list.items[1].text, "BRAVO");
    size_t resume = list.next_offset;
    strings_list_free(&list);

    ASSERT(strings_scan(&src, resume, src.size, 4, 0, NULL, 10, &list));
    ASSERT_EQ(list.count, 1u);
    ASSERT_EQ(list.truncated, 0);
    ASSERT_EQ(list.items[0].offset, 65532u);
    ASSERT_STR_EQ(list.items[0].text, "CROSSING");
    strings_list_free(&list);

    /* UTF-16LE straddling 65536 bytes (offset 65533, odd alignment). */
    memset(buf, 0, size);
    const char *w = "BOUNDARY";
    for (size_t i = 0; w[i]; ++i) {
        buf[65533 + 2 * i] = (uint8_t)w[i];
        buf[65533 + 2 * i + 1] = 0x00;
    }
    src = make_mem_source(buf, size);
    ASSERT(strings_scan(&src, 0, src.size, 4, 1, NULL, 0, &list));
    ASSERT_EQ(list.count, 1u);
    ASSERT_EQ(list.items[0].offset, 65533u);
    ASSERT_STR_EQ(list.items[0].text, "BOUNDARY");
    strings_list_free(&list);

    free(buf);
}

static void test_interactive_browser_and_block_scope(void) {
    char path[] = "/tmp/lhiew-strings-XXXXXX";
    int fd = mkstemp(path);
    ASSERT(fd >= 0);
    const uint8_t payload[] = {
        'F', 'I', 'R', 'S', 'T', 0x00,
        'S', 'E', 'C', 'O', 'N', 'D', 0x00, 0xff,
        'W', 0x00, 'I', 0x00, 'D', 0x00, 'E', 0x00, 0x00
    };
    ASSERT_EQ(write(fd, payload, sizeof(payload)), (ssize_t)sizeof(payload));
    close(fd);

    RESET_GLOBAL_CFG();
    init_editor(24, 80);
    ASSERT(open_file(path));

    /* Open browser, verify ASCII list and draw output. */
    strings_browser_open();
    ASSERT_EQ(global_cfg.strings_browser, 1);
    append_buffer ab = ABUF_INIT;
    strings_browser_draw(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(ab.buffer != NULL);
    ASSERT(strstr(ab.buffer, "FIRST") != NULL);
    ASSERT(strstr(ab.buffer, "SECOND") != NULL);
    ASSERT(strstr(ab.buffer, "ASC") != NULL);
    free_append_buffer(&ab);

    /* Move down to SECOND and press Enter -> jumps cur_byte to 6 and closes. */
    strings_browser_keypress(ARROW_DOWN);
    strings_browser_keypress('\r');
    ASSERT_EQ(global_cfg.strings_browser, 0);
    ASSERT_EQ(global_cfg.cur_byte, 6u);

    /* Reopen, toggle UTF-16LE with Tab, jump to WIDE at offset 14. */
    strings_browser_open();
    strings_browser_keypress('\t');
    ASSERT_EQ(global_cfg.strings_utf16, 1);
    strings_browser_keypress('\r');
    ASSERT_EQ(global_cfg.cur_byte, 14u);

    /* Switch back to ASCII, test filter prompt 'f' + "SEC*" + Enter. */
    strings_browser_open();
    strings_browser_keypress('\t');
    ASSERT_EQ(global_cfg.strings_utf16, 0);
    strings_browser_keypress('f');
    ASSERT_EQ(global_cfg.strings_prompt, 1);
    strings_browser_keypress('S');
    strings_browser_keypress('E');
    strings_browser_keypress('C');
    strings_browser_keypress('*');
    strings_browser_keypress('\r');
    ASSERT_EQ(global_cfg.strings_prompt, 0);
    strings_browser_keypress('\r');
    ASSERT_EQ(global_cfg.cur_byte, 6u);

    /* Clear filter and test block scoping: mark [0, 4] ("FIRST" only). */
    global_cfg.strings_filter[0] = '\0';
    global_cfg.strings_filter_length = 0;
    global_cfg.cur_byte = 0;
    block_toggle_mark();
    global_cfg.cur_byte = 4;
    block_toggle_mark();
    strings_browser_open();
    strings_browser_draw(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "BLK") != NULL);
    ASSERT(strstr(ab.buffer, "FIRST") != NULL);
    ASSERT(strstr(ab.buffer, "SECOND") == NULL);
    free_append_buffer(&ab);
    strings_browser_keypress('\x1b');
    ASSERT_EQ(global_cfg.strings_browser, 0);

    if (global_cfg.fp) {
        fclose(global_cfg.fp);
        global_cfg.fp = NULL;
    }
    unlink(path);
}

int main(void) {
    printf("test_strings:\n");
    RUN_TEST(test_ascii_extraction);
    RUN_TEST(test_utf16le_extraction);
    RUN_TEST(test_min_length_clamping);
    RUN_TEST(test_range_bounds);
    RUN_TEST(test_wildcard_filtering);
    RUN_TEST(test_long_string_1000_char_cap);
    RUN_TEST(test_empty_and_binary_files);
    RUN_TEST(test_max_results_and_chunk_boundary);
    RUN_TEST(test_interactive_browser_and_block_scope);
    TEST_REPORT();
}
