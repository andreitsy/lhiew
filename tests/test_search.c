#include "lhiew/types.h"
#include "lhiew/search.h"
#include "lhiew/block.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"
#include "lhiew/input.h"
#include "lhiew/terminal.h"

#include "test_harness.h"
#include "test_bytes.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const uint8_t sample[] = {
    0x00, 0x0d, 0x0a, 0x50, 0x4b, 0x03, 0x04, 0x0d,
    0x0a, 0xff, 0x50, 0x4b, 0x0d, 0x0a, 0x00, 0x00,
};

static void compile_hex(const char *text, const uint8_t *expected, size_t count) {
    uint8_t pattern[SEARCH_PATTERN_MAX];
    size_t length = 0;
    ASSERT(search_compile(text, strlen(text), 0, pattern, &length));
    ASSERT_EQ(count, length);
    ASSERT(!memcmp(pattern, expected, count));
}

static void test_compile_accepts_pairs_and_separators(void) {
    const uint8_t expected[] = {0x0d, 0x0a};
    compile_hex("0d0a", expected, 2);
    compile_hex("0D 0A", expected, 2);
    compile_hex(" 0d\t0a ", expected, 2);
}

static void test_compile_rejects_incomplete_bytes(void) {
    uint8_t pattern[SEARCH_PATTERN_MAX];
    size_t length = 1;
    /* A lone nibble is an unfinished byte rather than a short pattern. */
    ASSERT(!search_compile("0d0", 3, 0, pattern, &length));
    ASSERT(!search_compile("0d 0", 4, 0, pattern, &length));
    ASSERT(!search_compile("0 d", 3, 0, pattern, &length));
    ASSERT(!search_compile("zz", 2, 0, pattern, &length));
}

static void test_compile_empty_input_has_no_pattern(void) {
    uint8_t pattern[SEARCH_PATTERN_MAX];
    size_t length = 7;
    ASSERT(search_compile("", 0, 0, pattern, &length));
    ASSERT_EQ((size_t)0, length);
    ASSERT(search_compile("   ", 3, 0, pattern, &length));
    ASSERT_EQ((size_t)0, length);
}

static void test_compile_text_is_literal(void) {
    uint8_t pattern[SEARCH_PATTERN_MAX];
    size_t length = 0;
    ASSERT(search_compile("PK 0d", 5, 1, pattern, &length));
    ASSERT_EQ((size_t)5, length);
    ASSERT(!memcmp(pattern, "PK 0d", 5));
}

static void test_compile_enforces_pattern_limit(void) {
    char text[2 * SEARCH_PATTERN_MAX + 4];
    uint8_t pattern[SEARCH_PATTERN_MAX];
    size_t length = 0;
    memset(text, 'a', sizeof(text));
    ASSERT(search_compile(text, 2 * SEARCH_PATTERN_MAX, 0, pattern, &length));
    ASSERT_EQ((size_t)SEARCH_PATTERN_MAX, length);
    ASSERT(!search_compile(text, 2 * SEARCH_PATTERN_MAX + 2, 0, pattern, &length));
    ASSERT(!search_compile(text, SEARCH_PATTERN_MAX + 1, 1, pattern, &length));
}

static void test_find_forward_starts_at_offset(void) {
    const uint8_t needle[] = {0x0d, 0x0a};
    size_t found = SIZE_MAX;
    ASSERT(search_find(memory_source(sample, sizeof(sample)), needle, 2, 0, 0, &found));
    ASSERT_EQ((size_t)1, found);
    /* Starting on a match reports it in place; the caller advances to repeat. */
    ASSERT(search_find(memory_source(sample, sizeof(sample)), needle, 2, 1, 0, &found));
    ASSERT_EQ((size_t)1, found);
    ASSERT(search_find(memory_source(sample, sizeof(sample)), needle, 2, 2, 0, &found));
    ASSERT_EQ((size_t)7, found);
    ASSERT(search_find(memory_source(sample, sizeof(sample)), needle, 2, 8, 0, &found));
    ASSERT_EQ((size_t)12, found);
    ASSERT(!search_find(memory_source(sample, sizeof(sample)), needle, 2, 13, 0, &found));
}

