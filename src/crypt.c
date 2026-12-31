#include "lhiew/types.h"
#include "lhiew/crypt.h"
#include "byte_reader.h"
#include "lhiew/block.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"
#include "lhiew/input.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"
#include "lhiew/xlat.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <string.h>

#define CRYPT_FILE_MAX (64u * 1024u)
#define CRYPT_RANGE_CHUNK (64u * 1024u)
#define CRYPT_LINE_MAX 80
#define CRYPT_LINE_EDIT_MAX 72
#define CRYPT_PATH_MAX 256

#if defined(__GNUC__) || defined(__clang__)
#define CRYPT_PRINTF __attribute__((format(printf, 3, 4)))
#else
#define CRYPT_PRINTF
#endif

CRYPT_PRINTF static int set_error(char *errbuf, size_t errbuf_size,
                                  const char *fmt, ...) {
    if (errbuf && errbuf_size > 0) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(errbuf, errbuf_size, fmt, ap);
        va_end(ap);
    }
    return 0;
}

static unsigned reg_bits(cryptRegWidth width) {
    switch (width) {
    case CRYPT_REG_8L:
    case CRYPT_REG_8H:
        return 8;
    case CRYPT_REG_16:
        return 16;
    case CRYPT_REG_32:
        return 32;
    case CRYPT_REG_64:
        return 64;
    }
    return 64;
}

static uint64_t reg_mask(cryptRegWidth width) {
    switch (width) {
    case CRYPT_REG_8L:
    case CRYPT_REG_8H:
        return 0xFFULL;
    case CRYPT_REG_16:
        return 0xFFFFULL;
    case CRYPT_REG_32:
        return 0xFFFFFFFFULL;
    case CRYPT_REG_64:
        return 0xFFFFFFFFFFFFFFFFULL;
    }
    return 0xFFFFFFFFFFFFFFFFULL;
}

static uint64_t read_reg(const uint64_t regs[16], cryptReg reg) {
    uint64_t v = regs[reg.index];
    switch (reg.width) {
    case CRYPT_REG_8L:
        return v & 0xFFULL;
    case CRYPT_REG_8H:
        return (v >> 8) & 0xFFULL;
    case CRYPT_REG_16:
        return v & 0xFFFFULL;
    case CRYPT_REG_32:
        return v & 0xFFFFFFFFULL;
    case CRYPT_REG_64:
        return v;
    }
    return v;
}

static void write_reg(uint64_t regs[16], cryptReg reg, uint64_t value) {
    switch (reg.width) {
    case CRYPT_REG_8L:
        regs[reg.index] = (regs[reg.index] & ~0xFFULL) | (value & 0xFFULL);
        break;
    case CRYPT_REG_8H:
        regs[reg.index] = (regs[reg.index] & ~0xFF00ULL) | ((value & 0xFFULL) << 8);
        break;
    case CRYPT_REG_16:
        regs[reg.index] = (regs[reg.index] & ~0xFFFFULL) | (value & 0xFFFFULL);
        break;
    case CRYPT_REG_32:
        /* Hiew keeps the upper half, which an x86-64 CPU would clear. */
        regs[reg.index] = (regs[reg.index] & ~0xFFFFFFFFULL) | (value & 0xFFFFFFFFULL);
        break;
    case CRYPT_REG_64:
        regs[reg.index] = value;
        break;
    }
}

static int ascii_icmp(const char *a, size_t alen, const char *b) {
    size_t blen = strlen(b);
    if (alen != blen)
        return 1;
    for (size_t i = 0; i < alen; ++i) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i]))
            return 1;
    }
    return 0;
}

typedef struct regEntry {
    const char *name;
    uint8_t index;
    cryptRegWidth width;
} regEntry;

static const regEntry reg_table[] = {
    /* 64-bit */
    {"rax", 0, CRYPT_REG_64}, {"rcx", 1, CRYPT_REG_64},
    {"rdx", 2, CRYPT_REG_64}, {"rbx", 3, CRYPT_REG_64},
    {"rsp", 4, CRYPT_REG_64}, {"rbp", 5, CRYPT_REG_64},
    {"rsi", 6, CRYPT_REG_64}, {"rdi", 7, CRYPT_REG_64},
    {"r8",  8, CRYPT_REG_64}, {"r9",  9, CRYPT_REG_64},
    {"r10", 10, CRYPT_REG_64}, {"r11", 11, CRYPT_REG_64},
    {"r12", 12, CRYPT_REG_64}, {"r13", 13, CRYPT_REG_64},
    {"r14", 14, CRYPT_REG_64}, {"r15", 15, CRYPT_REG_64},
    /* 32-bit */
    {"eax", 0, CRYPT_REG_32}, {"ecx", 1, CRYPT_REG_32},
    {"edx", 2, CRYPT_REG_32}, {"ebx", 3, CRYPT_REG_32},
    {"esp", 4, CRYPT_REG_32}, {"ebp", 5, CRYPT_REG_32},
    {"esi", 6, CRYPT_REG_32}, {"edi", 7, CRYPT_REG_32},
    {"r8d",  8, CRYPT_REG_32}, {"r9d",  9, CRYPT_REG_32},
    {"r10d", 10, CRYPT_REG_32}, {"r11d", 11, CRYPT_REG_32},
    {"r12d", 12, CRYPT_REG_32}, {"r13d", 13, CRYPT_REG_32},
    {"r14d", 14, CRYPT_REG_32}, {"r15d", 15, CRYPT_REG_32},
    /* 16-bit */
    {"ax", 0, CRYPT_REG_16}, {"cx", 1, CRYPT_REG_16},
    {"dx", 2, CRYPT_REG_16}, {"bx", 3, CRYPT_REG_16},
    {"sp", 4, CRYPT_REG_16}, {"bp", 5, CRYPT_REG_16},
    {"si", 6, CRYPT_REG_16}, {"di", 7, CRYPT_REG_16},
    {"r8w",  8, CRYPT_REG_16}, {"r9w",  9, CRYPT_REG_16},
    {"r10w", 10, CRYPT_REG_16}, {"r11w", 11, CRYPT_REG_16},
    {"r12w", 12, CRYPT_REG_16}, {"r13w", 13, CRYPT_REG_16},
    {"r14w", 14, CRYPT_REG_16}, {"r15w", 15, CRYPT_REG_16},
    /* 8-bit low */
    {"al", 0, CRYPT_REG_8L}, {"cl", 1, CRYPT_REG_8L},
    {"dl", 2, CRYPT_REG_8L}, {"bl", 3, CRYPT_REG_8L},
    {"spl", 4, CRYPT_REG_8L}, {"bpl", 5, CRYPT_REG_8L},
    {"sil", 6, CRYPT_REG_8L}, {"dil", 7, CRYPT_REG_8L},
    {"r8b",  8, CRYPT_REG_8L}, {"r9b",  9, CRYPT_REG_8L},
    {"r10b", 10, CRYPT_REG_8L}, {"r11b", 11, CRYPT_REG_8L},
    {"r12b", 12, CRYPT_REG_8L}, {"r13b", 13, CRYPT_REG_8L},
    {"r14b", 14, CRYPT_REG_8L}, {"r15b", 15, CRYPT_REG_8L},
    /* 8-bit high */
    {"ah", 0, CRYPT_REG_8H}, {"ch", 1, CRYPT_REG_8H},
    {"dh", 2, CRYPT_REG_8H}, {"bh", 3, CRYPT_REG_8H},
};

