#include "lhiew/types.h"
#include "lhiew/wildcard.h"

#include "test_harness.h"

#include <string.h>

static void test_literal_and_empty_matching(void) {
    ASSERT(wildcard_match("", "", 0));
    ASSERT(wildcard_match("", "", 1));
    ASSERT(!wildcard_match("", "a", 0));
    ASSERT(!wildcard_match("a", "", 0));
    ASSERT(wildcard_match("hello", "hello", 0));
    ASSERT(!wildcard_match("hello", "hell", 0));
    ASSERT(!wildcard_match("hello", "hello!", 0));
    ASSERT(wildcard_match("hello!", "hello!", 0));
    ASSERT(!wildcard_match("Hello", "hello", 0));
    ASSERT(wildcard_match("Hello", "hello", 1));
    ASSERT(wildcard_match("HELLO_123", "hello_123", 1));
}

static void test_null_inputs_are_safe(void) {
    ASSERT(!wildcard_match(NULL, "abc", 0));
    ASSERT(!wildcard_match("abc", NULL, 0));
    ASSERT(!wildcard_match(NULL, NULL, 0));
    ASSERT(!wildcard_match_n(NULL, 0, "abc", 3, 0));
    ASSERT(!wildcard_match_n("abc", 3, NULL, 0, 0));
    ASSERT(!wildcard_has_meta(NULL));
    ASSERT(!wildcard_has_meta(""));
}

static void test_question_mark_wildcard(void) {
    ASSERT(wildcard_match("?", "a", 0));
    ASSERT(!wildcard_match("?", "", 0));
    ASSERT(!wildcard_match("?", "ab", 0));
    ASSERT(wildcard_match("a?c", "abc", 0));
    ASSERT(wildcard_match("a?c", "a9c", 0));
    ASSERT(!wildcard_match("a?c", "ac", 0));
    ASSERT(!wildcard_match("a?c", "abbc", 0));
    ASSERT(wildcard_match("???", "xyz", 0));
    ASSERT(!wildcard_match("???", "xy", 0));
}

static void test_star_wildcard(void) {
    ASSERT(wildcard_match("*", "", 0));
    ASSERT(wildcard_match("*", "anything at all", 0));
    ASSERT(wildcard_match("***", "", 0));
    ASSERT(wildcard_match("***", "abc", 0));
    ASSERT(wildcard_match("a*", "a", 0));
    ASSERT(wildcard_match("a*", "abcdef", 0));
    ASSERT(!wildcard_match("a*", "ba", 0));
    ASSERT(wildcard_match("*z", "z", 0));
    ASSERT(wildcard_match("*z", "xyz", 0));
    ASSERT(!wildcard_match("*z", "zy", 0));
    ASSERT(wildcard_match("reg*key*", "RegOpenKeyExW", 1));
    ASSERT(!wildcard_match("reg*key*", "RegOpenKeyExW", 0));
    ASSERT(wildcard_match("a*b*c", "abc", 0));
    ASSERT(wildcard_match("a*b*c", "aXXbYYc", 0));
    ASSERT(wildcard_match("a*b*c", "abbbbbc", 0));
    ASSERT(!wildcard_match("a*b*c", "aXXbYYd", 0));
    ASSERT(wildcard_match("*abc*", "123abc456", 0));
    ASSERT(wildcard_match("*abc*", "abababc", 0));
}

static void test_character_class_sets_and_ranges(void) {
    ASSERT(wildcard_match("{ABD}", "A", 0));
    ASSERT(wildcard_match("{ABD}", "B", 0));
    ASSERT(wildcard_match("{ABD}", "D", 0));
    ASSERT(!wildcard_match("{ABD}", "C", 0));
    ASSERT(!wildcard_match("{ABD}", "a", 0));
    ASSERT(wildcard_match("{ABD}", "a", 1));
    ASSERT(!wildcard_match("{ABD}", "", 0));
    ASSERT(!wildcard_match("{ABD}", "AB", 0));

    ASSERT(wildcard_match("{A-D}", "A", 0));
    ASSERT(wildcard_match("{A-D}", "B", 0));
    ASSERT(wildcard_match("{A-D}", "C", 0));
    ASSERT(wildcard_match("{A-D}", "D", 0));
    ASSERT(!wildcard_match("{A-D}", "E", 0));
    ASSERT(!wildcard_match("{A-D}", "b", 0));
    ASSERT(wildcard_match("{A-D}", "b", 1));
    ASSERT(wildcard_match("{a-d}", "B", 1));

    ASSERT(wildcard_match("{A-Z0-9_}", "M", 0));
    ASSERT(wildcard_match("{A-Z0-9_}", "7", 0));
    ASSERT(wildcard_match("{A-Z0-9_}", "_", 0));
    ASSERT(!wildcard_match("{A-Z0-9_}", "-", 0));
    ASSERT(!wildcard_match("{A-Z0-9_}", "m", 0));
    ASSERT(wildcard_match("{A-Z0-9_}", "m", 1));

    /* Mixed-case ASCII range preserves characters between 'Z' and 'a'. */
    ASSERT(wildcard_match("{A-z}", "[", 1));
    ASSERT(wildcard_match("{A-z}", "m", 1));
    ASSERT(wildcard_match("{A-z}", "M", 1));

    /* Multi-part pattern combining classes, *, and ?. */
    ASSERT(wildcard_match("mov {er}{a-d}x, *", "mov eax, 10", 0));
    ASSERT(wildcard_match("mov {er}{a-d}x, *", "MOV RDX, [RSI]", 1));
    ASSERT(!wildcard_match("mov {er}{a-d}x, *", "mov esi, 10", 0));
}

