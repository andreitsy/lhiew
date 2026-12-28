#include "lhiew/types.h"
#include "lhiew/names.h"
#include "lhiew/append_buffer.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/input.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"
#include "test_harness.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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

static void test_set_get_update_delete_names_and_comments(void) {
    names_clear();
    ASSERT_EQ(names_count(), 0u);
    ASSERT(names_get_symbol(0x10) == NULL);
    ASSERT(names_get_comment(0x10) == NULL);

    ASSERT(names_set_symbol(0x20, "second"));
    ASSERT(names_set_symbol(0x10, "first"));
    ASSERT(names_set_comment(0x10, "entry comment"));
    ASSERT(names_set_comment(0x30, "tail note"));
    ASSERT_EQ(names_count(), 4u);

    /* Sorted by (offset, kind): SYMBOL before COMMENT at same offset. */
    ASSERT_EQ(names_get(0)->offset, 0x10u);
    ASSERT_EQ(names_get(0)->kind, NAME_KIND_SYMBOL);
    ASSERT_STR_EQ(names_get(0)->text, "first");
    ASSERT_EQ(names_get(1)->offset, 0x10u);
    ASSERT_EQ(names_get(1)->kind, NAME_KIND_COMMENT);
    ASSERT_STR_EQ(names_get(1)->text, "entry comment");
    ASSERT_EQ(names_get(2)->offset, 0x20u);
    ASSERT_STR_EQ(names_get(2)->text, "second");
    ASSERT_EQ(names_get(3)->offset, 0x30u);
    ASSERT_STR_EQ(names_get(3)->text, "tail note");

    /* Update in place. */
    ASSERT(names_set_symbol(0x10, "main"));
    ASSERT_EQ(names_count(), 4u);
    ASSERT_STR_EQ(names_get_symbol(0x10), "main");
    ASSERT_STR_EQ(names_get_comment(0x10), "entry comment");

    /* Clearing via empty string / NULL. */
    ASSERT(names_set_symbol(0x20, ""));
    ASSERT(names_get_symbol(0x20) == NULL);
    ASSERT_EQ(names_count(), 3u);

    ASSERT(names_set_comment(0x30, NULL));
    ASSERT(names_get_comment(0x30) == NULL);
    ASSERT_EQ(names_count(), 2u);

    /* Delete both at 0x10. */
    ASSERT(names_delete_at(0x10));
    ASSERT(!names_delete_at(0x10));
    ASSERT_EQ(names_count(), 0u);
    names_clear();
}

static void test_symbol_validation_and_leading_dollar(void) {
    names_clear();

    /* Leading '$' and standard symbol characters (Hiew 8.13). */
    ASSERT(names_is_valid_symbol("$"));
    ASSERT(names_is_valid_symbol("$entry"));
    ASSERT(names_is_valid_symbol("$123"));
    ASSERT(names_is_valid_symbol("$_init"));
    ASSERT(names_is_valid_symbol("_start"));
    ASSERT(names_is_valid_symbol(".L0"));
    ASSERT(names_is_valid_symbol("?mangled@foo"));
    ASSERT(names_is_valid_symbol("std::vector~1"));
    ASSERT(names_set_symbol(0x40, "$hook_entry"));
    ASSERT_STR_EQ(names_get_symbol(0x40), "$hook_entry");

    /* Invalid symbols rejected. */
    ASSERT(!names_is_valid_symbol(NULL));
    ASSERT(!names_is_valid_symbol(""));
    ASSERT(!names_is_valid_symbol("123bad"));
    ASSERT(!names_is_valid_symbol("has space"));
    ASSERT(!names_is_valid_symbol("has;semi"));
    ASSERT(!names_is_valid_symbol("bad\nline"));
    ASSERT(!names_set_symbol(0x50, "has space"));
    ASSERT(names_get_symbol(0x50) == NULL);

    /* Comments allow spaces and punctuation, reject control bytes. */
    ASSERT(names_set_comment(0x50, "check eax != 0; return -1"));
    ASSERT_STR_EQ(names_get_comment(0x50), "check eax != 0; return -1");
    ASSERT(!names_set_comment(0x50, "bad\x1b[7m"));
    ASSERT_STR_EQ(names_get_comment(0x50), "check eax != 0; return -1");

    names_clear();
}