static void test_find_backward_scans_towards_zero(void) {
    const uint8_t needle[] = {0x0d, 0x0a};
    size_t found = SIZE_MAX;
    ASSERT(search_find(memory_source(sample, sizeof(sample)), needle, 2, sizeof(sample), 1, &found));
    ASSERT_EQ((size_t)12, found);
    ASSERT(search_find(memory_source(sample, sizeof(sample)), needle, 2, 11, 1, &found));
    ASSERT_EQ((size_t)7, found);
    ASSERT(search_find(memory_source(sample, sizeof(sample)), needle, 2, 6, 1, &found));
    ASSERT_EQ((size_t)1, found);
    ASSERT(!search_find(memory_source(sample, sizeof(sample)), needle, 2, 0, 1, &found));
}

/* As in search.c: how many offsets a search tries at first and at most. */
#define FIRST_BLOCK ((size_t)4096)
#define BLOCK ((size_t)256 * 1024)

static uint8_t haystack[2 * BLOCK + 77];
static size_t unreadable = SIZE_MAX;

static int read_haystack(size_t offset, void *bytes, size_t length) {
    memcpy(bytes, haystack + offset, length);
    return unreadable < offset || unreadable - offset >= length;
}

/* Whether each way to look for the only match, at at, gives the right answer. */
static int finds_only_match(const uint8_t *pattern, size_t length, size_t at) {
    byteSource file = {.size = sizeof(haystack), .read = read_haystack};
    size_t next = SIZE_MAX, previous = SIZE_MAX, other;
    memcpy(haystack + at, pattern, length);
    int found = search_find(&file, pattern, length, 0, 0, &next) && next == at &&
                search_find(&file, pattern, length, SIZE_MAX, 1, &previous) && previous == at &&
                !search_find(&file, pattern, length, at + 1, 0, &other) &&
                !(at && search_find(&file, pattern, length, at - 1, 1, &other));
    memset(haystack + at, 0, length);
    return found && !file.failed;
}

static void test_find_joins_blocks(void) {
    const uint8_t pattern[] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    const size_t lengths[] = {1, 2, sizeof(pattern)};
    for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); ++i) {
        size_t length = lengths[i], reach = 2 * length + 2;
        /* Blocks double in size, from the start or, backward, from the end. */
        for (size_t edge = 0; edge < sizeof(haystack); edge = 2 * edge + FIRST_BLOCK) {
            const size_t edges[] = {edge, sizeof(haystack) - edge};
            for (size_t j = 0; j < 2; ++j) {
                size_t at = edges[j] > reach ? edges[j] - reach : 0;
                for (; at <= edges[j] + reach && at + length <= sizeof(haystack); ++at)
                    ASSERT(finds_only_match(pattern, length, at));
            }
        }
    }
}

static int find_near_unreadable(size_t at, size_t from, int backward, int *failed) {
    const uint8_t needle[] = {0x50, 0x4b};
    byteSource file = {.size = sizeof(haystack), .read = read_haystack};
    size_t found = SIZE_MAX;
    unreadable = BLOCK + 5;
    memcpy(haystack + at, needle, 2);
    int result = search_find(&file, needle, 2, from, backward, &found) && found == at;
    memset(haystack + at, 0, 2);
    unreadable = SIZE_MAX;
    *failed = file.failed;
    return result;
}

static void test_find_stops_at_unreadable_bytes(void) {
    const size_t bad = BLOCK + 5, end = sizeof(haystack) - 2;
    int failed;
    ASSERT(find_near_unreadable(10, 0, 0, &failed));
    ASSERT(!failed);
    /* Matches up to the unreadable byte count, wherever a block would end. */
    for (size_t gap = 2; gap < 40; ++gap) {
        ASSERT(find_near_unreadable(bad - gap, 0, 0, &failed));
        ASSERT(find_near_unreadable(bad - 1 + gap, end, 1, &failed));
        /* One beyond it is neither the next match nor missing. */
        ASSERT(!find_near_unreadable(bad - 1 + gap, 0, 0, &failed));
        ASSERT(failed);
        ASSERT(!find_near_unreadable(bad - gap, end, 1, &failed));
        ASSERT(failed);
    }
    ASSERT(!find_near_unreadable(bad, 0, 0, &failed));
    ASSERT(failed);
    ASSERT(!find_near_unreadable(bad - 1, end, 1, &failed));
    ASSERT(failed);
}

