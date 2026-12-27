#include "lhiew/types.h"
#include "lhiew/calc.h"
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

typedef struct calcParser {
    const calcContext *ctx;
    const char        *pos;
    unsigned           depth;
    int                failed;
    char              *error;
    size_t             error_size;
} calcParser;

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

static uint64_t parse_expr(calcParser *p);

static uint64_t parse_digits(calcParser *p, const char *start, size_t len,
                             unsigned base, const char *label) {
    if (!len) {
        set_error(p, "Empty %s literal", label);
        return 0;
    }
    uint64_t value = 0;
    for (size_t i = 0; i < len; ++i) {
        int d = digit_value((unsigned char)start[i]);
        if (d < 0 || (unsigned)d >= base) {
            set_error(p, "Invalid digit '%c' in %s literal", start[i], label);
            return 0;
        }
        if (value > (UINT64_MAX - (uint64_t)d) / base) {
            set_error(p, "Integer literal overflow");
            return 0;
        }
        value = value * base + (uint64_t)d;
    }
    return value;
}

static uint64_t parse_char_literal(calcParser *p) {
    /* Current character is '\''. */
    p->pos++;
    if (!*p->pos || *p->pos == '\'') {
        set_error(p, "Empty character literal");
        return 0;
    }
    uint8_t ch;
    if (*p->pos == '\\') {
        p->pos++;
        switch (*p->pos) {
            case 'n':  ch = '\n'; break;
            case 'r':  ch = '\r'; break;
            case 't':  ch = '\t'; break;
            case '0':  ch = '\0'; break;
            case '\\': ch = '\\'; break;
            case '\'': ch = '\''; break;
            default:
                set_error(p, "Invalid escape sequence in character literal");
                return 0;
        }
        p->pos++;
    } else {
        ch = (uint8_t)*p->pos++;
    }
    if (*p->pos != '\'') {
        set_error(p, "Unterminated character literal");
        return 0;
    }
    p->pos++;
    return (uint64_t)ch;
}

static uint64_t parse_variable(calcParser *p) {
    char prefix = *p->pos++;
    char name = *p->pos;
    if (!name || is_alnum_ascii((unsigned char)p->pos[1])) {
        set_error(p, "Unknown variable");
        return 0;
    }
    p->pos++;

    if (prefix == '@' && name == 'O')
        return p->ctx ? (uint64_t)p->ctx->offset : 0;
    if (prefix == '@' && name == 'o')
        return p->ctx ? p->ctx->local_addr : 0;

    size_t width = 0;
    switch (name) {
        case 'b': width = 1; break;
        case 'w': width = 2; break;
        case 'd': width = 4; break;
        case 'q': width = 8; break;
        default:
            set_error(p, "Unknown variable '%c%c'", prefix, name);
            return 0;
    }

    if (!p->ctx || !p->ctx->source) {
        set_error(p, "Variable '%c%c' requires an open file", prefix, name);
        return 0;
    }
    if (!byte_span(p->ctx->source->size, p->ctx->offset, width)) {
        set_error(p, "Variable '%c%c' reads past end of file", prefix, name);
        return 0;
    }
    uint8_t buf[8] = {0};
    if (!source_read(p->ctx->source, p->ctx->offset, buf, width)) {
        set_error(p, "Cannot read variable '%c%c' at offset 0x%zx",
                  prefix, name, p->ctx->offset);
        return 0;
    }
    int be = (prefix == '#');
    switch (width) {
        case 1: return (uint64_t)buf[0];
        case 2: return (uint64_t)read_u16(buf, be);
        case 4: return (uint64_t)read_u32(buf, be);
        case 8: return read_u64(buf, be);
        default: return 0;
    }
}

static uint64_t parse_number(calcParser *p) {
    const char *start = p->pos;
    while (is_alnum_ascii((unsigned char)*p->pos))
        p->pos++;
    size_t len = (size_t)(p->pos - start);
    if (!len) {
        set_error(p, "Expected number");
        return 0;
    }

    if (len >= 2 && start[0] == '0' && (start[1] == 'x' || start[1] == 'X'))
        return parse_digits(p, start + 2, len - 2, 16, "hexadecimal");
    if (len >= 2 && (start[len - 1] == 'h' || start[len - 1] == 'H'))
        return parse_digits(p, start, len - 1, 16, "hexadecimal");
    if (len >= 2 && start[0] == '0' && (start[1] == 'b' || start[1] == 'B'))
        return parse_digits(p, start + 2, len - 2, 2, "binary");
    if (len >= 2 && start[0] == '0' && (start[1] == 'o' || start[1] == 'O'))
        return parse_digits(p, start + 2, len - 2, 8, "octal");
    if (len >= 2 && (start[len - 1] == 't' || start[len - 1] == 'T'))
        return parse_digits(p, start, len - 1, 10, "decimal");
    if (start[0] >= '0' && start[0] <= '9')
        return parse_digits(p, start, len, 10, "decimal");

    set_error(p, "Unexpected token '%.*s'", (int)(len < 16 ? len : 16), start);
    return 0;
}

