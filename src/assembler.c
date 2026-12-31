#include "lhiew/types.h"
#include "lhiew/assembler.h"
#include "lhiew/addressing.h"
#include "lhiew/architecture.h"
#include "lhiew/disassembler.h"
#include "lhiew/editor.h"
#include "lhiew/hex_edit.h"
#include "lhiew/input.h"
#include "lhiew/names.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Zydis/Zydis.h"

#define ASM_MAX_DEPTH 64

typedef struct asmParser {
    const assemblerContext *ctx;
    ZydisMachineMode        machine_mode;
    const char             *pos;
    unsigned                depth;
    int                     local_address;     /* Set after reading a ".401000" address. */
    int                     failed;
    char                   *error;
    size_t                  error_size;
} asmParser;

typedef struct memExpr {
    ZydisRegister base;
    ZydisRegister index;
    uint8_t       scale;
    int64_t       disp;
} memExpr;

static void set_error(asmParser *p, const char *msg) {
    if (p->failed)
        return;
    p->failed = 1;
    if (p->error && p->error_size)
        snprintf(p->error, p->error_size, "%s", msg);
}

static void skip_spaces(asmParser *p) {
    while (*p->pos == ' ' || *p->pos == '\t' || *p->pos == '\r' || *p->pos == '\n')
        p->pos++;
}

static int at_end(const asmParser *p) {
    return *p->pos == '\0' || *p->pos == ';';
}