static void test_find_rejects_impossible_spans(void) {
    const uint8_t needle[] = {0x50, 0x4b};
    size_t found = SIZE_MAX;
    /* A pattern longer than the file can never match at any offset. */
    ASSERT(!search_find(memory_source(sample, 1), needle, 2, 0, 0, &found));
    ASSERT(!search_find(memory_source(sample, sizeof(sample)), needle, 0, 0, 0, &found));
    ASSERT(!search_find(NULL, needle, 2, 0, 0, &found));
    /* A forward start past the last candidate offset is not a match. */
    ASSERT(!search_find(memory_source(sample, sizeof(sample)), needle, 2, sizeof(sample), 0, &found));
}

static void test_find_locates_single_byte_at_boundaries(void) {
    const uint8_t zero[] = {0x00};
    size_t found = SIZE_MAX;
    ASSERT(search_find(memory_source(sample, sizeof(sample)), zero, 1, 0, 0, &found));
    ASSERT_EQ((size_t)0, found);
    ASSERT(search_find(memory_source(sample, sizeof(sample)), zero, 1, sizeof(sample) - 1, 0, &found));
    ASSERT_EQ(sizeof(sample) - 1, found);
    ASSERT(search_find(memory_source(sample, sizeof(sample)), zero, 1, sizeof(sample) - 1, 1, &found));
    ASSERT_EQ(sizeof(sample) - 1, found);
}

static void test_compile_failure_never_exposes_partial_length(void) {
    uint8_t pattern[SEARCH_PATTERN_MAX];
    size_t length = 42;
    ASSERT(!search_compile("001", 3, 0, pattern, &length));
    ASSERT_EQ(length, (size_t)0);
    ASSERT(!search_compile("00zz", 4, 0, pattern, &length));
    ASSERT_EQ(length, (size_t)0);
    ASSERT(!search_compile(NULL, 0, 0, pattern, &length));
    ASSERT(!search_compile("00", 2, 0, NULL, &length));
    ASSERT(!search_compile("00", 2, 0, pattern, NULL));
}

static void test_find_overlapping_matches_and_extreme_starts(void) {
    const uint8_t data[] = "ababa";
    const uint8_t pattern[] = "aba";
    size_t found = SIZE_MAX;
    ASSERT(search_find(memory_source(data, 5), pattern, 3, 1, 0, &found));
    ASSERT_EQ(found, (size_t)2);
    ASSERT(search_find(memory_source(data, 5), pattern, 3, 1, 1, &found));
    ASSERT_EQ(found, (size_t)0);
    ASSERT(search_find(memory_source(data, 5), pattern, 3, SIZE_MAX, 1, &found));
    ASSERT_EQ(found, (size_t)2);
    ASSERT(!search_find(memory_source(data, 5), pattern, 3, SIZE_MAX, 0, &found));
    ASSERT_EQ(found, (size_t)2);
    ASSERT(!search_find(memory_source(data, 5), NULL, 3, 0, 0, &found));
    ASSERT(!search_find(memory_source(data, 5), pattern, 3, 0, 0, NULL));
}

static void test_failed_repeat_retains_selected_direction(void) {
    uint8_t data[] = "ababa";
    RESET_GLOBAL_CFG();
    view_bytes(data, sizeof(data) - 1);
    global_cfg.screencols = 24;
    memcpy(global_cfg.search_pattern, "aba", 3);
    global_cfg.search_pattern_length = 3;
    ASSERT(!search_repeat(1));
    ASSERT_EQ(global_cfg.search_backward, 1);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);
    ASSERT(search_repeat(0));
    ASSERT_EQ(global_cfg.search_backward, 0);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)2);
    ASSERT(!search_repeat(0));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)2);
    ASSERT(search_repeat(1));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);
}