static int parse_reg(const char *text, size_t len, cryptReg *out) {
    for (size_t i = 0; i < sizeof(reg_table) / sizeof(reg_table[0]); ++i) {
        if (ascii_icmp(text, len, reg_table[i].name) == 0) {
            out->index = reg_table[i].index;
            out->width = reg_table[i].width;
            return 1;
        }
    }
    return 0;
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F')
        return 10 + (c - 'A');
    return -1;
}

static int parse_uint(const char *text, size_t len, unsigned base, uint64_t *out) {
    if (len == 0)
        return 0;
    uint64_t val = 0;
    for (size_t i = 0; i < len; ++i) {
        int d = hex_digit(text[i]);
        if (d < 0 || (unsigned)d >= base)
            return 0;
        if (val > (UINT64_MAX - (uint64_t)d) / base)
            return 0;
        val = val * base + (uint64_t)d;
    }
    *out = val;
    return 1;
}

/* Parse Hiew immediate literal: 0xHEX, HEXh, DECt, or default HEX. */
static int parse_imm(const char *text, size_t len, uint64_t *out) {
    if (len == 0)
        return 0;
    if (len >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
        return parse_uint(text + 2, len - 2, 16, out);
    char last = text[len - 1];
    if (last == 't' || last == 'T')
        return parse_uint(text, len - 1, 10, out);
    if (last == 'h' || last == 'H')
        return parse_uint(text, len - 1, 16, out);
    return parse_uint(text, len, 16, out);
}

/* Parse 1-based decimal line number for LOOP (optional trailing 't'). */
static int parse_loop_target(const char *text, size_t len, uint64_t *out) {
    if (len == 0)
        return 0;
    if (text[len - 1] == 't' || text[len - 1] == 'T')
        len--;
    return parse_uint(text, len, 10, out);
}

typedef struct opcodeEntry {
    const char *name;
    cryptOpcode op;
} opcodeEntry;

static const opcodeEntry opcode_table[] = {
    {"mov",  CRYPT_OP_MOV},
    {"xor",  CRYPT_OP_XOR},
    {"add",  CRYPT_OP_ADD},
    {"sub",  CRYPT_OP_SUB},
    {"and",  CRYPT_OP_AND},
    {"or",   CRYPT_OP_OR},
    {"rol",  CRYPT_OP_ROL},
    {"ror",  CRYPT_OP_ROR},
    {"xchg", CRYPT_OP_XCHG},
    {"neg",  CRYPT_OP_NEG},
    {"mul",  CRYPT_OP_MUL},
    {"div",  CRYPT_OP_DIV},
    {"loop", CRYPT_OP_LOOP},
};

static int parse_opcode(const char *text, size_t len, cryptOpcode *out) {
    for (size_t i = 0; i < sizeof(opcode_table) / sizeof(opcode_table[0]); ++i) {
        if (ascii_icmp(text, len, opcode_table[i].name) == 0) {
            *out = opcode_table[i].op;
            return 1;
        }
    }
    return 0;
}

static void trim_span(const char **start, size_t *len) {
    const char *s = *start;
    size_t n = *len;
    while (n > 0 && isspace((unsigned char)s[0])) {
        s++;
        n--;
    }
    while (n > 0 && isspace((unsigned char)s[n - 1]))
        n--;
    *start = s;
    *len = n;
}

static int parse_line(const char *line, size_t len, unsigned src_line,
                      unsigned instr_num, cryptInstr *out,
                      char *errbuf, size_t errbuf_size) {
    /* Optional leading line number: "<digits>." */
    size_t p = 0;
    while (p < len && isdigit((unsigned char)line[p]))
        p++;
    if (p > 0 && p < len && line[p] == '.') {
        line += p + 1;
        len -= p + 1;
        trim_span(&line, &len);
        if (len == 0)
            return set_error(errbuf, errbuf_size, "line %u: empty instruction", src_line);
    }

    /* Mnemonic token */
    size_t mlen = 0;
    while (mlen < len && !isspace((unsigned char)line[mlen]) && line[mlen] != ',')
        mlen++;
    cryptOpcode op;
    if (!parse_opcode(line, mlen, &op))
        return set_error(errbuf, errbuf_size, "line %u: unknown instruction '%.*s'",
                         src_line, (int)mlen, line);

    const char *rest = line + mlen;
    size_t rlen = len - mlen;
    trim_span(&rest, &rlen);

    memset(out, 0, sizeof(*out));
    out->op = op;
    out->line = instr_num;
    out->src_line = src_line;

    /* 1-operand instructions: NEG, MUL, DIV, LOOP */
    if (op == CRYPT_OP_NEG || op == CRYPT_OP_MUL || op == CRYPT_OP_DIV ||
        op == CRYPT_OP_LOOP) {
        if (rlen == 0)
            return set_error(errbuf, errbuf_size, "line %u: missing operand", src_line);
        for (size_t i = 0; i < rlen; ++i) {
            if (isspace((unsigned char)rest[i]) || rest[i] == ',')
                return set_error(errbuf, errbuf_size, "line %u: unexpected extra tokens", src_line);
        }
        if (op == CRYPT_OP_NEG) {
            if (!parse_reg(rest, rlen, &out->dst))
                return set_error(errbuf, errbuf_size, "line %u: NEG requires a register", src_line);
            return 1;
        }
        if (op == CRYPT_OP_LOOP) {
            uint64_t target = 0;
            if (!parse_loop_target(rest, rlen, &target) || target == 0)
                return set_error(errbuf, errbuf_size, "line %u: invalid LOOP target '%.*s'",
                                 src_line, (int)rlen, rest);
            out->has_imm = 1;
            out->imm = target; /* Converted to 0-based after bounds check. */
            return 1;
        }
        /* MUL / DIV accept register or immediate */
        if (parse_reg(rest, rlen, &out->src)) {
            out->has_imm = 0;
            return 1;
        }
        if (parse_imm(rest, rlen, &out->imm)) {
            out->has_imm = 1;
            return 1;
        }
        return set_error(errbuf, errbuf_size, "line %u: invalid operand '%.*s'",
                         src_line, (int)rlen, rest);
    }

    /* 2-operand instructions: op dst, src */
    const char *comma = memchr(rest, ',', rlen);
    if (!comma)
        return set_error(errbuf, errbuf_size, "line %u: expected two operands separated by ','",
                         src_line);
    const char *op1 = rest;
    size_t op1_len = (size_t)(comma - rest);
    const char *op2 = comma + 1;
    size_t op2_len = rlen - op1_len - 1;
    trim_span(&op1, &op1_len);
    trim_span(&op2, &op2_len);

    if (op1_len == 0 || op2_len == 0)
        return set_error(errbuf, errbuf_size, "line %u: empty operand", src_line);
    for (size_t i = 0; i < op1_len; ++i) {
        if (isspace((unsigned char)op1[i]))
            return set_error(errbuf, errbuf_size, "line %u: invalid first operand", src_line);
    }
    for (size_t i = 0; i < op2_len; ++i) {
        if (isspace((unsigned char)op2[i]) || op2[i] == ',')
            return set_error(errbuf, errbuf_size, "line %u: unexpected extra tokens", src_line);
    }

    if (!parse_reg(op1, op1_len, &out->dst))
        return set_error(errbuf, errbuf_size, "line %u: invalid destination register '%.*s'",
                         src_line, (int)op1_len, op1);

    if (parse_reg(op2, op2_len, &out->src)) {
        if (reg_bits(out->dst.width) != reg_bits(out->src.width))
            return set_error(errbuf, errbuf_size,
                             "line %u: operand width mismatch (%u-bit vs %u-bit)",
                             src_line, reg_bits(out->dst.width), reg_bits(out->src.width));
        out->has_imm = 0;
        return 1;
    }

    if (op == CRYPT_OP_XCHG)
        return set_error(errbuf, errbuf_size, "line %u: XCHG requires two registers", src_line);

    if (!parse_imm(op2, op2_len, &out->imm))
        return set_error(errbuf, errbuf_size, "line %u: invalid source operand '%.*s'",
                         src_line, (int)op2_len, op2);
    if (out->imm > reg_mask(out->dst.width))
        return set_error(errbuf, errbuf_size, "line %u: immediate out of range for %u-bit register",
                         src_line, reg_bits(out->dst.width));
    out->has_imm = 1;
    return 1;
}

int crypt_compile(const char *source, size_t length, cryptProgram *program,
                  char *errbuf, size_t errbuf_size) {
    if (!source || !program)
        return set_error(errbuf, errbuf_size, "invalid arguments");

    memset(program, 0, sizeof(*program));
    int seen_header = 0;
    int seen_loop = 0;
    unsigned src_line = 0;
    size_t pos = 0;

    while (pos < length) {
        size_t line_start = pos;
        while (pos < length && source[pos] != '\n')
            pos++;
        size_t line_len = pos - line_start;
        if (pos < length && source[pos] == '\n')
            pos++;
        src_line++;

        const char *line = source + line_start;
        /* Strip ';' comments */
        const char *semi = memchr(line, ';', line_len);
        if (semi)
            line_len = (size_t)(semi - line);
        trim_span(&line, &line_len);
        if (line_len == 0)
            continue;

        /* Optional [HiewCrypt ...] header before any instructions */
        if (line[0] == '[') {
            if (program->count > 0 || seen_header)
                return set_error(errbuf, errbuf_size,
                                 "line %u: unexpected header line", src_line);
            if (line_len < 11 || line[line_len - 1] != ']' ||
                ascii_icmp(line + 1, 9, "hiewcrypt") != 0)
                return set_error(errbuf, errbuf_size,
                                 "line %u: unrecognized header '%.*s'",
                                 src_line, (int)line_len, line);
            seen_header = 1;
            continue;
        }

        if (seen_loop)
            return set_error(errbuf, errbuf_size,
                             "line %u: instructions after LOOP are not allowed", src_line);
        if (program->count >= CRYPT_MAX_LINES)
            return set_error(errbuf, errbuf_size,
                             "line %u: program exceeds %d instructions",
                             src_line, CRYPT_MAX_LINES);

        cryptInstr instr;
        if (!parse_line(line, line_len, src_line, (unsigned)(program->count + 1),
                        &instr, errbuf, errbuf_size))
            return 0;

        if (instr.op == CRYPT_OP_LOOP) {
            if (program->count == 0 || instr.imm < 1 || instr.imm > program->count)
                return set_error(errbuf, errbuf_size,
                                 "line %u: LOOP target %" PRIu64 " out of range (1..%zu)",
                                 src_line, instr.imm, program->count);
            instr.imm -= 1; /* Convert to 0-based instruction index. */
            seen_loop = 1;
        }

        program->instrs[program->count++] = instr;
    }

    if (!seen_loop)
        return set_error(errbuf, errbuf_size, "program must end with LOOP <line>");

    return 1;
}

int crypt_load_file(const char *path, cryptProgram *program,
                    char *errbuf, size_t errbuf_size) {
    if (!path || !program)
        return set_error(errbuf, errbuf_size, "invalid arguments");

    FILE *fp = fopen(path, "rb");
    if (!fp)
        return set_error(errbuf, errbuf_size, "cannot open '%s': %s", path, strerror(errno));

    char *buf = malloc(CRYPT_FILE_MAX + 1);
    if (!buf) {
        fclose(fp);
        return set_error(errbuf, errbuf_size, "out of memory");
    }

    size_t nread = fread(buf, 1, CRYPT_FILE_MAX + 1, fp);
    int read_err = ferror(fp);
    fclose(fp);

    if (read_err) {
        free(buf);
        return set_error(errbuf, errbuf_size, "cannot read '%s'", path);
    }
    if (nread > CRYPT_FILE_MAX) {
        free(buf);
        return set_error(errbuf, errbuf_size, "'%s' exceeds %u-byte script limit",
                         path, CRYPT_FILE_MAX);
    }

    int ok = crypt_compile(buf, nread, program, errbuf, errbuf_size);
    free(buf);
    return ok;
}

static uint64_t load_unit(const uint8_t *p, unsigned width) {
    switch (width) {
    case 1:
        return p[0];
    case 2:
        return read_le16(p);
    case 4:
        return read_le32(p);
    case 8:
        return read_le64(p);
    }
    return 0;
}

static void store_unit(uint8_t *p, unsigned width, uint64_t v) {
    for (unsigned i = 0; i < width; ++i)
        p[i] = (uint8_t)(v >> (i * 8u));
}

static int exec_instr(uint64_t regs[16], const cryptInstr *ins,
                      char *errbuf, size_t errbuf_size) {
    switch (ins->op) {
    case CRYPT_OP_MOV: {
        uint64_t rhs = ins->has_imm ? ins->imm : read_reg(regs, ins->src);
        write_reg(regs, ins->dst, rhs);
        return 1;
    }
    case CRYPT_OP_XOR: {
        uint64_t lhs = read_reg(regs, ins->dst);
        uint64_t rhs = ins->has_imm ? ins->imm : read_reg(regs, ins->src);
        write_reg(regs, ins->dst, lhs ^ rhs);
        return 1;
    }
    case CRYPT_OP_ADD: {
        uint64_t lhs = read_reg(regs, ins->dst);
        uint64_t rhs = ins->has_imm ? ins->imm : read_reg(regs, ins->src);
        write_reg(regs, ins->dst, lhs + rhs);
        return 1;
    }
    case CRYPT_OP_SUB: {
        uint64_t lhs = read_reg(regs, ins->dst);
        uint64_t rhs = ins->has_imm ? ins->imm : read_reg(regs, ins->src);
        write_reg(regs, ins->dst, lhs - rhs);
        return 1;
    }
    case CRYPT_OP_AND: {
        uint64_t lhs = read_reg(regs, ins->dst);
        uint64_t rhs = ins->has_imm ? ins->imm : read_reg(regs, ins->src);
        write_reg(regs, ins->dst, lhs & rhs);
        return 1;
    }
    case CRYPT_OP_OR: {
        uint64_t lhs = read_reg(regs, ins->dst);
        uint64_t rhs = ins->has_imm ? ins->imm : read_reg(regs, ins->src);
        write_reg(regs, ins->dst, lhs | rhs);
        return 1;
    }
    case CRYPT_OP_ROL: {
        unsigned bits = reg_bits(ins->dst.width);
        uint64_t lhs = read_reg(regs, ins->dst);
        uint64_t rhs = ins->has_imm ? ins->imm : read_reg(regs, ins->src);
        unsigned shift = (unsigned)(rhs % bits);
        uint64_t res = shift ? ((lhs << shift) | (lhs >> (bits - shift))) : lhs;
        write_reg(regs, ins->dst, res);
        return 1;
    }
    case CRYPT_OP_ROR: {
        unsigned bits = reg_bits(ins->dst.width);
        uint64_t lhs = read_reg(regs, ins->dst);
        uint64_t rhs = ins->has_imm ? ins->imm : read_reg(regs, ins->src);
        unsigned shift = (unsigned)(rhs % bits);
        uint64_t res = shift ? ((lhs >> shift) | (lhs << (bits - shift))) : lhs;
        write_reg(regs, ins->dst, res);
        return 1;
    }
    case CRYPT_OP_XCHG: {
        uint64_t a = read_reg(regs, ins->dst);
        uint64_t b = read_reg(regs, ins->src);
        write_reg(regs, ins->dst, b);
        write_reg(regs, ins->src, a);
        return 1;
    }
    case CRYPT_OP_NEG: {
        uint64_t v = read_reg(regs, ins->dst);
        write_reg(regs, ins->dst, (uint64_t)(0ULL - v));
        return 1;
    }
    case CRYPT_OP_MUL: {
        uint64_t rhs = ins->has_imm ? ins->imm : read_reg(regs, ins->src);
        regs[0] = regs[0] * rhs;
        return 1;
    }
    case CRYPT_OP_DIV: {
        uint64_t rhs = ins->has_imm ? ins->imm : read_reg(regs, ins->src);
        if (rhs == 0)
            return set_error(errbuf, errbuf_size, "instruction %u: division by zero", ins->line);
        uint64_t q = regs[0] / rhs;
        uint64_t r = regs[0] % rhs;
        regs[0] = q;
        regs[2] = r;
        return 1;
    }
    case CRYPT_OP_LOOP:
        return 1;
    }
    return set_error(errbuf, errbuf_size, "instruction %u: invalid opcode", ins->line);
}

static int valid_compiled_program(const cryptProgram *program) {
    return program && program->count >= 2 && program->count <= CRYPT_MAX_LINES &&
           program->instrs[program->count - 1].op == CRYPT_OP_LOOP &&
           program->instrs[program->count - 1].imm < program->count - 1;
}

static uint64_t width_mask(unsigned width) {
    switch (width) {
    case 1: return 0xFFULL;
    case 2: return 0xFFFFULL;
    case 4: return 0xFFFFFFFFULL;
    case 8: return 0xFFFFFFFFFFFFFFFFULL;
    }
    return 0xFFFFFFFFFFFFFFFFULL;
}

/* A unit replaces only its own part of RAX. As in Hiew, the rest carries over from the
   unit before. */
static void load_unit_register(uint64_t regs[16], uint64_t unit, unsigned width) {
    regs[0] = (regs[0] & ~width_mask(width)) | unit;
}

static int exec_units(const cryptProgram *program, uint64_t regs[16], size_t *pc_io,
                      uint8_t *buf, size_t units, unsigned width,
                      char *errbuf, size_t errbuf_size) {
    size_t pc = *pc_io;
    for (size_t u = 0; u < units; ++u) {
        uint8_t *slot = buf + u * width;
        load_unit_register(regs, load_unit(slot, width), width);
        for (;;) {
            const cryptInstr *ins = &program->instrs[pc];
            if (ins->op == CRYPT_OP_LOOP) {
                store_unit(slot, width, regs[0]);
                pc = (size_t)ins->imm;
                break;
            }
            if (!exec_instr(regs, ins, errbuf, errbuf_size))
                return 0;
            pc++;
        }
    }
    *pc_io = pc;
    return 1;
}

int crypt_apply_buffer(const cryptProgram *program, uint8_t *buf, size_t length,
                       unsigned width, char *errbuf, size_t errbuf_size) {
    if (!program || (length > 0 && !buf))
        return set_error(errbuf, errbuf_size, "invalid arguments");
    if (width != 1 && width != 2 && width != 4 && width != 8)
        return set_error(errbuf, errbuf_size, "invalid unit width %u (must be 1, 2, 4, or 8)",
                         width);
    if (!valid_compiled_program(program))
        return set_error(errbuf, errbuf_size, "invalid crypt program");

    uint64_t regs[16] = {0};
    size_t pc = 0;
    return exec_units(program, regs, &pc, buf, length / width, width, errbuf, errbuf_size);
}

int crypt_apply_range(const cryptProgram *program, size_t offset, size_t length,
                      unsigned width, char *errbuf, size_t errbuf_size) {
    if (!program)
        return set_error(errbuf, errbuf_size, "invalid arguments");
    if (width != 1 && width != 2 && width != 4 && width != 8)
        return set_error(errbuf, errbuf_size, "invalid unit width %u (must be 1, 2, 4, or 8)",
                         width);
    if (!valid_compiled_program(program))
        return set_error(errbuf, errbuf_size, "invalid crypt program");
    if (!byte_span(global_cfg.num_bytes, offset, length))
        return set_error(errbuf, errbuf_size, "range at 0x%zx (%zu bytes) exceeds file size 0x%zx",
                         offset, length, global_cfg.num_bytes);
    size_t effective_len = (length / width) * width;
    if (effective_len == 0)
        return 1;

    size_t chunk_cap = effective_len < CRYPT_RANGE_CHUNK ? effective_len : CRYPT_RANGE_CHUNK;
    uint8_t *buf = malloc(chunk_cap);
    if (!buf)
        return set_error(errbuf, errbuf_size, "out of memory");

    uint64_t regs[16] = {0};
    size_t pc = 0;
    size_t done = 0;
    int ok = 1;
    hex_edit_group_begin();
    while (done < effective_len) {
        size_t rem = effective_len - done;
        size_t chunk = rem < chunk_cap ? rem : chunk_cap;
        if (!file_read(offset + done, buf, chunk)) {
            set_error(errbuf, errbuf_size, "cannot read range at 0x%zx", offset + done);
            ok = 0;
            break;
        }
        if (!exec_units(program, regs, &pc, buf, chunk / width, width, errbuf, errbuf_size)) {
            ok = 0;
            break;
        }
        hexPatch patch = {offset + done, buf, chunk};
        if (!hex_edit_patch(&patch, 1)) {
            set_error(errbuf, errbuf_size, "%s", global_cfg.statusmsg);
            ok = 0;
            break;
        }
        done += chunk;
    }
    hex_edit_group_end(ok);
    free(buf);
    return ok;
}

int crypt_xor_bytes(uint8_t *buf, size_t length, const uint8_t *key, size_t key_len) {
    if (!key || key_len == 0 || (length > 0 && !buf))
        return 0;
    for (size_t i = 0; i < length; ++i)
        buf[i] ^= key[i % key_len];
    return 1;
}

int crypt_xor_range(size_t offset, size_t length, const uint8_t *key, size_t key_len,
                    char *errbuf, size_t errbuf_size) {
    if (!key || key_len == 0)
        return set_error(errbuf, errbuf_size, "empty XOR key");
    if (!byte_span(global_cfg.num_bytes, offset, length))
        return set_error(errbuf, errbuf_size, "range at 0x%zx (%zu bytes) exceeds file size 0x%zx",
                         offset, length, global_cfg.num_bytes);
    if (length == 0)
        return 1;

    uint8_t *buf = malloc(length);
    if (!buf)
        return set_error(errbuf, errbuf_size, "out of memory");

    int ok = 0;
    if (!file_read(offset, buf, length)) {
        set_error(errbuf, errbuf_size, "cannot read range at 0x%zx", offset);
    } else {
        crypt_xor_bytes(buf, length, key, key_len);
        hexPatch patch = {offset, buf, length};
        if (!hex_edit_patch(&patch, 1))
            set_error(errbuf, errbuf_size, "%s", global_cfg.statusmsg);
        else
            ok = 1;
    }

    free(buf);
    return ok;
}

/* --- Interactive Crypt Viewer (Ctrl-F7 / Alt-F3 while editing) --- */

enum {
    CRYPT_PROMPT_NONE = 0,
    CRYPT_PROMPT_SAVE = 1,
    CRYPT_PROMPT_LOAD = 2,
};

static int viewer_open;
static char prog_lines[CRYPT_MAX_LINES][CRYPT_LINE_MAX];
static size_t prog_line_count;
static size_t cur_line;
static unsigned prog_width;
static int file_prompt;
static char file_path[CRYPT_PATH_MAX];
static size_t file_path_len;

static int trace_active;
static cryptProgram trace_prog;
static uint64_t trace_regs[16];
static uint64_t trace_loop_count;
static size_t trace_pc;
static size_t trace_offset;

static void ensure_viewer_defaults(void) {
    if (prog_line_count == 0 || prog_line_count > CRYPT_MAX_LINES) {
        memset(prog_lines, 0, sizeof(prog_lines));
        prog_line_count = 1;
        cur_line = 0;
    }
    if (cur_line >= prog_line_count)
        cur_line = prog_line_count - 1;
    if (prog_width != 1 && prog_width != 2 && prog_width != 4 && prog_width != 8)
        prog_width = 1;
}

void crypt_viewer_reset(void) {
    viewer_open = 0;
    memset(prog_lines, 0, sizeof(prog_lines));
    prog_line_count = 1;
    cur_line = 0;
    prog_width = 1;
    file_prompt = CRYPT_PROMPT_NONE;
    file_path[0] = '\0';
    file_path_len = 0;
    trace_active = 0;
    memset(&trace_prog, 0, sizeof(trace_prog));
    memset(trace_regs, 0, sizeof(trace_regs));
    trace_loop_count = 0;
    trace_pc = 0;
    trace_offset = 0;
}

int crypt_viewer_is_open(void) {
    if (viewer_open && !global_cfg.editing) {
        viewer_open = 0;
        file_prompt = CRYPT_PROMPT_NONE;
        trace_active = 0;
    }
    return viewer_open;
}

void crypt_viewer_open(void) {
    ensure_viewer_defaults();
    if (!global_cfg.editing) {
        editor_set_status_message("Press F3 to enter edit mode before Crypt");
        return;
    }
    if (!hex_edit_check_file())
        return;
    viewer_open = 1;
    file_prompt = CRYPT_PROMPT_NONE;
    trace_active = 0;
    global_cfg.edit_nibble = 0;
    global_cfg.statusmsg[0] = '\0';
}

void crypt_viewer_close(void) {
    viewer_open = 0;
    file_prompt = CRYPT_PROMPT_NONE;
    trace_active = 0;
}

static int has_nonempty_program(void) {
    for (size_t i = 0; i < prog_line_count; ++i) {
        const char *s = prog_lines[i];
        size_t n = strlen(s);
        const char *semi = memchr(s, ';', n);
        if (semi)
            n = (size_t)(semi - s);
        trim_span(&s, &n);
        if (n > 0)
            return 1;
    }
    return 0;
}

static size_t join_program_lines(char *out, size_t out_size) {
    size_t pos = 0;
    for (size_t i = 0; i < prog_line_count; ++i) {
        size_t len = strlen(prog_lines[i]);
        if (pos + len + 2 > out_size)
            break;
        memcpy(out + pos, prog_lines[i], len);
        pos += len;
        out[pos++] = '\n';
    }
    if (out_size > 0)
        out[pos] = '\0';
    return pos;
}

static int compile_editor_program(cryptProgram *out, char *errbuf, size_t errbuf_size) {
    char joined[CRYPT_MAX_LINES * CRYPT_LINE_MAX + 1];
    size_t joined_len = join_program_lines(joined, sizeof(joined));
    return crypt_compile(joined, joined_len, out, errbuf, errbuf_size);
}

static int run_editor_program(const cryptProgram *prog, int close_on_success) {
    if (!global_cfg.editing) {
        editor_set_status_message("Press F3 to enter edit mode before Crypt");
        return 0;
    }
    if (!hex_edit_check_file())
        return 0;

    size_t bstart = 0, bend = 0;
    size_t offset = 0, length = 0;
    if (block_bounds(&bstart, &bend)) {
        offset = bstart;
        length = bend - bstart + 1;
        if (length < prog_width) {
            editor_set_status_message("Marked block (%zu byte%s) is smaller than unit width %u",
                                      length, length == 1 ? "" : "s", prog_width);
            return 0;
        }
    } else {
        if (global_cfg.cur_byte > global_cfg.num_bytes ||
            global_cfg.num_bytes - global_cfg.cur_byte < prog_width) {
            editor_set_status_message("Mark a block or position cursor within unit width");
            return 0;
        }
        offset = global_cfg.cur_byte;
        length = prog_width;
    }

    char err[192] = {0};
    if (!crypt_apply_range(prog, offset, length, prog_width, err, sizeof(err))) {
        editor_set_status_message("Crypt error: %s", err);
        return 0;
    }

    size_t transformed = (length / prog_width) * prog_width;
    if (close_on_success)
        crypt_viewer_close();
    global_cfg.edit_nibble = 0;
    editor_set_status_message("Crypt: transformed %zu byte%s (width %u; F9 save, Ctrl-U undo)",
                              transformed, transformed == 1 ? "" : "s", prog_width);
    return 1;
}

int crypt_viewer_run_or_open(void) {
    ensure_viewer_defaults();
    if (!global_cfg.editing) {
        editor_set_status_message("Press F3 to enter edit mode before Crypt");
        return 0;
    }
    if (!hex_edit_check_file())
        return 0;
    if (has_nonempty_program()) {
        cryptProgram prog;
        char err[192] = {0};
        if (compile_editor_program(&prog, err, sizeof(err)))
            return run_editor_program(&prog, 1);
        crypt_viewer_open();
        editor_set_status_message("Crypt error: %s", err);
        return 0;
    }
    crypt_viewer_open();
    return 0;
}

static size_t trace_initial_offset(void) {
    size_t bstart = 0, bend = 0;
    if (block_bounds(&bstart, &bend))
        return bstart;
    return global_cfg.cur_byte;
}

static uint64_t read_trace_unit_at(size_t offset) {
    uint8_t unit[8] = {0};
    if (offset < global_cfg.num_bytes) {
        size_t avail = global_cfg.num_bytes - offset;
        if (avail > prog_width)
            avail = prog_width;
        if (avail > 0)
            (void)file_read(offset, unit, avail);
    }
    return load_unit(unit, prog_width);
}

static int trace_init(void) {
    char err[192] = {0};
    if (!compile_editor_program(&trace_prog, err, sizeof(err))) {
        trace_active = 0;
        editor_set_status_message("Crypt error: %s", err);
        return 0;
    }
    memset(trace_regs, 0, sizeof(trace_regs));
    trace_offset = trace_initial_offset();
    load_unit_register(trace_regs, read_trace_unit_at(trace_offset), prog_width);
    trace_pc = 0;
    trace_loop_count = 0;
    trace_active = 1;
    if (trace_prog.count > 0 && trace_prog.instrs[0].src_line > 0 &&
        trace_prog.instrs[0].src_line <= prog_line_count)
        cur_line = (size_t)(trace_prog.instrs[0].src_line - 1);
    return 1;
}

static void trace_reset_cmd(void) {
    if (!trace_init())
        return;
    editor_set_status_message("Trace reset @0x%zx: RAX=0x%0*" PRIx64 " (F8 step)",
                              trace_offset, (int)(prog_width * 2u), trace_regs[0]);
}

static void trace_step_cmd(void) {
    if (!trace_active && !trace_init())
        return;
    if (trace_pc >= trace_prog.count)
        trace_pc = 0;

    const cryptInstr *ins = &trace_prog.instrs[trace_pc];
    if (ins->op == CRYPT_OP_LOOP) {
        uint64_t out_unit = trace_regs[0] & width_mask(prog_width);
        size_t finished_off = trace_offset;
        size_t bstart = 0, bend = 0;
        if (block_bounds(&bstart, &bend)) {
            size_t next = trace_offset + prog_width;
            trace_offset = (next <= bend && bend - next + 1 >= prog_width) ? next : bstart;
        }
        load_unit_register(trace_regs, read_trace_unit_at(trace_offset), prog_width);
        trace_pc = (size_t)ins->imm;
        trace_loop_count++;
        if (trace_pc < trace_prog.count && trace_prog.instrs[trace_pc].src_line > 0 &&
            trace_prog.instrs[trace_pc].src_line <= prog_line_count)
            cur_line = (size_t)(trace_prog.instrs[trace_pc].src_line - 1);
        editor_set_status_message("Trace LOOP: @0x%zx -> 0x%0*" PRIx64 " (next @0x%zx, line %u)",
                                  finished_off, (int)(prog_width * 2u), out_unit,
                                  trace_offset, trace_prog.instrs[trace_pc].line);
        return;
    }

    char err[192] = {0};
    if (!exec_instr(trace_regs, ins, err, sizeof(err))) {
        editor_set_status_message("Trace error: %s", err);
        return;
    }
    unsigned ran_line = ins->line;
    trace_pc++;
    trace_loop_count++;
    if (trace_pc < trace_prog.count && trace_prog.instrs[trace_pc].src_line > 0 &&
        trace_prog.instrs[trace_pc].src_line <= prog_line_count)
        cur_line = (size_t)(trace_prog.instrs[trace_pc].src_line - 1);
    editor_set_status_message("Trace #%u -> RAX=0x%016" PRIx64 " RDX=0x%016" PRIx64,
                              ran_line, trace_regs[0], trace_regs[2]);
}

/* Drop the "12." that a listing puts before an instruction. */
static void skip_line_number(const char **text, size_t *length) {
    size_t digits = 0;
    while (digits < *length && isdigit((unsigned char)(*text)[digits]))
        digits++;
    if (!digits || digits == *length || (*text)[digits] != '.')
        return;
    *text += digits + 1;
    *length -= digits + 1;
    trim_span(text, length);
}

static void save_cry_file(const char *raw_path) {
    const char *s = raw_path;
    size_t n = strlen(raw_path);
    trim_span(&s, &n);
    if (n == 0 || n >= CRYPT_PATH_MAX) {
        editor_set_status_message("Enter a .cry file path");
        return;
    }
    if (!has_nonempty_program()) {
        editor_set_status_message("Crypt program is empty");
        return;
    }
    char path[CRYPT_PATH_MAX];
    memcpy(path, s, n);
    path[n] = '\0';

    if (file_is_open_file(path)) {
        editor_set_status_message("Refusing to overwrite open file");
        return;
    }

    FILE *fp = fopen(path, "wb");
    if (!fp) {
        editor_set_status_message("Cannot write '%s': %s", path, strerror(errno));
        return;
    }

    /* Hiew refuses other headers, numbered lines and comment lines, limits the length of
       the others, and reads nothing from a file without CRLF. */
    int write_ok = fprintf(fp, "[HiewCrypt 7.40]\r\n") >= 0;
    int left_out = 0;
    for (size_t i = 0; i < prog_line_count && write_ok; ++i) {
        const char *ls = prog_lines[i];
        const char *comment = strchr(ls, ';');
        size_t ln = comment ? (size_t)(comment - ls) : strlen(ls);
        left_out |= comment != NULL;
        trim_span(&ls, &ln);
        skip_line_number(&ls, &ln);
        if (ln > 0 && ls[0] != '[')
            write_ok = fprintf(fp, "%.*s\r\n", (int)ln, ls) >= 0;
    }

    if (fflush(fp) != 0 || ferror(fp))
        write_ok = 0;
    int saved_errno = errno;
    if (fclose(fp) != 0) {
        if (!saved_errno)
            saved_errno = errno;
        write_ok = 0;
    }
    if (!write_ok) {
        editor_set_status_message("Cannot write '%s': %s", path,
                                  saved_errno ? strerror(saved_errno) : "I/O error");
        return;
    }

    file_prompt = CRYPT_PROMPT_NONE;
    editor_set_status_message("Saved Crypt program to %s%s", path,
                              left_out ? " without its comments" : "");
}

static void load_cry_file(const char *raw_path) {
    const char *s = raw_path;
    size_t n = strlen(raw_path);
    trim_span(&s, &n);
    if (n == 0 || n >= CRYPT_PATH_MAX) {
        editor_set_status_message("Enter a .cry file path");
        return;
    }
    char path[CRYPT_PATH_MAX];
    memcpy(path, s, n);
    path[n] = '\0';

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        editor_set_status_message("Crypt load error: cannot open '%s': %s",
                                  path, strerror(errno));
        return;
    }
    char *buf = malloc(CRYPT_FILE_MAX + 1);
    if (!buf) {
        fclose(fp);
        editor_set_status_message("Out of memory");
        return;
    }
    size_t nread = fread(buf, 1, CRYPT_FILE_MAX + 1, fp);
    int read_err = ferror(fp);
    fclose(fp);
    if (read_err || nread > CRYPT_FILE_MAX) {
        free(buf);
        editor_set_status_message(read_err ? "Cannot read '%s'" : "'%s' exceeds script limit",
                                  path);
        return;
    }

    cryptProgram loaded;
    char err[192] = {0};
    if (!crypt_compile(buf, nread, &loaded, err, sizeof(err))) {
        free(buf);
        editor_set_status_message("Crypt load error: %s", err);
        return;
    }

    memset(prog_lines, 0, sizeof(prog_lines));
    size_t count = 0;
    size_t pos = 0;
    while (pos < nread && count < CRYPT_MAX_LINES) {
        size_t start = pos;
        while (pos < nread && buf[pos] != '\n')
            pos++;
        size_t len = pos - start;
        if (pos < nread && buf[pos] == '\n')
            pos++;

        const char *ls = buf + start;
        const char *semi = memchr(ls, ';', len);
        size_t code_len = semi ? (size_t)(semi - ls) : len;
        trim_span(&ls, &code_len);
        if (code_len == 0 || ls[0] == '[')
            continue;

        skip_line_number(&ls, &code_len);
        if (code_len == 0)
            continue;
        if (code_len > CRYPT_LINE_EDIT_MAX)
            code_len = CRYPT_LINE_EDIT_MAX;
        memcpy(prog_lines[count], ls, code_len);
        prog_lines[count][code_len] = '\0';
        count++;
    }
    free(buf);

    prog_line_count = count > 0 ? count : 1;
    cur_line = 0;
    trace_active = 0;
    file_prompt = CRYPT_PROMPT_NONE;
    editor_set_status_message("Loaded %zu Crypt instruction%s from %s",
                              loaded.count, loaded.count == 1 ? "" : "s", path);
}