static int is_alpha_ascii(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static int is_digit_ascii(unsigned char c) {
    return c >= '0' && c <= '9';
}

static int is_alnum_ascii(unsigned char c) {
    return is_alpha_ascii(c) || is_digit_ascii(c) || c == '_';
}

static int is_symbol_char(unsigned char c) {
    return is_alnum_ascii(c) || c == '$' || c == '.' || c == '@';
}

static int hex_digit_val(unsigned char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static char lower_ascii(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static int iequals_n(const char *a, size_t len, const char *lit) {
    size_t lit_len = strlen(lit);
    if (len != lit_len)
        return 0;
    for (size_t i = 0; i < len; ++i) {
        if (lower_ascii(a[i]) != lower_ascii(lit[i]))
            return 0;
    }
    return 1;
}

static ZydisMachineMode to_zydis_mode(disassemblerMode mode) {
    switch (mode) {
        case REAL:                return ZYDIS_MACHINE_MODE_REAL_16;
        case MODE_LONG_COMPAT_16: return ZYDIS_MACHINE_MODE_LONG_COMPAT_16;
        case MODE_LONG_COMPAT_32: return ZYDIS_MACHINE_MODE_LONG_COMPAT_32;
        case MODE_LONG_COMPAT_64: return ZYDIS_MACHINE_MODE_LONG_64;
        default:                  return ZYDIS_MACHINE_MODE_LONG_COMPAT_32;
    }
}

static ZydisStackWidth to_zydis_stack_width(disassemblerMode mode) {
    switch (mode) {
        case REAL:
        case MODE_LONG_COMPAT_16: return ZYDIS_STACK_WIDTH_16;
        case MODE_LONG_COMPAT_32: return ZYDIS_STACK_WIDTH_32;
        case MODE_LONG_COMPAT_64: return ZYDIS_STACK_WIDTH_64;
        default:                  return ZYDIS_STACK_WIDTH_32;
    }
}

static uint16_t mode_width_bytes(ZydisMachineMode mode) {
    switch (mode) {
        case ZYDIS_MACHINE_MODE_REAL_16:
        case ZYDIS_MACHINE_MODE_LONG_COMPAT_16:
        case ZYDIS_MACHINE_MODE_LEGACY_16:
            return 2;
        case ZYDIS_MACHINE_MODE_LONG_64:
            return 8;
        default:
            return 4;
    }
}

/* --- Bookmark and symbol resolution --- */

static int resolve_bookmark_addr(const asmParser *p, unsigned slot, uint64_t *addr) {
    if (slot < 1 || slot > BOOKMARK_COUNT)
        return 0;
    if (p->ctx && p->ctx->resolve_bookmark)
        return p->ctx->resolve_bookmark(slot, addr, p->ctx->user);
    const editorBookmark *mark = &global_cfg.bookmarks[DISASSEMBLER_MODE].slots[slot - 1];
    if (!mark->valid)
        return 0;
    if (addressing_offset_to_local(mark->cur_byte, addr))
        return 1;
    if (!global_cfg.fp && global_cfg.num_bytes == 0) {
        uint64_t base = (uint64_t)mark->cur_byte;
        if (global_cfg.has_rebase)
            base += (uint64_t)global_cfg.rebase_delta;
        *addr = base;
        return 1;
    }
    return 0;
}

static int resolve_symbol_addr(const asmParser *p, const char *name, size_t len, uint64_t *addr) {
    if (p->ctx && p->ctx->resolve_symbol)
        return p->ctx->resolve_symbol(name, len, addr, p->ctx->user);
    size_t count = names_count();
    for (size_t i = 0; i < count; ++i) {
        const nameEntry *entry = names_get(i);
        if (!entry || entry->kind != NAME_KIND_SYMBOL)
            continue;
        if (strlen(entry->text) == len && memcmp(entry->text, name, len) == 0) {
            if (addressing_offset_to_local(entry->offset, addr))
                return 1;
            if (!global_cfg.fp && global_cfg.num_bytes == 0) {
                uint64_t base = (uint64_t)entry->offset;
                if (global_cfg.has_rebase)
                    base += (uint64_t)global_cfg.rebase_delta;
                *addr = base;
                return 1;
            }
            return 0;
        }
    }
    return 0;
}

/* --- Register and mnemonic lookup --- */

static ZydisRegister lookup_register(const char *name, size_t len) {
    if (!len || len > 15)
        return ZYDIS_REGISTER_NONE;
    char lower[16];
    for (size_t i = 0; i < len; ++i)
        lower[i] = lower_ascii(name[i]);
    lower[len] = '\0';

    if (strcmp(lower, "st") == 0)
        return ZYDIS_REGISTER_ST0;
    /* Intel alias r8l..r15l -> r8b..r15b */
    if (len >= 3 && lower[0] == 'r' && lower[len - 1] == 'l') {
        lower[len - 1] = 'b';
    }

    for (unsigned r = 1; r <= (unsigned)ZYDIS_REGISTER_MAX_VALUE; ++r) {
        const char *str = ZydisRegisterGetString((ZydisRegister)r);
        if (str && str[0] == lower[0] && strcmp(str, lower) == 0)
            return (ZydisRegister)r;
    }
    return ZYDIS_REGISTER_NONE;
}

/* Parse a register token at p->pos, including st(0)..st(7). Does not consume on failure. */
static ZydisRegister try_parse_register(asmParser *p) {
    const char *save = p->pos;
    if (!is_alpha_ascii((unsigned char)*p->pos))
        return ZYDIS_REGISTER_NONE;
    while (is_alnum_ascii((unsigned char)*p->pos))
        p->pos++;
    size_t len = (size_t)(p->pos - save);

    /* Handle st(0)..st(7) */
    if (iequals_n(save, len, "st") && *p->pos == '(') {
        const char *q = p->pos + 1;
        while (*q == ' ' || *q == '\t')
            q++;
        if (*q >= '0' && *q <= '7') {
            unsigned idx = (unsigned)(*q - '0');
            q++;
            while (*q == ' ' || *q == '\t')
                q++;
            if (*q == ')') {
                p->pos = q + 1;
                return (ZydisRegister)((unsigned)ZYDIS_REGISTER_ST0 + idx);
            }
        }
        p->pos = save;
        return ZYDIS_REGISTER_NONE;
    }

    ZydisRegister reg = lookup_register(save, len);
    if (reg == ZYDIS_REGISTER_NONE)
        p->pos = save;
    return reg;
}

static ZydisInstructionAttributes segment_prefix_for(const char *name, size_t len) {
    if (iequals_n(name, len, "cs")) return ZYDIS_ATTRIB_HAS_SEGMENT_CS;
    if (iequals_n(name, len, "ds")) return ZYDIS_ATTRIB_HAS_SEGMENT_DS;
    if (iequals_n(name, len, "es")) return ZYDIS_ATTRIB_HAS_SEGMENT_ES;
    if (iequals_n(name, len, "fs")) return ZYDIS_ATTRIB_HAS_SEGMENT_FS;
    if (iequals_n(name, len, "gs")) return ZYDIS_ATTRIB_HAS_SEGMENT_GS;
    if (iequals_n(name, len, "ss")) return ZYDIS_ATTRIB_HAS_SEGMENT_SS;
    return 0;
}

static ZydisInstructionAttributes instruction_prefix_for(const char *name, size_t len) {
    if (iequals_n(name, len, "lock"))     return ZYDIS_ATTRIB_HAS_LOCK;
    if (iequals_n(name, len, "rep"))      return ZYDIS_ATTRIB_HAS_REP;
    if (iequals_n(name, len, "repe") || iequals_n(name, len, "repz"))
        return ZYDIS_ATTRIB_HAS_REPE;
    if (iequals_n(name, len, "repne") || iequals_n(name, len, "repnz"))
        return ZYDIS_ATTRIB_HAS_REPNE;
    if (iequals_n(name, len, "bnd"))      return ZYDIS_ATTRIB_HAS_BND;
    if (iequals_n(name, len, "xacquire")) return ZYDIS_ATTRIB_HAS_XACQUIRE;
    if (iequals_n(name, len, "xrelease")) return ZYDIS_ATTRIB_HAS_XRELEASE;
    if (iequals_n(name, len, "notrack"))  return ZYDIS_ATTRIB_HAS_NOTRACK;
    return segment_prefix_for(name, len);
}

static const char *canonical_cc_suffix(const char *cc) {
    if (strcmp(cc, "e") == 0)   return "z";
    if (strcmp(cc, "ne") == 0)  return "nz";
    if (strcmp(cc, "a") == 0)   return "nbe";
    if (strcmp(cc, "ae") == 0)  return "nb";
    if (strcmp(cc, "c") == 0)   return "b";
    if (strcmp(cc, "nc") == 0)  return "nb";
    if (strcmp(cc, "na") == 0)  return "be";
    if (strcmp(cc, "nae") == 0) return "b";
    if (strcmp(cc, "g") == 0)   return "nle";
    if (strcmp(cc, "ge") == 0)  return "nl";
    if (strcmp(cc, "ng") == 0)  return "le";
    if (strcmp(cc, "nge") == 0) return "l";
    if (strcmp(cc, "pe") == 0)  return "p";
    if (strcmp(cc, "po") == 0)  return "np";
    return NULL;
}

static ZydisMnemonic lookup_zydis_mnemonic(const char *lower) {
    for (unsigned m = 1; m <= (unsigned)ZYDIS_MNEMONIC_MAX_VALUE; ++m) {
        const char *str = ZydisMnemonicGetString((ZydisMnemonic)m);
        if (str && str[0] == lower[0] && strcmp(str, lower) == 0)
            return (ZydisMnemonic)m;
    }
    return ZYDIS_MNEMONIC_INVALID;
}

static ZydisMnemonic resolve_mnemonic(const char *tok, size_t len,
                                      ZydisBranchType *branch_type,
                                      ZydisBranchWidth *branch_width,
                                      int *branch_forced) {
    if (!len || len > 31)
        return ZYDIS_MNEMONIC_INVALID;
    char lower[32];
    for (size_t i = 0; i < len; ++i)
        lower[i] = lower_ascii(tok[i]);
    lower[len] = '\0';

    /* Hiew & Intel convenience mnemonics. */
    if (strcmp(lower, "jmps") == 0) {
        *branch_type = ZYDIS_BRANCH_TYPE_SHORT;
        *branch_width = ZYDIS_BRANCH_WIDTH_8;
        *branch_forced = 1;
        return ZYDIS_MNEMONIC_JMP;
    }
    if (strcmp(lower, "jmpf") == 0) {
        *branch_type = ZYDIS_BRANCH_TYPE_FAR;
        *branch_forced = 1;
        return ZYDIS_MNEMONIC_JMP;
    }
    if (strcmp(lower, "callf") == 0) {
        *branch_type = ZYDIS_BRANCH_TYPE_FAR;
        *branch_forced = 1;
        return ZYDIS_MNEMONIC_CALL;
    }
    if (strcmp(lower, "retn") == 0) {
        *branch_type = ZYDIS_BRANCH_TYPE_NEAR;
        *branch_forced = 1;
        return ZYDIS_MNEMONIC_RET;
    }
    if (strcmp(lower, "retf") == 0) {
        *branch_type = ZYDIS_BRANCH_TYPE_FAR;
        *branch_forced = 1;
        return ZYDIS_MNEMONIC_RET;
    }
    if (strcmp(lower, "sal") == 0)    return ZYDIS_MNEMONIC_SHL;
    if (strcmp(lower, "loopz") == 0)  return ZYDIS_MNEMONIC_LOOPE;
    if (strcmp(lower, "loopnz") == 0) return ZYDIS_MNEMONIC_LOOPNE;
    if (strcmp(lower, "xlatb") == 0)  return ZYDIS_MNEMONIC_XLAT;
    if (strcmp(lower, "movabs") == 0) return ZYDIS_MNEMONIC_MOV;

    /* Direct Zydis mnemonic table lookup. */
    ZydisMnemonic m = lookup_zydis_mnemonic(lower);
    if (m != ZYDIS_MNEMONIC_INVALID)
        return m;

    /* Condition-code aliases: j<cc>, cmov<cc>, set<cc>. */
    char mapped[32];
    if (lower[0] == 'j' && len >= 2 && len <= 4) {
        const char *canon = canonical_cc_suffix(lower + 1);
        if (canon) {
            snprintf(mapped, sizeof(mapped), "j%s", canon);
            return lookup_zydis_mnemonic(mapped);
        }
    } else if (strncmp(lower, "cmov", 4) == 0 && len >= 5 && len <= 7) {
        const char *canon = canonical_cc_suffix(lower + 4);
        if (canon) {
            snprintf(mapped, sizeof(mapped), "cmov%s", canon);
            return lookup_zydis_mnemonic(mapped);
        }
    } else if (strncmp(lower, "set", 3) == 0 && len >= 4 && len <= 6) {
        const char *canon = canonical_cc_suffix(lower + 3);
        if (canon) {
            snprintf(mapped, sizeof(mapped), "set%s", canon);
            return lookup_zydis_mnemonic(mapped);
        }
    }
    return ZYDIS_MNEMONIC_INVALID;
}

static int is_relative_branch_mnemonic(ZydisMnemonic m) {
    switch (m) {
        case ZYDIS_MNEMONIC_CALL:
        case ZYDIS_MNEMONIC_JMP:
        case ZYDIS_MNEMONIC_JB:
        case ZYDIS_MNEMONIC_JBE:
        case ZYDIS_MNEMONIC_JL:
        case ZYDIS_MNEMONIC_JLE:
        case ZYDIS_MNEMONIC_JNB:
        case ZYDIS_MNEMONIC_JNBE:
        case ZYDIS_MNEMONIC_JNL:
        case ZYDIS_MNEMONIC_JNLE:
        case ZYDIS_MNEMONIC_JNO:
        case ZYDIS_MNEMONIC_JNP:
        case ZYDIS_MNEMONIC_JNS:
        case ZYDIS_MNEMONIC_JNZ:
        case ZYDIS_MNEMONIC_JO:
        case ZYDIS_MNEMONIC_JP:
        case ZYDIS_MNEMONIC_JS:
        case ZYDIS_MNEMONIC_JZ:
        case ZYDIS_MNEMONIC_JCXZ:
        case ZYDIS_MNEMONIC_JECXZ:
        case ZYDIS_MNEMONIC_JRCXZ:
        case ZYDIS_MNEMONIC_JKNZD:
        case ZYDIS_MNEMONIC_JKZD:
        case ZYDIS_MNEMONIC_LOOP:
        case ZYDIS_MNEMONIC_LOOPE:
        case ZYDIS_MNEMONIC_LOOPNE:
        case ZYDIS_MNEMONIC_XBEGIN:
            return 1;
        default:
            return 0;
    }
}

static uint16_t mem_size_keyword(const char *tok, size_t len) {
    if (iequals_n(tok, len, "byte"))    return 1;
    if (iequals_n(tok, len, "word"))    return 2;
    if (iequals_n(tok, len, "dword"))   return 4;
    if (iequals_n(tok, len, "fword"))   return 6;
    if (iequals_n(tok, len, "qword"))   return 8;
    if (iequals_n(tok, len, "tbyte") || iequals_n(tok, len, "tword"))
        return 10;
    if (iequals_n(tok, len, "oword") || iequals_n(tok, len, "dqword") ||
        iequals_n(tok, len, "xmmword"))
        return 16;
    if (iequals_n(tok, len, "ymmword") || iequals_n(tok, len, "qqword"))
        return 32;
    if (iequals_n(tok, len, "zmmword")) return 64;
    return 0;
}

/* --- Literal and constant expression parser --- */

static uint64_t parse_digits_u64(asmParser *p, const char *start, size_t len, unsigned base) {
    if (!len) {
        set_error(p, "syntax error");
        return 0;
    }
    uint64_t val = 0;
    for (size_t i = 0; i < len; ++i) {
        int d = hex_digit_val((unsigned char)start[i]);
        if (d < 0 || (unsigned)d >= base) {
            set_error(p, "syntax error");
            return 0;
        }
        if (val > (UINT64_MAX - (uint64_t)d) / base) {
            set_error(p, "invalid operand");
            return 0;
        }
        val = val * base + (uint64_t)d;
    }
    return val;
}

static uint64_t parse_number_literal(asmParser *p) {
    const char *start = p->pos;
    while (is_alnum_ascii((unsigned char)*p->pos))
        p->pos++;
    size_t len = (size_t)(p->pos - start);
    if (!len) {
        set_error(p, "syntax error");
        return 0;
    }

    /* 0x... / 0X... hex */
    if (len >= 2 && start[0] == '0' && (start[1] == 'x' || start[1] == 'X'))
        return parse_digits_u64(p, start + 2, len - 2, 16);

    /* ...h / ...H hex */
    if (len >= 2 && (start[len - 1] == 'h' || start[len - 1] == 'H'))
        return parse_digits_u64(p, start, len - 1, 16);

    /* ...t / ...T decimal (Hiew convention) */
    if (len >= 2 && (start[len - 1] == 't' || start[len - 1] == 'T'))
        return parse_digits_u64(p, start, len - 1, 10);

    /* Default: hexadecimal */
    return parse_digits_u64(p, start, len, 16);
}

static uint64_t parse_string_literal(asmParser *p) {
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
                    int hi = hex_digit_val((unsigned char)p->pos[0]);
                    int lo = hi >= 0 ? hex_digit_val((unsigned char)p->pos[1]) : -1;
                    if (hi < 0 || lo < 0) {
                        set_error(p, "syntax error");
                        return 0;
                    }
                    byte = (uint8_t)((hi << 4) | lo);
                    p->pos += 2;
                    break;
                }
                default:
                    set_error(p, "syntax error");
                    return 0;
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
        set_error(p, "syntax error");
        return 0;
    }
    p->pos++;
    if (count == 0) {
        set_error(p, "syntax error");
        return 0;
    }
    if (too_long) {
        set_error(p, "invalid operand");
        return 0;
    }
    return val;
}

static uint64_t parse_dollar_or_symbol(asmParser *p) {
    const char *start = p->pos;
    if (*p->pos == '$') {
        /* $1..$8 bookmark reference when followed by a non-symbol character. */
        if (p->pos[1] >= '1' && p->pos[1] <= '8' &&
            !is_symbol_char((unsigned char)p->pos[2])) {
            unsigned slot = (unsigned)(p->pos[1] - '0');
            p->pos += 2;
            uint64_t addr = 0;
            if (!resolve_bookmark_addr(p, slot, &addr)) {
                set_error(p, "invalid operand");
                return 0;
            }
            return addr;
        }
        /* Standalone $ means current instruction runtime address. */
        if (!is_symbol_char((unsigned char)p->pos[1])) {
            p->pos++;
            return p->ctx ? p->ctx->runtime_address : 0;
        }
    }

    while (is_symbol_char((unsigned char)*p->pos))
        p->pos++;
    size_t len = (size_t)(p->pos - start);
    if (!len) {
        set_error(p, "syntax error");
        return 0;
    }
    uint64_t addr = 0;
    if (resolve_symbol_addr(p, start, len, &addr))
        return addr;
    /* Hiew marks a local address, the only kind there is here, with a dot. */
    if (*start == '.' && len > 1) {
        p->pos = start + 1;
        addr = parse_number_literal(p);
        if (!p->failed && p->pos == start + len) {
            p->local_address = 1;
            return addr;
        }
    }
    set_error(p, "invalid operand");
    return 0;
}

static uint64_t parse_const_expr(asmParser *p);

static uint64_t parse_const_primary(asmParser *p) {
    skip_spaces(p);
    if (p->failed)
        return 0;
    char c = *p->pos;
    if (!c || c == ';') {
        set_error(p, "syntax error");
        return 0;
    }
    if (c == '(') {
        if (p->depth >= ASM_MAX_DEPTH) {
            set_error(p, "syntax error");
            return 0;
        }
        p->pos++;
        p->depth++;
        uint64_t v = parse_const_expr(p);
        p->depth--;
        if (p->failed)
            return 0;
        skip_spaces(p);
        if (*p->pos != ')') {
            set_error(p, "syntax error");
            return 0;
        }
        p->pos++;
        return v;
    }
    if (c == '"' || c == '\'')
        return parse_string_literal(p);
    if (is_digit_ascii((unsigned char)c))
        return parse_number_literal(p);
    if (c == '$' || is_alpha_ascii((unsigned char)c) || c == '_' || c == '.' || c == '@')
        return parse_dollar_or_symbol(p);

    set_error(p, "syntax error");
    return 0;
}

static uint64_t parse_const_unary(asmParser *p) {
    skip_spaces(p);
    if (p->failed)
        return 0;
    char c = *p->pos;
    if (c == '+' || c == '-' || c == '~') {
        if (p->depth >= ASM_MAX_DEPTH) {
            set_error(p, "syntax error");
            return 0;
        }
        p->pos++;
        p->depth++;
        uint64_t v = parse_const_unary(p);
        p->depth--;
        if (p->failed)
            return 0;
        if (c == '-') return (uint64_t)0 - v;
        if (c == '~') return ~v;
        return v;
    }
    return parse_const_primary(p);
}

static uint64_t parse_const_mul(asmParser *p) {
    uint64_t lhs = parse_const_unary(p);
    while (!p->failed) {
        skip_spaces(p);
        char op = *p->pos;
        if (op != '*' && op != '/' && op != '%')
            break;
        p->pos++;
        uint64_t rhs = parse_const_unary(p);
        if (p->failed)
            return 0;
        if (op == '*') {
            lhs *= rhs;
        } else if (op == '/') {
            if (!rhs) {
                set_error(p, "invalid operand");
                return 0;
            }
            lhs /= rhs;
        } else {
            if (!rhs) {
                set_error(p, "invalid operand");
                return 0;
            }
            lhs %= rhs;
        }
    }
    return lhs;
}

static uint64_t parse_const_add(asmParser *p) {
    uint64_t lhs = parse_const_mul(p);
    while (!p->failed) {
        skip_spaces(p);
        char op = *p->pos;
        if (op != '+' && op != '-')
            break;
        p->pos++;
        uint64_t rhs = parse_const_mul(p);
        if (p->failed)
            return 0;
        lhs = (op == '+') ? (lhs + rhs) : (lhs - rhs);
    }
    return lhs;
}

static uint64_t parse_const_shift(asmParser *p) {
    uint64_t lhs = parse_const_add(p);
    while (!p->failed) {
        skip_spaces(p);
        if (p->pos[0] == '<' && p->pos[1] == '<') {
            p->pos += 2;
            uint64_t rhs = parse_const_add(p);
            if (p->failed) return 0;
            lhs = rhs >= 64 ? 0 : (lhs << rhs);
        } else if (p->pos[0] == '>' && p->pos[1] == '>') {
            p->pos += 2;
            uint64_t rhs = parse_const_add(p);
            if (p->failed) return 0;
            lhs = rhs >= 64 ? 0 : (lhs >> rhs);
        } else {
            break;
        }
    }
    return lhs;
}

static uint64_t parse_const_and(asmParser *p) {
    uint64_t lhs = parse_const_shift(p);
    while (!p->failed) {
        skip_spaces(p);
        if (*p->pos != '&')
            break;
        p->pos++;
        uint64_t rhs = parse_const_shift(p);
        if (p->failed) return 0;
        lhs &= rhs;
    }
    return lhs;
}

static uint64_t parse_const_xor(asmParser *p) {
    uint64_t lhs = parse_const_and(p);
    while (!p->failed) {
        skip_spaces(p);
        if (*p->pos != '^')
            break;
        p->pos++;
        uint64_t rhs = parse_const_and(p);
        if (p->failed) return 0;
        lhs ^= rhs;
    }
    return lhs;
}

static uint64_t parse_const_expr(asmParser *p) {
    uint64_t lhs = parse_const_xor(p);
    while (!p->failed) {
        skip_spaces(p);
        if (*p->pos != '|')
            break;
        p->pos++;
        uint64_t rhs = parse_const_xor(p);
        if (p->failed) return 0;
        lhs |= rhs;
    }
    return lhs;
}

/* --- Affine memory address expression parser inside [...] --- */

static int mem_is_const(const memExpr *e) {
    return e->base == ZYDIS_REGISTER_NONE && e->index == ZYDIS_REGISTER_NONE;
}

static int mem_is_single_unscaled_reg(const memExpr *e) {
    return e->base != ZYDIS_REGISTER_NONE && e->index == ZYDIS_REGISTER_NONE && e->disp == 0;
}

static int mem_merge_reg(asmParser *p, memExpr *dst, ZydisRegister reg, uint8_t scale) {
    if (reg == ZYDIS_REGISTER_NONE)
        return 1;
    if (scale > 1) {
        if (dst->index != ZYDIS_REGISTER_NONE) {
            set_error(p, "invalid operand");
            return 0;
        }
        dst->index = reg;
        dst->scale = scale;
        return 1;
    }
    if (dst->base == ZYDIS_REGISTER_NONE) {
        dst->base = reg;
        return 1;
    }
    if (dst->index == ZYDIS_REGISTER_NONE) {
        dst->index = reg;
        dst->scale = 1;
        return 1;
    }
    set_error(p, "invalid operand");
    return 0;
}

static memExpr parse_mem_expr(asmParser *p);

static memExpr parse_mem_primary(asmParser *p) {
    memExpr res = {ZYDIS_REGISTER_NONE, ZYDIS_REGISTER_NONE, 0, 0};
    skip_spaces(p);
    if (p->failed)
        return res;
    char c = *p->pos;
    if (!c || c == ']' || c == ';') {
        set_error(p, "syntax error");
        return res;
    }
    if (c == '(') {
        if (p->depth >= ASM_MAX_DEPTH) {
            set_error(p, "syntax error");
            return res;
        }
        p->pos++;
        p->depth++;
        res = parse_mem_expr(p);
        p->depth--;
        if (p->failed)
            return res;
        skip_spaces(p);
        if (*p->pos != ')') {
            set_error(p, "syntax error");
            return res;
        }
        p->pos++;
        return res;
    }
    if (c == '"' || c == '\'') {
        res.disp = (int64_t)parse_string_literal(p);
        return res;
    }
    if (is_digit_ascii((unsigned char)c)) {
        res.disp = (int64_t)parse_number_literal(p);
        return res;
    }
    ZydisRegister reg = try_parse_register(p);
    if (reg != ZYDIS_REGISTER_NONE) {
        res.base = reg;
        return res;
    }
    if (c == '$' || is_alpha_ascii((unsigned char)c) || c == '_' || c == '.' || c == '@') {
        res.disp = (int64_t)parse_dollar_or_symbol(p);
        return res;
    }
    set_error(p, "syntax error");
    return res;
}

static memExpr parse_mem_unary(asmParser *p) {
    skip_spaces(p);
    if (p->failed)
        return (memExpr){ZYDIS_REGISTER_NONE, ZYDIS_REGISTER_NONE, 0, 0};
    char c = *p->pos;
    if (c == '+' || c == '-' || c == '~') {
        if (p->depth >= ASM_MAX_DEPTH) {
            set_error(p, "syntax error");
            return (memExpr){ZYDIS_REGISTER_NONE, ZYDIS_REGISTER_NONE, 0, 0};
        }
        p->pos++;
        p->depth++;
        memExpr v = parse_mem_unary(p);
        p->depth--;
        if (p->failed)
            return v;
        if (c == '+')
            return v;
        if (!mem_is_const(&v)) {
            set_error(p, "invalid operand");
            return v;
        }
        if (c == '-')
            v.disp = (int64_t)((uint64_t)0 - (uint64_t)v.disp);
        else
            v.disp = (int64_t)(~(uint64_t)v.disp);
        return v;
    }
    return parse_mem_primary(p);
}

static memExpr parse_mem_mul(asmParser *p) {
    memExpr lhs = parse_mem_unary(p);
    while (!p->failed) {
        skip_spaces(p);
        char op = *p->pos;
        if (op != '*' && op != '/' && op != '%')
            break;
        p->pos++;
        memExpr rhs = parse_mem_unary(p);
        if (p->failed)
            return lhs;
        if (mem_is_const(&lhs) && mem_is_const(&rhs)) {
            uint64_t a = (uint64_t)lhs.disp;
            uint64_t b = (uint64_t)rhs.disp;
            if (op == '*') {
                lhs.disp = (int64_t)(a * b);
            } else if (op == '/') {
                if (!b) {
                    set_error(p, "invalid operand");
                    return lhs;
                }
                lhs.disp = (int64_t)(a / b);
            } else {
                if (!b) {
                    set_error(p, "invalid operand");
                    return lhs;
                }
                lhs.disp = (int64_t)(a % b);
            }
        } else if (op == '*' && mem_is_single_unscaled_reg(&lhs) && mem_is_const(&rhs)) {
            if (rhs.disp != 1 && rhs.disp != 2 && rhs.disp != 4 && rhs.disp != 8) {
                set_error(p, "invalid operand");
                return lhs;
            }
            lhs.index = lhs.base;
            lhs.base = ZYDIS_REGISTER_NONE;
            lhs.scale = (uint8_t)rhs.disp;
        } else if (op == '*' && mem_is_const(&lhs) && mem_is_single_unscaled_reg(&rhs)) {
            if (lhs.disp != 1 && lhs.disp != 2 && lhs.disp != 4 && lhs.disp != 8) {
                set_error(p, "invalid operand");
                return lhs;
            }
            lhs.index = rhs.base;
            lhs.base = ZYDIS_REGISTER_NONE;
            lhs.scale = (uint8_t)lhs.disp;
            lhs.disp = 0;
        } else {
            set_error(p, "invalid operand");
            return lhs;
        }
    }
    return lhs;
}

static memExpr parse_mem_add(asmParser *p) {
    memExpr lhs = parse_mem_mul(p);
    while (!p->failed) {
        skip_spaces(p);
        char op = *p->pos;
        if (op != '+' && op != '-')
            break;
        p->pos++;
        memExpr rhs = parse_mem_mul(p);
        if (p->failed)
            return lhs;
        if (op == '+') {
            if (!mem_merge_reg(p, &lhs, rhs.base, 1) ||
                !mem_merge_reg(p, &lhs, rhs.index, rhs.scale))
                return lhs;
            lhs.disp = (int64_t)((uint64_t)lhs.disp + (uint64_t)rhs.disp);
        } else {
            if (!mem_is_const(&rhs)) {
                set_error(p, "invalid operand");
                return lhs;
            }
            lhs.disp = (int64_t)((uint64_t)lhs.disp - (uint64_t)rhs.disp);
        }
    }
    return lhs;
}

static memExpr parse_mem_expr(asmParser *p) {
    memExpr lhs = parse_mem_add(p);
    while (!p->failed) {
        skip_spaces(p);
        if ((p->pos[0] == '<' && p->pos[1] == '<') ||
            (p->pos[0] == '>' && p->pos[1] == '>')) {
            int left = p->pos[0] == '<';
            p->pos += 2;
            memExpr rhs = parse_mem_add(p);
            if (p->failed) return lhs;
            if (!mem_is_const(&lhs) || !mem_is_const(&rhs)) {
                set_error(p, "invalid operand");
                return lhs;
            }
            uint64_t sh = (uint64_t)rhs.disp;
            uint64_t a = (uint64_t)lhs.disp;
            lhs.disp = (int64_t)(sh >= 64 ? 0 : (left ? (a << sh) : (a >> sh)));
        } else if (*p->pos == '&' || *p->pos == '^' || *p->pos == '|') {
            char op = *p->pos++;
            memExpr rhs = parse_mem_add(p);
            if (p->failed) return lhs;
            if (!mem_is_const(&lhs) || !mem_is_const(&rhs)) {
                set_error(p, "invalid operand");
                return lhs;
            }
            uint64_t a = (uint64_t)lhs.disp;
            uint64_t b = (uint64_t)rhs.disp;
            if (op == '&') lhs.disp = (int64_t)(a & b);
            else if (op == '^') lhs.disp = (int64_t)(a ^ b);
            else lhs.disp = (int64_t)(a | b);
        } else {
            break;
        }
    }
    return lhs;
}

static int normalize_mem_expr(asmParser *p, ZydisEncoderRequest *req, memExpr *m) {
    /* ESP/RSP cannot be SIB index. */
    if (m->index == ZYDIS_REGISTER_ESP || m->index == ZYDIS_REGISTER_RSP) {
        if (m->scale == 1 &&
            m->base != ZYDIS_REGISTER_ESP && m->base != ZYDIS_REGISTER_RSP) {
            ZydisRegister tmp = m->base;
            m->base = m->index;
            m->index = tmp;
            if (m->index == ZYDIS_REGISTER_NONE)
                m->scale = 0;
        } else {
            set_error(p, "invalid operand");
            return 0;
        }
    }

    ZydisRegisterClass bc = ZydisRegisterGetClass(m->base);
    ZydisRegisterClass ic = ZydisRegisterGetClass(m->index);

    /* Simplify [reg*1] (without base) to [reg] for non-VSIB GPRs. */
    if (m->base == ZYDIS_REGISTER_NONE && m->index != ZYDIS_REGISTER_NONE &&
        m->scale == 1 &&
        (ic == ZYDIS_REGCLASS_GPR16 || ic == ZYDIS_REGCLASS_GPR32 ||
         ic == ZYDIS_REGCLASS_GPR64)) {
        m->base = m->index;
        m->index = ZYDIS_REGISTER_NONE;
        m->scale = 0;
        bc = ic;
        ic = ZYDIS_REGCLASS_INVALID;
    }

    /* 16-bit addressing normalization: [si+bx] -> [bx+si], unsigned disp16 -> signed. */
    if (bc == ZYDIS_REGCLASS_GPR16 || ic == ZYDIS_REGCLASS_GPR16) {
        if (m->scale > 1) {
            set_error(p, "invalid operand");
            return 0;
        }
        if (m->base != ZYDIS_REGISTER_NONE && m->index != ZYDIS_REGISTER_NONE) {
            if ((m->base == ZYDIS_REGISTER_SI || m->base == ZYDIS_REGISTER_DI) &&
                (m->index == ZYDIS_REGISTER_BX || m->index == ZYDIS_REGISTER_BP)) {
                ZydisRegister tmp = m->base;
                m->base = m->index;
                m->index = tmp;
            }
            if (!((m->base == ZYDIS_REGISTER_BX || m->base == ZYDIS_REGISTER_BP) &&
                  (m->index == ZYDIS_REGISTER_SI || m->index == ZYDIS_REGISTER_DI))) {
                set_error(p, "invalid operand");
                return 0;
            }
        } else if (m->base != ZYDIS_REGISTER_NONE) {
            if (m->base != ZYDIS_REGISTER_BX && m->base != ZYDIS_REGISTER_BP &&
                m->base != ZYDIS_REGISTER_SI && m->base != ZYDIS_REGISTER_DI) {
                set_error(p, "invalid operand");
                return 0;
            }
        }
        uint64_t udisp = (uint64_t)m->disp;
        if (udisp >= 0x8000u && udisp <= 0xFFFFu)
            m->disp = (int64_t)(int16_t)(uint16_t)udisp;
        return 1;
    }

    /* 32-bit addressing: unsigned disp32 [0x80000000..0xFFFFFFFF] -> signed. */
    if (bc == ZYDIS_REGCLASS_GPR32 || ic == ZYDIS_REGCLASS_GPR32) {
        uint64_t udisp = (uint64_t)m->disp;
        if (udisp >= 0x80000000u && udisp <= 0xFFFFFFFFu)
            m->disp = (int64_t)(int32_t)(uint32_t)udisp;
        return 1;
    }

    /* Displacement-only addressing. */
    if (m->base == ZYDIS_REGISTER_NONE && m->index == ZYDIS_REGISTER_NONE) {
        uint64_t udisp = (uint64_t)m->disp;
        uint16_t mw = mode_width_bytes(p->machine_mode);
        if (mw == 2) {
            if (udisp >= 0x8000u && udisp <= 0xFFFFu) {
                m->disp = (int64_t)(int16_t)(uint16_t)udisp;
            } else if (udisp > 0xFFFFu && udisp <= 0xFFFFFFFFu) {
                req->address_size_hint = ZYDIS_ADDRESS_SIZE_HINT_32;
                if (udisp >= 0x80000000u)
                    m->disp = (int64_t)(int32_t)(uint32_t)udisp;
            }
        } else if (mw == 4) {
            if (udisp >= 0x80000000u && udisp <= 0xFFFFFFFFu)
                m->disp = (int64_t)(int32_t)(uint32_t)udisp;
        }
    }
    return 1;
}

/* --- Operand parser --- */

typedef struct parsedInstruction {
    ZydisEncoderRequest req;
    int                 branch_forced;
    int                 is_rip_rel_abs;
    int                 try_rip_first;     /* The address may as well be relative to RIP. */
    int                 mem_index;         /* -1 if no memory operand */
    uint16_t            mem_explicit_size; /* 0 if omitted */
} parsedInstruction;

/* Consume keyword if present and followed by a non-alnum separator. */
static int consume_keyword(asmParser *p, const char *kw) {
    const char *save = p->pos;
    size_t klen = strlen(kw);
    for (size_t i = 0; i < klen; ++i) {
        if (lower_ascii(p->pos[i]) != lower_ascii(kw[i]))
            return 0;
    }
    if (is_alnum_ascii((unsigned char)p->pos[klen]))
        return 0;
    p->pos = save + klen;
    return 1;
}

/* Consume one of Hiew's memory sizes: a letter and a comma before the operand, as in
   "mov b,[eax],1". An immediate never comes before a memory operand, so this cannot be
   one. Returns the size in bytes, or zero. */
static uint16_t consume_size_letter(asmParser *p) {
    static const struct {
        char     letter;
        uint16_t size;
    } sizes[] = {{'b', 1}, {'w', 2}, {'d', 4}, {'f', 6}, {'q', 8}, {'t', 10}};
    const char *save = p->pos;
    char letter = lower_ascii(*p->pos++);
    skip_spaces(p);
    if (*p->pos == ',') {
        p->pos++;
        skip_spaces(p);
        const char *next = p->pos;
        while (is_alpha_ascii((unsigned char)*next))
            next++;
        int segment = *next == ':' && segment_prefix_for(p->pos, (size_t)(next - p->pos));
        for (size_t i = 0; (*p->pos == '[' || segment) && i < sizeof(sizes) / sizeof(sizes[0]); ++i)
            if (sizes[i].letter == letter)
                return sizes[i].size;
    }
    p->pos = save;
    return 0;
}

static int find_lowest_address(const binaryRegion *region, void *context) {
    uint64_t *lowest = context;
    if (region->address < *lowest)
        *lowest = region->address;
    return 1;
}

/* Whether code that refers to this address most likely does so relative to RIP: the open
   executable is loaded there, or no 32-bit displacement reaches it. */
static int is_rip_relative_address(const parsedInstruction *ins, uint64_t address) {
    if (ins->req.prefixes & (ZYDIS_ATTRIB_HAS_SEGMENT_FS | ZYDIS_ATTRIB_HAS_SEGMENT_GS))
        return 0;
    if (address > UINT32_MAX && address < UINT64_C(0xFFFFFFFF80000000))
        return 1;
    const binaryInfo *info = global_cfg.fp ? architecture_binary_info() : NULL;
    if (!info || info->status != BINARY_DETECTED || info->is_object || !info->container_64)
        return 0;
    if (global_cfg.has_rebase)
        address -= (uint64_t)global_cfg.rebase_delta;
    uint64_t lowest = UINT64_MAX;
    return architecture_enum_regions(find_lowest_address, &lowest) && address >= lowest;
}

static int parse_operand(asmParser *p, parsedInstruction *ins, size_t op_idx) {
    ZydisEncoderOperand *op = &ins->req.operands[op_idx];
    skip_spaces(p);
    if (at_end(p) || *p->pos == ',') {
        set_error(p, "syntax error");
        return 0;
    }

    /* Optional branch qualifier on first operand: short / near / far. */
    if (op_idx == 0) {
        if (consume_keyword(p, "short")) {
            if (ins->branch_forced && ins->req.branch_type != ZYDIS_BRANCH_TYPE_SHORT) {
                set_error(p, "invalid operand");
                return 0;
            }
            ins->req.branch_type = ZYDIS_BRANCH_TYPE_SHORT;
            ins->req.branch_width = ZYDIS_BRANCH_WIDTH_8;
            ins->branch_forced = 1;
            skip_spaces(p);
        } else if (consume_keyword(p, "near")) {
            if (ins->branch_forced && ins->req.branch_type != ZYDIS_BRANCH_TYPE_NEAR) {
                set_error(p, "invalid operand");
                return 0;
            }
            ins->req.branch_type = ZYDIS_BRANCH_TYPE_NEAR;
            ins->branch_forced = 1;
            skip_spaces(p);
            if (consume_keyword(p, "ptr"))
                skip_spaces(p);
        } else if (consume_keyword(p, "far")) {
            if (ins->branch_forced && ins->req.branch_type != ZYDIS_BRANCH_TYPE_FAR) {
                set_error(p, "invalid operand");
                return 0;
            }
            ins->req.branch_type = ZYDIS_BRANCH_TYPE_FAR;
            ins->branch_forced = 1;
            skip_spaces(p);
            if (consume_keyword(p, "ptr"))
                skip_spaces(p);
        }
    }

    /* Optional memory size override: byte/word/dword/qword/xmmword/ymmword/... [ptr]. */
    uint16_t explicit_size = 0;
    {
        const char *save = p->pos;
        if (is_alpha_ascii((unsigned char)*p->pos)) {
            while (is_alnum_ascii((unsigned char)*p->pos))
                p->pos++;
            uint16_t sz = mem_size_keyword(save, (size_t)(p->pos - save));
            if (sz) {
                explicit_size = sz;
                skip_spaces(p);
                if (consume_keyword(p, "ptr"))
                    skip_spaces(p);
            } else {
                p->pos = save;
                explicit_size = consume_size_letter(p);
            }
        }
    }

    /* Optional segment override before memory bracket: fs:[...], gs:[...], etc. */
    ZydisInstructionAttributes seg_prefix = 0;
    {
        const char *save = p->pos;
        if (is_alpha_ascii((unsigned char)*p->pos)) {
            while (is_alnum_ascii((unsigned char)*p->pos))
                p->pos++;
            ZydisInstructionAttributes sp = segment_prefix_for(save, (size_t)(p->pos - save));
            if (sp) {
                skip_spaces(p);
                if (*p->pos == ':') {
                    p->pos++;
                    skip_spaces(p);
                    if (*p->pos == '[') {
                        seg_prefix = sp;
                    } else {
                        p->pos = save;
                    }
                } else {
                    p->pos = save;
                }
            } else {
                p->pos = save;
            }
        }
    }

    if (seg_prefix) {
        if ((ins->req.prefixes & ZYDIS_ATTRIB_HAS_SEGMENT) &&
            (ins->req.prefixes & ZYDIS_ATTRIB_HAS_SEGMENT) != seg_prefix) {
            set_error(p, "invalid operand");
            return 0;
        }
        ins->req.prefixes |= seg_prefix;
    }

    /* Memory operand: [...] */
    if (*p->pos == '[') {
        if (ins->mem_index >= 0) {
            set_error(p, "invalid operand");
            return 0;
        }
        p->pos++;
        skip_spaces(p);
        if (*p->pos == ']') {
            set_error(p, "syntax error");
            return 0;
        }

        memExpr me = {ZYDIS_REGISTER_NONE, ZYDIS_REGISTER_NONE, 0, 0};
        int code_64 = p->machine_mode == ZYDIS_MACHINE_MODE_LONG_64;
        if (consume_keyword(p, "rel")) {
            skip_spaces(p);
            uint64_t target = parse_const_expr(p);
            if (p->failed)
                return 0;
            me.base = code_64 ? ZYDIS_REGISTER_RIP : ZYDIS_REGISTER_EIP;
            me.disp = (int64_t)target;
            ins->is_rip_rel_abs = 1;
        } else {
            int absolute = consume_keyword(p, "abs");
            p->local_address = 0;
            me = parse_mem_expr(p);
            if (p->failed)
                return 0;
            if (absolute && !mem_is_const(&me)) {
                set_error(p, "invalid operand");
                return 0;
            }
            if (code_64 && !absolute && mem_is_const(&me)) {
                if (p->local_address) {
                    me.base = ZYDIS_REGISTER_RIP;
                    ins->is_rip_rel_abs = 1;
                } else {
                    ins->try_rip_first = is_rip_relative_address(ins, (uint64_t)me.disp);
                }
            }
            if (!normalize_mem_expr(p, &ins->req, &me))
                return 0;
        }

        skip_spaces(p);
        if (*p->pos != ']') {
            set_error(p, "syntax error");
            return 0;
        }
        p->pos++;

        op->type = ZYDIS_OPERAND_TYPE_MEMORY;
        op->mem.base = me.base;
        op->mem.index = me.index;
        op->mem.scale = me.scale;
        op->mem.displacement = me.disp;
        op->mem.size = explicit_size;
        ins->mem_index = (int)op_idx;
        ins->mem_explicit_size = explicit_size;
        return 1;
    }

    if (explicit_size) {
        set_error(p, "syntax error");
        return 0;
    }

    /* Register operand (only if the entire operand is the register). */
    {
        const char *save = p->pos;
        ZydisRegister reg = try_parse_register(p);
        if (reg != ZYDIS_REGISTER_NONE) {
            skip_spaces(p);
            if (at_end(p) || *p->pos == ',') {
                op->type = ZYDIS_OPERAND_TYPE_REGISTER;
                op->reg.value = reg;
                op->reg.is4 = ZYAN_FALSE;
                return 1;
            }
            /* A register followed by operators outside [...] is invalid. */
            set_error(p, "invalid operand");
            return 0;
        }
        p->pos = save;
    }

    /* Immediate or far seg:off pointer expression. */
    uint64_t val = parse_const_expr(p);
    if (p->failed)
        return 0;
    skip_spaces(p);
    if (*p->pos == ':') {
        p->pos++;
        uint64_t off = parse_const_expr(p);
        if (p->failed)
            return 0;
        if (val > UINT16_MAX || off > UINT32_MAX) {
            set_error(p, "invalid operand");
            return 0;
        }
        if (ins->branch_forced && ins->req.branch_type != ZYDIS_BRANCH_TYPE_FAR) {
            set_error(p, "invalid operand");
            return 0;
        }
        ins->req.branch_type = ZYDIS_BRANCH_TYPE_FAR;
        ins->branch_forced = 1;
        op->type = ZYDIS_OPERAND_TYPE_POINTER;
        op->ptr.segment = (ZyanU16)val;
        op->ptr.offset = (ZyanU32)off;
        return 1;
    }

    op->type = ZYDIS_OPERAND_TYPE_IMMEDIATE;
    op->imm.u = val;
    return 1;
}

static int parse_instruction(asmParser *p, parsedInstruction *ins) {
    memset(ins, 0, sizeof(*ins));
    ins->req.machine_mode = p->machine_mode;
    ins->mem_index = -1;

    skip_spaces(p);
    if (at_end(p)) {
        set_error(p, "syntax error");
        return 0;
    }

    /* Parse optional prefixes followed by mnemonic. */
    const char *mnem_start = NULL;
    size_t mnem_len = 0;
    for (;;) {
        skip_spaces(p);
        if (!is_alpha_ascii((unsigned char)*p->pos)) {
            set_error(p, "invalid command");
            return 0;
        }
        const char *tok = p->pos;
        while (is_alnum_ascii((unsigned char)*p->pos))
            p->pos++;
        size_t len = (size_t)(p->pos - tok);

        /* Peek ahead: if followed by whitespace and another word, check if prefix. */
        const char *after = p->pos;
        while (*after == ' ' || *after == '\t')
            after++;
        if (is_alpha_ascii((unsigned char)*after)) {
            ZydisInstructionAttributes pfx = instruction_prefix_for(tok, len);
            if (pfx) {
                if ((ins->req.prefixes & pfx) == pfx) {
                    set_error(p, "syntax error");
                    return 0;
                }
                ins->req.prefixes |= pfx;
                continue;
            }
        }
        mnem_start = tok;
        mnem_len = len;
        break;
    }

    /* Ensure mnemonic ends cleanly before operands or end of line. */
    if (*p->pos && *p->pos != ' ' && *p->pos != '\t' && *p->pos != '\r' &&
        *p->pos != '\n' && *p->pos != ';') {
        set_error(p, "invalid command");
        return 0;
    }

    ZydisMnemonic mnem = resolve_mnemonic(mnem_start, mnem_len,
                                          &ins->req.branch_type,
                                          &ins->req.branch_width,
                                          &ins->branch_forced);
    if (mnem == ZYDIS_MNEMONIC_INVALID) {
        set_error(p, "invalid command");
        return 0;
    }
    ins->req.mnemonic = mnem;

    /* Parse 0..ZYDIS_ENCODER_MAX_OPERANDS operands. */
    skip_spaces(p);
    if (!at_end(p)) {
        size_t count = 0;
        for (;;) {
            if (count >= ZYDIS_ENCODER_MAX_OPERANDS) {
                set_error(p, "invalid operand");
                return 0;
            }
            if (!parse_operand(p, ins, count))
                return 0;
            count++;
            skip_spaces(p);
            if (*p->pos == ',') {
                p->pos++;
                skip_spaces(p);
                if (at_end(p)) {
                    set_error(p, "syntax error");
                    return 0;
                }
                continue;
            }
            if (at_end(p))
                break;
            set_error(p, "syntax error");
            return 0;
        }
        ins->req.operand_count = (ZyanU8)count;
    }

    /* Map `movsx r64, r/m32` to Zydis's `movsxd`. */
    if (ins->req.mnemonic == ZYDIS_MNEMONIC_MOVSX && ins->req.operand_count == 2 &&
        ins->req.operands[0].type == ZYDIS_OPERAND_TYPE_REGISTER &&
        ZydisRegisterGetClass(ins->req.operands[0].reg.value) == ZYDIS_REGCLASS_GPR64) {
        const ZydisEncoderOperand *src = &ins->req.operands[1];
        if ((src->type == ZYDIS_OPERAND_TYPE_REGISTER &&
             ZydisRegisterGetClass(src->reg.value) == ZYDIS_REGCLASS_GPR32) ||
            (src->type == ZYDIS_OPERAND_TYPE_MEMORY && src->mem.size == 4)) {
            ins->req.mnemonic = ZYDIS_MNEMONIC_MOVSXD;
        }
    }

    return 1;
}

/* --- Low-level Zydis encoder invocation with retries and variants --- */

static uint16_t operand_width_bits(const ZydisEncoderRequest *req) {
    for (ZyanU8 i = 0; i < req->operand_count; ++i) {
        const ZydisEncoderOperand *op = &req->operands[i];
        if (op->type == ZYDIS_OPERAND_TYPE_REGISTER) {
            ZydisRegisterWidth w = ZydisRegisterGetWidth(req->machine_mode, op->reg.value);
            if (w == 8 || w == 16 || w == 32 || w == 64)
                return w;
        } else if (op->type == ZYDIS_OPERAND_TYPE_MEMORY && op->mem.size) {
            if (op->mem.size == 1 || op->mem.size == 2 ||
                op->mem.size == 4 || op->mem.size == 8)
                return (uint16_t)(op->mem.size * 8u);
        }
    }
    return 0;
}

static int run_encoder(ZydisEncoderRequest *req, int use_absolute, uint64_t runtime_address,
                       uint8_t *out, size_t *out_len) {
    ZyanUSize len = ASSEMBLER_MAX_BYTES;
    ZyanStatus status = use_absolute
        ? ZydisEncoderEncodeInstructionAbsolute(req, out, &len, runtime_address)
        : ZydisEncoderEncodeInstruction(req, out, &len);
    if (!ZYAN_SUCCESS(status))
        return 0;
    *out_len = (size_t)len;
    return 1;
}

static int encode_once(const ZydisEncoderRequest *req, int use_absolute,
                       uint64_t runtime_address, uint8_t *out, size_t *out_len) {
    ZydisEncoderRequest copy = *req;
    if (run_encoder(&copy, use_absolute, runtime_address, out, out_len))
        return 1;

    /* Retry 1: sign-extend unsigned immediate that matches an explicit 8/16/32-bit operand. */
    uint16_t width = operand_width_bits(req);
    if (width == 8 || width == 16 || width == 32) {
        int adjusted = 0;
        copy = *req;
        for (ZyanU8 i = 0; i < copy.operand_count; ++i) {
            if (copy.operands[i].type != ZYDIS_OPERAND_TYPE_IMMEDIATE)
                continue;
            uint64_t u = copy.operands[i].imm.u;
            if (width == 8 && u >= 0x80u && u <= 0xFFu) {
                copy.operands[i].imm.s = (int64_t)(int8_t)(uint8_t)u;
                adjusted = 1;
            } else if (width == 16 && u >= 0x8000u && u <= 0xFFFFu) {
                copy.operands[i].imm.s = (int64_t)(int16_t)(uint16_t)u;
                adjusted = 1;
            } else if (width == 32 && u >= 0x80000000u && u <= 0xFFFFFFFFu) {
                copy.operands[i].imm.s = (int64_t)(int32_t)(uint32_t)u;
                adjusted = 1;
            }
        }
        if (adjusted && run_encoder(&copy, use_absolute, runtime_address, out, out_len))
            return 1;
    }

    /* Retry 2: 3- or 4-operand VEX instructions whose last register uses IS4 encoding
       (e.g., vblendvps, vblendvpd, vpblendvb). */
    if (req->operand_count >= 3) {
        ZyanU8 last = (ZyanU8)(req->operand_count - 1);
        if (req->operands[last].type == ZYDIS_OPERAND_TYPE_REGISTER &&
            !req->operands[last].reg.is4) {
            ZydisRegisterClass rc = ZydisRegisterGetClass(req->operands[last].reg.value);
            if (rc == ZYDIS_REGCLASS_XMM || rc == ZYDIS_REGCLASS_YMM) {
                copy = *req;
                copy.operands[last].reg.is4 = ZYAN_TRUE;
                if (run_encoder(&copy, use_absolute, runtime_address, out, out_len))
                    return 1;
            }
        }
    }

    /* Retry 3: 64-bit disp-only memory operand in [0x80000000..0xFFFFFFFF] via 32-bit addr hint. */
    if (!use_absolute && req->machine_mode == ZYDIS_MACHINE_MODE_LONG_64 &&
        req->address_size_hint == ZYDIS_ADDRESS_SIZE_HINT_NONE) {
        copy = *req;
        int adjusted = 0;
        for (ZyanU8 i = 0; i < copy.operand_count; ++i) {
            if (copy.operands[i].type == ZYDIS_OPERAND_TYPE_MEMORY &&
                copy.operands[i].mem.base == ZYDIS_REGISTER_NONE &&
                copy.operands[i].mem.index == ZYDIS_REGISTER_NONE) {
                uint64_t udisp = (uint64_t)copy.operands[i].mem.displacement;
                if (udisp >= 0x80000000u && udisp <= 0xFFFFFFFFu) {
                    copy.address_size_hint = ZYDIS_ADDRESS_SIZE_HINT_32;
                    copy.operands[i].mem.displacement = (int64_t)(int32_t)(uint32_t)udisp;
                    adjusted = 1;
                }
            }
        }
        if (adjusted && run_encoder(&copy, use_absolute, runtime_address, out, out_len))
            return 1;
    }

    /* Retry 4: EVEX vector instructions require implicit k0 mask operand at index 1 in Zydis. */
    if ((req->allowed_encodings == ZYDIS_ENCODABLE_ENCODING_DEFAULT ||
         (req->allowed_encodings & ZYDIS_ENCODABLE_ENCODING_EVEX)) &&
        req->operand_count >= 2 && req->operand_count < ZYDIS_ENCODER_MAX_OPERANDS) {
        int has_vector = 0;
        for (ZyanU8 i = 0; i < req->operand_count; ++i) {
            if (req->operands[i].type == ZYDIS_OPERAND_TYPE_REGISTER) {
                ZydisRegisterClass rc = ZydisRegisterGetClass(req->operands[i].reg.value);
                if (rc == ZYDIS_REGCLASS_XMM || rc == ZYDIS_REGCLASS_YMM ||
                    rc == ZYDIS_REGCLASS_ZMM) {
                    has_vector = 1;
                    break;
                }
            }
        }
        int op1_is_mask = req->operands[1].type == ZYDIS_OPERAND_TYPE_REGISTER &&
            ZydisRegisterGetClass(req->operands[1].reg.value) == ZYDIS_REGCLASS_MASK;
        if (has_vector && !op1_is_mask) {
            copy = *req;
            copy.allowed_encodings = ZYDIS_ENCODABLE_ENCODING_EVEX;
            for (ZyanU8 i = copy.operand_count; i > 1; --i)
                copy.operands[i] = copy.operands[i - 1];
            memset(&copy.operands[1], 0, sizeof(copy.operands[1]));
            copy.operands[1].type = ZYDIS_OPERAND_TYPE_REGISTER;
            copy.operands[1].reg.value = ZYDIS_REGISTER_K0;
            copy.operand_count++;
            if (run_encoder(&copy, use_absolute, runtime_address, out, out_len))
                return 1;
        }
    }

    return 0;
}

static uint16_t infer_address_size_bytes(const ZydisEncoderRequest *req,
                                         const ZydisEncoderOperand *mem_op) {
    ZydisRegister reg = mem_op->mem.base != ZYDIS_REGISTER_NONE
        ? mem_op->mem.base : mem_op->mem.index;
    if (reg != ZYDIS_REGISTER_NONE) {
        if (reg == ZYDIS_REGISTER_RIP) return 8;
        if (reg == ZYDIS_REGISTER_EIP) return 4;
        ZydisRegisterWidth w = ZydisRegisterGetWidth(req->machine_mode, reg);
        if (w == 16 || w == 32 || w == 64)
            return (uint16_t)(w / 8u);
    }
    return mode_width_bytes(req->machine_mode);
}

static int resolve_memory_size(parsedInstruction *ins, int use_absolute,
                               uint64_t runtime_address, const char **err_out) {
    if (ins->mem_index < 0)
        return 1;

    ZydisEncoderOperand *mem = &ins->req.operands[ins->mem_index];
    uint8_t dummy[ASSEMBLER_MAX_BYTES];
    size_t dummy_len = 0;

    /* Explicit size given: verify it works, else report size vs operand mismatch. */
    if (ins->mem_explicit_size > 0) {
        if (encode_once(&ins->req, use_absolute, runtime_address, dummy, &dummy_len))
            return 1;
        static const uint16_t probe_sizes[] = { 1, 2, 4, 6, 8, 10, 16, 32, 64 };
        ZydisEncoderRequest probe = ins->req;
        for (size_t i = 0; i < sizeof(probe_sizes) / sizeof(probe_sizes[0]); ++i) {
            if (probe_sizes[i] == ins->mem_explicit_size)
                continue;
            probe.operands[ins->mem_index].mem.size = probe_sizes[i];
            if (encode_once(&probe, use_absolute, runtime_address, dummy, &dummy_len)) {
                *err_out = "missing/invalid size";
                return 0;
            }
        }
        *err_out = "invalid operand";
        return 0;
    }

    /* LEA: Zydis expects mem.size equal to the effective address size in bytes. */
    if (ins->req.mnemonic == ZYDIS_MNEMONIC_LEA) {
        mem->mem.size = infer_address_size_bytes(&ins->req, mem);
        if (encode_once(&ins->req, use_absolute, runtime_address, dummy, &dummy_len))
            return 1;
        *err_out = "invalid operand";
        return 0;
    }

    /* Indirect JMP/CALL without explicit size defaults to mode width (or far pointer size). */
    if ((ins->req.mnemonic == ZYDIS_MNEMONIC_JMP ||
         ins->req.mnemonic == ZYDIS_MNEMONIC_CALL) &&
        ins->req.operand_count == 1) {
        if (ins->req.branch_type == ZYDIS_BRANCH_TYPE_FAR) {
            uint16_t mw = mode_width_bytes(ins->req.machine_mode);
            mem->mem.size = (uint16_t)(mw + 2u);
            if (encode_once(&ins->req, use_absolute, runtime_address, dummy, &dummy_len))
                return 1;
            if (mw == 8) {
                mem->mem.size = 6;
                if (encode_once(&ins->req, use_absolute, runtime_address, dummy, &dummy_len))
                    return 1;
            }
        } else {
            mem->mem.size = mode_width_bytes(ins->req.machine_mode);
            if (encode_once(&ins->req, use_absolute, runtime_address, dummy, &dummy_len))
                return 1;
        }
        *err_out = "invalid operand";
        return 0;
    }

    /* Probe all valid memory operand sizes; succeed only if uniquely determined. */
    static const uint16_t candidate_sizes[] = { 0, 1, 2, 4, 6, 8, 10, 16, 32, 64 };
    uint16_t unique_size = 0;
    size_t matches = 0;
    ZydisEncoderRequest probe = ins->req;
    for (size_t i = 0; i < sizeof(candidate_sizes) / sizeof(candidate_sizes[0]); ++i) {
        probe.operands[ins->mem_index].mem.size = candidate_sizes[i];
        if (encode_once(&probe, use_absolute, runtime_address, dummy, &dummy_len)) {
            unique_size = candidate_sizes[i];
            matches++;
        }
    }

    if (matches == 1) {
        mem->mem.size = unique_size;
        return 1;
    }
    *err_out = (matches > 1) ? "missing/invalid size" : "invalid operand";
    return 0;
}

static void add_variant_unique(assemblerResult *out, const uint8_t *bytes, size_t length) {
    if (!length || length > ASSEMBLER_MAX_BYTES)
        return;
    for (size_t i = 0; i < out->count; ++i) {
        if (out->variants[i].length == length &&
            memcmp(out->variants[i].bytes, bytes, length) == 0)
            return;
    }
    if (out->count >= ASSEMBLER_MAX_VARIANTS)
        return;
    memcpy(out->variants[out->count].bytes, bytes, length);
    out->variants[out->count].length = length;
    out->count++;
}

static void sort_variants(assemblerResult *out) {
    for (size_t i = 1; i < out->count; ++i) {
        assemblerVariant cur = out->variants[i];
        size_t j = i;
        while (j > 0) {
            const assemblerVariant *prev = &out->variants[j - 1];
            int cmp = 0;
            if (prev->length != cur.length)
                cmp = prev->length > cur.length ? 1 : -1;
            else
                cmp = memcmp(prev->bytes, cur.bytes, cur.length);
            if (cmp <= 0)
                break;
            out->variants[j] = out->variants[j - 1];
            j--;
        }
        out->variants[j] = cur;
    }
}

/* Try flipping the ModRM direction bit (0x02) on legacy reg-reg ALU/MOV instructions
   and verify round-trip equivalence via Zydis decoder. */
static void add_direction_variant(const ZydisEncoderRequest *req,
                                  disassemblerMode mode,
                                  const uint8_t *base_bytes, size_t base_len,
                                  assemblerResult *out) {
    if (req->operand_count != 2 || req->prefixes != 0 ||
        req->operands[0].type != ZYDIS_OPERAND_TYPE_REGISTER ||
        req->operands[1].type != ZYDIS_OPERAND_TYPE_REGISTER)
        return;

    switch (req->mnemonic) {
        case ZYDIS_MNEMONIC_MOV:
        case ZYDIS_MNEMONIC_ADD:
        case ZYDIS_MNEMONIC_OR:
        case ZYDIS_MNEMONIC_ADC:
        case ZYDIS_MNEMONIC_SBB:
        case ZYDIS_MNEMONIC_AND:
        case ZYDIS_MNEMONIC_SUB:
        case ZYDIS_MNEMONIC_XOR:
        case ZYDIS_MNEMONIC_CMP:
            break;
        default:
            return;
    }

    /* Decode base_bytes to locate the opcode and ModRM bytes cleanly. */
    ZydisDecoder dec;
    if (!ZYAN_SUCCESS(ZydisDecoderInit(&dec, to_zydis_mode(mode), to_zydis_stack_width(mode))))
        return;
    ZydisDecodedInstruction dec_insn;
    ZydisDecodedOperand dec_ops[ZYDIS_MAX_OPERAND_COUNT];
    if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, base_bytes, base_len, &dec_insn, dec_ops)))
        return;
    if (dec_insn.encoding != ZYDIS_INSTRUCTION_ENCODING_LEGACY ||
        dec_insn.opcode_map != ZYDIS_OPCODE_MAP_DEFAULT ||
        !(dec_insn.attributes & ZYDIS_ATTRIB_HAS_MODRM) ||
        dec_insn.raw.modrm.mod != 3)
        return;

    size_t op_off = dec_insn.raw.prefix_count;
    if (op_off + 2 != base_len)
        return;

    uint8_t alt[ASSEMBLER_MAX_BYTES];
    memcpy(alt, base_bytes, base_len);
    alt[op_off] ^= 0x02u;
    uint8_t modrm = alt[op_off + 1];
    unsigned reg_f = (unsigned)((modrm >> 3) & 7u);
    unsigned rm_f = (unsigned)(modrm & 7u);
    alt[op_off + 1] = (uint8_t)(((unsigned)modrm & 0xC0u) | (rm_f << 3u) | reg_f);

    /* Swap REX.R (bit 2) and REX.B (bit 0) if a REX prefix is present. */
    if ((dec_insn.attributes & ZYDIS_ATTRIB_HAS_REX) && op_off > 0) {
        uint8_t rex = alt[op_off - 1];
        unsigned r_bit = (unsigned)((rex >> 2) & 1u);
        unsigned b_bit = (unsigned)(rex & 1u);
        rex = (uint8_t)(((unsigned)rex & ~0x05u) | (b_bit << 2u) | r_bit);
        alt[op_off - 1] = rex;
    }

    ZydisDecodedInstruction alt_insn;
    ZydisDecodedOperand alt_ops[ZYDIS_MAX_OPERAND_COUNT];
    if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, alt, base_len, &alt_insn, alt_ops)))
        return;
    if (alt_insn.length == base_len &&
        alt_insn.mnemonic == dec_insn.mnemonic &&
        alt_insn.operand_count_visible == 2 &&
        alt_ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER &&
        alt_ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER &&
        alt_ops[0].reg.value == req->operands[0].reg.value &&
        alt_ops[1].reg.value == req->operands[1].reg.value) {
        add_variant_unique(out, alt, base_len);
    }
}