static void test_text_prompt_retains_and_corrects_long_hex_input(void) {
    uint8_t data[SEARCH_PATTERN_MAX];
    memset(data, 'a', sizeof(data));
    RESET_GLOBAL_CFG();
    view_bytes(data, sizeof(data));
    global_cfg.screencols = 24;
    search_open_prompt();
    for (size_t i = 0; i < 2 * SEARCH_PATTERN_MAX; ++i)
        search_keypress('a');
    search_keypress('\t');
    ASSERT_EQ(global_cfg.search_ascii, 1);
    ASSERT_EQ(global_cfg.search_input_length, (size_t)2 * SEARCH_PATTERN_MAX);
    search_keypress('b');
    ASSERT_EQ(global_cfg.search_input_length, (size_t)2 * SEARCH_PATTERN_MAX);
    ASSERT_EQ(global_cfg.search_input[2 * SEARCH_PATTERN_MAX - 1], 'a');
    search_keypress('\r');
    ASSERT_EQ(global_cfg.search_prompt, 1);
    ASSERT_EQ(global_cfg.search_pattern_length, (size_t)0);

    /* Backspace can correct retained input even while above the text limit. */
    for (size_t i = 0; i < SEARCH_PATTERN_MAX; ++i)
        search_keypress(127);
    ASSERT_EQ(global_cfg.search_input_length, (size_t)SEARCH_PATTERN_MAX);
    ASSERT_EQ(global_cfg.search_input[SEARCH_PATTERN_MAX], '\0');
    search_keypress('b');
    ASSERT_EQ(global_cfg.search_input_length, (size_t)SEARCH_PATTERN_MAX);
    search_keypress('\r');
    ASSERT_EQ(global_cfg.search_prompt, 0);
    ASSERT_EQ(global_cfg.search_pattern_length, sizeof(data));
    ASSERT_EQ(memcmp(global_cfg.search_pattern, data, sizeof(data)), 0);

    search_open_prompt();
    search_keypress(CTRL_KEY('u'));
    search_keypress(CTRL_KEY('h'));
    ASSERT_EQ(global_cfg.search_input_length, (size_t)0);
    ASSERT_EQ(global_cfg.search_input[0], '\0');
}

static void test_invalid_pattern_keeps_the_previous_one(void) {
    char text[SEARCH_PATTERN_MAX + 1];
    memset(text, 'a', sizeof(text));
    RESET_GLOBAL_CFG();
    ASSERT(search_set_pattern("50 4b", 5, 0));
    ASSERT(!search_set_pattern("5", 1, 0));
    ASSERT(!search_set_pattern("", 0, 1));
    ASSERT(!search_set_pattern(text, sizeof(text), 1));
    ASSERT_EQ(global_cfg.search_pattern_length, (size_t)2);
    ASSERT_EQ(global_cfg.search_pattern[0], 0x50);
    ASSERT_EQ(global_cfg.search_pattern[1], 0x4b);
}

static void test_run_includes_its_start_and_repeat_leaves_it(void) {
    uint8_t data[] = {'P', 'K', '.', 'P', 'K', '.', 'P', 'K'};
    RESET_GLOBAL_CFG();
    view_bytes(data, sizeof(data));
    ASSERT(search_set_pattern("PK", 2, 1));
    ASSERT(search_run(0, 0));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);
    ASSERT(search_repeat(0));
    ASSERT(search_repeat(0));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)6);
    ASSERT(!search_repeat(0));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)6);
    ASSERT(search_run(sizeof(data), 1));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)6);
    ASSERT(search_repeat(1));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)3);
    RESET_GLOBAL_CFG();
}