static void test_shift_offsets_clamp_and_overflow_safety(void) {
    names_clear();
    ASSERT(names_set_symbol(0x10, "a"));
    ASSERT(names_set_symbol(0x50, "b"));
    ASSERT(names_set_comment(0x50, "note_b"));

    /* Positive shift. */
    names_shift_offsets(0x100);
    ASSERT(names_get_symbol(0x110) != NULL);
    ASSERT_STR_EQ(names_get_symbol(0x110), "a");
    ASSERT_STR_EQ(names_get_symbol(0x150), "b");
    ASSERT_STR_EQ(names_get_comment(0x150), "note_b");

    /* Zero shift is a no-op. */
    names_shift_offsets(0);
    ASSERT_EQ(names_count(), 3u);
    ASSERT_STR_EQ(names_get_symbol(0x110), "a");

    /* Negative shift that clamps 0x110 -> 0 and shifts 0x150 -> 0x20. */
    names_shift_offsets(-0x130);
    ASSERT_EQ(names_count(), 3u);
    ASSERT_STR_EQ(names_get_symbol(0), "a");
    ASSERT_STR_EQ(names_get_symbol(0x20), "b");
    ASSERT_STR_EQ(names_get_comment(0x20), "note_b");

    /* Extreme negative shift (INT64_MIN) clamps safely without UB and deduplicates. */
    names_shift_offsets(INT64_MIN);
    ASSERT_EQ(names_count(), 2u);
    ASSERT(names_get_symbol(0) != NULL);
    ASSERT_STR_EQ(names_get_comment(0), "note_b");

    /* Positive overflow clamps safely to SIZE_MAX and deduplicates colliding symbols. */
    names_clear();
    ASSERT(names_set_symbol(SIZE_MAX - 0x20, "near_max_1"));
    ASSERT(names_set_symbol(SIZE_MAX - 0x10, "near_max_2"));
    ASSERT(names_set_comment(SIZE_MAX - 0x10, "max_cmt"));
    names_shift_offsets(0x100);
    ASSERT_EQ(names_count(), 2u);
    ASSERT(names_get_symbol(SIZE_MAX) != NULL);
    ASSERT_STR_EQ(names_get_comment(SIZE_MAX), "max_cmt");

    /* Signed hex parser checks. */
    int64_t delta = 0;
    ASSERT(names_parse_signed_hex("+100", 4, &delta));
    ASSERT_EQ(delta, (int64_t)0x100);
    ASSERT(names_parse_signed_hex("-20", 3, &delta));
    ASSERT_EQ(delta, (int64_t)-0x20);
    ASSERT(names_parse_signed_hex("  -0x1a  ", 9, &delta));
    ASSERT_EQ(delta, (int64_t)-0x1a);
    ASSERT(names_parse_signed_hex("0x7fffffffffffffff", 18, &delta));
    ASSERT_EQ(delta, INT64_MAX);
    ASSERT(names_parse_signed_hex("-0x8000000000000000", 19, &delta));
    ASSERT_EQ(delta, INT64_MIN);
    ASSERT(!names_parse_signed_hex("0x8000000000000000", 18, &delta));
    ASSERT(!names_parse_signed_hex("-0x8000000000000001", 19, &delta));
    ASSERT(!names_parse_signed_hex("", 0, &delta));
    ASSERT(!names_parse_signed_hex("+", 1, &delta));
    ASSERT(!names_parse_signed_hex("0x", 2, &delta));
    ASSERT(!names_parse_signed_hex("xyz", 3, &delta));

    names_clear();
}

