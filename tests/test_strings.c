#include "lhiew/types.h"
#include "lhiew/strings.h"
#include "lhiew/analysis.h"
#include "lhiew/append_buffer.h"
#include "lhiew/architecture.h"
#include "lhiew/block.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/input.h"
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

static void cleanup_editor_state(void) {
    if (global_cfg.fp) {
        fclose(global_cfg.fp);
        global_cfg.fp = NULL;
    }
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    free(global_cfg.disassembler_buffer);
    global_cfg.disassembler_buffer = NULL;
    RESET_GLOBAL_CFG();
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

    cleanup_editor_state();
    unlink(path);
}

static void type_keys(const char *s) {
    for (size_t i = 0; s[i]; ++i)
        strings_browser_keypress((unsigned char)s[i]);
}

static void read_file_text(const char *path, char *buf, size_t buf_size) {
    FILE *fp = fopen(path, "r");
    ASSERT(fp != NULL);
    size_t n = fread(buf, 1, buf_size - 1, fp);
    buf[n] = '\0';
    fclose(fp);
}

static void test_dialog_min_length_plus_minus(void) {
    char path[] = "/tmp/lhiew-strings-minlen-XXXXXX";
    int fd = mkstemp(path);
    ASSERT(fd >= 0);
    const char payload[] = "FOUR\0FIVE5\0SIXXX6\0SEVEN77\0";
    ASSERT_EQ(write(fd, payload, sizeof(payload) - 1), (ssize_t)(sizeof(payload) - 1));
    close(fd);

    RESET_GLOBAL_CFG();
    init_editor(24, 80);
    ASSERT(open_file(path));

    strings_browser_open();
    append_buffer ab = ABUF_INIT;
    strings_browser_draw(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "min 4") != NULL);
    ASSERT(strstr(ab.buffer, "FOUR") != NULL);
    ASSERT(strstr(ab.buffer, "SEVEN77") != NULL);
    free_append_buffer(&ab);

    /* '-' at minimum 4 clamps and reports limit. */
    strings_browser_keypress('-');
    ASSERT_EQ(global_cfg.strings_min_length, (size_t)STRINGS_MIN_LENGTH_DEFAULT);
    ASSERT_STR_EQ(global_cfg.statusmsg, "Minimum string length is 4");

    /* '+' increases minimum length and rescans live. */
    strings_browser_keypress('+');
    ASSERT_EQ(global_cfg.strings_min_length, 5u);
    ASSERT_STR_EQ(global_cfg.statusmsg, "Minimum string length: 5");
    strings_browser_draw(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "min 5") != NULL);
    ASSERT(strstr(ab.buffer, "FOUR") == NULL);
    ASSERT(strstr(ab.buffer, "FIVE5") != NULL);
    ASSERT(strstr(ab.buffer, "SEVEN77") != NULL);
    free_append_buffer(&ab);

    strings_browser_keypress('+');
    strings_browser_keypress('+');
    ASSERT_EQ(global_cfg.strings_min_length, 7u);
    strings_browser_draw(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "min 7") != NULL);
    ASSERT(strstr(ab.buffer, "SIXXX6") == NULL);
    ASSERT(strstr(ab.buffer, "SEVEN77") != NULL);
    free_append_buffer(&ab);

    /* '-' decreases back to 6 and restores SIXXX6. */
    strings_browser_keypress('-');
    ASSERT_EQ(global_cfg.strings_min_length, 6u);
    strings_browser_draw(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "min 6") != NULL);
    ASSERT(strstr(ab.buffer, "FIVE5") == NULL);
    ASSERT(strstr(ab.buffer, "SIXXX6") != NULL);
    ASSERT(strstr(ab.buffer, "SEVEN77") != NULL);
    free_append_buffer(&ab);

    /* '+' clamps at STRINGS_MAX_MATCH_CHARS. */
    global_cfg.strings_min_length = STRINGS_MAX_MATCH_CHARS;
    strings_browser_keypress('+');
    ASSERT_EQ(global_cfg.strings_min_length, (size_t)STRINGS_MAX_MATCH_CHARS);

    strings_browser_close();
    cleanup_editor_state();
    unlink(path);
}