static void test_find_other_byte_forward_and_backward(void) {
    const uint8_t data[] = {
        0x90, 0x90, 0x90, 0x90,
        0xC3,
        0x00, 0x00, 0x00,
        0x55,
    };
    RESET_GLOBAL_CFG();
    view_bytes(data, sizeof(data));
    global_cfg.screencols = 80;
    global_cfg.cur_byte = 0;

    /* Forward from 0 (0x90) skips to 4 (0xC3). */
    ASSERT(search_find_other_byte(0));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)4);
    ASSERT_EQ(global_cfg.search_backward, 0);

    /* Forward from 4 (0xC3) skips to 5 (0x00). */
    ASSERT(search_find_other_byte(0));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)5);

    /* Forward from 5 (0x00) skips to 8 (0x55). */
    ASSERT(search_find_other_byte(0));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)8);

    /* Forward from last byte fails and stays at 8. */
    ASSERT(!search_find_other_byte(0));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)8);

    /* Backward from 7 (0x00) skips to 4 (0xC3). */
    global_cfg.cur_byte = 7;
    ASSERT(search_find_other_byte(1));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)4);
    ASSERT_EQ(global_cfg.search_backward, 1);

    /* Backward from 3 (0x90) has no other byte before it. */
    global_cfg.cur_byte = 3;
    ASSERT(!search_find_other_byte(1));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)3);

    /* Uniform file returns 0 in both directions. */
    const uint8_t uniform[] = {0xAA, 0xAA, 0xAA, 0xAA};
    view_bytes(uniform, sizeof(uniform));
    global_cfg.cur_byte = 1;
    ASSERT(!search_find_other_byte(0));
    ASSERT(!search_find_other_byte(1));
    RESET_GLOBAL_CFG();
}

static void test_512_byte_pattern_limit_and_match(void) {
    ASSERT_EQ(SEARCH_PATTERN_MAX, 512);
    uint8_t buf[SEARCH_PATTERN_MAX + 32];
    uint8_t needle[SEARCH_PATTERN_MAX];
    for (size_t i = 0; i < sizeof(buf); ++i)
        buf[i] = (uint8_t)((i * 37u + 13u) & 0xffu);
    memcpy(needle, buf + 17, SEARCH_PATTERN_MAX);

    size_t found = SIZE_MAX;
    ASSERT(search_find(memory_source(buf, sizeof(buf)), needle, SEARCH_PATTERN_MAX,
                       0, 0, &found));
    ASSERT_EQ(found, (size_t)17);
    ASSERT(search_find(memory_source(buf, sizeof(buf)), needle, SEARCH_PATTERN_MAX,
                       sizeof(buf), 1, &found));
    ASSERT_EQ(found, (size_t)17);
}

static void test_wildcard_compile_and_match(void) {
    uint8_t pat[SEARCH_PATTERN_MAX];
    uint8_t mask[SEARCH_PATTERN_MAX];
    size_t len = 0;

    ASSERT(search_compile_masked("00 01 ?? 03 04", 14, 0, pat, mask, &len));
    ASSERT_EQ(len, (size_t)5);
    ASSERT_EQ(pat[0], 0x00);
    ASSERT_EQ(pat[1], 0x01);
    ASSERT_EQ(pat[3], 0x03);
    ASSERT_EQ(pat[4], 0x04);
    ASSERT_EQ(mask[0], 1);
    ASSERT_EQ(mask[1], 1);
    ASSERT_EQ(mask[2], 0);
    ASSERT_EQ(mask[3], 1);
    ASSERT_EQ(mask[4], 1);

    /* Reject incomplete or half-wildcards, and reject ?? when mask is NULL. */
    uint8_t bad_pat[SEARCH_PATTERN_MAX];
    uint8_t bad_mask[SEARCH_PATTERN_MAX];
    size_t bad_len = 9;
    ASSERT(!search_compile_masked("?", 1, 0, bad_pat, bad_mask, &bad_len));
    ASSERT_EQ(bad_len, (size_t)0);
    ASSERT(!search_compile_masked("? ?", 3, 0, bad_pat, bad_mask, &bad_len));
    ASSERT(!search_compile_masked("0?", 2, 0, bad_pat, bad_mask, &bad_len));
    ASSERT(!search_compile_masked("?0", 2, 0, bad_pat, bad_mask, &bad_len));
    ASSERT(!search_compile("00 ?? 01", 8, 0, bad_pat, &bad_len));

    const uint8_t data[] = {
        0x10, 0x00, 0x01, 0xaa, 0x03, 0x04,
        0x20, 0x00, 0x01, 0xbb, 0x03, 0x04,
        0x30,
    };
    size_t found = SIZE_MAX;
    ASSERT(search_find_masked(memory_source(data, sizeof(data)), pat, mask, len,
                              0, 0, sizeof(data), 0, 0, &found));
    ASSERT_EQ(found, (size_t)1);
    ASSERT(search_find_masked(memory_source(data, sizeof(data)), pat, mask, len,
                              2, 0, sizeof(data), 0, 0, &found));
    ASSERT_EQ(found, (size_t)7);
    ASSERT(search_find_masked(memory_source(data, sizeof(data)), pat, mask, len,
                              sizeof(data), 0, sizeof(data), 1, 0, &found));
    ASSERT_EQ(found, (size_t)7);
    ASSERT(search_find_masked(memory_source(data, sizeof(data)), pat, mask, len,
                              6, 0, sizeof(data), 1, 0, &found));
    ASSERT_EQ(found, (size_t)1);

    /* Leading wildcard: ?? 03 04 */
    ASSERT(search_compile_masked("?? 03 04", 8, 0, pat, mask, &len));
    ASSERT_EQ(len, (size_t)3);
    ASSERT(search_find_masked(memory_source(data, sizeof(data)), pat, mask, len,
                              0, 0, sizeof(data), 0, 0, &found));
    ASSERT_EQ(found, (size_t)3);
    ASSERT(search_find_masked(memory_source(data, sizeof(data)), pat, mask, len,
                              sizeof(data), 0, sizeof(data), 1, 0, &found));
    ASSERT_EQ(found, (size_t)9);

    /* All-wildcard: ?? ?? */
    ASSERT(search_compile_masked("????", 4, 0, pat, mask, &len));
    ASSERT_EQ(len, (size_t)2);
    ASSERT(search_find_masked(memory_source(data, sizeof(data)), pat, mask, len,
                              4, 0, sizeof(data), 0, 0, &found));
    ASSERT_EQ(found, (size_t)4);
    ASSERT(search_find_masked(memory_source(data, sizeof(data)), pat, mask, len,
                              sizeof(data), 0, sizeof(data), 1, 0, &found));
    ASSERT_EQ(found, sizeof(data) - 2);
}