static void test_names_file_round_trip_and_nm_parsing(void) {
    char path[] = "/tmp/lhiew-names-XXXXXX";
    int fd = mkstemp(path);
    ASSERT(fd >= 0);
    close(fd);

    names_clear();
    ASSERT(names_set_symbol(0x0, "$start"));
    ASSERT(names_set_comment(0x0, "program entry"));
    ASSERT(names_set_symbol(0x1040, "helper_fn"));
    ASSERT(names_set_comment(0x1040, "loops; preserves rbx"));
    ASSERT(names_set_comment(0x2000, "data table"));
    ASSERT(names_save_file(path));

    names_clear();
    ASSERT_EQ(names_count(), 0u);
    ASSERT(names_load_file(path));
    ASSERT_EQ(names_count(), 5u);
    ASSERT_STR_EQ(names_get_symbol(0x0), "$start");
    ASSERT_STR_EQ(names_get_comment(0x0), "program entry");
    ASSERT_STR_EQ(names_get_symbol(0x1040), "helper_fn");
    ASSERT_STR_EQ(names_get_comment(0x1040), "loops; preserves rbx");
    ASSERT_STR_EQ(names_get_comment(0x2000), "data table");

    /* Write nm-style and mixed .names content and load it. */
    FILE *f = fopen(path, "w");
    ASSERT(f != NULL);
    fputs("# comment line\n", f);
    fputs("; another comment line\n", f);
    fputs("\n", f);
    fputs("0000000000001149 T main\n", f);
    fputs("0000000000001050 t _start\n", f);
    fputs("0000000000002000 r .LC0\n", f);
    fputs("                 U printf\n", f);
    fputs("0x3000 $custom_sym ; inline note\n", f);
    fputs("00004000 ; standalone comment\n", f);
    ASSERT_EQ(fclose(f), 0);

    names_clear();
    ASSERT(names_load_file(path));
    ASSERT_EQ(names_count(), 6u);
    ASSERT_STR_EQ(names_get_symbol(0x1149), "main");
    ASSERT_STR_EQ(names_get_symbol(0x1050), "_start");
    ASSERT_STR_EQ(names_get_symbol(0x2000), ".LC0");
    ASSERT_STR_EQ(names_get_symbol(0x3000), "$custom_sym");
    ASSERT_STR_EQ(names_get_comment(0x3000), "inline note");
    ASSERT_STR_EQ(names_get_comment(0x4000), "standalone comment");

    names_clear();
    unlink(path);
}

static void test_browser_wildcard_filtering_navigation_and_f6_shift(void) {
    char path[] = "/tmp/lhiew-names-bin-XXXXXX";
    int fd = mkstemp(path);
    ASSERT(fd >= 0);
    uint8_t payload[64];
    memset(payload, 0x90, sizeof(payload));
    ASSERT_EQ(write(fd, payload, sizeof(payload)), (ssize_t)sizeof(payload));
    close(fd);

    RESET_GLOBAL_CFG();
    init_editor(24, 80);
    ASSERT(open_file(path));

    /* Set symbol at offset 0x04 via interactive prompt. */
    global_cfg.cur_byte = 0x04;
    names_open_symbol_prompt();
    ASSERT_EQ(global_cfg.names_prompt, 1);
    const char *sym = "$init";
    for (size_t i = 0; sym[i]; ++i)
        names_keypress(sym[i]);
    names_keypress('\r');
    ASSERT_EQ(global_cfg.names_prompt, 0);
    ASSERT_STR_EQ(names_get_symbol(0x04), "$init");

    /* Set comment at offset 0x10 via interactive prompt. */
    global_cfg.cur_byte = 0x10;
    names_open_comment_prompt();
    ASSERT_EQ(global_cfg.names_prompt, 2);
    const char *cmt = "loop body";
    for (size_t i = 0; cmt[i]; ++i)
        names_keypress(cmt[i]);
    names_keypress('\r');
    ASSERT_EQ(global_cfg.names_prompt, 0);
    ASSERT_STR_EQ(names_get_comment(0x10), "loop body");

    /* Add one more symbol at 0x20. */
    ASSERT(names_set_symbol(0x20, "worker_fn"));

    /* Open F12 browser, verify rendering. */
    names_browser_open();
    ASSERT_EQ(global_cfg.names_browser, 1);
    append_buffer ab = ABUF_INIT;
    names_draw(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(ab.buffer != NULL);
    ASSERT(strstr(ab.buffer, "$init") != NULL);
    ASSERT(strstr(ab.buffer, "loop body") != NULL);
    ASSERT(strstr(ab.buffer, "worker_fn") != NULL);
    free_append_buffer(&ab);

    /* Wildcard filter '/' -> "work*" -> Enter -> only worker_fn remains. */
    names_keypress('/');
    ASSERT_EQ(global_cfg.names_prompt, 3);
    const char *flt = "work*";
    for (size_t i = 0; flt[i]; ++i)
        names_keypress(flt[i]);
    names_keypress('\r');
    ASSERT_EQ(global_cfg.names_prompt, 0);

    names_draw(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "worker_fn") != NULL);
    ASSERT(strstr(ab.buffer, "$init") == NULL);
    ASSERT(strstr(ab.buffer, "loop body") == NULL);
    free_append_buffer(&ab);

    /* Enter jumps cur_byte to 0x20 and closes browser. */
    names_keypress('\r');
    ASSERT_EQ(global_cfg.names_browser, 0);
    ASSERT_EQ(global_cfg.cur_byte, 0x20u);

    /* Reopen browser, clear filter via 'f' + Ctrl-U + Enter, then F6 shift by +0x04. */
    names_browser_open();
    names_keypress('f');
    names_keypress(CTRL_KEY('u'));
    names_keypress('\r');
    names_keypress(F6_KEY);
    ASSERT_EQ(global_cfg.names_prompt, 4);
    names_keypress('+');
    names_keypress('4');
    names_keypress('\r');
    ASSERT_EQ(global_cfg.names_prompt, 0);
    ASSERT_STR_EQ(names_get_symbol(0x08), "$init");
    ASSERT_STR_EQ(names_get_comment(0x14), "loop body");
    ASSERT_STR_EQ(names_get_symbol(0x24), "worker_fn");

    /* Navigate with j and jump to comment at 0x14. */
    global_cfg.names_choice = 0;
    names_keypress('j');
    ASSERT_EQ(global_cfg.names_choice, 1u);
    names_keypress('\r');
    ASSERT_EQ(global_cfg.names_browser, 0);
    ASSERT_EQ(global_cfg.cur_byte, 0x14u);

    /* Esc closes browser without moving cursor. */
    names_browser_open();
    names_keypress('\x1b');
    ASSERT_EQ(global_cfg.names_browser, 0);
    ASSERT_EQ(global_cfg.cur_byte, 0x14u);

    /* Re-opening file clears names table. */
    ASSERT(open_file(path));
    ASSERT_EQ(names_count(), 0u);

    if (global_cfg.fp) {
        fclose(global_cfg.fp);
        global_cfg.fp = NULL;
    }
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    free(global_cfg.disassembler_buffer);
    global_cfg.disassembler_buffer = NULL;
    unlink(path);
}