static void test_negated_character_class(void) {
    ASSERT(!wildcard_match("{!ABC}", "A", 0));
    ASSERT(!wildcard_match("{!ABC}", "B", 0));
    ASSERT(!wildcard_match("{!ABC}", "C", 0));
    ASSERT(wildcard_match("{!ABC}", "D", 0));
    ASSERT(wildcard_match("{!ABC}", "a", 0));
    ASSERT(!wildcard_match("{!ABC}", "a", 1));
    ASSERT(!wildcard_match("{!ABC}", "", 0));

    ASSERT(!wildcard_match("{!0-9}", "0", 0));
    ASSERT(!wildcard_match("{!0-9}", "5", 0));
    ASSERT(!wildcard_match("{!0-9}", "9", 0));
    ASSERT(wildcard_match("{!0-9}", "a", 0));
    ASSERT(wildcard_match("{!0-9}", "/", 0));

    ASSERT(!wildcard_match("{!a-z_}", "m", 0));
    ASSERT(!wildcard_match("{!a-z_}", "_", 0));
    ASSERT(wildcard_match("{!a-z_}", "M", 0));
    ASSERT(!wildcard_match("{!a-z_}", "M", 1));
    ASSERT(wildcard_match("{!a-z_}", "7", 1));

    /* Negated literal '!' inside class. */
    ASSERT(!wildcard_match("{!!}", "!", 0));
    ASSERT(wildcard_match("{!!}", "a", 0));
}

static void test_leading_negation(void) {
    ASSERT(!wildcard_match("!foo", "foo", 0));
    ASSERT(wildcard_match("!foo", "bar", 0));
    ASSERT(wildcard_match("!foo", "FOO", 0));
    ASSERT(!wildcard_match("!foo", "FOO", 1));

    ASSERT(!wildcard_match("!*abc*", "123abc456", 0));
    ASSERT(wildcard_match("!*abc*", "123def456", 0));
    ASSERT(!wildcard_match("!*", "", 0));
    ASSERT(!wildcard_match("!*", "anything", 0));

    /* Leading '!' alone negates empty pattern. */
    ASSERT(!wildcard_match("!", "", 0));
    ASSERT(wildcard_match("!", "a", 0));

    /* Only the first '!' negates the whole pattern; a second '!' is literal. */
    ASSERT(!wildcard_match("!!foo", "!foo", 0));
    ASSERT(wildcard_match("!!foo", "foo", 0));

    /* Leading '!' combined with character class. */
    ASSERT(!wildcard_match("!{0-9}*", "9lives", 0));
    ASSERT(wildcard_match("!{0-9}*", "lives", 0));
}