static void test_case_insensitive_ascii_search(void) {
    const uint8_t data[] = "abc HeLLo world HELLO!";
    const uint8_t needle[] = "hello";
    size_t found = SIZE_MAX;

    /* Case-sensitive finds nothing. */
    ASSERT(!search_find_masked(memory_source(data, sizeof(data) - 1), needle, NULL, 5,
                               0, 0, sizeof(data) - 1, 0, 0, &found));
    /* Case-insensitive finds both occurrences forward and backward. */
    ASSERT(search_find_masked(memory_source(data, sizeof(data) - 1), needle, NULL, 5,
                              0, 0, sizeof(data) - 1, 0, 1, &found));
    ASSERT_EQ(found, (size_t)4);
    ASSERT(search_find_masked(memory_source(data, sizeof(data) - 1), needle, NULL, 5,
                              5, 0, sizeof(data) - 1, 0, 1, &found));
    ASSERT_EQ(found, (size_t)16);
    ASSERT(search_find_masked(memory_source(data, sizeof(data) - 1), needle, NULL, 5,
                              sizeof(data) - 1, 0, sizeof(data) - 1, 1, 1, &found));
    ASSERT_EQ(found, (size_t)16);
    ASSERT(search_find_masked(memory_source(data, sizeof(data) - 1), needle, NULL, 5,
                              15, 0, sizeof(data) - 1, 1, 1, &found));
    ASSERT_EQ(found, (size_t)4);
}

