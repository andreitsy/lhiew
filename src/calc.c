#include "lhiew/types.h"
#include "lhiew/calc.h"
#include "lhiew/addressing.h"
#include "lhiew/architecture.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/input.h"
#include "lhiew/render.h"
#include "byte_reader.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define CALC_MAX_DEPTH 64

typedef struct calcVal {
    uint64_t v;
    int      is_signed;
} calcVal;

typedef struct calcParser {
    const calcContext *ctx;
    const char        *pos;
    unsigned           depth;
    unsigned           suppress_eval;
    int                failed;
    char              *error;
    size_t             error_size;
} calcParser;

static calcVal make_val(uint64_t v, int is_signed) {
    calcVal out = { .v = v, .is_signed = is_signed };
    return out;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
static void set_error(calcParser *p, const char *fmt, ...) {
    if (p->failed)
        return;
    p->failed = 1;
    if (!p->error || !p->error_size)
        return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(p->error, p->error_size, fmt, ap);
    va_end(ap);
}

static void skip_spaces(calcParser *p) {
    while (*p->pos == ' ' || *p->pos == '\t' || *p->pos == '\r' || *p->pos == '\n')
        p->pos++;
}

static int is_alnum_ascii(unsigned char c) {
    return (c >= '0' && c <= '9') ||
           (c >= 'a' && c <= 'z') ||
           (c >= 'A' && c <= 'Z') ||
           c == '_';
}

static int digit_value(unsigned char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static calcVal parse_expr(calcParser *p);

static calcVal parse_digits(calcParser *p, const char *start, size_t len,
                            unsigned base, const char *label) {
    if (!len) {
        set_error(p, "Empty %s literal", label);
        return make_val(0, 0);
    }
    uint64_t value = 0;
    for (size_t i = 0; i < len; ++i) {
        int d = digit_value((unsigned char)start[i]);
        if (d < 0 || (unsigned)d >= base) {
            set_error(p, "Invalid digit '%c' in %s literal", start[i], label);
            return make_val(0, 0);
        }
        if (value > (UINT64_MAX - (uint64_t)d) / base) {
            set_error(p, "Integer literal overflow");
            return make_val(0, 0);
        }
        value = value * base + (uint64_t)d;
    }
    return make_val(value, 0);
}

static calcVal parse_string_literal(calcParser *p) {
    char quote = *p->pos++;
    uint64_t val = 0;
    size_t count = 0;
    int too_long = 0;
    while (*p->pos && *p->pos != quote) {
        uint8_t byte;
        if (*p->pos == '\\') {
            p->pos++;
            switch (*p->pos) {
                case 'n':  byte = '\n'; p->pos++; break;
                case 'r':  byte = '\r'; p->pos++; break;
                case 't':  byte = '\t'; p->pos++; break;
                case '0':  byte = '\0'; p->pos++; break;
                case '\\': byte = '\\'; p->pos++; break;
                case '\'': byte = '\''; p->pos++; break;
                case '"':  byte = '"';  p->pos++; break;
                case 'x': {
                    p->pos++;
                    int hi = digit_value((unsigned char)p->pos[0]);
                    int lo = hi >= 0 ? digit_value((unsigned char)p->pos[1]) : -1;
                    if (hi < 0 || lo < 0) {
                        set_error(p, "Invalid hex escape in string literal");
                        return make_val(0, 0);
                    }
                    byte = (uint8_t)(((unsigned)hi << 4u) | (unsigned)lo);
                    p->pos += 2;
                    break;
                }
                default:
                    set_error(p, "Invalid escape sequence in string literal");
                    return make_val(0, 0);
            }
        } else {
            byte = (uint8_t)*p->pos++;
        }
        if (count >= 8) {
            too_long = 1;
        } else {
            val = (val << 8) | byte;
            count++;
        }
    }
    if (*p->pos != quote) {
        set_error(p, "Unterminated string literal");
        return make_val(0, 0);
    }
    p->pos++;
    if (count == 0) {
        set_error(p, "Empty string literal");
        return make_val(0, 0);
    }
    if (too_long) {
        set_error(p, "String literal exceeds 8 bytes");
        return make_val(0, 0);
    }
    return make_val(val, 0);
}

static calcVal parse_variable(calcParser *p) {
    char prefix = *p->pos++;
    char name = *p->pos;
    if (!name || is_alnum_ascii((unsigned char)p->pos[1])) {
        set_error(p, "Unknown variable");
        return make_val(0, 0);
    }
    p->pos++;

    if (prefix == '@' && name == 'O')
        return make_val(p->ctx ? (uint64_t)p->ctx->offset : 0, 0);
    if (prefix == '@' && name == 'o')
        return make_val(p->ctx ? p->ctx->local_addr : 0, 0);

    size_t width = 0;
    int is_signed = 0;
    switch (name) {
        case 'b': width = 1; is_signed = 1; break;
        case 'w': width = 2; is_signed = 1; break;
        case 'd': width = 4; is_signed = 1; break;
        case 'q': width = 8; is_signed = 1; break;
        case 'B': width = 1; is_signed = 0; break;
        case 'W': width = 2; is_signed = 0; break;
        case 'D': width = 4; is_signed = 0; break;
        case 'Q': width = 8; is_signed = 0; break;
        default:
            set_error(p, "Unknown variable '%c%c'", prefix, name);
            return make_val(0, 0);
    }

    if (p->suppress_eval)
        return make_val(0, is_signed);

    if (!p->ctx || !p->ctx->source) {
        set_error(p, "Variable '%c%c' requires an open file", prefix, name);
        return make_val(0, 0);
    }
    if (!byte_span(p->ctx->source->size, p->ctx->offset, width)) {
        set_error(p, "Variable '%c%c' reads past end of file", prefix, name);
        return make_val(0, 0);
    }
    uint8_t buf[8] = {0};
    if (!source_read(p->ctx->source, p->ctx->offset, buf, width)) {
        set_error(p, "Cannot read variable '%c%c' at offset 0x%zx",
                  prefix, name, p->ctx->offset);
        return make_val(0, 0);
    }
    int be = (prefix == '#');
    uint64_t val = 0;
    if (is_signed) {
        switch (width) {
            case 1: val = (uint64_t)(int64_t)(int8_t)buf[0]; break;
            case 2: val = (uint64_t)(int64_t)(int16_t)read_u16(buf, be); break;
            case 4: val = (uint64_t)(int64_t)(int32_t)read_u32(buf, be); break;
            case 8: val = read_u64(buf, be); break;
            default: break;
        }
    } else {
        switch (width) {
            case 1: val = (uint64_t)buf[0]; break;
            case 2: val = (uint64_t)read_u16(buf, be); break;
            case 4: val = (uint64_t)read_u32(buf, be); break;
            case 8: val = read_u64(buf, be); break;
            default: break;
        }
    }
    return make_val(val, is_signed);
}

static calcVal parse_number(calcParser *p) {
    const char *start = p->pos;
    while (is_alnum_ascii((unsigned char)*p->pos))
        p->pos++;
    size_t len = (size_t)(p->pos - start);
    if (!len) {
        set_error(p, "Expected number");
        return make_val(0, 0);
    }

    if (len >= 2 && start[0] == '0' && (start[1] == 'x' || start[1] == 'X'))
        return parse_digits(p, start + 2, len - 2, 16, "hexadecimal");
    if (len >= 2 && start[0] == '0' && (start[1] == 'o' || start[1] == 'O'))
        return parse_digits(p, start + 2, len - 2, 8, "octal");
    if (len >= 2 && (start[len - 1] == 'h' || start[len - 1] == 'H'))
        return parse_digits(p, start, len - 1, 16, "hexadecimal");
    if (len >= 2 && (start[len - 1] == 't' || start[len - 1] == 'T'))
        return parse_digits(p, start, len - 1, 10, "decimal");
    if (len >= 2 && (start[len - 1] == 'o' || start[len - 1] == 'O'))
        return parse_digits(p, start, len - 1, 8, "octal");
    if (len >= 2 && (start[len - 1] == 'i' || start[len - 1] == 'I'))
        return parse_digits(p, start, len - 1, 2, "binary");

    return parse_digits(p, start, len, 16, "hexadecimal");
}

static calcVal parse_primary(calcParser *p) {
    skip_spaces(p);
    if (p->failed)
        return make_val(0, 0);
    char c = *p->pos;
    if (!c) {
        set_error(p, "Unexpected end of expression");
        return make_val(0, 0);
    }
    if (c == '(') {
        if (p->depth >= CALC_MAX_DEPTH) {
            set_error(p, "Expression nested too deeply");
            return make_val(0, 0);
        }
        p->pos++;
        p->depth++;
        calcVal value = parse_expr(p);
        p->depth--;
        if (p->failed)
            return make_val(0, 0);
        skip_spaces(p);
        if (*p->pos != ')') {
            set_error(p, "Expected ')'");
            return make_val(0, 0);
        }
        p->pos++;
        return value;
    }
    if (c == '\'' || c == '"')
        return parse_string_literal(p);
    if (c == '@' || c == '#')
        return parse_variable(p);
    if (is_alnum_ascii((unsigned char)c))
        return parse_number(p);

    set_error(p, "Unexpected character '%c'", c);
    return make_val(0, 0);
}

static calcVal parse_unary(calcParser *p) {
    skip_spaces(p);
    if (p->failed)
        return make_val(0, 0);
    char c = *p->pos;
    if (c == '+' || c == '-' || c == '~' || c == '!') {
        if (p->depth >= CALC_MAX_DEPTH) {
            set_error(p, "Expression nested too deeply");
            return make_val(0, 0);
        }
        p->pos++;
        p->depth++;
        calcVal v = parse_unary(p);
        p->depth--;
        if (p->failed)
            return make_val(0, 0);
        switch (c) {
            case '+': return v;
            case '-': return make_val((uint64_t)0 - v.v, 1);
            case '~': return make_val(~v.v, 0);
            case '!': return make_val(v.v == 0 ? 1 : 0, 0);
            default:  return v;
        }
    }
    return parse_primary(p);
}

/* Divide by a nonzero value, rounding toward zero. Like a comparison, this is signed if
   either side is. */
static calcVal divide(calcVal lhs, calcVal rhs, int remainder) {
    if (!lhs.is_signed && !rhs.is_signed)
        return make_val(remainder ? lhs.v % rhs.v : lhs.v / rhs.v, 0);
    /* The one quotient that does not fit wraps around; in C it is undefined. */
    if (rhs.v == UINT64_MAX)
        return make_val(remainder ? 0 : (uint64_t)0 - lhs.v, 1);
    int64_t a = (int64_t)lhs.v, b = (int64_t)rhs.v;
    return make_val((uint64_t)(remainder ? a % b : a / b), 1);
}

static calcVal parse_multiplicative(calcParser *p) {
    calcVal lhs = parse_unary(p);
    while (!p->failed) {
        skip_spaces(p);
        char op = *p->pos;
        if (op != '*' && op != '/' && op != '%')
            break;
        p->pos++;
        calcVal rhs = parse_unary(p);
        if (p->failed)
            return make_val(0, 0);
        if (op == '*') {
            lhs = make_val(lhs.v * rhs.v, lhs.is_signed || rhs.is_signed);
        } else if (op == '/') {
            if (!rhs.v) {
                if (p->suppress_eval) {
                    lhs = make_val(0, 0);
                    continue;
                }
                set_error(p, "Division by zero");
                return make_val(0, 0);
            }
            lhs = divide(lhs, rhs, 0);
        } else {
            if (!rhs.v) {
                if (p->suppress_eval) {
                    lhs = make_val(0, 0);
                    continue;
                }
                set_error(p, "Modulo by zero");
                return make_val(0, 0);
            }
            lhs = divide(lhs, rhs, 1);
        }
    }
    return lhs;
}

static calcVal parse_additive(calcParser *p) {
    calcVal lhs = parse_multiplicative(p);
    while (!p->failed) {
        skip_spaces(p);
        char op = *p->pos;
        if (op != '+' && op != '-')
            break;
        p->pos++;
        calcVal rhs = parse_multiplicative(p);
        if (p->failed)
            return make_val(0, 0);
        lhs = make_val((op == '+') ? (lhs.v + rhs.v) : (lhs.v - rhs.v),
                       lhs.is_signed || rhs.is_signed);
    }
    return lhs;
}

static calcVal parse_shift(calcParser *p) {
    calcVal lhs = parse_additive(p);
    while (!p->failed) {
        skip_spaces(p);
        if (p->pos[0] == '<' && p->pos[1] == '<') {
            p->pos += 2;
            calcVal rhs = parse_additive(p);
            if (p->failed)
                return make_val(0, 0);
            lhs = make_val(rhs.v >= 64 ? 0 : (lhs.v << rhs.v), 0);
        } else if (p->pos[0] == '>' && p->pos[1] == '>') {
            p->pos += 2;
            calcVal rhs = parse_additive(p);
            if (p->failed)
                return make_val(0, 0);
            lhs = make_val(rhs.v >= 64 ? 0 : (lhs.v >> rhs.v), 0);
        } else {
            break;
        }
    }
    return lhs;
}

static calcVal parse_relational(calcParser *p) {
    calcVal lhs = parse_shift(p);
    while (!p->failed) {
        skip_spaces(p);
        int op = 0; /* 1: <, 2: <=, 3: >, 4: >= */
        if (p->pos[0] == '<' && p->pos[1] != '<') {
            if (p->pos[1] == '=') {
                op = 2;
                p->pos += 2;
            } else {
                op = 1;
                p->pos++;
            }
        } else if (p->pos[0] == '>' && p->pos[1] != '>') {
            if (p->pos[1] == '=') {
                op = 4;
                p->pos += 2;
            } else {
                op = 3;
                p->pos++;
            }
        } else {
            break;
        }
        calcVal rhs = parse_shift(p);
        if (p->failed)
            return make_val(0, 0);
        int res = 0;
        if (lhs.is_signed || rhs.is_signed) {
            int64_t a = (int64_t)lhs.v;
            int64_t b = (int64_t)rhs.v;
            switch (op) {
                case 1: res = a < b; break;
                case 2: res = a <= b; break;
                case 3: res = a > b; break;
                case 4: res = a >= b; break;
                default: break;
            }
        } else {
            switch (op) {
                case 1: res = lhs.v < rhs.v; break;
                case 2: res = lhs.v <= rhs.v; break;
                case 3: res = lhs.v > rhs.v; break;
                case 4: res = lhs.v >= rhs.v; break;
                default: break;
            }
        }
        lhs = make_val((uint64_t)(res ? 1 : 0), 0);
    }
    return lhs;
}

static calcVal parse_equality(calcParser *p) {
    calcVal lhs = parse_relational(p);
    while (!p->failed) {
        skip_spaces(p);
        int eq;
        if (p->pos[0] == '=' && p->pos[1] == '=') {
            eq = 1;
            p->pos += 2;
        } else if (p->pos[0] == '!' && p->pos[1] == '=') {
            eq = 0;
            p->pos += 2;
        } else {
            break;
        }
        calcVal rhs = parse_relational(p);
        if (p->failed)
            return make_val(0, 0);
        int res = eq ? (lhs.v == rhs.v) : (lhs.v != rhs.v);
        lhs = make_val((uint64_t)(res ? 1 : 0), 0);
    }
    return lhs;
}

static calcVal parse_bit_and(calcParser *p) {
    calcVal lhs = parse_equality(p);
    while (!p->failed) {
        skip_spaces(p);
        if (p->pos[0] != '&' || p->pos[1] == '&')
            break;
        p->pos++;
        calcVal rhs = parse_equality(p);
        if (p->failed)
            return make_val(0, 0);
        lhs = make_val(lhs.v & rhs.v, 0);
    }
    return lhs;
}

static calcVal parse_bit_xor(calcParser *p) {
    calcVal lhs = parse_bit_and(p);
    while (!p->failed) {
        skip_spaces(p);
        if (*p->pos != '^')
            break;
        p->pos++;
        calcVal rhs = parse_bit_and(p);
        if (p->failed)
            return make_val(0, 0);
        lhs = make_val(lhs.v ^ rhs.v, 0);
    }
    return lhs;
}

static calcVal parse_bit_or(calcParser *p) {
    calcVal lhs = parse_bit_xor(p);
    while (!p->failed) {
        skip_spaces(p);
        if (p->pos[0] != '|' || p->pos[1] == '|')
            break;
        p->pos++;
        calcVal rhs = parse_bit_xor(p);
        if (p->failed)
            return make_val(0, 0);
        lhs = make_val(lhs.v | rhs.v, 0);
    }
    return lhs;
}

static calcVal parse_logical_and(calcParser *p) {
    calcVal lhs = parse_bit_or(p);
    while (!p->failed) {
        skip_spaces(p);
        if (p->pos[0] != '&' || p->pos[1] != '&')
            break;
        p->pos += 2;
        int skip = (lhs.v == 0);
        if (skip)
            p->suppress_eval++;
        calcVal rhs = parse_bit_or(p);
        if (skip)
            p->suppress_eval--;
        if (p->failed)
            return make_val(0, 0);
        lhs = make_val((!skip && rhs.v != 0) ? 1 : 0, 0);
    }
    return lhs;
}

static calcVal parse_logical_or(calcParser *p) {
    calcVal lhs = parse_logical_and(p);
    while (!p->failed) {
        skip_spaces(p);
        if (p->pos[0] != '|' || p->pos[1] != '|')
            break;
        p->pos += 2;
        int skip = (lhs.v != 0);
        if (skip)
            p->suppress_eval++;
        calcVal rhs = parse_logical_and(p);
        if (skip)
            p->suppress_eval--;
        if (p->failed)
            return make_val(0, 0);
        lhs = make_val((skip || rhs.v != 0) ? 1 : 0, 0);
    }
    return lhs;
}

static calcVal parse_expr(calcParser *p) {
    return parse_logical_or(p);
}

int calc_eval(const calcContext *ctx, const char *expr, uint64_t *result,
              char *error, size_t error_size) {
    if (error && error_size)
        error[0] = '\0';
    if (!expr || !result) {
        if (error && error_size)
            snprintf(error, error_size, "Missing expression");
        return 0;
    }
    calcParser parser = {
        .ctx = ctx,
        .pos = expr,
        .depth = 0,
        .suppress_eval = 0,
        .failed = 0,
        .error = error,
        .error_size = error_size,
    };
    skip_spaces(&parser);
    if (!*parser.pos) {
        set_error(&parser, "Empty expression");
        return 0;
    }
    calcVal value = parse_expr(&parser);
    if (parser.failed)
        return 0;
    skip_spaces(&parser);
    if (*parser.pos) {
        set_error(&parser, "Unexpected character '%c'", *parser.pos);
        return 0;
    }
    *result = value.v;
    return 1;
}

uint64_t calc_current_local_addr(void) {
    uint64_t local = 0;
    if (addressing_offset_to_local(global_cfg.cur_byte, &local))
        return local;
    return (uint64_t)global_cfg.cur_byte;
}

void calc_format_binary(uint64_t value, char *buf, size_t size) {
    if (!buf || !size)
        return;
    char tmp[67];
    size_t pos = 0;
    tmp[pos++] = '0';
    tmp[pos++] = 'b';
    if (!value) {
        tmp[pos++] = '0';
    } else {
        int started = 0;
        for (int bit = 63; bit >= 0; --bit) {
            int set = (int)((value >> (unsigned)bit) & 1u);
            if (set)
                started = 1;
            if (started)
                tmp[pos++] = set ? '1' : '0';
        }
    }
    tmp[pos] = '\0';
    snprintf(buf, size, "%s", tmp);
}

/* --- Interactive prompt --- */

static void append_prompt_line(append_buffer *ab, const char *text) {
    size_t width = global_cfg.screencols;
    size_t len = strlen(text);
    size_t count = len < width ? len : width;
    for (size_t i = 0; i < count; ++i) {
        unsigned char c = (unsigned char)text[i];
        char ch = (len > width && i + 1 == width) ? '~'
            : (c >= 32 && c < 127) ? (char)c : '?';
        append_to_buffer(ab, &ch, 1);
    }
}

void calc_open_prompt(void) {
    global_cfg.calc_prompt = 1;
    global_cfg.edit_nibble = 0;
    global_cfg.statusmsg[0] = '\0';
    global_cfg.calc_input[global_cfg.calc_input_length] = '\0';
}

void calc_keypress(int key) {
    if (key == '\x1b') {
        global_cfg.calc_prompt = 0;
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == '\r' || key == '\n') {
        if (!global_cfg.calc_input_length) {
            editor_set_status_message("Enter an expression to evaluate");
            return;
        }
        byteSource file = file_source();
        calcContext ctx = {
            .source = global_cfg.fp ? &file : NULL,
            .offset = global_cfg.cur_byte,
            .local_addr = global_cfg.fp ? calc_current_local_addr() : 0,
        };
        uint64_t value = 0;
        char error[CALC_ERROR_MAX];
        if (calc_eval(&ctx, global_cfg.calc_input, &value, error, sizeof(error))) {
            editor_set_status_message("= 0x%" PRIx64 " (%" PRIu64 ")", value, value);
        } else {
            editor_set_status_message("%s", error);
        }
        return;
    }
    int edited = editor_prompt_key(global_cfg.calc_input, &global_cfg.calc_input_length,
                                   sizeof(global_cfg.calc_input), key);
    if (edited < 0)
        editor_set_status_message("Expression too long; Backspace to correct");
    else if (edited)
        global_cfg.statusmsg[0] = '\0';
}

void calc_draw_prompt(append_buffer *ab) {
    size_t width = global_cfg.screencols;
    size_t room = width > 3 ? width - 3 : 0;
    size_t length = global_cfg.calc_input_length;
    size_t start = length > room ? length - room : 0;

    byteSource file = file_source();
    uint64_t local_addr = global_cfg.fp ? calc_current_local_addr() : 0;
    calcContext ctx = {
        .source = global_cfg.fp ? &file : NULL,
        .offset = global_cfg.cur_byte,
        .local_addr = local_addr,
    };

    char title[128];
    if (global_cfg.fp && width >= 48) {
        snprintf(title, sizeof(title),
                 "Calculator (64-bit)  @O=0x%zx  @o=0x%" PRIx64,
                 global_cfg.cur_byte, local_addr);
    } else {
        snprintf(title, sizeof(title), "Calculator (64-bit)");
    }

    char line2[CALC_ERROR_MAX + 16] = "";
    char line3[128] = "";
    char line4[128] = "";
    char line5[128] = "";
    const char *vars_help =
        "Vars: @b..@q/#b..#q signed, @B..@Q/#B..#Q unsigned (LE/BE), @o/@O";

    if (length) {
        uint64_t value = 0;
        char error[CALC_ERROR_MAX];
        if (calc_eval(&ctx, global_cfg.calc_input, &value, error, sizeof(error))) {
            char bin[80];
            calc_format_binary(value, bin, sizeof(bin));
            if (global_cfg.screenrows <= 3) {
                snprintf(line2, sizeof(line2), "= 0x%" PRIx64 " (%" PRIu64 ")",
                         value, value);
            } else {
                snprintf(line2, sizeof(line2), "Hex: 0x%" PRIx64, value);
                snprintf(line3, sizeof(line3), "Dec: %" PRIu64 " (signed: %" PRId64 ")",
                         value, (int64_t)value);
                snprintf(line4, sizeof(line4), "Oct: 0o%" PRIo64, value);
                snprintf(line5, sizeof(line5), "Bin: %s", bin);
            }
        } else {
            snprintf(line2, sizeof(line2), "Error: %s", error);
        }
    } else {
        snprintf(line2, sizeof(line2), "%s", vars_help);
    }

    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        if (y == 0) {
            append_prompt_line(ab, title);
        } else if (y == 1) {
            const char *prefix = start ? "< " : "> ";
            size_t prefix_len = width < 2 ? width : 2;
            append_to_buffer(ab, prefix, prefix_len);
            size_t shown = length - start;
            if (shown > room)
                shown = room;
            for (size_t i = 0; i < shown; ++i) {
                unsigned char c = (unsigned char)global_cfg.calc_input[start + i];
                char ch = (c >= 32 && c < 127) ? (char)c : '?';
                append_to_buffer(ab, &ch, 1);
            }
        } else if (y == 2) {
            append_prompt_line(ab, line2);
        } else if (y == 3 && length) {
            append_prompt_line(ab, line3);
        } else if (y == 4 && length) {
            append_prompt_line(ab, line4);
        } else if (y == 5 && length) {
            append_prompt_line(ab, line5);
        } else if (y == 7 && length) {
            append_prompt_line(ab, vars_help);
        }
        append_to_buffer(ab, "\r\n", 2);
    }
}

const char *calc_prompt_message(void) {
    return global_cfg.screencols < 40 ? "Ctrl-U clear | Esc close"
        : "Enter eval | Ctrl-U clear | Esc close";
}
