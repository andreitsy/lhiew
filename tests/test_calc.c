#include "lhiew/types.h"
#include "lhiew/calc.h"
#include "lhiew/append_buffer.h"
#include "lhiew/editor.h"
#include "lhiew/input.h"
#include "lhiew/render.h"

#include "test_harness.h"
#include "test_bytes.h"

#include <string.h>

static int eval_plain(const char *expr, uint64_t *out) {
    char err[CALC_ERROR_MAX];
    return calc_eval(NULL, expr, out, err, sizeof(err));
}

static void assert_eval(const char *expr, uint64_t expected) {
    uint64_t got = 0;
    char err[CALC_ERROR_MAX];
    if (!calc_eval(NULL, expr, &got, err, sizeof(err))) {
        fprintf(stderr, "  unexpected error for \"%s\": %s\n", expr, err);
        ASSERT(0);
    }
    ASSERT_EQ(got, expected);
}

static void assert_fail(const char *expr) {
    uint64_t got = 0xdeadbeefULL;
    char err[CALC_ERROR_MAX];
    ASSERT(!calc_eval(NULL, expr, &got, err, sizeof(err)));
    ASSERT(err[0] != '\0');
}

static void test_precedence_and_parentheses(void) {
    assert_eval("1 + 2 * 3", 7);
    assert_eval("(1 + 2) * 3", 9);
    assert_eval("20t - 6 / 2 + 1", 18);
    assert_eval("20 - 6 / 2 + 1", 0x1e);
    assert_eval("17t % 5 + 1", 3);
    assert_eval("17 % 5 + 1", 4);
    assert_eval("1 << 2 + 3", 32);
    assert_eval("(1 << 2) + 3", 7);
    assert_eval("0xff & 0x0f | 0xf0", 0xff);
    assert_eval("0xff & 0x0f ^ 0x05", 0x0a);
    assert_eval("1 | 2 ^ 3 & 1", 3);
    assert_eval("((10t + 5) * (2 + 4)) / 3", 30);
    assert_eval("((10 + 5) * (2 + 4)) / 3", 0x2a);
    assert_eval("100t - 20t - 10t", 70);
    assert_eval("100 - 20 - 10", 0xd0);
    assert_eval("64t / 4 / 2", 8);
    assert_eval("64 / 4 / 2", 0x0c);
}

static void test_unary_operators(void) {
    assert_eval("+42", 0x42);
    assert_eval("+42t", 42);
    assert_eval("-1", UINT64_MAX);
    assert_eval("-0", 0);
    assert_eval("--5", 5);
    assert_eval("+-7", (uint64_t)-7);
    assert_eval("~0", UINT64_MAX);
    assert_eval("~0xffffffff00000000", 0xffffffffULL);
    assert_eval("!0", 1);
    assert_eval("!1", 0);
    assert_eval("!0x1234", 0);
    assert_eval("!!42", 1);
    assert_eval("-(1 << 63t)", 1ULL << 63);
    assert_eval("-(1 << 3f)", 1ULL << 63);
    assert_eval("~(!0)", UINT64_MAX - 1);
}