static void test_dialog_save_list_f10_and_f2(void) {
    char path[] = "/tmp/lhiew-strings-src-XXXXXX";
    int fd = mkstemp(path);
    ASSERT(fd >= 0);
    const char payload[] = "ALPHA_ONE\0BETA_TWO\0ALPHA_THREE\0";
    ASSERT_EQ(write(fd, payload, sizeof(payload) - 1), (ssize_t)(sizeof(payload) - 1));
    close(fd);

    char out1[] = "/tmp/lhiew-strings-out1-XXXXXX";
    int fd1 = mkstemp(out1);
    ASSERT(fd1 >= 0);
    close(fd1);

    char out2[] = "/tmp/lhiew-strings-out2-XXXXXX";
    int fd2 = mkstemp(out2);
    ASSERT(fd2 >= 0);
    close(fd2);

    RESET_GLOBAL_CFG();
    init_editor(24, 80);
    ASSERT(open_file(path));

    /* Open browser and apply filter "ALPHA*". */
    strings_browser_open();
    strings_browser_keypress('f');
    type_keys("ALPHA*");
    strings_browser_keypress('\r');
    ASSERT_STR_EQ(global_cfg.strings_filter, "ALPHA*");

    /* Press F10: enters save prompt, clears input, shows save title and message. */
    strings_browser_keypress(F10_KEY);
    ASSERT_EQ(global_cfg.strings_prompt, 2);
    ASSERT_EQ(global_cfg.strings_filter_length, 0u);
    ASSERT_STR_EQ(strings_browser_message(), "Enter save | ^U clear | Esc cancel");
    append_buffer ab = ABUF_INIT;
    strings_browser_draw(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "Save strings list to file") != NULL);
    free_append_buffer(&ab);

    /* Empty path stays in prompt with message. */
    strings_browser_keypress('\r');
    ASSERT_EQ(global_cfg.strings_prompt, 2);
    ASSERT_STR_EQ(global_cfg.statusmsg, "Enter output file path");

    /* Path aliasing the open file must be refused. */
    type_keys(path);
    strings_browser_keypress('\r');
    ASSERT_EQ(global_cfg.strings_prompt, 2);
    ASSERT(strstr(global_cfg.statusmsg, "is the open file") != NULL);

    /* Esc cancels and restores the active filter. */
    strings_browser_keypress('\x1b');
    ASSERT_EQ(global_cfg.strings_prompt, 0);
    ASSERT_STR_EQ(global_cfg.strings_filter, "ALPHA*");
    ASSERT_EQ(global_cfg.strings_filter_length, 6u);

    /* F10 again with whitespace-padded output path saves filtered strings and restores filter. */
    strings_browser_keypress(F10_KEY);
    type_keys("  ");
    type_keys(out1);
    type_keys(" ");
    strings_browser_keypress('\r');
    ASSERT_EQ(global_cfg.strings_prompt, 0);
    ASSERT_STR_EQ(global_cfg.strings_filter, "ALPHA*");
    ASSERT(strstr(global_cfg.statusmsg, "Saved 2 strings to ") != NULL);

    char saved[512];
    read_file_text(out1, saved, sizeof(saved));
    ASSERT_STR_EQ(saved, "00000000  ASC  ALPHA_ONE\n00000013  ASC  ALPHA_THREE\n");

    /* Closing while save prompt is active also restores the filter. */
    strings_browser_keypress(F10_KEY);
    ASSERT_EQ(global_cfg.strings_prompt, 2);
    strings_browser_close();
    ASSERT_STR_EQ(global_cfg.strings_filter, "ALPHA*");
    ASSERT_EQ(global_cfg.strings_filter_length, 6u);

    /* Clear filter, mark block covering only BETA_TWO [10, 17], and save with F2. */
    global_cfg.strings_filter[0] = '\0';
    global_cfg.strings_filter_length = 0;
    global_cfg.cur_byte = 10;
    block_toggle_mark();
    global_cfg.cur_byte = 17;
    block_toggle_mark();

    strings_browser_open();
    strings_browser_keypress(F2_KEY);
    ASSERT_EQ(global_cfg.strings_prompt, 2);
    type_keys(out2);
    strings_browser_keypress('\r');
    ASSERT_EQ(global_cfg.strings_prompt, 0);
    ASSERT(strstr(global_cfg.statusmsg, "Saved 1 string to ") != NULL);

    read_file_text(out2, saved, sizeof(saved));
    ASSERT_STR_EQ(saved, "0000000a  ASC  BETA_TWO\n");

    strings_browser_close();
    cleanup_editor_state();
    unlink(path);
    unlink(out1);
    unlink(out2);
}