static void test_block_scoped_search_and_prompt_toggles(void) {
    const uint8_t data[] = "PK..PK..PK..PK";
    RESET_GLOBAL_CFG();
    view_bytes(data, sizeof(data) - 1);
    global_cfg.screencols = 80;

    /* Mark block [4, 10] covering the middle two "PK"s at offsets 4 and 8. */
    global_cfg.cur_byte = 4;
    ASSERT(block_toggle_mark());
    global_cfg.cur_byte = 10;
    ASSERT(block_toggle_mark());

    /* Use prompt toggles: Tab (ASCII), F4 (block), F6 (ignore case), enter "pk". */
    global_cfg.cur_byte = 0;
    search_open_prompt();
    search_keypress('\t');
    search_keypress(F4_KEY);
    search_keypress(F6_KEY);
    ASSERT_EQ(global_cfg.search_ascii, 1);
    ASSERT_EQ(global_cfg.search_block_only, 1);
    ASSERT_EQ(global_cfg.search_ignore_case, 1);
    search_keypress('p');
    search_keypress('k');
    search_keypress('\r');
    ASSERT_EQ(global_cfg.search_prompt, 0);
    /* Should skip offset 0 (outside block) and land on offset 4. */
    ASSERT_EQ(global_cfg.cur_byte, (size_t)4);
    ASSERT(search_repeat(0));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)8);
    /* Offset 12 is outside [4, 10], so repeat forward must stop. */
    ASSERT(!search_repeat(0));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)8);

    /* Alt-? inserts ?? in hex mode and Alt-I toggles ignore_case. */
    search_open_prompt();
    search_keypress(CTRL_KEY('u'));
    search_keypress('\t'); /* back to hex */
    search_keypress(ALT_I);
    ASSERT_EQ(global_cfg.search_ignore_case, 0);
    search_keypress('5');
    search_keypress('0');
    search_keypress(ALT_QUESTION);
    ASSERT_EQ(global_cfg.search_input_length, (size_t)4);
    ASSERT(!memcmp(global_cfg.search_input, "50??", 4));
    search_keypress('\x1b');
    RESET_GLOBAL_CFG();
}

static void test_yank_cursor_alt_s_and_shift_alt_s(void) {
    uint8_t data[64];
    for (size_t i = 0; i < sizeof(data); ++i)
        data[i] = (uint8_t)i;
    RESET_GLOBAL_CFG();
    view_bytes(data, sizeof(data));
    global_cfg.cur_byte = 5;

    ASSERT(search_yank_cursor(16));
    ASSERT_EQ(global_cfg.search_pattern_length, (size_t)16);
    ASSERT_EQ(global_cfg.search_ascii, 0);
    ASSERT_EQ(global_cfg.search_input_length, (size_t)32);
    ASSERT(!memcmp(global_cfg.search_pattern, data + 5, 16));
    ASSERT(!strncmp(global_cfg.search_input, "05060708", 8));

    ASSERT(search_yank_cursor(48));
    ASSERT_EQ(global_cfg.search_pattern_length, (size_t)48);
    ASSERT_EQ(global_cfg.search_input_length, (size_t)96);
    ASSERT(!memcmp(global_cfg.search_pattern, data + 5, 48));

    /* Near EOF clamps to remaining bytes. */
    global_cfg.cur_byte = 60;
    ASSERT(search_yank_cursor(16));
    ASSERT_EQ(global_cfg.search_pattern_length, (size_t)4);
    ASSERT(!strcmp(global_cfg.search_input, "3c3d3e3f"));
    RESET_GLOBAL_CFG();
}

static void test_search_replace_range(void) {
    char tmpl[] = "/tmp/lhiew_test_replace_XXXXXX";
    int fd = mkstemp(tmpl);
    ASSERT(fd >= 0);
    const uint8_t initial[] = "Foo bar FOO baz foo!";
    const size_t len = sizeof(initial) - 1;
    ASSERT_EQ((ssize_t)len, write(fd, initial, len));
    close(fd);

    char backup_path[sizeof(tmpl) + 8];
    snprintf(backup_path, sizeof(backup_path), "%s.backup", tmpl);

    RESET_GLOBAL_CFG();
    ASSERT(open_file(tmpl));

    /* Reject unequal lengths without opening an edit session or creating backup. */
    size_t replaced = 99;
    ASSERT(!search_replace_range(0, len, (const uint8_t *)"foo", NULL, 3,
                                 (const uint8_t *)"xx", 2, 1, 0, &replaced));
    ASSERT_EQ(replaced, (size_t)0);
    ASSERT_EQ(global_cfg.editing, 0);
    ASSERT(access(backup_path, F_OK) != 0);

    /* Zero matches succeeds cleanly without creating backup. */
    ASSERT(search_replace_range(0, len, (const uint8_t *)"zzz", NULL, 3,
                                (const uint8_t *)"yyy", 3, 0, 0, &replaced));
    ASSERT_EQ(replaced, (size_t)0);
    ASSERT_EQ(global_cfg.editing, 0);
    ASSERT(access(backup_path, F_OK) != 0);

    /* Case-insensitive replace limited to max_replacements = 2. */
    ASSERT(search_replace_range(0, len, (const uint8_t *)"foo", NULL, 3,
                                (const uint8_t *)"QUX", 3, 1, 2, &replaced));
    ASSERT_EQ(replaced, (size_t)2);
    ASSERT_EQ(global_cfg.editing, 1);
    ASSERT(access(backup_path, F_OK) == 0);
    ASSERT(hex_edit_save());

    uint8_t after[sizeof(initial)] = {0};
    ASSERT(file_read(0, after, len));
    ASSERT(!memcmp(after, "QUX bar QUX baz foo!", len));

    /* Wildcard replace in sub-range [12, len). */
    const uint8_t wpat[] = {'f', 0x00, 'o'};
    const uint8_t wmask[] = {1, 0, 1};
    ASSERT(search_replace_range(12, len, wpat, wmask, 3,
                                (const uint8_t *)"END", 3, 0, 0, &replaced));
    ASSERT_EQ(replaced, (size_t)1);
    ASSERT(hex_edit_save());
    ASSERT(file_read(0, after, len));
    ASSERT(!memcmp(after, "QUX bar QUX baz END!", len));

    hex_edit_cancel();
    if (global_cfg.fp) {
        fclose(global_cfg.fp);
        global_cfg.fp = NULL;
    }
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    unlink(tmpl);
    unlink(backup_path);
    RESET_GLOBAL_CFG();
}