static void handle_file_prompt_key(int key) {
    if (key == '\x1b') {
        file_prompt = CRYPT_PROMPT_NONE;
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == '\r' || key == '\n') {
        if (file_prompt == CRYPT_PROMPT_SAVE)
            save_cry_file(file_path);
        else
            load_cry_file(file_path);
        return;
    }
    int r = editor_prompt_key(file_path, &file_path_len, sizeof(file_path), key);
    if (r < 0)
        editor_set_status_message("Path too long; Backspace to correct");
    else if (r > 0)
        global_cfg.statusmsg[0] = '\0';
}

static void remove_prog_line(size_t idx) {
    if (prog_line_count <= 1 || idx >= prog_line_count)
        return;
    if (idx + 1 < prog_line_count) {
        memmove(&prog_lines[idx], &prog_lines[idx + 1],
                (prog_line_count - idx - 1) * sizeof(prog_lines[0]));
    }
    prog_lines[prog_line_count - 1][0] = '\0';
    prog_line_count--;
}

void crypt_viewer_keypress(int key) {
    ensure_viewer_defaults();
    if (file_prompt != CRYPT_PROMPT_NONE) {
        handle_file_prompt_key(key);
        return;
    }

    switch (key) {
    case '\x1b':
    case F10_KEY:
        crypt_viewer_close();
        global_cfg.statusmsg[0] = '\0';
        return;
    case '\t':
        prog_width = prog_width == 1 ? 2 : prog_width == 2 ? 4 : prog_width == 4 ? 8 : 1;
        trace_active = 0;
        global_cfg.statusmsg[0] = '\0';
        return;
    case SHIFT_TAB:
        prog_width = prog_width == 1 ? 8 : prog_width == 8 ? 4 : prog_width == 4 ? 2 : 1;
        trace_active = 0;
        global_cfg.statusmsg[0] = '\0';
        return;
    case ARROW_UP:
        if (cur_line > 0)
            cur_line--;
        return;
    case ARROW_DOWN:
        if (cur_line + 1 < prog_line_count)
            cur_line++;
        return;
    case HOME_KEY:
    case PAGE_UP:
    case CTRL_HOME:
        cur_line = 0;
        return;
    case END_KEY:
    case PAGE_DOWN:
    case CTRL_END:
        cur_line = prog_line_count - 1;
        return;
    case '\r':
    case '\n':
        if (prog_line_count >= CRYPT_MAX_LINES) {
            editor_set_status_message("Crypt program limit is %d lines", CRYPT_MAX_LINES);
            return;
        }
        if (cur_line + 1 < prog_line_count) {
            memmove(&prog_lines[cur_line + 2], &prog_lines[cur_line + 1],
                    (prog_line_count - cur_line - 1) * sizeof(prog_lines[0]));
        }
        cur_line++;
        prog_lines[cur_line][0] = '\0';
        prog_line_count++;
        trace_active = 0;
        global_cfg.statusmsg[0] = '\0';
        return;
    case 127:
    case CTRL_KEY('h'): {
        size_t len = strlen(prog_lines[cur_line]);
        if (len > 0) {
            prog_lines[cur_line][len - 1] = '\0';
            trace_active = 0;
            global_cfg.statusmsg[0] = '\0';
        } else if (prog_line_count > 1) {
            size_t del = cur_line;
            remove_prog_line(del);
            if (del > 0)
                cur_line = del - 1;
            else
                cur_line = 0;
            trace_active = 0;
            global_cfg.statusmsg[0] = '\0';
        }
        return;
    }
    case CTRL_KEY('u'):
        prog_lines[cur_line][0] = '\0';
        trace_active = 0;
        global_cfg.statusmsg[0] = '\0';
        return;
    case DEL_KEY:
        if (prog_lines[cur_line][0] != '\0') {
            prog_lines[cur_line][0] = '\0';
        } else if (prog_line_count > 1) {
            remove_prog_line(cur_line);
            if (cur_line >= prog_line_count)
                cur_line = prog_line_count - 1;
        }
        trace_active = 0;
        global_cfg.statusmsg[0] = '\0';
        return;
    case F7_KEY:
    case ALT_F3:
    case F9_KEY: {
        cryptProgram prog;
        char err[192] = {0};
        if (!compile_editor_program(&prog, err, sizeof(err))) {
            editor_set_status_message("Crypt error: %s", err);
            return;
        }
        (void)run_editor_program(&prog, 1);
        return;
    }
    case F5_KEY:
        trace_reset_cmd();
        return;
    case F8_KEY:
        trace_step_cmd();
        return;
    case F2_KEY:
        file_prompt = CRYPT_PROMPT_SAVE;
        global_cfg.statusmsg[0] = '\0';
        return;
    case F3_KEY:
    case CTRL_F2:
        file_prompt = CRYPT_PROMPT_LOAD;
        global_cfg.statusmsg[0] = '\0';
        return;
    default:
        break;
    }

    if (key >= 32 && key < 127) {
        size_t len = strlen(prog_lines[cur_line]);
        if (len >= CRYPT_LINE_EDIT_MAX) {
            editor_set_status_message("Instruction line too long; Backspace to correct");
            return;
        }
        prog_lines[cur_line][len] = (char)key;
        prog_lines[cur_line][len + 1] = '\0';
        trace_active = 0;
        global_cfg.statusmsg[0] = '\0';
    }
}