static void test_dialog_find_references_f6(void) {
    char path[] = "/tmp/lhiew-strings-xref-XXXXXX";
    int fd = mkstemp(path);
    ASSERT(fd >= 0);

    /* Raw x86-64:
       0x00: lea 0x19(%rip), %rax -> 48 8d 05 19 00 00 00 (next = 0x07, target = 0x20)
       0x07: ret (0xc3)
       0x20: "TARGET_STR" */
    uint8_t payload[48];
    memset(payload, 0, sizeof(payload));
    const uint8_t lea_rip[] = {0x48, 0x8d, 0x05, 0x19, 0x00, 0x00, 0x00, 0xc3};
    memcpy(payload, lea_rip, sizeof(lea_rip));
    memcpy(payload + 0x20, "TARGET_STR", 10);

    ASSERT_EQ(write(fd, payload, sizeof(payload)), (ssize_t)sizeof(payload));
    close(fd);

    RESET_GLOBAL_CFG();
    init_editor(24, 80);
    ASSERT(open_file(path));
    size_t arch_idx = 0;
    ASSERT(architecture_find("x86-64", &arch_idx));
    architecture_select(arch_idx);
    ASSERT_EQ(global_cfg.mode, TEXT_MODE);

    /* F6 when filter yields no strings reports "No string selected". */
    strings_browser_open();
    strings_browser_keypress('f');
    type_keys("NOMATCH*");
    strings_browser_keypress('\r');
    strings_browser_keypress(F6_KEY);
    ASSERT_EQ(global_cfg.strings_browser, 1);
    ASSERT_EQ(global_cfg.refer_browser, 0);
    ASSERT_STR_EQ(global_cfg.statusmsg, "No string selected");

    /* Clear filter, select TARGET_STR at 0x20, and press F6. */
    strings_browser_keypress('f');
    strings_browser_keypress(CTRL_KEY('u'));
    strings_browser_keypress('\r');
    strings_browser_keypress(F6_KEY);

    ASSERT_EQ(global_cfg.strings_browser, 0);
    ASSERT_EQ(global_cfg.mode, DISASSEMBLER_MODE);
    ASSERT_EQ(global_cfg.refer_browser, 1);

    append_buffer ab = ABUF_INIT;
    analysis_refer_draw(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "References to 0x20 (20)") != NULL);
    ASSERT(strstr(ab.buffer, "PTR") != NULL);
    ASSERT(strstr(ab.buffer, "lea") != NULL);
    free_append_buffer(&ab);

    /* Pressing Enter in Refer jumps to the lea instruction at offset 0. */
    analysis_refer_keypress('\r');
    ASSERT_EQ(global_cfg.refer_browser, 0);
    ASSERT_EQ(global_cfg.cur_byte, 0u);

    analysis_reset_file_state();
    cleanup_editor_state();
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
    RUN_TEST(test_dialog_min_length_plus_minus);
    RUN_TEST(test_dialog_save_list_f10_and_f2);
    RUN_TEST(test_dialog_find_references_f6);
    TEST_REPORT();
}
