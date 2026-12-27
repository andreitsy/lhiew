#include "lhiew/types.h"
#include "lhiew/crypt.h"
#include "byte_reader.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <string.h>

#define CRYPT_FILE_MAX (64u * 1024u)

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
        /* Standard x86-64: writing a 32-bit GPR zero-extends to 64 bits. */
        regs[reg.index] = value & 0xFFFFFFFFULL;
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

int crypt_apply_buffer(const cryptProgram *program, uint8_t *buf, size_t length,
                       unsigned width, char *errbuf, size_t errbuf_size) {
    if (!program || (length > 0 && !buf))
        return set_error(errbuf, errbuf_size, "invalid arguments");
    if (width != 1 && width != 2 && width != 4 && width != 8)
        return set_error(errbuf, errbuf_size, "invalid unit width %u (must be 1, 2, 4, or 8)",
                         width);
    if (program->count < 2 || program->count > CRYPT_MAX_LINES ||
        program->instrs[program->count - 1].op != CRYPT_OP_LOOP ||
        program->instrs[program->count - 1].imm >= program->count - 1)
        return set_error(errbuf, errbuf_size, "invalid crypt program");

    uint64_t regs[16] = {0};
    size_t units = length / width;
    size_t pc = 0;

    for (size_t u = 0; u < units; ++u) {
        uint8_t *slot = buf + u * width;
        regs[0] = load_unit(slot, width);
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
    return 1;
}

int crypt_apply_range(const cryptProgram *program, size_t offset, size_t length,
                      unsigned width, char *errbuf, size_t errbuf_size) {
    if (!program)
        return set_error(errbuf, errbuf_size, "invalid arguments");
    if (width != 1 && width != 2 && width != 4 && width != 8)
        return set_error(errbuf, errbuf_size, "invalid unit width %u (must be 1, 2, 4, or 8)",
                         width);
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
    } else if (crypt_apply_buffer(program, buf, length, width, errbuf, errbuf_size)) {
        hexPatch patch = {offset, buf, length};
        if (!hex_edit_patch(&patch, 1))
            set_error(errbuf, errbuf_size, "%s", global_cfg.statusmsg);
        else
            ok = 1;
    }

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