/* xchg is symmetric, but Zydis offers the short 90+r form only when the
   accumulator comes second, so try the other order if that saves a byte. Equal
   registers are left alone: 90 is a NOP, while xchg eax, eax clears the upper half
   of rax. */
static void add_xchg_variant(const ZydisEncoderRequest *req, uint64_t address,
                             size_t base_len, assemblerResult *out) {
    if (req->mnemonic != ZYDIS_MNEMONIC_XCHG || req->operand_count != 2 ||
        req->operands[0].type != ZYDIS_OPERAND_TYPE_REGISTER ||
        req->operands[1].type != ZYDIS_OPERAND_TYPE_REGISTER ||
        req->operands[0].reg.value == req->operands[1].reg.value)
        return;
    ZydisEncoderRequest swapped = *req;
    swapped.operands[0] = req->operands[1];
    swapped.operands[1] = req->operands[0];
    uint8_t bytes[ASSEMBLER_MAX_BYTES];
    size_t length = 0;
    if (encode_once(&swapped, 0, address, bytes, &length) && length < base_len)
        add_variant_unique(out, bytes, length);
}

static void collect_nop_variants(disassemblerMode mode, assemblerResult *out) {
    ZydisDecoder dec;
    if (!ZYAN_SUCCESS(ZydisDecoderInit(&dec, to_zydis_mode(mode), to_zydis_stack_width(mode))))
        return;
    for (size_t n = 1; n <= 9; ++n) {
        uint8_t buf[ASSEMBLER_MAX_BYTES];
        if (!ZYAN_SUCCESS(ZydisEncoderNopFill(buf, n)))
            continue;
        ZydisDecodedInstruction dec_insn;
        ZydisDecodedOperand dec_ops[ZYDIS_MAX_OPERAND_COUNT];
        if (ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, buf, n, &dec_insn, dec_ops)) &&
            dec_insn.length == n && dec_insn.mnemonic == ZYDIS_MNEMONIC_NOP) {
            add_variant_unique(out, buf, n);
        }
    }
}