static void test_number_literals(void) {
    assert_eval("0", 0);
    assert_eval("10", 0x10);
    assert_eval("ff", 0xff);
    assert_eval("deadBEEF", 0xdeadbeefULL);
    assert_eval("123456", 0x123456);
    assert_eval("0b", 0x0b);
    assert_eval("0b10", 0x0b10);
    assert_eval("0bad", 0x0bad);
    assert_eval("0B11", 0x0b11);
    assert_eval("ffffffffffffffff", UINT64_MAX);
    assert_eval("0t", 0);
    assert_eval("123t", 123);
    assert_eval("999T", 999);
    assert_eval("18446744073709551615t", UINT64_MAX);
    assert_eval("0x0", 0);
    assert_eval("0xdeadBEEF", 0xdeadbeefULL);
    assert_eval("0X10", 16);
    assert_eval("10h", 0x10);
    assert_eval("0ffh", 0xff);
    assert_eval("ffh", 0xff);
    assert_eval("0bh", 0x0b);
    assert_eval("deadbeefH", 0xdeadbeefULL);
    assert_eval("0xffffffffffffffff", UINT64_MAX);
    assert_eval("0o755", 0755);
    assert_eval("0O10", 8);
    assert_eval("755o", 0755);
    assert_eval("10O", 8);
    assert_eval("00o", 0);
    assert_eval("0i", 0);
    assert_eval("1i", 1);
    assert_eval("101010i", 42);
    assert_eval("11111111I", 255);
    assert_eval("'A'", 0x41);
    assert_eval("'A' + 1", 0x42);
    assert_eval("'\\n'", '\n');
    assert_eval("'\\r'", '\r');
    assert_eval("'\\t'", '\t');
    assert_eval("'\\0'", 0);
    assert_eval("'\\\\'", '\\');
    assert_eval("'\\''", '\'');
    assert_eval("'\\\"'", '"');
    assert_eval("\"\\\"\"", '"');
    assert_eval("\"'\"", '\'');
    /* As in Hiew, the first character is the highest byte. */
    assert_eval("'ABCD'", 0x41424344ULL);
    assert_eval("\"AB\" + 1", 0x4143ULL);
    assert_eval("\"sign\"", 0x7369676eULL);
    assert_eval("\"\\x01\\x02\"", 0x0102ULL);
    assert_eval("'\\x7f\\x80\\xff'", 0x7f80ffULL);
    assert_eval("\"12345678\"", 0x3132333435363738ULL);
    assert_eval("\"A\\0B\"", 0x410042ULL);
}

static void test_signed_division(void) {
    assert_eval("-8 / 3", (uint64_t)INT64_C(-2));
    assert_eval("-8 % 3", (uint64_t)INT64_C(-2));
    assert_eval("8 / -3", (uint64_t)INT64_C(-2));
    assert_eval("8 % -3", 2);
    assert_eval("-8 % -3", (uint64_t)INT64_C(-2));
    assert_eval("(2 - 0a) / 4", 0x3ffffffffffffffeULL);     /* No sign in sight. */
    assert_eval("(-6 + 0) / 2", (uint64_t)INT64_C(-3));
    /* The quotient that does not fit wraps around instead of trapping. */
    assert_eval("8000000000000000 / -1", UINT64_C(0x8000000000000000));
    assert_eval("8000000000000000 % -1", 0);
    assert_eval("0ffffffffffffffff / 2", UINT64_C(0x7fffffffffffffff));
}