static void test_cancel_and_yank_leave_no_instruction_search(void) {
    const uint8_t data[] = {1, 2, 3, 1, 2, 3};
    RESET_GLOBAL_CFG();
    view_bytes(data, sizeof(data));
    ASSERT(search_set_pattern("0102", 4, 0));
    strcpy(global_cfg.search_input, "0102");
    global_cfg.search_input_length = 4;
    search_open_prompt();
    search_keypress(F7_KEY);
    search_keypress('x');
    ASSERT(global_cfg.search_disasm);
    search_keypress('\x1b');
    ASSERT(!global_cfg.search_disasm);
    ASSERT_STR_EQ(global_cfg.search_input, "0102");
    ASSERT(search_repeat(0));
    ASSERT_EQ(global_cfg.cur_byte, 3u);

    global_cfg.search_disasm = 1;
    ASSERT(search_yank_cursor(2));
    ASSERT(!global_cfg.search_disasm);
    RESET_GLOBAL_CFG();
}

int main(void) {
    RUN_TEST(test_compile_accepts_pairs_and_separators);
    RUN_TEST(test_compile_rejects_incomplete_bytes);
    RUN_TEST(test_compile_empty_input_has_no_pattern);
    RUN_TEST(test_compile_text_is_literal);
    RUN_TEST(test_compile_enforces_pattern_limit);
    RUN_TEST(test_find_forward_starts_at_offset);
    RUN_TEST(test_find_backward_scans_towards_zero);
    RUN_TEST(test_find_joins_blocks);
    RUN_TEST(test_find_stops_at_unreadable_bytes);
    RUN_TEST(test_find_rejects_impossible_spans);
    RUN_TEST(test_find_locates_single_byte_at_boundaries);
    RUN_TEST(test_compile_failure_never_exposes_partial_length);
    RUN_TEST(test_find_overlapping_matches_and_extreme_starts);
    RUN_TEST(test_failed_repeat_retains_selected_direction);
    RUN_TEST(test_text_prompt_retains_and_corrects_long_hex_input);
    RUN_TEST(test_invalid_pattern_keeps_the_previous_one);
    RUN_TEST(test_run_includes_its_start_and_repeat_leaves_it);
    RUN_TEST(test_find_other_byte_forward_and_backward);
    RUN_TEST(test_512_byte_pattern_limit_and_match);
    RUN_TEST(test_wildcard_compile_and_match);
    RUN_TEST(test_case_insensitive_ascii_search);
    RUN_TEST(test_block_scoped_search_and_prompt_toggles);
    RUN_TEST(test_yank_cursor_alt_s_and_shift_alt_s);
    RUN_TEST(test_search_replace_range);
    RUN_TEST(test_cancel_and_yank_leave_no_instruction_search);
    TEST_REPORT();
}