static const char *width_label(unsigned width) {
    switch (width) {
    case 1: return "Byte";
    case 2: return "Word";
    case 4: return "Dword";
    case 8: return "Qword";
    }
    return "Byte";
}

static void append_crypt_clipped(append_buffer *ab, const char *text, size_t len,
                                 size_t width, int mark_trunc) {
    size_t count = len < width ? len : width;
    for (size_t i = 0; i < count; ++i) {
        char ch = mark_trunc && len > width && i + 1 == width
            ? '~' : xlat_printable_byte((uint8_t)text[i]);
        append_to_buffer(ab, &ch, 1);
    }
}

static size_t crypt_footer_rows(size_t screenrows) {
    if (screenrows >= 12)
        return 7;
    if (screenrows >= 6)
        return 3;
    return 0;
}

void crypt_viewer_draw(append_buffer *ab) {
    ensure_viewer_defaults();
    if (file_prompt != CRYPT_PROMPT_NONE) {
        const char *title = file_prompt == CRYPT_PROMPT_SAVE
            ? "Save Crypt program (.cry)" : "Load Crypt program (.cry)";
        const char *help = file_prompt == CRYPT_PROMPT_SAVE
            ? "Enter path to save Hiew .cry script | Esc back"
            : "Enter path to load Hiew .cry script | Esc back";
        editor_draw_prompt(ab, title, file_path, file_path_len, help);
        return;
    }

    size_t rows = global_cfg.screenrows;
    size_t cols = global_cfg.screencols;
    if (!rows)
        return;

    size_t footer = crypt_footer_rows(rows);
    size_t list_rows = rows > 1 + footer ? rows - 1 - footer : 1;
    size_t first_line = cur_line >= list_rows ? cur_line - list_rows + 1 : 0;

    /* Row 0: title bar */
    append_to_buffer(ab, "\x1b[K", 3);
    {
        char scope[96];
        size_t bstart = 0, bend = 0;
        if (block_bounds(&bstart, &bend)) {
            snprintf(scope, sizeof(scope), "BLK 0x%zx..0x%zx (%zuB)",
                     bstart, bend, bend - bstart + 1);
        } else {
            snprintf(scope, sizeof(scope), "cursor 0x%zx", global_cfg.cur_byte);
        }
        char title[256];
        if (cols >= 52) {
            snprintf(title, sizeof(title), "Crypt Editor [width=%u %s, %s] line %zu/%zu",
                     prog_width, width_label(prog_width), scope,
                     cur_line + 1, prog_line_count);
        } else {
            snprintf(title, sizeof(title), "Crypt [%uB] %zu/%zu",
                     prog_width, cur_line + 1, prog_line_count);
        }
        append_crypt_clipped(ab, title, strlen(title), cols, 1);
    }
    append_to_buffer(ab, "\r\n", 2);

    /* Program editor rows */
    for (size_t i = 0; i < list_rows; ++i) {
        append_to_buffer(ab, "\x1b[K", 3);
        size_t idx = first_line + i;
        if (idx < prog_line_count) {
            int is_trace = trace_active && trace_pc < trace_prog.count &&
                           trace_prog.instrs[trace_pc].src_line == (unsigned)(idx + 1);
            char prefix[32];
            snprintf(prefix, sizeof(prefix), "%s%2zu. ", is_trace ? "=>" : "  ", idx + 1);
            size_t prefix_len = strlen(prefix);
            size_t pref_cols = prefix_len < cols ? prefix_len : cols;
            size_t room = cols > pref_cols ? cols - pref_cols : 0;

            const char *text = prog_lines[idx];
            size_t text_len = strlen(text);
            size_t start = (idx == cur_line && text_len > room && room > 0)
                ? text_len - room : 0;

            if (idx == cur_line)
                append_to_buffer(ab, "\x1b[7m", 4);
            append_crypt_clipped(ab, prefix, prefix_len, pref_cols, 0);
            if (room > 0)
                append_crypt_clipped(ab, text + start, text_len - start, room,
                                     idx != cur_line);
            if (idx == cur_line)
                append_to_buffer(ab, "\x1b[m", 3);
        } else if (cols > 0) {
            append_to_buffer(ab, "~", 1);
        }
        append_to_buffer(ab, "\r\n", 2);
    }

    /* Register trace summary rows */
    if (footer > 0) {
        char hdr[192];
        if (trace_active) {
            unsigned next_ln = trace_pc < trace_prog.count
                ? trace_prog.instrs[trace_pc].line : 0;
            snprintf(hdr, sizeof(hdr),
                     "--- Trace @0x%zx [steps=%" PRIu64 ", next=#%u] (F8 step, F5 reset) ---",
                     trace_offset, trace_loop_count, next_ln);
        } else {
            snprintf(hdr, sizeof(hdr),
                     "--- Registers (F8 trace/step, F5 reset, Tab width, F7 run) ---");
        }
        append_to_buffer(ab, "\x1b[K", 3);
        append_crypt_clipped(ab, hdr, strlen(hdr), cols, 1);
        append_to_buffer(ab, "\r\n", 2);

        /* Reg indices in x86 order: 0=RAX,1=RCX,2=RDX,3=RBX,4=RSP,5=RBP,6=RSI,7=RDI,8..15=R8..R15 */
        if (footer == 7) {
            char rlines[6][96];
            snprintf(rlines[0], sizeof(rlines[0]),
                     "RAX=%016" PRIx64 " RBX=%016" PRIx64 " RCX=%016" PRIx64,
                     trace_regs[0], trace_regs[3], trace_regs[1]);
            snprintf(rlines[1], sizeof(rlines[1]),
                     "RDX=%016" PRIx64 " RSI=%016" PRIx64 " RDI=%016" PRIx64,
                     trace_regs[2], trace_regs[6], trace_regs[7]);
            snprintf(rlines[2], sizeof(rlines[2]),
                     "RBP=%016" PRIx64 " RSP=%016" PRIx64 " R8 =%016" PRIx64,
                     trace_regs[5], trace_regs[4], trace_regs[8]);
            snprintf(rlines[3], sizeof(rlines[3]),
                     "R9 =%016" PRIx64 " R10=%016" PRIx64 " R11=%016" PRIx64,
                     trace_regs[9], trace_regs[10], trace_regs[11]);
            snprintf(rlines[4], sizeof(rlines[4]),
                     "R12=%016" PRIx64 " R13=%016" PRIx64 " R14=%016" PRIx64,
                     trace_regs[12], trace_regs[13], trace_regs[14]);
            snprintf(rlines[5], sizeof(rlines[5]),
                     "R15=%016" PRIx64,
                     trace_regs[15]);
            for (size_t r = 0; r < 6; ++r) {
                append_to_buffer(ab, "\x1b[K", 3);
                append_crypt_clipped(ab, rlines[r], strlen(rlines[r]), cols, 1);
                append_to_buffer(ab, "\r\n", 2);
            }
        } else {
            char rlines[2][128];
            snprintf(rlines[0], sizeof(rlines[0]),
                     "RAX=%08" PRIx32 " RBX=%08" PRIx32 " RCX=%08" PRIx32 " RDX=%08" PRIx32,
                     (uint32_t)trace_regs[0], (uint32_t)trace_regs[3],
                     (uint32_t)trace_regs[1], (uint32_t)trace_regs[2]);
            snprintf(rlines[1], sizeof(rlines[1]),
                     "RSI=%08" PRIx32 " RDI=%08" PRIx32 " RBP=%08" PRIx32 " RSP=%08" PRIx32,
                     (uint32_t)trace_regs[6], (uint32_t)trace_regs[7],
                     (uint32_t)trace_regs[5], (uint32_t)trace_regs[4]);
            for (size_t r = 0; r < 2; ++r) {
                append_to_buffer(ab, "\x1b[K", 3);
                append_crypt_clipped(ab, rlines[r], strlen(rlines[r]), cols, 1);
                append_to_buffer(ab, "\r\n", 2);
            }
        }
    }
}