static void test_comparisons_and_logical(void) {
    /* Unsigned comparisons. */
    assert_eval("1 < 2", 1);
    assert_eval("2 < 1", 0);
    assert_eval("2 <= 2", 1);
    assert_eval("3 <= 2", 0);
    assert_eval("3 > 2", 1);
    assert_eval("2 > 3", 0);
    assert_eval("2 >= 2", 1);
    assert_eval("1 >= 2", 0);
    assert_eval("2 == 2", 1);
    assert_eval("2 == 3", 0);
    assert_eval("2 != 3", 1);
    assert_eval("2 != 2", 0);
    assert_eval("0xffffffffffffffff > 1", 1);
    assert_eval("0xffffffffffffffff < 0", 0);
    assert_eval("~0 > 1", 1);

    /* Signed comparisons via unary minus and signed arithmetic propagation. */
    assert_eval("-1 < 0", 1);
    assert_eval("-1 <= -1", 1);
    assert_eval("-2 < -1", 1);
    assert_eval("-1 > -2", 1);
    assert_eval("-1 >= 0", 0);
    assert_eval("0 > -1", 1);
    assert_eval("+(-1) < 0", 1);
    assert_eval("-5 + 2 < 0", 1);
    assert_eval("-(1 << 3f) < 0", 1);
    assert_eval("-1 == 0xffffffffffffffff", 1);
    assert_eval("-1 != 0", 1);

    /* Logical && and || plus precedence against bitwise and comparisons. */
    assert_eval("0 && 0", 0);
    assert_eval("0 && 1", 0);
    assert_eval("1 && 0", 0);
    assert_eval("1 && 1", 1);
    assert_eval("2 && 3", 1);
    assert_eval("0 || 0", 0);
    assert_eval("0 || 1", 1);
    assert_eval("1 || 0", 1);
    assert_eval("1 || 1", 1);
    assert_eval("2 || 3", 1);

    assert_eval("0 || 1 && 0", 0);
    assert_eval("1 || 0 && 0", 1);
    assert_eval("1 | 2 && 0", 0);
    assert_eval("0 && 1 | 2", 0);
    assert_eval("1 & 2 || 3", 1);
    assert_eval("1 & 2 == 2", 1);
    assert_eval("1 << 2 < 5", 1);
    assert_eval("1 < 2 << 1", 1);
    assert_eval("1 < 2 == 1", 1);
    assert_eval("1 == 1 < 2", 1);
    assert_eval("1 ^ 1 || 1", 1);
    assert_eval("0 || 1 ^ 1", 0);

    /* Short-circuit evaluation. */
    assert_eval("0 && (1 / 0)", 0);
    assert_eval("0 && (1 % 0)", 0);
    assert_eval("1 || (1 / 0)", 1);
    assert_eval("1 || (1 % 0)", 1);
    assert_eval("0 && (1 / 0 + 2 / 0)", 0);
    assert_eval("1 || (1 && (1 / 0))", 1);
    assert_eval("0 && (0 || (1 / 0))", 0);
    assert_eval("0 && @b", 0);
    assert_eval("1 || @q", 1);

    /* Non-short-circuited runtime errors and short-circuited syntax errors still fail. */
    assert_fail("1 && (1 / 0)");
    assert_fail("0 || (1 / 0)");
    assert_fail("0 && )");
    assert_fail("1 || )");
    assert_fail("0 && (1 / 0 + )");
    assert_fail("0 && @x");
    assert_fail("1 || @bad");
}

static void test_division_and_modulo_by_zero(void) {
    assert_fail("1 / 0");
    assert_fail("1 % 0");
    assert_fail("100 / (5 - 5)");
    assert_fail("100 % (3 & 4)");
}

static void test_shifts_and_wrapping(void) {
    assert_eval("1 << 0", 1);
    assert_eval("1 << 63t", 1ULL << 63);
    assert_eval("1 << 3f", 1ULL << 63);
    assert_eval("1 << 64t", 0);
    assert_eval("1 << 40", 0);
    assert_eval("1 << 100", 0);
    assert_eval("1 << 0xffffffffffffffff", 0);
    assert_eval("0xffffffffffffffff >> 63t", 1);
    assert_eval("0xffffffffffffffff >> 3f", 1);
    assert_eval("0xffffffffffffffff >> 64t", 0);
    assert_eval("0xffffffffffffffff >> 40", 0);
    assert_eval("0xffffffffffffffff >> 999", 0);
    assert_eval("0xffffffffffffffff + 1", 0);
    assert_eval("0 - 1", UINT64_MAX);
    assert_eval("0x8000000000000000 * 2", 0);
    assert_eval("0xffffffffffffffff * 2", UINT64_MAX - 1);
}