/* --- Public encoding API --- */

/* Add every encoding of a parsed instruction. On failure, *why says what is wrong. */
static int encode_forms(const assemblerContext *active, parsedInstruction *ins,
                        assemblerResult *out, const char **why) {
    int is_rel_imm = is_relative_branch_mnemonic(ins->req.mnemonic) &&
                     ins->req.operand_count == 1 &&
                     ins->req.operands[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE;
    int use_absolute = is_rel_imm || ins->is_rip_rel_abs;

    *why = "invalid operand";
    if (!resolve_memory_size(ins, use_absolute, active->runtime_address, why))
        return 0;

    uint8_t buf[ASSEMBLER_MAX_BYTES];
    size_t len = 0;

    if (is_rel_imm && !ins->branch_forced) {
        /* Try all valid branch widths (short 8-bit, near 16-bit, near 32-bit). */
        static const struct {
            ZydisBranchType  type;
            ZydisBranchWidth width;
        } branch_forms[] = {
            { ZYDIS_BRANCH_TYPE_SHORT, ZYDIS_BRANCH_WIDTH_8  },
            { ZYDIS_BRANCH_TYPE_NEAR,  ZYDIS_BRANCH_WIDTH_16 },
            { ZYDIS_BRANCH_TYPE_NEAR,  ZYDIS_BRANCH_WIDTH_32 },
            { ZYDIS_BRANCH_TYPE_NONE,  ZYDIS_BRANCH_WIDTH_NONE },
        };
        int code_16 = to_zydis_stack_width(active->mode) == ZYDIS_STACK_WIDTH_16;
        for (size_t i = 0; i < sizeof(branch_forms) / sizeof(branch_forms[0]); ++i) {
            /* Elsewhere this form clears the upper half of the instruction pointer. */
            if (branch_forms[i].width == ZYDIS_BRANCH_WIDTH_16 && !code_16)
                continue;
            ZydisEncoderRequest cand = ins->req;
            cand.branch_type = branch_forms[i].type;
            cand.branch_width = branch_forms[i].width;
            if (encode_once(&cand, 1, active->runtime_address, buf, &len))
                add_variant_unique(out, buf, len);
        }
    } else {
        /* Try default encoding plus explicit LEGACY / VEX / EVEX families. */
        static const ZydisEncodableEncoding families[] = {
            ZYDIS_ENCODABLE_ENCODING_DEFAULT,
            ZYDIS_ENCODABLE_ENCODING_LEGACY,
            ZYDIS_ENCODABLE_ENCODING_VEX,
            ZYDIS_ENCODABLE_ENCODING_EVEX,
        };
        for (size_t i = 0; i < sizeof(families) / sizeof(families[0]); ++i) {
            ZydisEncoderRequest cand = ins->req;
            cand.allowed_encodings = families[i];
            if (encode_once(&cand, use_absolute, active->runtime_address, buf, &len)) {
                add_variant_unique(out, buf, len);
                if (i == 0) {
                    add_direction_variant(&ins->req, active->mode, buf, len, out);
                    add_xchg_variant(&ins->req, active->runtime_address, len, out);
                }
            }
        }
    }

    return out->count > 0;
}

int assembler_encode_variants(const assemblerContext *ctx, const char *text,
                              assemblerResult *out, char *error, size_t error_size) {
    if (error && error_size)
        error[0] = '\0';
    if (out)
        memset(out, 0, sizeof(*out));
    if (!text || !out) {
        if (error && error_size)
            snprintf(error, error_size, "syntax error");
        return 0;
    }

    assemblerContext default_ctx = {
        .mode = global_cfg.disassembler_mode,
        .runtime_address = 0,
        .resolve_bookmark = NULL,
        .resolve_symbol = NULL,
        .user = NULL,
    };
    const assemblerContext *active = ctx ? ctx : &default_ctx;

    asmParser parser = {
        .ctx = active,
        .machine_mode = to_zydis_mode(active->mode),
        .pos = text,
        .depth = 0,
        .failed = 0,
        .error = error,
        .error_size = error_size,
    };

    parsedInstruction ins;
    if (!parse_instruction(&parser, &ins))
        return 0;

    /* Special case: bare `nop` enumerates canonical 1-to-9-byte NOP forms via ZydisEncoderNopFill. */
    if (ins.req.mnemonic == ZYDIS_MNEMONIC_NOP && ins.req.operand_count == 0 &&
        ins.req.prefixes == 0) {
        collect_nop_variants(active->mode, out);
        if (out->count > 0) {
            sort_variants(out);
            return 1;
        }
    }

    const char *why = NULL;
    int encoded = 0;
    if (ins.try_rip_first) {
        parsedInstruction relative = ins;
        relative.req.operands[ins.mem_index].mem.base = ZYDIS_REGISTER_RIP;
        relative.is_rip_rel_abs = 1;
        encoded = encode_forms(active, &relative, out, &why);
    }
    if (!encoded && !encode_forms(active, &ins, out, &why)) {
        if (error && error_size)
            snprintf(error, error_size, "%s", why);
        return 0;
    }
    /* Interrupt 3 has an encoding of its own, which debuggers and compilers use. */
    if (ins.req.mnemonic == ZYDIS_MNEMONIC_INT && !ins.req.prefixes &&
        ins.req.operands[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && ins.req.operands[0].imm.u == 3)
        add_variant_unique(out, &(const uint8_t){0xCC}, 1);

    sort_variants(out);
    return 1;
}

int assembler_encode(const assemblerContext *ctx, const char *text,
                     uint8_t *bytes, size_t capacity, size_t *length,
                     char *error, size_t error_size) {
    if (!bytes || !length) {
        if (error && error_size)
            snprintf(error, error_size, "syntax error");
        return 0;
    }
    assemblerResult res;
    if (!assembler_encode_variants(ctx, text, &res, error, error_size))
        return 0;
    if (res.variants[0].length > capacity) {
        if (error && error_size)
            snprintf(error, error_size, "invalid operand");
        return 0;
    }
    memcpy(bytes, res.variants[0].bytes, res.variants[0].length);
    *length = res.variants[0].length;
    return 1;
}

/* --- Interactive inline assembler prompt --- */

static assemblerContext current_editor_context(void) {
    uint64_t runtime_addr = (uint64_t)global_cfg.cur_byte;
    if (global_cfg.fp)
        (void)addressing_offset_to_local(global_cfg.cur_byte, &runtime_addr);
    assemblerContext ctx = {
        .mode = global_cfg.disassembler_mode,
        .runtime_address = runtime_addr,
        .resolve_bookmark = NULL,
        .resolve_symbol = NULL,
        .user = NULL,
    };
    return ctx;
}

static void format_hex_bytes(const uint8_t *bytes, size_t length, char *out, size_t capacity) {
    static const char hex[] = "0123456789abcdef";
    size_t pos = 0;
    for (size_t i = 0; i < length && pos + 3 < capacity; ++i) {
        if (i)
            out[pos++] = ' ';
        out[pos++] = hex[bytes[i] >> 4];
        out[pos++] = hex[bytes[i] & 0x0Fu];
    }
    if (capacity)
        out[pos < capacity ? pos : capacity - 1] = '\0';
}

static void append_line(append_buffer *ab, const char *text) {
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

void assembler_open_prompt(void) {
    if (global_cfg.architecture != ARCH_X86) {
        editor_set_status_message("Inline assembler supports x86 only");
        return;
    }
    if (!global_cfg.fp || !global_cfg.num_bytes) {
        editor_set_status_message("Open a non-empty regular file to assemble");
        return;
    }
    if (global_cfg.cur_byte >= global_cfg.num_bytes) {
        editor_set_status_message("End of file: overwrite existing bytes only");
        return;
    }
    global_cfg.asm_prompt = 1;
    global_cfg.asm_input_length = 0;
    global_cfg.asm_input[0] = '\0';
    global_cfg.asm_variant_choice = 0;
    global_cfg.edit_nibble = 0;
    global_cfg.statusmsg[0] = '\0';
}

void assembler_keypress(int key) {
    if (key == '\x1b') {
        global_cfg.asm_prompt = 0;
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == F4_KEY) {
        global_cfg.asm_choose_variant = !global_cfg.asm_choose_variant;
        global_cfg.asm_variant_choice = 0;
        editor_set_status_message("Assembler encoding: %s",
                                  global_cfg.asm_choose_variant ? "choose variant" : "shortest");
        return;
    }

    assemblerContext ctx = current_editor_context();
    if (global_cfg.asm_choose_variant &&
        (key == ARROW_UP || key == ARROW_DOWN || key == PAGE_UP || key == PAGE_DOWN)) {
        assemblerResult res;
        char err[ASSEMBLER_ERROR_MAX];
        if (global_cfg.asm_input_length &&
            assembler_encode_variants(&ctx, global_cfg.asm_input, &res, err, sizeof(err)) &&
            res.count > 0) {
            if (key == ARROW_UP || key == PAGE_UP) {
                if (global_cfg.asm_variant_choice > 0)
                    global_cfg.asm_variant_choice--;
            } else {
                if (global_cfg.asm_variant_choice + 1 < res.count)
                    global_cfg.asm_variant_choice++;
            }
        }
        return;
    }

    if (key == '\r' || key == '\n') {
        if (!global_cfg.asm_input_length) {
            editor_set_status_message("Enter an instruction to assemble");
            return;
        }
        assemblerResult res;
        char err[ASSEMBLER_ERROR_MAX];
        if (!assembler_encode_variants(&ctx, global_cfg.asm_input, &res, err, sizeof(err))) {
            editor_set_status_message("%s", err);
            return;
        }
        size_t idx = 0;
        if (global_cfg.asm_choose_variant && global_cfg.asm_variant_choice < res.count)
            idx = global_cfg.asm_variant_choice;
        const assemblerVariant *chosen = &res.variants[idx];
        if (chosen->length > global_cfg.num_bytes - global_cfg.cur_byte) {
            editor_set_status_message("Assembled bytes (%zu) exceed end of file", chosen->length);
            return;
        }
        if (!hex_edit_begin())
            return;
        hexPatch patch = {global_cfg.cur_byte, chosen->bytes, chosen->length};
        if (!hex_edit_patch(&patch, 1))
            return;
        global_cfg.cur_byte += chosen->length;
        disassembler_clear_cache();
        switch_mode();
        global_cfg.asm_prompt = 0;
        editor_set_status_message("Assembled %zu byte%s (F9 save, Ctrl-U undo)",
                                  chosen->length, chosen->length == 1 ? "" : "s");
        return;
    }

    int edited = editor_prompt_key(global_cfg.asm_input, &global_cfg.asm_input_length,
                                   sizeof(global_cfg.asm_input), key);
    if (edited < 0) {
        editor_set_status_message("Instruction too long; Backspace to correct");
    } else if (edited) {
        global_cfg.asm_variant_choice = 0;
        global_cfg.statusmsg[0] = '\0';
    }
}

void assembler_draw_prompt(append_buffer *ab) {
    size_t width = global_cfg.screencols;
    size_t room = width > 3 ? width - 3 : 0;
    size_t length = global_cfg.asm_input_length;
    size_t start = length > room ? length - room : 0;

    assemblerContext ctx = current_editor_context();
    const char *bits = "32";
    if (global_cfg.disassembler_mode == REAL)
        bits = "16R";
    else if (global_cfg.disassembler_mode == MODE_LONG_COMPAT_16)
        bits = "16";
    else if (global_cfg.disassembler_mode == MODE_LONG_COMPAT_64)
        bits = "64";

    char title[128];
    snprintf(title, sizeof(title), "Assemble x86-%s @ 0x%" PRIx64 " [F4: %s]",
             bits, ctx.runtime_address,
             global_cfg.asm_choose_variant ? "Variants" : "Shortest");

    assemblerResult res = {0};
    char err[ASSEMBLER_ERROR_MAX] = {0};
    int valid = 0;
    if (length)
        valid = assembler_encode_variants(&ctx, global_cfg.asm_input, &res, err, sizeof(err));

    size_t choice = global_cfg.asm_variant_choice;
    if (valid && res.count && choice >= res.count)
        choice = res.count - 1;
    size_t list_rows = global_cfg.screenrows > 3 ? global_cfg.screenrows - 3 : 0;
    size_t first_variant = (list_rows && choice >= list_rows) ? (choice - list_rows + 1) : 0;

    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        if (y == 0) {
            append_line(ab, title);
        } else if (y == 1) {
            const char *prefix = start ? "< " : "> ";
            size_t prefix_len = width < 2 ? width : 2;
            append_to_buffer(ab, prefix, prefix_len);
            size_t shown = length - start;
            if (shown > room)
                shown = room;
            for (size_t i = 0; i < shown; ++i) {
                unsigned char c = (unsigned char)global_cfg.asm_input[start + i];
                char ch = (c >= 32 && c < 127) ? (char)c : '?';
                append_to_buffer(ab, &ch, 1);
            }
        } else if (!length && y == 2) {
            append_line(ab, "Intel syntax; hex default, Nt dec, \"str\", .addr, $1..$8, jmps/jmpf/callf");
        } else if (length && !valid && y == 2) {
            char line[ASSEMBLER_ERROR_MAX + 16];
            snprintf(line, sizeof(line), "Error: %s", err);
            append_line(ab, line);
        } else if (length && valid && !global_cfg.asm_choose_variant && y == 2) {
            char hexbuf[ASSEMBLER_MAX_BYTES * 3 + 4];
            format_hex_bytes(res.variants[0].bytes, res.variants[0].length,
                             hexbuf, sizeof(hexbuf));
            char line[160];
            if (res.count > 1) {
                snprintf(line, sizeof(line), "Bytes (%zu): %s  (%zu variants; F4 to choose)",
                         res.variants[0].length, hexbuf, res.count);
            } else {
                snprintf(line, sizeof(line), "Bytes (%zu): %s",
                         res.variants[0].length, hexbuf);
            }
            append_line(ab, line);
        } else if (length && valid && global_cfg.asm_choose_variant) {
            if (y == 2) {
                char hdr[96];
                snprintf(hdr, sizeof(hdr), "Variants (%zu/%zu) - Up/Down to select:",
                         choice + 1, res.count);
                append_line(ab, hdr);
            } else {
                size_t v_idx = first_variant + (y - 3);
                if (v_idx < res.count) {
                    char hexbuf[ASSEMBLER_MAX_BYTES * 3 + 4];
                    format_hex_bytes(res.variants[v_idx].bytes, res.variants[v_idx].length,
                                     hexbuf, sizeof(hexbuf));
                    char line[128];
                    snprintf(line, sizeof(line), "%c %zu. [%zuB] %s",
                             v_idx == choice ? '>' : ' ',
                             v_idx + 1, res.variants[v_idx].length, hexbuf);
                    if (v_idx == choice)
                        append_to_buffer(ab, "\x1b[7m", 4);
                    append_line(ab, line);
                    if (v_idx == choice)
                        append_to_buffer(ab, "\x1b[m", 3);
                }
            }
        }
        append_to_buffer(ab, "\r\n", 2);
    }
}

const char *assembler_prompt_message(void) {
    return global_cfg.screencols < 56
        ? "Enter patch | F4 mode | Esc cancel"
        : "Enter patch | F4 shortest/variants | Up/Down pick | Ctrl-U clear | Esc cancel";
}