static void test_disassembler_rendering_with_names_and_comments(void) {
    char path[] = "/tmp/lhiew-names-dis-XXXXXX";
    int fd = mkstemp(path);
    ASSERT(fd >= 0);
    const uint8_t code[] = {0x90, 0xc3};
    ASSERT_EQ(write(fd, code, sizeof(code)), (ssize_t)sizeof(code));
    close(fd);

    RESET_GLOBAL_CFG();
    init_editor(8, 100);
    ASSERT(open_file(path));
    global_cfg.mode = DISASSEMBLER_MODE;

    ASSERT(names_set_symbol(0, "$entry"));
    ASSERT(names_set_comment(0, "do nothing"));

    const disassemblerRow row = {
        .start_byte = 0,
        .end_byte = 1,
        .address = 0,
        .diss_str = "nop",
    };

    /* Interactive cursor: renders both "<name>:" and "; <comment>". */
    append_buffer ab = ABUF_INIT;
    draw_instruction(&ab, &row, 0);
    char *plain = plain_output(&ab);
    ASSERT(strlen(plain) <= global_cfg.screencols);
    ASSERT(strstr(plain, "$entry: nop ; do nothing") != NULL);
    free(plain);
    free_append_buffer(&ab);

    /* CLI mode (cursor == NO_CURSOR): unaffected by user names/comments. */
    draw_instruction(&ab, &row, NO_CURSOR);
    plain = plain_output(&ab);
    ASSERT(strstr(plain, "$entry") == NULL);
    ASSERT(strstr(plain, "do nothing") == NULL);
    ASSERT(strstr(plain, "nop") != NULL);
    free(plain);
    free_append_buffer(&ab);

    /* Narrow terminal (24 cols): still clips cleanly to width. */
    editor_resize(5, 24);
    draw_instruction(&ab, &row, 0);
    plain = plain_output(&ab);
    ASSERT(strlen(plain) <= 24u);
    free(plain);
    free_append_buffer(&ab);

    /* init_editor clears names. */
    if (global_cfg.fp) {
        fclose(global_cfg.fp);
        global_cfg.fp = NULL;
    }
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    free(global_cfg.disassembler_buffer);
    global_cfg.disassembler_buffer = NULL;
    init_editor(8, 80);
    ASSERT_EQ(names_count(), 0u);

    free(global_cfg.disassembler_buffer);
    global_cfg.disassembler_buffer = NULL;
    unlink(path);
}

int main(void) {
    printf("test_names:\n");
    RUN_TEST(test_set_get_update_delete_names_and_comments);
    RUN_TEST(test_symbol_validation_and_leading_dollar);
    RUN_TEST(test_shift_offsets_clamp_and_overflow_safety);
    RUN_TEST(test_names_file_round_trip_and_nm_parsing);
    RUN_TEST(test_browser_wildcard_filtering_navigation_and_f6_shift);
    RUN_TEST(test_disassembler_rendering_with_names_and_comments);
    TEST_REPORT();
}