static uint64_t parse_primary(calcParser *p) {
    skip_spaces(p);
    if (p->failed)
        return 0;
    char c = *p->pos;
    if (!c) {
        set_error(p, "Unexpected end of expression");
        return 0;
    }
    if (c == '(') {
        if (p->depth >= CALC_MAX_DEPTH) {
            set_error(p, "Expression nested too deeply");
            return 0;
        }
        p->pos++;
        p->depth++;
        uint64_t value = parse_expr(p);
        p->depth--;
        if (p->failed)
            return 0;
        skip_spaces(p);
        if (*p->pos != ')') {
            set_error(p, "Expected ')'");
            return 0;
        }
        p->pos++;
        return value;
    }
    if (c == '\'')
        return parse_char_literal(p);
    if (c == '@' || c == '#')
        return parse_variable(p);
    if (is_alnum_ascii((unsigned char)c))
        return parse_number(p);

    set_error(p, "Unexpected character '%c'", c);
    return 0;
}

static uint64_t parse_unary(calcParser *p) {
    skip_spaces(p);
    if (p->failed)
        return 0;
    char c = *p->pos;
    if (c == '+' || c == '-' || c == '~' || c == '!') {
        if (p->depth >= CALC_MAX_DEPTH) {
            set_error(p, "Expression nested too deeply");
            return 0;
        }
        p->pos++;
        p->depth++;
        uint64_t v = parse_unary(p);
        p->depth--;
        if (p->failed)
            return 0;
        switch (c) {
            case '+': return v;
            case '-': return (uint64_t)0 - v;
            case '~': return ~v;
            case '!': return v == 0 ? 1 : 0;
            default:  return v;
        }
    }
    return parse_primary(p);
}

static uint64_t parse_multiplicative(calcParser *p) {
    uint64_t lhs = parse_unary(p);
    while (!p->failed) {
        skip_spaces(p);
        char op = *p->pos;
        if (op != '*' && op != '/' && op != '%')
            break;
        p->pos++;
        uint64_t rhs = parse_unary(p);
        if (p->failed)
            return 0;
        if (op == '*') {
            lhs *= rhs;
        } else if (op == '/') {
            if (!rhs) {
                set_error(p, "Division by zero");
                return 0;
            }
            lhs /= rhs;
        } else {
            if (!rhs) {
                set_error(p, "Modulo by zero");
                return 0;
            }
            lhs %= rhs;
        }
    }
    return lhs;
}

static uint64_t parse_additive(calcParser *p) {
    uint64_t lhs = parse_multiplicative(p);
    while (!p->failed) {
        skip_spaces(p);
        char op = *p->pos;
        if (op != '+' && op != '-')
            break;
        p->pos++;
        uint64_t rhs = parse_multiplicative(p);
        if (p->failed)
            return 0;
        lhs = (op == '+') ? (lhs + rhs) : (lhs - rhs);
    }
    return lhs;
}

static uint64_t parse_shift(calcParser *p) {
    uint64_t lhs = parse_additive(p);
    while (!p->failed) {
        skip_spaces(p);
        if (p->pos[0] == '<' && p->pos[1] == '<') {
            p->pos += 2;
            uint64_t rhs = parse_additive(p);
            if (p->failed)
                return 0;
            lhs = rhs >= 64 ? 0 : (lhs << rhs);
        } else if (p->pos[0] == '>' && p->pos[1] == '>') {
            p->pos += 2;
            uint64_t rhs = parse_additive(p);
            if (p->failed)
                return 0;
            lhs = rhs >= 64 ? 0 : (lhs >> rhs);
        } else {
            break;
        }
    }
    return lhs;
}

static uint64_t parse_bit_and(calcParser *p) {
    uint64_t lhs = parse_shift(p);
    while (!p->failed) {
        skip_spaces(p);
        if (*p->pos != '&')
            break;
        p->pos++;
        uint64_t rhs = parse_shift(p);
        if (p->failed)
            return 0;
        lhs &= rhs;
    }
    return lhs;
}

static uint64_t parse_bit_xor(calcParser *p) {
    uint64_t lhs = parse_bit_and(p);
    while (!p->failed) {
        skip_spaces(p);
        if (*p->pos != '^')
            break;
        p->pos++;
        uint64_t rhs = parse_bit_and(p);
        if (p->failed)
            return 0;
        lhs ^= rhs;
    }
    return lhs;
}

static uint64_t parse_bit_or(calcParser *p) {
    uint64_t lhs = parse_bit_xor(p);
    while (!p->failed) {
        skip_spaces(p);
        if (*p->pos != '|')
            break;
        p->pos++;
        uint64_t rhs = parse_bit_xor(p);
        if (p->failed)
            return 0;
        lhs |= rhs;
    }
    return lhs;
}

static uint64_t parse_expr(calcParser *p) {
    return parse_bit_or(p);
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
        .failed = 0,
        .error = error,
        .error_size = error_size,
    };
    skip_spaces(&parser);
    if (!*parser.pos) {
        set_error(&parser, "Empty expression");
        return 0;
    }
    uint64_t value = parse_expr(&parser);
    if (parser.failed)
        return 0;
    skip_spaces(&parser);
    if (*parser.pos) {
        set_error(&parser, "Unexpected character '%c'", *parser.pos);
        return 0;
    }
    *result = value;
    return 1;
}

uint64_t calc_current_local_addr(void) {
    binaryRegion region;
    if (architecture_region(global_cfg.cur_byte, &region))
        return region.address + (uint64_t)(global_cfg.cur_byte - region.offset);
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
        "Vars: @b/@w/@d/@q (LE) #b/#w/#d/#q (BE) @o (local) @O (offset)";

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