static void test_edge_cases_and_malformed_classes(void) {
    /* Unclosed '{' is treated as a literal character without OOB reads. */
    ASSERT(wildcard_match("{abc", "{abc", 0));
    ASSERT(!wildcard_match("{abc", "a", 0));
    ASSERT(wildcard_match("foo{bar", "foo{bar", 0));
    ASSERT(wildcard_match("{", "{", 0));
    ASSERT(wildcard_match("{!", "{!", 0));
    ASSERT(wildcard_match("*{a-z", "xyz{a-z", 0));

    /* Empty and negated-empty classes. */
    ASSERT(!wildcard_match("{}", "a", 0));
    ASSERT(!wildcard_match("{}", "", 0));
    ASSERT(wildcard_match("{!}", "a", 0));
    ASSERT(!wildcard_match("{!}", "", 0));

    /* Leading, trailing, lone, and chained hyphens inside classes. */
    ASSERT(wildcard_match("{-a}", "-", 0));
    ASSERT(wildcard_match("{-a}", "a", 0));
    ASSERT(!wildcard_match("{-a}", "b", 0));
    ASSERT(wildcard_match("{a-}", "-", 0));
    ASSERT(wildcard_match("{a-}", "a", 0));
    ASSERT(wildcard_match("{-}", "-", 0));
    ASSERT(!wildcard_match("{!-}", "-", 0));
    ASSERT(wildcard_match("{!-}", "x", 0));
    ASSERT(wildcard_match("{a-c-e}", "b", 0));
    ASSERT(wildcard_match("{a-c-e}", "-", 0));
    ASSERT(wildcard_match("{a-c-e}", "e", 0));
    ASSERT(!wildcard_match("{a-c-e}", "d", 0));

    /* Reversed range matches nothing. */
    ASSERT(!wildcard_match("{z-a}", "m", 0));
    ASSERT(!wildcard_match("{z-a}", "a", 0));
    ASSERT(!wildcard_match("{z-a}", "z", 0));

    /* Metacharacters inside {...} and stray '}' outside {...} are literal. */
    ASSERT(wildcard_match("{?*}", "?", 0));
    ASSERT(wildcard_match("{?*}", "*", 0));
    ASSERT(!wildcard_match("{?*}", "a", 0));
    ASSERT(wildcard_match("{a{b}", "{", 0));
    ASSERT(wildcard_match("a}b", "a}b", 0));

    /* High-bit bytes are handled as unsigned without UB. */
    ASSERT(wildcard_match("{\x80-\xff}", "\xfe", 0));
    ASSERT(!wildcard_match("{\x80-\xff}", "A", 0));
}

static void test_length_bounded_matching(void) {
    const char pat[] = "a\0*b";
    const char txt[] = "a\0xyzb";
    ASSERT(wildcard_match_n(pat, 4, txt, 6, 0));
    ASSERT(!wildcard_match_n(pat, 4, "a\0xyzc", 6, 0));
    ASSERT(wildcard_match_n("foo", 3, "foobar", 3, 0));
    ASSERT(!wildcard_match_n("foo", 3, "foobar", 6, 0));
}

static void test_has_meta(void) {
    ASSERT(!wildcard_has_meta("plain"));
    ASSERT(!wildcard_has_meta("hello!"));
    ASSERT(!wildcard_has_meta("a}b"));
    ASSERT(!wildcard_has_meta("mov eax, [ebx+4]"));
    ASSERT(wildcard_has_meta("*"));
    ASSERT(wildcard_has_meta("foo*bar"));
    ASSERT(wildcard_has_meta("foo?bar"));
    ASSERT(wildcard_has_meta("foo{a-z}"));
    ASSERT(wildcard_has_meta("{unclosed"));
    ASSERT(wildcard_has_meta("!foo"));
    ASSERT(wildcard_has_meta("!"));
}

static void test_pathological_patterns_are_bounded(void) {
    /* Many consecutive stars followed by a mismatching tail. */
    char stars_pat[258];
    memset(stars_pat, '*', 256);
    stars_pat[256] = 'a';
    stars_pat[257] = '\0';

    char long_text[4097];
    memset(long_text, 'b', 4096);
    long_text[4096] = '\0';
    ASSERT(!wildcard_match(stars_pat, long_text, 0));
    long_text[4095] = 'a';
    ASSERT(wildcard_match(stars_pat, long_text, 0));

    /* Classic exponential backtracking trap: *a*a*a*...*a*b against all 'a's. */
    char trap_pat[128];
    size_t pos = 0;
    for (int i = 0; i < 40; i++) {
        trap_pat[pos++] = '*';
        trap_pat[pos++] = 'a';
    }
    trap_pat[pos++] = '*';
    trap_pat[pos++] = 'b';
    trap_pat[pos] = '\0';

    memset(long_text, 'a', 4096);
    long_text[4096] = '\0';
    ASSERT(!wildcard_match(trap_pat, long_text, 0));
    long_text[4095] = 'b';
    ASSERT(wildcard_match(trap_pat, long_text, 0));
}

int main(void) {
    RUN_TEST(test_literal_and_empty_matching);
    RUN_TEST(test_null_inputs_are_safe);
    RUN_TEST(test_question_mark_wildcard);
    RUN_TEST(test_star_wildcard);
    RUN_TEST(test_character_class_sets_and_ranges);
    RUN_TEST(test_negated_character_class);
    RUN_TEST(test_leading_negation);
    RUN_TEST(test_edge_cases_and_malformed_classes);
    RUN_TEST(test_length_bounded_matching);
    RUN_TEST(test_has_meta);
    RUN_TEST(test_pathological_patterns_are_bounded);
    TEST_REPORT();
}