void crypt_viewer_place_cursor(append_buffer *ab) {
    ensure_viewer_defaults();
    size_t rows = global_cfg.screenrows;
    size_t cols = global_cfg.screencols;
    if (!rows || !cols)
        return;

    size_t row = 1;
    size_t col = 1;
    if (file_prompt != CRYPT_PROMPT_NONE) {
        row = rows >= 2 ? 2 : 1;
        col = file_path_len + 3;
        if (col > cols)
            col = cols;
    } else {
        size_t footer = crypt_footer_rows(rows);
        size_t list_rows = rows > 1 + footer ? rows - 1 - footer : 1;
        size_t first_line = cur_line >= list_rows ? cur_line - list_rows + 1 : 0;
        row = (cur_line - first_line) + 2;
        if (row > rows)
            row = rows;
        size_t pref_cols = 6 < cols ? 6 : cols;
        size_t room = cols > pref_cols ? cols - pref_cols : 0;
        size_t text_len = strlen(prog_lines[cur_line]);
        size_t vis_len = text_len > room ? room : text_len;
        col = pref_cols + vis_len + 1;
        if (col > cols)
            col = cols;
    }
    char seq[64];
    int len = snprintf(seq, sizeof(seq), "\x1b[%zu;%zuH\x1b[?25h", row, col);
    if (len > 0)
        append_to_buffer(ab, seq, (size_t)len);
}

const char *crypt_viewer_message(void) {
    if (file_prompt != CRYPT_PROMPT_NONE) {
        return global_cfg.screencols < 48
            ? "Enter confirm | ^U clear | Esc back"
            : "Enter confirm | Backspace edit | Ctrl-U clear | Esc back";
    }
    if (global_cfg.screencols < 48)
        return "F7 run F8 step Tab width Esc close";
    if (global_cfg.screencols < 80)
        return "F7 run | F8 step | F5 reset | Tab width | F2 save | F3 load | Esc";
    return "F7 run | F8 step | F5 reset | Tab width | Enter line | F2 save | F3 load | Esc";
}