static void test_file_context_variables(void) {
    const uint8_t data[] = {
        0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
        0xaa, 0xbb,
    };
    calcContext ctx = {
        .source = memory_source(data, sizeof(data)),
        .offset = 0,
        .local_addr = 0x401000ULL,
    };
    uint64_t val = 0;
    char err[CALC_ERROR_MAX];

    ASSERT(calc_eval(&ctx, "@b", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0x01ULL);
    ASSERT(calc_eval(&ctx, "@w", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0x0201ULL);
    ASSERT(calc_eval(&ctx, "@d", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0x04030201ULL);
    ASSERT(calc_eval(&ctx, "@q", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0x0807060504030201ULL);
    ASSERT(calc_eval(&ctx, "@B", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0x01ULL);
    ASSERT(calc_eval(&ctx, "@W", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0x0201ULL);
    ASSERT(calc_eval(&ctx, "@D", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0x04030201ULL);
    ASSERT(calc_eval(&ctx, "@Q", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0x0807060504030201ULL);

    ASSERT(calc_eval(&ctx, "#b", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0x01ULL);
    ASSERT(calc_eval(&ctx, "#w", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0x0102ULL);
    ASSERT(calc_eval(&ctx, "#d", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0x01020304ULL);
    ASSERT(calc_eval(&ctx, "#q", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0x0102030405060708ULL);
    ASSERT(calc_eval(&ctx, "#B", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0x01ULL);
    ASSERT(calc_eval(&ctx, "#W", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0x0102ULL);
    ASSERT(calc_eval(&ctx, "#D", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0x01020304ULL);
    ASSERT(calc_eval(&ctx, "#Q", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0x0102030405060708ULL);

    ASSERT(calc_eval(&ctx, "@O", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0ULL);
    ASSERT(calc_eval(&ctx, "@o", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0x401000ULL);
    ASSERT(calc_eval(&ctx, "@o + @d", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0x401000ULL + 0x04030201ULL);

    /* Nonzero offset near end of buffer with high bits set (signed vs unsigned). */
    ctx.offset = 8;
    ctx.local_addr = 0x401008ULL;
    ASSERT(calc_eval(&ctx, "@O", &val, err, sizeof(err)));
    ASSERT_EQ(val, 8ULL);
    ASSERT(calc_eval(&ctx, "@b", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0xffffffffffffffaaULL);
    ASSERT(calc_eval(&ctx, "@B", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0xaaULL);
    ASSERT(calc_eval(&ctx, "#b", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0xffffffffffffffaaULL);
    ASSERT(calc_eval(&ctx, "#B", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0xaaULL);
    ASSERT(calc_eval(&ctx, "@w", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0xffffffffffffbbaaULL);
    ASSERT(calc_eval(&ctx, "@W", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0xbbaaULL);
    ASSERT(calc_eval(&ctx, "#w", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0xffffffffffffaabbULL);
    ASSERT(calc_eval(&ctx, "#W", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0xaabbULL);
    ASSERT(calc_eval(&ctx, "@b < 0", &val, err, sizeof(err)));
    ASSERT_EQ(val, 1ULL);
    ASSERT(calc_eval(&ctx, "@B < 0", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0ULL);
    ASSERT(calc_eval(&ctx, "@w < 0", &val, err, sizeof(err)));
    ASSERT_EQ(val, 1ULL);
    ASSERT(calc_eval(&ctx, "@W < 0", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0ULL);

    /* Out of bounds reads must fail cleanly, unless short-circuited. */
    ASSERT(!calc_eval(&ctx, "@d", &val, err, sizeof(err)));
    ASSERT(!calc_eval(&ctx, "#q", &val, err, sizeof(err)));
    ASSERT(calc_eval(&ctx, "0 && @d", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0ULL);
    ASSERT(calc_eval(&ctx, "1 || #q", &val, err, sizeof(err)));
    ASSERT_EQ(val, 1ULL);
    ASSERT(!calc_eval(&ctx, "1 && @d", &val, err, sizeof(err)));

    ctx.offset = sizeof(data);
    ASSERT(!calc_eval(&ctx, "@b", &val, err, sizeof(err)));
    ASSERT(!calc_eval(&ctx, "#b", &val, err, sizeof(err)));
    /* @O and @o remain valid at one-past-EOF. */
    ASSERT(calc_eval(&ctx, "@O", &val, err, sizeof(err)));
    ASSERT_EQ(val, (uint64_t)sizeof(data));

    /* Without an open file, byte variables fail cleanly unless short-circuited. */
    ctx.source = NULL;
    ASSERT(!calc_eval(&ctx, "@b", &val, err, sizeof(err)));
    ASSERT(!calc_eval(&ctx, "#d", &val, err, sizeof(err)));
    ASSERT(calc_eval(&ctx, "0 && @b", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0ULL);
    ASSERT(calc_eval(&ctx, "@O + 1", &val, err, sizeof(err)));

    /* Signed vs unsigned 32-bit and 64-bit reads. */
    const uint8_t neg_bytes[] = {
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0x00, 0x00, 0x00, 0x80,
        0x80, 0x00, 0x00, 0x00,
    };
    calcContext neg_ctx = {
        .source = memory_source(neg_bytes, sizeof(neg_bytes)),
        .offset = 0,
        .local_addr = 0,
    };
    ASSERT(calc_eval(&neg_ctx, "@b", &val, err, sizeof(err)));
    ASSERT_EQ(val, UINT64_MAX);
    ASSERT(calc_eval(&neg_ctx, "@B", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0xffULL);
    ASSERT(calc_eval(&neg_ctx, "@d", &val, err, sizeof(err)));
    ASSERT_EQ(val, UINT64_MAX);
    ASSERT(calc_eval(&neg_ctx, "@D", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0xffffffffULL);
    ASSERT(calc_eval(&neg_ctx, "@q < 0", &val, err, sizeof(err)));
    ASSERT_EQ(val, 1ULL);
    ASSERT(calc_eval(&neg_ctx, "@Q < 0", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0ULL);
    ASSERT(calc_eval(&neg_ctx, "#q < 0", &val, err, sizeof(err)));
    ASSERT_EQ(val, 1ULL);
    ASSERT(calc_eval(&neg_ctx, "#Q < 0", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0ULL);
    ASSERT(calc_eval(&neg_ctx, "@Q > 1", &val, err, sizeof(err)));
    ASSERT_EQ(val, 1ULL);
    neg_ctx.offset = 8;
    ASSERT(calc_eval(&neg_ctx, "@d", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0xffffffff80000000ULL);
    ASSERT(calc_eval(&neg_ctx, "@D", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0x80000000ULL);
    ASSERT(calc_eval(&neg_ctx, "@d < 0", &val, err, sizeof(err)));
    ASSERT_EQ(val, 1ULL);
    ASSERT(calc_eval(&neg_ctx, "@D < 0", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0ULL);
    neg_ctx.offset = 12;
    ASSERT(calc_eval(&neg_ctx, "#d", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0xffffffff80000000ULL);
    ASSERT(calc_eval(&neg_ctx, "#D", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0x80000000ULL);
    ASSERT(calc_eval(&neg_ctx, "#d < 0", &val, err, sizeof(err)));
    ASSERT_EQ(val, 1ULL);
    ASSERT(calc_eval(&neg_ctx, "#D < 0", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0ULL);
}

static int failing_read(size_t offset, void *bytes, size_t length) {
    (void)offset;
    memset(bytes, 0, length);
    return 0;
}

static void test_unreadable_source_fails(void) {
    byteSource broken = {.size = 16, .read = failing_read};
    calcContext ctx = {.source = &broken, .offset = 0, .local_addr = 0};
    uint64_t val = 0;
    char err[CALC_ERROR_MAX];
    ASSERT(!calc_eval(&ctx, "@d", &val, err, sizeof(err)));
    ASSERT(err[0] != '\0');
    ASSERT(calc_eval(&ctx, "0 && @d", &val, err, sizeof(err)));
    ASSERT_EQ(val, 0ULL);
}

static void test_syntax_and_literal_errors(void) {
    assert_fail("");
    assert_fail("   \t  ");
    assert_fail("(1 + 2");
    assert_fail("1 + 2)");
    assert_fail("1 2");
    assert_fail("1 +");
    assert_fail("* 2");
    assert_fail("1 = 2");
    assert_fail("1 === 2");
    assert_fail("1 <<< 2");
    assert_fail("1 >>> 2");
    assert_fail("h");
    assert_fail("H");
    assert_fail("t");
    assert_fail("T");
    assert_fail("o");
    assert_fail("O");
    assert_fail("i");
    assert_fail("I");
    assert_fail("0x");
    assert_fail("0xh");
    assert_fail("0xg");
    assert_fail("0o");
    assert_fail("0o8");
    assert_fail("2i");
    assert_fail("8o");
    assert_fail("1at");
    assert_fail("123g");
    assert_fail("foo");
    assert_fail("0x10000000000000000");
    assert_fail("10000000000000000");
    assert_fail("18446744073709551616t");
    assert_fail("''");
    assert_fail("\"\"");
    assert_fail("'123456789'");
    assert_fail("\"123456789\"");
    assert_fail("'A");
    assert_fail("\"A");
    assert_fail("'\\z'");
    assert_fail("\"\\x\"");
    assert_fail("\"\\x1\"");
    assert_fail("\"\\xgg\"");
    assert_fail("@");
    assert_fail("#");
    assert_fail("@x");
    assert_fail("#o");
    assert_fail("#O");
    assert_fail("@bad");

    /* Excessively deep parentheses must fail rather than overflow the stack. */
    char deep[200];
    memset(deep, '(', 80);
    deep[80] = '1';
    memset(deep + 81, ')', 80);
    deep[161] = '\0';
    assert_fail(deep);

    /* Null arguments fail safely. */
    uint64_t val = 0;
    ASSERT(!eval_plain(NULL, &val));
    ASSERT(!calc_eval(NULL, "1", NULL, NULL, 0));
}

static void test_format_binary(void) {
    char buf[80];
    calc_format_binary(0, buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "0b0");
    calc_format_binary(1, buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "0b1");
    calc_format_binary(0x2a, buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "0b101010");
    calc_format_binary(UINT64_MAX, buf, sizeof(buf));
    ASSERT_EQ(strlen(buf), (size_t)66);
    ASSERT(strncmp(buf, "0b1111", 6) == 0);
}

static void test_interactive_prompt(void) {
    uint8_t data[] = {0x34, 0x12, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    RESET_GLOBAL_CFG();
    init_editor(24, 80);
    view_bytes(data, sizeof(data));

    calc_open_prompt();
    ASSERT_EQ(global_cfg.calc_prompt, 1);

    const char *expr = "@w+1";
    for (size_t i = 0; expr[i]; ++i)
        calc_keypress(expr[i]);
    ASSERT_STR_EQ(global_cfg.calc_input, "@w+1");

    append_buffer ab = ABUF_INIT;
    editor_draw_screen(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "Hex: 0x1235") != NULL);
    ASSERT(strstr(ab.buffer, "Dec: 4661") != NULL);
    ASSERT(strstr(ab.buffer, "Oct: 0o11065") != NULL);
    ASSERT(strstr(ab.buffer, "Bin: 0b1001000110101") != NULL);
    ASSERT(strstr(ab.buffer, "@b..@q/#b..#q") != NULL);
    ASSERT(strstr(ab.buffer, "@B..@Q/#B..#Q") != NULL);
    free_append_buffer(&ab);

    calc_keypress('\r');
    ASSERT_STR_EQ(global_cfg.statusmsg, "= 0x1235 (4661)");
    ASSERT_EQ(global_cfg.calc_prompt, 1);

    calc_keypress(CTRL_KEY('u'));
    ASSERT_EQ(global_cfg.calc_input_length, (size_t)0);
    ASSERT_STR_EQ(global_cfg.calc_input, "");

    calc_keypress('\x1b');
    ASSERT_EQ(global_cfg.calc_prompt, 0);
    if (global_cfg.fp) {
        fclose(global_cfg.fp);
        global_cfg.fp = NULL;
    }
    free(global_cfg.disassembler_buffer);
    global_cfg.disassembler_buffer = NULL;
    RESET_GLOBAL_CFG();
}

int main(void) {
    printf("test_calc:\n");
    RUN_TEST(test_precedence_and_parentheses);
    RUN_TEST(test_unary_operators);
    RUN_TEST(test_number_literals);
    RUN_TEST(test_signed_division);
    RUN_TEST(test_comparisons_and_logical);
    RUN_TEST(test_division_and_modulo_by_zero);
    RUN_TEST(test_shifts_and_wrapping);
    RUN_TEST(test_file_context_variables);
    RUN_TEST(test_unreadable_source_fails);
    RUN_TEST(test_syntax_and_literal_errors);
    RUN_TEST(test_format_binary);
    RUN_TEST(test_interactive_prompt);
    TEST_REPORT();
}
