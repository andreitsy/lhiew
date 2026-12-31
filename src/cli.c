#include "lhiew/types.h"
#include "lhiew/cli.h"
#include "byte_reader.h"
#include "lhiew/addressing.h"
#include "lhiew/analysis.h"
#include "lhiew/append_buffer.h"
#include "lhiew/architecture.h"
#include "lhiew/assembler.h"
#include "lhiew/block_ops.h"
#include "lhiew/calc.h"
#include "lhiew/config.h"
#include "lhiew/crypt.h"
#include "lhiew/device.h"
#include "lhiew/disassembler.h"
#include "lhiew/editor.h"
#include "lhiew/executable_browser.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"
#include "lhiew/input.h"
#include "lhiew/plugin.h"
#include "lhiew/render.h"
#include "lhiew/search.h"
#include "lhiew/strings.h"
#include "lhiew/terminal.h"
#include "lhiew/text_layout.h"
#include "lhiew/xlat.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

/* This module only reads arguments and prints. Commands do what the viewer does
   for the matching keys by calling the same functions; keep it that way. */

#if defined(__GNUC__) || defined(__clang__)
#define PRINTF_LIKE __attribute__((format(printf, 1, 2)))
#else
#define PRINTF_LIKE
#endif

#define FLUSH_SIZE (64 * 1024)
#define HELP_COLUMNS 78
#define BIT(option) (UINT64_C(1) << (option))

enum { CLI_OK = 0, CLI_NO_MATCH = 1, CLI_ERROR = 2 };

typedef enum cliArgument {
    OPT_OFFSET = 0, OPT_AROUND, OPT_COUNT, OPT_ARCH, OPT_MZ, OPT_BASE, OPT_SYNTAX, OPT_SLICE, OPT_WIDTH,
    OPT_WRAP, OPT_EOL, OPT_TABS, OPT_TAB_SIZE, OPT_HEX, OPT_TEXT, OPT_ENCODING,
    OPT_ASM, OPT_REPLACE_HEX, OPT_REPLACE_TEXT, OPT_IGNORE_CASE,
    OPT_BACKWARD, OPT_NAME, OPT_ORDINAL, OPT_EXPR, OPT_PROGRAM, OPT_SCRIPT, OPT_XOR,
    OPT_OUTPUT, OPT_DEST_OFFSET, OPT_EXTRACT_OFFSET, OPT_MODE, OPT_INSERT, OPT_NOP, OPT_RANDOM,
    OPT_MIN_LEN, OPT_FILTER, OPT_UTF16, OPT_MODULE, OPT_PATTERN, OPT_JOURNAL,
    OPT_DRY_RUN, OPT_JSON, OPT_HELP, OPT_LIMIT,
    ARG_FILE, ARG_END, ARG_INVALID
} cliArgument;

typedef struct cliOption {
    const char *name;
    const char *value;           /* Placeholder in the help; NULL for a switch. */
    const char *help;
} cliOption;

static const cliOption option_table[OPT_LIMIT] = {
    [OPT_OFFSET] = {"--offset", "OFFSET", "0x hex, 0, Nt dec, +/-rel, .VA, entry/OEP, or end"},
    [OPT_AROUND] = {"--around", "OFFSET", "Center the rows on the instruction holding OFFSET"},
    [OPT_COUNT] = {"--count", "N", "Bytes, instructions, matches or max replacements"},
    [OPT_ARCH] = {"--arch", "ID", "Decode for this architecture, not the detected one"},
    [OPT_MZ] = {"--mz", NULL, "Use the DOS MZ header on a dual-header PE/NE/LE/LX file"},
    [OPT_BASE] = {"--base", "ADDR", "Rebase disassembly addresses (hex or *ADDR for cursor)"},
    [OPT_SYNTAX] = {"--syntax", "STYLE", "x86 disassembly syntax: att (default) or intel"},
    [OPT_SLICE] = {"--slice", "N", "Select 0-based slice index in a universal Mach-O binary"},
    [OPT_WIDTH] = {"--width", "N", "Terminal width in columns, or unit width (1, 2, 4, 8) for crypt"},
    [OPT_WRAP] = {"--wrap", "WHEN", "Start rows at line endings: on also wraps them, off, or auto"},
    [OPT_EOL] = {"--eol", "ENDING", "Line ending: auto, crlf, lf, cr or none"},
    [OPT_TABS] = {"--tabs", "WHEN", "Expand tabs in rows that start at line endings: on, off, auto"},
    [OPT_TAB_SIZE] = {"--tab-size", "N", "Columns between tab stops, 1 to 64 (default 8)"},
    [OPT_HEX] = {"--hex", "BYTES", "Hex byte pairs (or ?? wildcard in search/replace)"},
    [OPT_TEXT] = {"--text", "TEXT", "The bytes of TEXT, without escape sequences"},
    [OPT_ENCODING] = {"--encoding", "ENC", "Text encoding: utf-8, utf-16le, utf-16be, or xlat table"},
    [OPT_ASM] = {"--asm", "INSN", "Assemble an x86-16/32/64 or AVX instruction at offset"},
    [OPT_REPLACE_HEX] = {"--replace-hex", "BYTES", "Replacement hex byte pairs (equal length to pattern)"},
    [OPT_REPLACE_TEXT] = {"--replace-text", "TEXT", "Replacement literal text (equal length to pattern)"},
    [OPT_IGNORE_CASE] = {"--ignore-case", NULL, "Match letters case-insensitively (encoding-aware)"},
    [OPT_BACKWARD] = {"--backward", NULL, "Search toward offset 0, by default from the end"},
    [OPT_NAME] = {"--name", "NAME", "New import name, exactly as long as the old one"},
    [OPT_ORDINAL] = {"--ordinal", "N", "New import ordinal, in decimal"},
    [OPT_EXPR] = {"--expr", "EXPR", "64-bit integer expression to evaluate"},
    [OPT_PROGRAM] = {"--program", "TEXT", "Crypt VM instructions (separated by newlines)"},
    [OPT_SCRIPT] = {"--script", "PATH", "Read Crypt VM instructions from a .cry file"},
    [OPT_XOR] = {"--xor", "HEX", "Repeating hexadecimal XOR key, such as \"de ad\""},
    [OPT_OUTPUT] = {"--output", "PATH", "Destination file path for extract, print-block or resources"},
    [OPT_DEST_OFFSET] = {"--dest-offset", "OFFSET", "Destination offset (0x..., 0, or append for extract)"},
    [OPT_EXTRACT_OFFSET] = {"--extract-offset", "OFFSET", "Resource file offset to extract to --output"},
    [OPT_MODE] = {"--mode", "MODE", "Formatted export mode for print-block: hex (default) or disasm"},
    [OPT_INSERT] = {"--insert", NULL, "Insert the block instead of overwriting in copy-block and move-block"},
    [OPT_NOP] = {"--nop", NULL, "Fill with NOPs; without --count, the instruction at --offset"},
    [OPT_RANDOM] = {"--random", NULL, "Fill with random bytes"},
    [OPT_MIN_LEN] = {"--min-len", "N", "Minimum string length (default 4, minimum 4)"},
    [OPT_FILTER] = {"--filter", "PATTERN", "Hiew wildcard filter (*, ?, {a-z}, !negate)"},
    [OPT_UTF16] = {"--utf16", NULL, "Extract UTF-16LE strings instead of ASCII"},
    [OPT_MODULE] = {"--module", "PATH", "Path to a shared-object (.so) plugin"},
    [OPT_PATTERN] = {"--pattern", "PATTERN", "Instruction wildcard sequence (use / between instructions)"},
    [OPT_JOURNAL] = {"--journal", "PATH", "Rollback journal that a save to a block device left"},
    [OPT_DRY_RUN] = {"--dry-run", NULL, "Show the change without writing FILE or a backup"},
    [OPT_JSON] = {"--json", NULL, "Print one JSON object"},
    [OPT_HELP] = {"--help", NULL, "Show this help"},
};

typedef struct cliOptions {
    const struct cliCommand *command;
    char **arguments;            /* What follows the command, NULL-terminated. */
    const char *values[OPT_LIMIT]; /* As typed, "" for a switch, NULL if absent. */
    size_t count;
} cliOptions;

typedef struct cliCommand {
    const char *name;
    int (*run)(const cliOptions *options);
    editorMode mode;
    uint64_t options;
    size_t count;                /* Default --count; zero without that option. */
    const char *help;
} cliCommand;

static append_buffer out;
static int output_error;         /* errno of the first failed write. */
static int json;
static size_t json_rows;         /* Rows in the open JSON array. */
static executableInfo records;

/* --- Output --- */

/* Print a line on stderr. Returns CLI_ERROR for callers that stop here. */
PRINTF_LIKE static int report(const char *format, ...) {
    va_list arguments;
    va_start(arguments, format);
    fputs("lhiew: ", stderr);
    vfprintf(stderr, format, arguments);
    fputc('\n', stderr);
    va_end(arguments);
    return CLI_ERROR;
}

static int report_status(void) {
    return report("%s", global_cfg.statusmsg);
}

static void put_text(const char *text) {
    append_to_buffer(&out, text, strlen(text));
}

/* For short fields only: longer results are cut. */
PRINTF_LIKE static void put(const char *format, ...) {
    char text[256];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(text, sizeof(text), format, arguments);
    va_end(arguments);
    put_text(text);
}

static void put_json_string(const char *text, size_t length) {
    put_text("\"");
    for (size_t i = 0; i < length; ++i) {
        unsigned char byte = (unsigned char)text[i];
        if (byte < 32 || byte >= 127)
            put("\\u%04x", byte);
        else
            put(byte == '"' || byte == '\\' ? "\\%c" : "%c", byte);
    }
    put_text("\"");
}

static void flush_output(void) {
    if (!output_error && !terminal_write(out.buffer, out.len))
        output_error = errno;
    out.len = 0;
}

/* Listings are written as they grow; zero once that fails. Edits are not, so
   that a failed edit leaves stdout empty. */
static int keep_listing(void) {
    if (out.len >= FLUSH_SIZE)
        flush_output();
    return !output_error;
}

static void begin_rows(const char *before) {
    if (json)
        put("%s[", before);
    json_rows = 0;
}

static void begin_json_row(size_t offset) {
    put("%s{\"offset\":\"0x%zx\"", json_rows++ ? ",\n" : "\n", offset);
}

/* Print file bytes, and the instruction they encode if there is one, exactly as
   the current view draws them, or as a JSON object. */
static void put_row(size_t start, size_t length, const disassemblerRow *instruction) {
    if (!json) {
        if (instruction)
            draw_instruction(&out, instruction, NO_CURSOR);
        else if (global_cfg.mode == TEXT_MODE)
            draw_text_at(&out, start, length);
        else
            draw_hex_at(&out, start, length, NO_CURSOR);
        put_text("\n");
        return;
    }
    begin_json_row(start);
    if (instruction)
        put(",\"address\":\"0x%" PRIx64 "\"", instruction->address);
    put_text(",\"bytes\":\"");
    for (size_t i = 0; i < length; ++i)
        put("%02x", file_byte(start + i));
    put_text("\",\"text\":");
    if (instruction) {
        put_json_string(instruction->diss_str, strlen(instruction->diss_str));
        if (instruction->has_branch_target && instruction->branch_is_indirect) {
            put(",\"target_address\":\"0x%" PRIx64 "\",\"target_offset\":\"0x%zx\"",
                instruction->branch_target_addr, instruction->branch_target);
        }
        const char *target = disassembler_operand_name(instruction);
        if (instruction->branch_is_indirect) {
            if (target) {
                put_text(",\"pointer_name\":");
                put_json_string(target, strlen(target));
            }
            target = disassembler_indirect_target_name(instruction);
        }
        if (target) {
            put_text(",\"target_name\":");
            put_json_string(target, strlen(target));
        }
    } else {
        append_buffer text = ABUF_INIT;
        draw_text_at(&text, start, length);
        put_json_string(text.buffer, text.len);
        free_append_buffer(&text);
    }
    put_text("}");
}

/* The bytes from the cursor that fit in one row and in limit. */
static size_t row_length(size_t limit) {
    size_t length = global_cfg.num_bytes - global_cfg.cur_byte;
    if (length > global_cfg.cur_screencols)
        length = global_cfg.cur_screencols;
    return length < limit ? length : limit;
}

/* End a listing. If there is more, it starts at the cursor. */
static int finish_rows(const cliOptions *options, int more) {
    if (json) {
        put_text("\n],\"next_offset\":");
        if (more)
            put("\"0x%zx\"}\n", global_cfg.cur_byte);
        else
            put_text("null}\n");
    } else if (more && !options->values[OPT_COUNT]) {
        flush_output();
        if (!output_error)
            report("stopped after %zu; continue with --offset 0x%zx or set --count",
                   options->count, global_cfg.cur_byte);
    }
    return CLI_OK;
}

/* --- Viewing --- */

static int cli_offset_allowed(const char *text) {
    size_t len = strlen(text);
    if (!len)
        return 0;
    if (!strcasecmp(text, "entry") || !strcasecmp(text, "oep") ||
        !strcasecmp(text, "end") || !strcmp(text, "0"))
        return 1;
    if (len > 1 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
        return 1;
    if (text[0] == '.' || text[0] == '+' || text[0] == '-')
        return 1;
    if (len > 1 && (text[len - 1] == 't' || text[len - 1] == 'T'))
        return 1;
    return 0;
}

/* A bare number without 0x could be meant as decimal, so it is refused. */
static int go_to(const char *text) {
    if (!cli_offset_allowed(text)) {
        report("offset '%s' needs a 0x prefix, unless it is 0, entry or end", text);
        return 0;
    }
    int moved = editor_goto(text, strlen(text));
    if (!moved)
        report("offset '%s': %s", text, global_cfg.statusmsg);
    return moved;
}

static int run_info(const cliOptions *options) {
    (void)options;
    const architectureProfile *profile = architecture_active_profile();
    byteSource file = file_source();
    binaryFatSlice slices[BINARY_FAT_MAX_SLICES];
    size_t slice_count = 0;
    int is_fat = binary_macho_fat_slices(&file, slices, BINARY_FAT_MAX_SLICES, &slice_count);

    put(json ? "{\"size\":%zu" : "size: %zu\n", global_cfg.num_bytes);
    put(json ? ",\"detected\":\"%s\"" : "detected: %s\n", architecture_detection_label());
    put(json ? ",\"architecture\":\"%s\",\"selection\":\"%s\"" : "architecture: %s (%s)\n",
        profile ? profile->id : "unsupported", architecture_selection_label());
    if (architecture_jump_to_entry())
        put(json ? ",\"entry\":\"0x%zx\"" : "entry: 0x%zx\n", global_cfg.cur_byte);
    else
        put_text(json ? ",\"entry\":null" : "entry: none\n");
    if (global_cfg.macho_slice_selected)
        put(json ? ",\"slice\":%zu" : "slice: %zu\n", global_cfg.macho_slice);
    if (is_fat) {
        if (json) {
            put_text(",\"slices\":[");
            for (size_t i = 0; i < slice_count; ++i) {
                put("%s{\"index\":%zu,\"name\":", i ? ",\n" : "\n", i);
                put_json_string(slices[i].name, strlen(slices[i].name));
                put(",\"cpu_type\":\"0x%" PRIx32 "\",\"cpu_subtype\":\"0x%" PRIx32
                    "\",\"offset\":\"0x%zx\",\"size\":%zu,\"architecture\":\"%s\"}",
                    slices[i].cpu_type, slices[i].cpu_subtype,
                    slices[i].offset, slices[i].size,
                    architecture_spec_id(slices[i].arch));
            }
            put_text("\n]");
        } else {
            put("slices: %zu\n", slice_count);
            for (size_t i = 0; i < slice_count; ++i) {
                put("  slice %zu: %s offset=0x%zx size=0x%zx (%s)\n",
                    i, slices[i].name, slices[i].offset, slices[i].size,
                    architecture_spec_id(slices[i].arch));
            }
        }
    }
    if (json)
        put_text("}\n");
    return CLI_OK;
}

static int run_bytes(const cliOptions *options) {
    int varying = global_cfg.mode == TEXT_MODE && text_rows_vary();
    size_t left = options->count;
    if (varying && !json) {
        /* The listing that stopped here has shown this line, and no row is left of it. */
        size_t ending = text_ending_at(global_cfg.cur_byte);
        if (ending > left)
            ending = left;
        global_cfg.cur_byte += ending;
        left -= ending;
    }
    /* What could not be read so far is no error for rows of bytes. */
    file_refresh();
    begin_rows("{\"rows\":");
    if (varying && text_rows_scroll())
        global_cfg.screencols = SIZE_MAX;    /* Print long lines in full. */
    size_t length;
    for (; left && keep_listing(); left -= length) {
        if (varying) {
            size_t rest = global_cfg.num_bytes - global_cfg.cur_byte;
            length = text_row_end(global_cfg.cur_byte, global_cfg.cur_byte +
                                  (left < rest ? left : rest)) - global_cfg.cur_byte;
        } else {
            length = row_length(left);
        }
        if (!length)
            break;
        put_row(global_cfg.cur_byte, length, NULL);
        global_cfg.cur_byte += length;
    }
    return finish_rows(options, global_cfg.cur_byte < global_cfg.num_bytes);
}

static int put_instruction(const disassemblerRow *row, void *context) {
    size_t *left = context;
    put_row(row->start_byte, row->end_byte - row->start_byte, row);
    global_cfg.cur_byte = row->end_byte;
    return --*left && keep_listing();
}

static int run_disasm(const cliOptions *options) {
    size_t left = options->count;
    if (options->values[OPT_AROUND]) {
        if (options->values[OPT_OFFSET])
            return report("use either --offset or --around");
        if (left > UINT16_MAX)
            return report("--around shows at most %d instructions", UINT16_MAX);
        /* The viewer centers the cursor in as many rows as it has. */
        editor_resize(left + 2, global_cfg.screencols);
        disassemble_block(global_cfg.cur_byte);
    }
    begin_rows("{\"rows\":");
    if (options->values[OPT_AROUND]) {
        for (size_t i = 0; i < global_cfg.screenrows; ++i) {
            const disassemblerRow *row = &global_cfg.disassembler_buffer[i];
            if (row->start_byte < row->end_byte)
                put_instruction(row, &left);
        }
    } else {
        disassemble_from(global_cfg.cur_byte, put_instruction, &left);
    }
    return finish_rows(options, global_cfg.cur_byte < global_cfg.num_bytes);
}

static int parse_search_encoding(const char *arg, searchEncoding *enc, size_t *xlat_index) {
    *enc = SEARCH_ENC_XLAT;
    *xlat_index = 0;
    if (!arg)
        return 1;
    if (!strcasecmp(arg, "utf-8") || !strcasecmp(arg, "utf8")) {
        *enc = SEARCH_ENC_UTF8;
        return 1;
    }
    if (!strcasecmp(arg, "utf-16le") || !strcasecmp(arg, "utf16le") ||
        !strcasecmp(arg, "utf-16") || !strcasecmp(arg, "utf16")) {
        *enc = SEARCH_ENC_UTF16LE;
        return 1;
    }
    if (!strcasecmp(arg, "utf-16be") || !strcasecmp(arg, "utf16be")) {
        *enc = SEARCH_ENC_UTF16BE;
        return 1;
    }
    if (xlat_find_by_name(arg, xlat_index)) {
        *enc = SEARCH_ENC_XLAT;
        return 1;
    }
    return 0;
}

static int run_search(const cliOptions *options) {
    const char *text = options->values[OPT_TEXT];
    const char *pattern = text ? text : options->values[OPT_HEX];
    const char *enc_arg = options->values[OPT_ENCODING];
    int backward = options->values[OPT_BACKWARD] != NULL;
    if (!pattern || (text && options->values[OPT_HEX]))
        return report("search needs either --hex or --text");
    if (enc_arg && !text)
        return report("--encoding applies only to --text");
    searchEncoding enc = SEARCH_ENC_XLAT;
    size_t xlat_index = 0;
    if (!parse_search_encoding(enc_arg, &enc, &xlat_index))
        return report("unknown encoding '%s'; use utf-8, utf-16le, utf-16be, ascii, latin1, "
                      "cp437, cp866, cp1251, koi8-r or ebcdic", enc_arg);
    global_cfg.search_encoding = enc;
    xlat_select(xlat_index);
    if (!search_set_pattern(pattern, strlen(pattern), text != NULL))
        return report_status();
    global_cfg.search_ignore_case = options->values[OPT_IGNORE_CASE] != NULL;
    if (backward && !options->values[OPT_OFFSET])
        global_cfg.cur_byte = global_cfg.num_bytes;

    file_refresh();              /* As in run_bytes. */
    int found = search_run(global_cfg.cur_byte, backward);
    int status = found ? CLI_OK : CLI_NO_MATCH;
    if (!found && !json && !file_report_error())
        report_status();
    begin_rows("{\"rows\":");
    for (size_t left = options->count; found && keep_listing(); found = search_repeat(backward)) {
        put_row(global_cfg.cur_byte, row_length(SIZE_MAX), NULL);
        /* Stop at the last match: looking for another could read a huge file. */
        if (!--left)
            break;
    }
    size_t next;
    int more = found && search_repeat_start(backward, &next) && next < global_cfg.num_bytes;
    if (more)
        global_cfg.cur_byte = next;
    finish_rows(options, more);
    return status;
}

static int run_calc(const cliOptions *options) {
    const char *expr = options->values[OPT_EXPR];
    if (!expr)
        return report("calc needs --expr");
    byteSource file = {0};
    if (global_cfg.fp) {
        file_refresh();
        file = file_source();
    }
    calcContext ctx = {
        .source = global_cfg.fp ? &file : NULL,
        .offset = global_cfg.cur_byte,
        .local_addr = global_cfg.fp ? calc_current_local_addr() : 0,
    };
    uint64_t value = 0;
    char error[CALC_ERROR_MAX];
    if (!calc_eval(&ctx, expr, &value, error, sizeof(error)))
        return report("%s", error);
    char bin[80];
    calc_format_binary(value, bin, sizeof(bin));
    if (json) {
        put("{\"hex\":\"0x%" PRIx64 "\",\"unsigned\":%" PRIu64 ",\"signed\":%" PRId64,
            value, value, (int64_t)value);
        put(",\"octal\":\"0o%" PRIo64 "\",\"binary\":\"%s\"}\n", value, bin);
    } else {
        put("hex: 0x%" PRIx64 "\n", value);
        put("unsigned: %" PRIu64 "\n", value);
        put("signed: %" PRId64 "\n", (int64_t)value);
        put("octal: 0o%" PRIo64 "\n", value);
        put("binary: %s\n", bin);
    }
    return CLI_OK;
}

/* --- Executable tables --- */

static void put_record(const executableRow *row) {
    static const char *const kinds[] = {
        "header", "region", "module", "import", "export", "resource", "exception"
    };
    if (!json) {
        executable_draw_row(&out, row, SIZE_MAX);
        put_text("\n");
        return;
    }
    begin_json_row(row->offset);
    put(",\"length\":%zu,\"kind\":\"%s\",\"text\":", row->length, kinds[row->kind]);
    put_json_string(row->label, strlen(row->label));
    if (row->kind == EXE_EXPORT) {
        put(",\"rva\":\"0x%" PRIx32 "\"", row->rva);
    } else if (row->kind == EXE_RESOURCE) {
        put(",\"rva\":\"0x%" PRIx32 "\",\"codepage\":%" PRIu32, row->rva, row->extra_rva);
    } else if (row->kind == EXE_EXCEPTION) {
        put(",\"begin_rva\":\"0x%" PRIx32 "\",\"end_rva\":\"0x%" PRIx32 "\",\"unwind_rva\":\"0x%" PRIx32 "\"",
            row->rva, row->end_rva, row->extra_rva);
    }
    if (row->name_offset != SIZE_MAX) {
        char name[256];
        size_t nlen = row->name_length < sizeof(name) ? row->name_length : sizeof(name) - 1;
        file_read(row->name_offset, name, nlen);
        name[nlen] = '\0';
        put_text(",\"name\":");
        put_json_string(name, nlen);
        if (row->kind == EXE_EXPORT) {
            char undec[256];
            if (executable_undecorate_msvc(name, undec, sizeof(undec))) {
                put_text(",\"undecorated\":");
                put_json_string(undec, strlen(undec));
            }
        }
    }
    if (row->is_hex_field) {
        put(",\"value\":\"0x%" PRIx64 "\"", row->field_value);
    } else if (row->ordinal_offset != SIZE_MAX || row->has_ordinal) {
        put(",\"ordinal\":%" PRIu32, row->ordinal);
    }
    if (row->is_slice)
        put(",\"slice\":%zu", row->slice_index);
    put(",\"editable\":%s}", row->editable ? "true" : "false");
}

static const char *empty_tab_notice(executableTab tab) {
    switch (tab) {
        case EXE_TAB_HEADERS:    return "no header records";
        case EXE_TAB_IMPORTS:    return "no imports";
        case EXE_TAB_EXPORTS:    return "no exports";
        case EXE_TAB_RESOURCES:  return "no resources";
        case EXE_TAB_EXCEPTIONS: return "no exception handlers";
    }
    return "no records";
}

/* A table that ends early still lists what it holds, but as an error. */
static int list_records(const cliOptions *options, executableTab tab) {
    static const char *const statuses[] = {"ok", "unsupported", "malformed", "limit"};
    const char *filter = options->values[OPT_FILTER];
    size_t filter_len = filter ? strlen(filter) : 0;
    size_t shown = 0;
    byteSource file = file_source();
    if (global_cfg.macho_slice_selected)
        executable_parse_slice(&file, global_cfg.macho_slice, &records);
    else
        executable_parse(&file, &records);
    executableStatus status = records.status;
    const char *message = records.message;
    const executableProblem *problem = executable_tab_problem(&records, tab);
    if (status == EXE_OK && problem) {
        status = problem->status;
        message = problem->message;
    }
    if (json) {
        put("{\"format\":\"%s\",\"status\":\"%s\",\"message\":", records.format,
            statuses[status]);
        put_json_string(message, strlen(message));
    }
    begin_rows(",\"rows\":");
    for (size_t i = 0; i < records.count && keep_listing(); ++i) {
        if (!executable_row_in_tab(&records.rows[i], tab))
            continue;
        if (filter_len && !executable_row_matches_filter(&records.rows[i], filter, filter_len))
            continue;
        put_record(&records.rows[i]);
        shown++;
    }
    if (json)
        put_text("\n]}\n");
    flush_output();
    if (status != EXE_OK)
        return report("%s", message);
    if (!json && !shown)
        report("%s", filter_len ? "no matching records" : empty_tab_notice(tab));
    if (!json && records.message[0])
        report("%s", records.message);
    return CLI_OK;
}

static int run_imports(const cliOptions *options) {
    return list_records(options, EXE_TAB_IMPORTS);
}

static int run_headers(const cliOptions *options) {
    return list_records(options, EXE_TAB_HEADERS);
}

static int run_exports(const cliOptions *options) {
    return list_records(options, EXE_TAB_EXPORTS);
}

static int run_exceptions(const cliOptions *options) {
    return list_records(options, EXE_TAB_EXCEPTIONS);
}

static int run_resources(const cliOptions *options) {
    const char *extract_arg = options->values[OPT_EXTRACT_OFFSET];
    const char *output_path = options->values[OPT_OUTPUT];
    if (!extract_arg && !output_path)
        return list_records(options, EXE_TAB_RESOURCES);
    if (!extract_arg || !output_path)
        return report("resources extraction needs both --extract-offset and --output");
    if (!cli_offset_allowed(extract_arg))
        return report("offset '%s' needs a 0x prefix, unless it is 0, entry or end", extract_arg);
    size_t target = 0;
    char errbuf[160] = {0};
    if (!addressing_parse_goto(extract_arg, strlen(extract_arg), &target, errbuf, sizeof(errbuf)))
        return report("offset '%s': %s", extract_arg, errbuf);
    file_refresh();
    byteSource file = file_source();
    if (global_cfg.macho_slice_selected)
        executable_parse_slice(&file, global_cfg.macho_slice, &records);
    else
        executable_parse(&file, &records);
    if (records.status != EXE_OK)
        return report("%s", records.message);
    const executableRow *match = NULL;
    for (size_t i = 0; i < records.count; ++i) {
        if (records.rows[i].kind == EXE_RESOURCE && records.rows[i].offset == target) {
            if (match && match->length != records.rows[i].length)
                return report("multiple resources with different sizes at 0x%zx", target);
            match = &records.rows[i];
        }
    }
    const executableProblem *problem = executable_tab_problem(&records, EXE_TAB_RESOURCES);
    if (!match && problem)
        return report("%s", problem->message);
    if (!match)
        return report("no resource at 0x%zx; 'lhiew resources' lists their offsets", target);
    if (!executable_extract_resource_from(&file, match->offset, match->length,
                                          output_path, errbuf, sizeof(errbuf)))
        return report("%s", errbuf);
    if (json) {
        put("{\"offset\":\"0x%zx\",\"length\":%zu,\"output\":", match->offset, match->length);
        put_json_string(output_path, strlen(output_path));
        put(",\"written\":%zu}\n", match->length);
    } else {
        put("Extracted resource (%zu byte%s) from 0x%zx to %s\n",
            match->length, match->length == 1 ? "" : "s", match->offset, output_path);
    }
    return CLI_OK;
}

/* --- Editing --- */

static void put_patches(const hexPatch *patches, size_t count, char sign) {
    for (size_t i = 0; i < count; ++i) {
        size_t left = patches[i].length;
        global_cfg.cur_byte = patches[i].offset;
        while (left) {
            size_t length = row_length(left);
            if (!json)
                put("%c ", sign);
            put_row(global_cfg.cur_byte, length, NULL);
            global_cfg.cur_byte += length;
            left -= length;
        }
    }
}

/* Stage and save the patches, showing their bytes before and after. */
static int apply_patches(const cliOptions *options, const hexPatch *patches, size_t count) {
    int dry_run = options->values[OPT_DRY_RUN] != NULL;
    if (!(dry_run ? hex_edit_preview() : hex_edit_begin()))
        return report_status();
    begin_rows("{\"before\":");
    put_patches(patches, count, '-');
    if (!hex_edit_patch(patches, count))
        return report_status();
    begin_rows("\n],\"after\":");
    put_patches(patches, count, '+');

    size_t changed = hex_edit_dirty_count();
    if (!dry_run && !hex_edit_save())
        return report_status();
    if (json)
        put("\n],\"changed\":%zu,\"saved\":%s}\n", changed, dry_run ? "false" : "true");
    else if (dry_run)
        put("Dry run: %zu byte%s would change\n", changed, changed == 1 ? "" : "s");
    else
        put("%s\n", global_cfg.statusmsg);
    return CLI_OK;
}

static cliArgument read_argument(const cliCommand *command, char ***next, const char **value);

/* Collect the patches in argument order. Each value moves the cursor past its
   bytes, as typing them does. Returns how many there are, or zero on an error. */
static size_t collect_patches(const cliOptions *options, hexPatch *patches, uint8_t *bytes) {
    char **next = options->arguments;
    const char *value;
    size_t count = 0;
    int positioned = 0;
    cliArgument argument;
    while ((argument = read_argument(options->command, &next, &value)) != ARG_END) {
        if (argument == OPT_OFFSET && !go_to(value))
            return 0;
        positioned |= argument == OPT_OFFSET;
        if (argument != OPT_HEX && argument != OPT_TEXT && argument != OPT_ASM)
            continue;
        if (!positioned) {
            report("patch needs --offset before --hex, --text or --asm");
            return 0;
        }
        size_t typed = strlen(value), length = typed;
        if (argument == OPT_ASM) {
            if (global_cfg.architecture != ARCH_X86) {
                report("--asm requires an x86 architecture (current: %s)",
                       architecture_current_name());
                return 0;
            }
            uint64_t runtime_addr = (uint64_t)global_cfg.cur_byte;
            (void)addressing_offset_to_local(global_cfg.cur_byte, &runtime_addr);
            assemblerContext ctx = {
                .mode = global_cfg.disassembler_mode,
                .runtime_address = runtime_addr,
                .resolve_bookmark = NULL,
                .resolve_symbol = NULL,
                .user = NULL,
            };
            char err[ASSEMBLER_ERROR_MAX] = {0};
            if (!assembler_encode(&ctx, value, bytes, ASSEMBLER_MAX_BYTES, &length,
                                  err, sizeof(err))) {
                report("--asm '%s': %s", value, err);
                return 0;
            }
        } else if (argument == OPT_TEXT) {
            memcpy(bytes, value, typed);
            if (!length) {
                report("--text '%s' is empty", value);
                return 0;
            }
        } else {
            if (!editor_parse_hex(value, typed, bytes, typed / 2, &length) || !length) {
                report("--hex '%s' is not complete byte pairs", value);
                return 0;
            }
        }
        if (length > global_cfg.num_bytes - global_cfg.cur_byte) {
            report("the patch at 0x%zx ends at 0x%zx, past the end of the file at 0x%zx",
                   global_cfg.cur_byte, global_cfg.cur_byte + length, global_cfg.num_bytes);
            return 0;
        }
        patches[count++] = (hexPatch){global_cfg.cur_byte, bytes, length};
        bytes += length;
        global_cfg.cur_byte += length;
    }
    if (!count)
        report("patch needs --hex or --text (or --asm)");
    return count;
}

static int run_patch(const cliOptions *options) {
    /* The arguments bound both the number of patches and their bytes. */
    size_t arguments = 0, characters = 0;
    while (options->arguments[arguments])
        characters += strlen(options->arguments[arguments++]);
    size_t asm_reserve = arguments <= SIZE_MAX / ASSEMBLER_MAX_BYTES
        ? arguments * ASSEMBLER_MAX_BYTES : SIZE_MAX;
    size_t buf_size = characters <= SIZE_MAX - asm_reserve
        ? characters + asm_reserve : 0;
    hexPatch *patches = calloc(arguments ? arguments : 1, sizeof(*patches));
    uint8_t *bytes = buf_size ? malloc(buf_size) : NULL;
    int status = CLI_ERROR;
    if (!patches || !bytes) {
        report("not enough memory");
    } else {
        size_t count = collect_patches(options, patches, bytes);
        if (count)
            status = apply_patches(options, patches, count);
    }
    free(bytes);
    free(patches);
    return status;
}

static int run_edit_import(const cliOptions *options) {
    const char *name = options->values[OPT_NAME];
    const char *value = name ? name : options->values[OPT_ORDINAL];
    if (!options->values[OPT_OFFSET] || !value || (name && options->values[OPT_ORDINAL]))
        return report("edit-import needs --offset and either --name or --ordinal");
    byteSource file = file_source();
    if (global_cfg.macho_slice_selected)
        executable_parse_slice(&file, global_cfg.macho_slice, &records);
    else
        executable_parse(&file, &records);
    if (records.status != EXE_OK)
        return report("%s", records.message);
    const executableRow *row = NULL;
    size_t matches = 0;
    for (size_t i = 0; i < records.count; ++i) {
        if (executable_row_is_import(&records.rows[i]) &&
            records.rows[i].offset == global_cfg.cur_byte) {
            row = &records.rows[i];
            matches++;
        }
    }
    if (!row || matches > 1)
        return report("%zu import records at 0x%zx; 'lhiew imports' lists their offsets",
                      matches, global_cfg.cur_byte);
    if ((row->name_offset != SIZE_MAX) != (name != NULL))
        return report("this import has %s", name ? "an ordinal; use --ordinal"
                                                 : "a name; use --name");
    executableEdit edit;
    if (!executable_encode_edit(row, value, strlen(value), &edit))
        return report_status();
    return apply_patches(options, edit.patches, edit.count);
}

static int read_number(const char *text, size_t *number);

static int run_crypt(const cliOptions *options) {
    if (!options->values[OPT_OFFSET] || !options->values[OPT_COUNT])
        return report("crypt needs --offset and --count");
    const char *prog_text = options->values[OPT_PROGRAM];
    const char *script_path = options->values[OPT_SCRIPT];
    const char *xor_hex = options->values[OPT_XOR];
    int modes = (prog_text != NULL) + (script_path != NULL) + (xor_hex != NULL);
    if (modes != 1)
        return report("crypt needs exactly one of --program, --script or --xor");

    unsigned unit_width = 1;
    if (options->values[OPT_WIDTH]) {
        if (xor_hex)
            return report("--width applies only to --program or --script");
        size_t parsed = 0;
        if (!read_number(options->values[OPT_WIDTH], &parsed) ||
            (parsed != 1 && parsed != 2 && parsed != 4 && parsed != 8))
            return report("--width '%s' must be 1, 2, 4 or 8", options->values[OPT_WIDTH]);
        unit_width = (unsigned)parsed;
    }

    size_t offset = global_cfg.cur_byte;
    size_t count = options->count;
    if (count > global_cfg.num_bytes - offset)
        return report("the crypt range at 0x%zx ends at 0x%zx, past the end of the file at 0x%zx",
                      offset, offset + count, global_cfg.num_bytes);

    cryptProgram program;
    uint8_t *xor_key = NULL;
    size_t xor_len = 0;
    char errbuf[160] = {0};

    if (prog_text) {
        if (!crypt_compile(prog_text, strlen(prog_text), &program, errbuf, sizeof(errbuf)))
            return report("crypt program error: %s", errbuf);
    } else if (script_path) {
        if (!crypt_load_file(script_path, &program, errbuf, sizeof(errbuf)))
            return report("crypt script error: %s", errbuf);
    } else {
        size_t typed = strlen(xor_hex);
        xor_key = malloc(typed ? typed : 1);
        if (!xor_key)
            return report("not enough memory");
        if (!editor_parse_hex(xor_hex, typed, xor_key, typed / 2, &xor_len) || xor_len == 0) {
            free(xor_key);
            return report("--xor '%s' is not complete byte pairs", xor_hex);
        }
    }

    uint8_t *buf = malloc(count);
    if (!buf) {
        free(xor_key);
        return report("not enough memory");
    }

    int status = CLI_ERROR;
    file_refresh();
    if (!file_read(offset, buf, count)) {
        status = file_report_error() ? report_status()
                                     : report("cannot read range at 0x%zx", offset);
    } else if (xor_key) {
        crypt_xor_bytes(buf, count, xor_key, xor_len);
        hexPatch patch = {offset, buf, count};
        status = apply_patches(options, &patch, 1);
    } else if (!crypt_apply_buffer(&program, buf, count, unit_width, errbuf, sizeof(errbuf))) {
        status = report("crypt execution error: %s", errbuf);
    } else {
        hexPatch patch = {offset, buf, count};
        status = apply_patches(options, &patch, 1);
    }

    free(buf);
    free(xor_key);
    return status;
}

static int parse_dest_offset(const char *text, size_t *offset, int *append) {
    *offset = 0;
    *append = 0;
    if (!strcmp(text, "append") || !strcmp(text, "*")) {
        *append = 1;
        return 1;
    }
    if (!strcmp(text, "0"))
        return 1;
    if (strncmp(text, "0x", 2) != 0 && strncmp(text, "0X", 2) != 0)
        return 0;
    const char *hex = text + 2;
    if (!hex[0])
        return 0;
    size_t val = 0;
    for (size_t i = 0; hex[i]; ++i) {
        int digit = editor_hex_digit((unsigned char)hex[i]);
        if (digit < 0 || val > (SIZE_MAX - (size_t)digit) / 16)
            return 0;
        val = val * 16 + (size_t)digit;
    }
    *offset = val;
    return 1;
}

static int run_extract(const cliOptions *options) {
    if (!options->values[OPT_OFFSET] || !options->values[OPT_COUNT] || !options->values[OPT_OUTPUT])
        return report("extract needs --offset, --count and --output");
    size_t offset = global_cfg.cur_byte;
    size_t count = options->count;
    if (count > global_cfg.num_bytes - offset)
        return report("the extract range at 0x%zx ends at 0x%zx, past the end of the file at 0x%zx",
                      offset, offset + count, global_cfg.num_bytes);

    size_t dest_offset = 0;
    int append = 0;
    if (options->values[OPT_DEST_OFFSET] &&
        !parse_dest_offset(options->values[OPT_DEST_OFFSET], &dest_offset, &append))
        return report("--dest-offset '%s' must be 0, 0x... or append",
                      options->values[OPT_DEST_OFFSET]);

    uint8_t *xor_key = NULL;
    size_t xor_len = 0;
    const char *xor_hex = options->values[OPT_XOR];
    if (xor_hex) {
        size_t typed = strlen(xor_hex);
        xor_key = malloc(typed ? typed : 1);
        if (!xor_key)
            return report("not enough memory");
        if (!editor_parse_hex(xor_hex, typed, xor_key, typed / 2, &xor_len) || xor_len == 0) {
            free(xor_key);
            return report("--xor '%s' is not complete byte pairs", xor_hex);
        }
    }

    const char *output_path = options->values[OPT_OUTPUT];
    char errbuf[160] = {0};
    file_refresh();
    int ok = block_ops_put(offset, count, output_path, dest_offset, append,
                           xor_key, xor_len, errbuf, sizeof(errbuf));
    free(xor_key);
    if (!ok)
        return report("%s", errbuf);

    if (json) {
        put("{\"offset\":\"0x%zx\",\"count\":%zu,\"output\":", offset, count);
        put_json_string(output_path, strlen(output_path));
        if (append)
            put_text(",\"dest_offset\":\"append\"");
        else
            put(",\"dest_offset\":\"0x%zx\"", dest_offset);
        put(",\"written\":%zu}\n", count);
    } else {
        put("Extracted %zu byte%s to %s\n", count, count == 1 ? "" : "s", output_path);
    }
    return CLI_OK;
}

static int parse_file_offset_arg(const char *arg, size_t *target) {
    if (!cli_offset_allowed(arg)) {
        report("offset '%s' needs a 0x prefix, unless it is 0, entry or end", arg);
        return 0;
    }
    char errbuf[160] = {0};
    if (!addressing_parse_goto(arg, strlen(arg), target, errbuf, sizeof(errbuf))) {
        report("offset '%s': %s", arg, errbuf);
        return 0;
    }
    return 1;
}

static int run_print_block(const cliOptions *options) {
    if (!options->values[OPT_OFFSET] || !options->values[OPT_COUNT] || !options->values[OPT_OUTPUT])
        return report("print-block needs --offset, --count and --output");
    editorMode mode = HEX_MODE;
    const char *mode_name = "hex";
    const char *mode_arg = options->values[OPT_MODE];
    if (mode_arg) {
        if (!strcasecmp(mode_arg, "hex")) {
            mode = HEX_MODE;
            mode_name = "hex";
        } else if (!strcasecmp(mode_arg, "disasm")) {
            mode = DISASSEMBLER_MODE;
            mode_name = "disasm";
        } else {
            return report("unknown mode '%s'; use hex or disasm", mode_arg);
        }
    }
    size_t offset = global_cfg.cur_byte;
    size_t count = options->count;
    if (!byte_span(global_cfg.num_bytes, offset, count))
        return report("the print-block range at 0x%zx (%zu bytes) exceeds the file size 0x%zx",
                      offset, count, global_cfg.num_bytes);
    size_t end = offset + count - 1;
    const char *output_path = options->values[OPT_OUTPUT];
    if (!block_ops_export_formatted(offset, end, mode, output_path))
        return report_status();
    if (json) {
        put("{\"offset\":\"0x%zx\",\"count\":%zu,\"mode\":\"%s\",\"output\":",
            offset, count, mode_name);
        put_json_string(output_path, strlen(output_path));
        put_text("}\n");
    } else {
        put("Printed %zu byte%s (%s) to %s\n",
            count, count == 1 ? "" : "s", mode_name, output_path);
    }
    return CLI_OK;
}

static int run_insert(const cliOptions *options) {
    if (!options->values[OPT_OFFSET] || !options->values[OPT_COUNT])
        return report("insert needs --offset and --count");
    size_t offset = global_cfg.cur_byte;
    size_t count = options->count;
    size_t old_size = global_cfg.num_bytes;
    if (count > SIZE_MAX - old_size ||
        (uint64_t)old_size > (uint64_t)INT64_MAX - (uint64_t)count)
        return report("resulting file size overflow");
    size_t new_size = old_size + count;
    int dry_run = options->values[OPT_DRY_RUN] != NULL;
    if (dry_run) {
        if (!block_ops_can_modify())
            return report_status();
    } else if (!block_ops_insert_zeros(offset, count)) {
        return report_status();
    }
    if (json) {
        put("{\"offset\":\"0x%zx\",\"count\":%zu,\"old_size\":%zu,\"new_size\":%zu,\"saved\":%s}\n",
            offset, count, old_size, new_size, dry_run ? "false" : "true");
    } else if (dry_run) {
        put("Dry run: would insert %zu NUL byte%s at 0x%zx (size %zu -> %zu)\n",
            count, count == 1 ? "" : "s", offset, old_size, new_size);
    } else {
        put("Inserted %zu NUL byte%s at 0x%zx (size %zu -> %zu)\n",
            count, count == 1 ? "" : "s", offset, old_size, new_size);
    }
    return CLI_OK;
}

static int run_delete(const cliOptions *options) {
    if (!options->values[OPT_OFFSET] || !options->values[OPT_COUNT])
        return report("delete needs --offset and --count");
    size_t offset = global_cfg.cur_byte;
    size_t count = options->count;
    size_t old_size = global_cfg.num_bytes;
    if (!byte_span(old_size, offset, count))
        return report("the delete range at 0x%zx (%zu bytes) exceeds the file size 0x%zx",
                      offset, count, old_size);
    size_t end = offset + count - 1;
    size_t new_size = old_size - count;
    int dry_run = options->values[OPT_DRY_RUN] != NULL;
    if (dry_run) {
        if (!block_ops_can_modify())
            return report_status();
    } else if (!block_ops_delete_range(offset, end)) {
        return report_status();
    }
    if (json) {
        put("{\"offset\":\"0x%zx\",\"count\":%zu,\"old_size\":%zu,\"new_size\":%zu,\"saved\":%s}\n",
            offset, count, old_size, new_size, dry_run ? "false" : "true");
    } else if (dry_run) {
        put("Dry run: would delete %zu byte%s at 0x%zx (size %zu -> %zu)\n",
            count, count == 1 ? "" : "s", offset, old_size, new_size);
    } else {
        put("Deleted %zu byte%s at 0x%zx (size %zu -> %zu)\n",
            count, count == 1 ? "" : "s", offset, old_size, new_size);
    }
    return CLI_OK;
}

static int run_copy_block(const cliOptions *options) {
    if (!options->values[OPT_OFFSET] || !options->values[OPT_COUNT] ||
        !options->values[OPT_DEST_OFFSET])
        return report("copy-block needs --offset, --count and --dest-offset");
    size_t offset = global_cfg.cur_byte;
    size_t count = options->count;
    size_t old_size = global_cfg.num_bytes;
    int insert = options->values[OPT_INSERT] != NULL;
    if (!byte_span(old_size, offset, count))
        return report("the copy-block source range at 0x%zx (%zu bytes) exceeds the file size 0x%zx",
                      offset, count, old_size);
    size_t dest = 0;
    if (!parse_file_offset_arg(options->values[OPT_DEST_OFFSET], &dest))
        return CLI_ERROR;
    size_t new_size = old_size;
    if (insert) {
        if (count > SIZE_MAX - old_size ||
            (uint64_t)old_size > (uint64_t)INT64_MAX - (uint64_t)count)
            return report("resulting file size overflow");
        new_size = old_size + count;
    } else if (!byte_span(old_size, dest, count)) {
        return report("destination range at 0x%zx (%zu bytes) exceeds the file size 0x%zx (use --insert to grow)",
                      dest, count, old_size);
    }
    size_t end = offset + count - 1;
    int dry_run = options->values[OPT_DRY_RUN] != NULL;
    if (dry_run) {
        if (!block_ops_can_modify())
            return report_status();
    } else if (!block_ops_copy_range(offset, end, dest, insert)) {
        return report_status();
    }
    if (json) {
        put("{\"offset\":\"0x%zx\",\"count\":%zu,\"dest_offset\":\"0x%zx\",\"insert\":%s,"
            "\"old_size\":%zu,\"new_size\":%zu,\"saved\":%s}\n",
            offset, count, dest, insert ? "true" : "false",
            old_size, new_size, dry_run ? "false" : "true");
    } else if (dry_run) {
        put("Dry run: would copy %zu byte%s from 0x%zx to 0x%zx (%s, size %zu -> %zu)\n",
            count, count == 1 ? "" : "s", offset, dest,
            insert ? "insert" : "overwrite", old_size, new_size);
    } else {
        put("Copied %zu byte%s from 0x%zx to 0x%zx (%s, size %zu -> %zu)\n",
            count, count == 1 ? "" : "s", offset, dest,
            insert ? "insert" : "overwrite", old_size, new_size);
    }
    return CLI_OK;
}

static int run_move_block(const cliOptions *options) {
    if (!options->values[OPT_OFFSET] || !options->values[OPT_COUNT] ||
        !options->values[OPT_DEST_OFFSET])
        return report("move-block needs --offset, --count and --dest-offset");
    size_t offset = global_cfg.cur_byte;
    size_t count = options->count;
    size_t old_size = global_cfg.num_bytes;
    int insert = options->values[OPT_INSERT] != NULL;
    if (!byte_span(old_size, offset, count))
        return report("the move-block source range at 0x%zx (%zu bytes) exceeds the file size 0x%zx",
                      offset, count, old_size);
    size_t dest = 0;
    if (!parse_file_offset_arg(options->values[OPT_DEST_OFFSET], &dest))
        return CLI_ERROR;
    if (insert ? dest > old_size : !byte_span(old_size, dest, count))
        return report("destination range at 0x%zx (%zu bytes) exceeds the file size 0x%zx%s",
                      dest, count, old_size, insert ? "" : " (use --insert)");
    size_t end = offset + count - 1;
    size_t landing = block_ops_move_landing(offset, end, dest);
    /* An overwriting move leaves out the source, except where the block now covers it. */
    size_t apart = dest > offset ? dest - offset : offset - dest;
    size_t new_size = insert ? old_size : old_size - (apart < count ? apart : count);
    int dry_run = options->values[OPT_DRY_RUN] != NULL;
    if (dry_run) {
        if (!block_ops_can_modify())
            return report_status();
    } else if (!block_ops_move_range(offset, end, dest, insert)) {
        return report_status();
    }
    if (json) {
        put("{\"offset\":\"0x%zx\",\"count\":%zu,\"dest_offset\":\"0x%zx\",\"insert\":%s,"
            "\"new_offset\":\"0x%zx\",\"old_size\":%zu,\"new_size\":%zu,\"saved\":%s}\n",
            offset, count, dest, insert ? "true" : "false", landing,
            old_size, new_size, dry_run ? "false" : "true");
    } else {
        put("%s %zu byte%s from 0x%zx to 0x%zx (%s, size %zu -> %zu)\n",
            dry_run ? "Dry run: would move" : "Moved", count, count == 1 ? "" : "s",
            offset, landing, insert ? "insert" : "overwrite", old_size, new_size);
    }
    return CLI_OK;
}

static void put_range(size_t offset, size_t count, char sign) {
    size_t left = count;
    global_cfg.cur_byte = offset;
    while (left) {
        size_t length = row_length(left);
        if (!json)
            put("%c ", sign);
        put_row(global_cfg.cur_byte, length, NULL);
        global_cfg.cur_byte += length;
        left -= length;
    }
}

static int measure_instruction(const disassemblerRow *row, void *context) {
    size_t *length = context;
    *length = row->end_byte - row->start_byte;
    return 0;
}

static int run_fill(const cliOptions *options) {
    int one_instruction = options->values[OPT_NOP] && !options->values[OPT_COUNT];
    if (!options->values[OPT_OFFSET] || (!options->values[OPT_COUNT] && !one_instruction))
        return report("fill needs --offset and, except with --nop, --count");
    const char *hex_str = options->values[OPT_HEX];
    const char *text_str = options->values[OPT_TEXT];
    int use_nop = options->values[OPT_NOP] != NULL;
    int use_random = options->values[OPT_RANDOM] != NULL;
    int modes = (hex_str != NULL) + (text_str != NULL) + use_nop + use_random;
    if (modes != 1)
        return report("fill needs exactly one of --hex, --text, --nop or --random");

    size_t offset = global_cfg.cur_byte;
    size_t count = one_instruction ? 0 : options->count;
    if (one_instruction) {
        disassemble_from(offset, measure_instruction, &count);
        if (!count)
            return report("no instruction at 0x%zx, the end of the file", offset);
        uint8_t nop[BLOCK_OPS_NOP_MAX];
        char error[128];
        if (!block_ops_instruction_nop(count, nop, error, sizeof(error)))
            return report("%s", error);
    }
    if (count > global_cfg.num_bytes - offset)
        return report("the fill range at 0x%zx ends at 0x%zx, past the end of the file at 0x%zx",
                      offset, offset + count, global_cfg.num_bytes);

    uint8_t *pattern = NULL;
    size_t pattern_len = 0;
    if (hex_str) {
        size_t typed = strlen(hex_str);
        pattern = malloc(typed ? typed : 1);
        if (!pattern)
            return report("not enough memory");
        if (!editor_parse_hex(hex_str, typed, pattern, typed / 2, &pattern_len) ||
            pattern_len == 0) {
            free(pattern);
            return report("--hex '%s' is not complete byte pairs", hex_str);
        }
    } else if (text_str) {
        pattern_len = strlen(text_str);
        if (pattern_len == 0)
            return report("--text '' is empty");
    } else if (use_nop) {
        uint8_t nop[BLOCK_OPS_NOP_MAX];
        if (block_ops_nop_bytes(global_cfg.architecture, global_cfg.big_endian,
                                nop, sizeof(nop)) == 0)
            return report("no NOP encoding for current architecture");
    }

    int dry_run = options->values[OPT_DRY_RUN] != NULL;
    if (!(dry_run ? hex_edit_preview() : hex_edit_begin())) {
        free(pattern);
        return report_status();
    }

    begin_rows("{\"before\":");
    put_range(offset, count, '-');

    char errbuf[160] = {0};
    int ok = 0;
    if (hex_str) {
        ok = block_ops_fill_pattern(offset, count, pattern, pattern_len, errbuf, sizeof(errbuf));
    } else if (text_str) {
        ok = block_ops_fill_pattern(offset, count, (const uint8_t *)text_str, pattern_len,
                                    errbuf, sizeof(errbuf));
    } else if (one_instruction) {
        ok = block_ops_nop_instruction(offset, count, errbuf, sizeof(errbuf));
    } else if (use_nop) {
        ok = block_ops_fill_nop(offset, count, global_cfg.architecture, global_cfg.big_endian,
                                errbuf, sizeof(errbuf));
    } else {
        ok = block_ops_fill_random(offset, count, 0, 0, errbuf, sizeof(errbuf));
    }
    free(pattern);
    if (!ok)
        return report("%s", errbuf);

    begin_rows("\n],\"after\":");
    put_range(offset, count, '+');

    size_t changed = hex_edit_dirty_count();
    if (!dry_run && !hex_edit_save())
        return report_status();
    if (json)
        put("\n],\"changed\":%zu,\"saved\":%s}\n", changed, dry_run ? "false" : "true");
    else if (dry_run)
        put("Dry run: %zu byte%s would change\n", changed, changed == 1 ? "" : "s");
    else
        put("%s\n", global_cfg.statusmsg);
    return CLI_OK;
}

static int run_replace(const cliOptions *options) {
    const char *pat_text = options->values[OPT_TEXT];
    const char *pat_hex = options->values[OPT_HEX];
    if ((!pat_text && !pat_hex) || (pat_text && pat_hex))
        return report("replace needs either --hex or --text");
    const char *repl_text = options->values[OPT_REPLACE_TEXT];
    const char *repl_hex = options->values[OPT_REPLACE_HEX];
    if ((!repl_text && !repl_hex) || (repl_text && repl_hex))
        return report("replace needs either --replace-hex or --replace-text");
    const char *enc_arg = options->values[OPT_ENCODING];
    if (enc_arg && !pat_text && !repl_text)
        return report("--encoding applies only to --text or --replace-text");
    searchEncoding enc = SEARCH_ENC_XLAT;
    size_t xlat_index = 0;
    if (!parse_search_encoding(enc_arg, &enc, &xlat_index))
        return report("unknown encoding '%s'; use utf-8, utf-16le, utf-16be, ascii, latin1, "
                      "cp437, cp866, cp1251, koi8-r or ebcdic", enc_arg);
    xlat_select(xlat_index);

    uint8_t pat[SEARCH_PATTERN_MAX];
    uint8_t mask[SEARCH_PATTERN_MAX];
    size_t pat_len = 0;
    char errbuf[160] = {0};
    if (pat_text) {
        if (!search_encode_text(pat_text, strlen(pat_text), enc, pat, &pat_len,
                                errbuf, sizeof(errbuf)))
            return report("%s", errbuf[0] ? errbuf : "Invalid search text");
        memset(mask, 1, pat_len);
    } else {
        if (!search_compile_masked(pat_hex, strlen(pat_hex), 0, pat, mask, &pat_len))
            return report("Enter complete hex byte pairs or ?? (max %d)", SEARCH_PATTERN_MAX);
    }
    if (!pat_len)
        return report("Enter bytes to search for");

    uint8_t repl[SEARCH_PATTERN_MAX];
    size_t repl_len = 0;
    if (repl_text) {
        if (!search_encode_text(repl_text, strlen(repl_text), enc, repl, &repl_len,
                                errbuf, sizeof(errbuf)))
            return report("%s", errbuf[0] ? errbuf : "Invalid replacement text");
    } else {
        if (!search_compile(repl_hex, strlen(repl_hex), 0, repl, &repl_len))
            return report("--replace-hex '%s' is not complete byte pairs", repl_hex);
    }
    if (!repl_len)
        return report("Replacement bytes cannot be empty");
    if (repl_len != pat_len)
        return report("replacement length (%zu) must match pattern length (%zu)",
                      repl_len, pat_len);

    size_t range_start = global_cfg.cur_byte;
    size_t range_end = global_cfg.num_bytes;
    int ignore_case = options->values[OPT_IGNORE_CASE] != NULL;
    size_t max_replacements = options->values[OPT_COUNT] ? options->count : 0;
    searchEncoding match_enc = pat_text ? enc : SEARCH_ENC_XLAT;
    const uint8_t *pat_mask = pat_text ? NULL : mask;

    file_refresh();
    byteSource file = file_source();
    hexPatch *matches = NULL;
    size_t match_count = 0;
    size_t match_cap = 0;
    size_t pos = range_start;
    size_t found = 0;
    while (pos < range_end && range_end - pos >= pat_len &&
           (!max_replacements || match_count < max_replacements) &&
           search_find_encoded(&file, pat, pat_mask, pat_len, pos, range_start, range_end,
                               0, ignore_case, match_enc, &found)) {
        if (match_count == match_cap) {
            size_t next_cap = match_cap ? match_cap * 2 : 16;
            if (next_cap < match_cap || next_cap > SIZE_MAX / sizeof(*matches)) {
                free(matches);
                return report("too many matches");
            }
            hexPatch *grown = realloc(matches, next_cap * sizeof(*matches));
            if (!grown) {
                free(matches);
                return report("not enough memory");
            }
            matches = grown;
            match_cap = next_cap;
        }
        matches[match_count++] = (hexPatch){found, repl, repl_len};
        pos = found + pat_len;
    }
    if (file.failed) {
        free(matches);
        return file_report_error() ? report_status() : report("cannot read file");
    }
    if (!match_count) {
        free(matches);
        if (json)
            put_text("{\"before\":[],\"after\":[],\"matches\":0,\"changed\":0,\"saved\":false}\n");
        else
            report("Pattern not found");
        return CLI_NO_MATCH;
    }

    int dry_run = options->values[OPT_DRY_RUN] != NULL;
    if (!(dry_run ? hex_edit_preview() : hex_edit_begin())) {
        free(matches);
        return report_status();
    }

    begin_rows("{\"before\":");
    put_patches(matches, match_count, '-');

    size_t replaced = 0;
    if (!search_replace_range_encoded(range_start, range_end, pat, pat_mask, pat_len,
                                      repl, repl_len, ignore_case, match_enc,
                                      max_replacements, &replaced)) {
        free(matches);
        return report_status();
    }

    begin_rows("\n],\"after\":");
    put_patches(matches, match_count, '+');
    free(matches);

    size_t changed = hex_edit_dirty_count();
    if (!dry_run && !hex_edit_save())
        return report_status();
    if (json)
        put("\n],\"matches\":%zu,\"changed\":%zu,\"saved\":%s}\n",
            replaced, changed, dry_run ? "false" : "true");
    else if (dry_run)
        put("Dry run: %zu match%s, %zu byte%s would change\n",
            replaced, replaced == 1 ? "" : "es", changed, changed == 1 ? "" : "s");
    else
        put("Replaced %zu occurrence%s (%zu byte%s saved)\n",
            replaced, replaced == 1 ? "" : "s", changed, changed == 1 ? "" : "s");
    return CLI_OK;
}

static int run_strings(const cliOptions *options) {
    size_t min_len = STRINGS_MIN_LENGTH_DEFAULT;
    if (options->values[OPT_MIN_LEN] &&
        !read_number(options->values[OPT_MIN_LEN], &min_len))
        return report("--min-len '%s' is not a positive number", options->values[OPT_MIN_LEN]);
    int utf16 = options->values[OPT_UTF16] != NULL;
    const char *filter = options->values[OPT_FILTER];

    file_refresh();
    byteSource file = file_source();
    stringList list = {0};
    if (!strings_scan(&file, global_cfg.cur_byte, file.size, min_len, utf16,
                      filter, options->count, &list)) {
        strings_list_free(&list);
        return file_report_error() ? report_status()
                                   : report("failed to extract strings");
    }

    begin_rows("{\"rows\":");
    for (size_t i = 0; i < list.count && keep_listing(); ++i) {
        const stringEntry *entry = &list.items[i];
        if (!json) {
            char offset_str[24];
            editor_format_offset(offset_str, sizeof(offset_str), entry->offset, 0);
            put("%s  %s  ", offset_str,
                entry->encoding == STRING_ENC_UTF16LE ? "U16" : "ASC");
            put_text(entry->text);
            put_text("\n");
        } else {
            begin_json_row(entry->offset);
            put(",\"length\":%zu,\"byte_length\":%zu,\"encoding\":\"%s\",\"text\":",
                entry->char_length, entry->byte_length,
                entry->encoding == STRING_ENC_UTF16LE ? "utf16le" : "ascii");
            put_json_string(entry->text, strlen(entry->text));
            put_text("}");
        }
    }
    int more = list.truncated;
    if (more)
        global_cfg.cur_byte = list.next_offset;
    strings_list_free(&list);
    return finish_rows(options, more);
}

static int run_plugin(const cliOptions *options) {
    const char *module = options->values[OPT_MODULE];
    if (!module || !module[0])
        return report("plugin needs --module PATH");
    int dry_run = options->values[OPT_DRY_RUN] != NULL;
    pluginRunResult result = {0};
    if (!plugin_run_file(module, dry_run, &result)) {
        if (global_cfg.editing)
            hex_edit_cancel();
        return report("%s", result.error[0] ? result.error : "plugin execution failed");
    }
    int saved = 0;
    if (result.changed > 0) {
        if (dry_run) {
            hex_edit_cancel();
        } else {
            if (!hex_edit_save())
                return report_status();
            saved = 1;
        }
    } else if (global_cfg.editing) {
        hex_edit_cancel();
    }
    if (json) {
        put_text("{\"plugin\":");
        put_json_string(result.name, strlen(result.name));
        put(",\"code\":%d,\"status\":", result.code);
        put_json_string(result.status, strlen(result.status));
        put(",\"changed\":%zu,\"saved\":%s,\"reloaded\":%s,\"offset\":\"0x%zx\"}\n",
            result.changed, saved ? "true" : "false",
            result.reloaded ? "true" : "false", result.cur_byte);
    } else {
        put("plugin: %s\n", result.name);
        put("status: %s\n", result.status[0] ? result.status : "ok");
        put("changed: %zu%s\n", result.changed,
            result.changed ? (saved ? " (saved)" : " (dry-run)") : "");
        put("reloaded: %s\n", result.reloaded ? "yes" : "no");
    }
    return CLI_OK;
}

static int run_xrefs(const cliOptions *options) {
    if (global_cfg.num_bytes && global_cfg.cur_byte >= global_cfg.num_bytes)
        return report("offset 0x%zx is past the end of the file", global_cfg.cur_byte);
    size_t target_offset = global_cfg.cur_byte;
    uint64_t target_addr = (uint64_t)target_offset;
    (void)addressing_offset_to_local(target_offset, &target_addr);

    file_refresh();
    xrefList list = {0};
    if (!analysis_find_xrefs(target_addr, target_offset, &list, options->count, NULL, NULL)) {
        analysis_xref_list_free(&list);
        return report("failed to scan cross-references");
    }

    if (json) {
        put("{\"target_offset\":\"0x%zx\",\"target_address\":\"0x%" PRIx64 "\"",
            target_offset, target_addr);
        begin_rows(",\"rows\":");
        for (size_t i = 0; i < list.count && keep_listing(); ++i) {
            const xrefEntry *e = &list.items[i];
            begin_json_row(e->offset);
            put(",\"address\":\"0x%" PRIx64 "\",\"kind\":\"%s\",\"text\":",
                e->address, analysis_xref_kind_name(e->kind));
            put_json_string(e->context, strlen(e->context));
            put_text("}");
        }
        put("\n],\"truncated\":%s}\n", list.truncated ? "true" : "false");
    } else {
        for (size_t i = 0; i < list.count && keep_listing(); ++i) {
            const xrefEntry *e = &list.items[i];
            char offset_str[24];
            editor_format_offset(offset_str, sizeof(offset_str), e->offset, 0);
            put("%s  %-4s  ", offset_str, analysis_xref_kind_name(e->kind));
            put_text(e->context);
            put_text("\n");
        }
        if (!list.count)
            report("no references to 0x%" PRIx64 " (offset 0x%zx)", target_addr, target_offset);
        else if (list.truncated && !options->values[OPT_COUNT]) {
            flush_output();
            if (!output_error)
                report("stopped after %zu; set --count to see more", options->count);
        }
    }
    analysis_xref_list_free(&list);
    return CLI_OK;
}

static int run_offtbl(const cliOptions *options) {
    size_t start = global_cfg.cur_byte;
    file_refresh();
    offTblList list = {0};
    if (!analysis_inspect_offtbl(start, options->count, &list)) {
        analysis_offtbl_list_free(&list);
        return report("failed to inspect pointer table");
    }

    if (json)
        put("{\"offset\":\"0x%zx\",\"pointer_size\":%zu", start, list.pointer_size);
    begin_rows(json ? ",\"rows\":" : "");
    for (size_t i = 0; i < list.count && keep_listing(); ++i) {
        const offTblEntry *e = &list.items[i];
        if (!json) {
            char slot_str[24];
            editor_format_offset(slot_str, sizeof(slot_str), e->slot_offset, 0);
            if (e->pointer_size == 8)
                put("%s  %016" PRIx64, slot_str, e->value);
            else
                put("%s  %08" PRIx64, slot_str, e->value);
            if (e->mapped) {
                char tgt_str[24];
                editor_format_offset(tgt_str, sizeof(tgt_str), e->target_offset, 0);
                put(" -> %s", tgt_str);
                if (e->label[0]) {
                    put("  [%s] ", analysis_offtbl_kind_name(e->kind));
                    put_text(e->label);
                }
            } else {
                put_text("  (unmapped)");
            }
            put_text("\n");
        } else {
            begin_json_row(e->slot_offset);
            put(",\"value\":\"0x%" PRIx64 "\",\"mapped\":%s,\"target_offset\":",
                e->value, e->mapped ? "true" : "false");
            if (e->mapped)
                put("\"0x%zx\"", e->target_offset);
            else
                put_text("null");
            put(",\"kind\":\"%s\",\"label\":", analysis_offtbl_kind_name(e->kind));
            put_json_string(e->label, strlen(e->label));
            put_text("}");
        }
    }
    size_t next_off = start + list.count * list.pointer_size;
    int more = list.count == options->count && next_off < global_cfg.num_bytes;
    if (more)
        global_cfg.cur_byte = next_off;
    analysis_offtbl_list_free(&list);
    return finish_rows(options, more);
}

static int run_disasm_search(const cliOptions *options) {
    const char *pattern = options->values[OPT_PATTERN];
    if (!pattern)
        return report("disasm-search needs --pattern");
    size_t from = options->values[OPT_OFFSET] ? global_cfg.cur_byte : 0;

    file_refresh();
    insnMatchList list = {0};
    if (!analysis_search_instructions(from, pattern, options->count, &list, NULL, NULL)) {
        analysis_insn_match_list_free(&list);
        return report("invalid --pattern '%s' (use 1..%d parts separated by /)",
                      pattern, ANALYSIS_SEQ_MAX_PARTS);
    }

    int status = list.count ? CLI_OK : CLI_NO_MATCH;
    size_t next_off = 0;
    if (list.truncated && list.count)
        next_off = list.items[list.count - 1].next_offset;
    int more = next_off && next_off < global_cfg.num_bytes;

    if (json) {
        put_text("{\"pattern\":");
        put_json_string(pattern, strlen(pattern));
        begin_rows(",\"rows\":");
        for (size_t i = 0; i < list.count && keep_listing(); ++i) {
            const insnMatch *m = &list.items[i];
            begin_json_row(m->offset);
            put(",\"address\":\"0x%" PRIx64 "\",\"length\":%zu,\"instructions\":%zu,\"text\":",
                m->address, m->end_offset - m->offset, m->insn_count);
            put_json_string(m->text, strlen(m->text));
            put_text("}");
        }
        put_text("\n],\"next_offset\":");
        if (more)
            put("\"0x%zx\"", next_off);
        else
            put_text("null");
        put(",\"truncated\":%s}\n", list.truncated ? "true" : "false");
    } else {
        for (size_t i = 0; i < list.count && keep_listing(); ++i) {
            const insnMatch *m = &list.items[i];
            char offset_str[24];
            editor_format_offset(offset_str, sizeof(offset_str), m->offset, 0);
            put("%s  ", offset_str);
            put_text(m->text);
            put_text("\n");
        }
        if (!list.count)
            report("instruction sequence '%s' not found", pattern);
        else if (more && !options->values[OPT_COUNT]) {
            flush_output();
            if (!output_error)
                report("stopped after %zu; continue with --offset 0x%zx or set --count",
                       options->count, next_off);
        }
    }
    analysis_insn_match_list_free(&list);
    return status;
}

static int run_devices(const cliOptions *options) {
    (void)options;
    deviceList list = {0};
    if (!device_enumerate(&list))
        return report("not enough memory");
    if (json) {
        put_text("{\"devices\":[");
        for (size_t i = 0; i < list.count && keep_listing(); ++i) {
            const deviceEntry *e = &list.items[i];
            put("%s{\"name\":", i ? ",\n" : "\n");
            put_json_string(e->name, strlen(e->name));
            put_text(",\"path\":");
            put_json_string(e->path, strlen(e->path));
            put(",\"major\":%u,\"minor\":%u,\"blocks\":%" PRIu64 ",\"size\":%" PRIu64
                ",\"human_size\":",
                e->dev_major, e->dev_minor, e->blocks_1k, e->size_bytes);
            put_json_string(e->size_str, strlen(e->size_str));
            put(",\"type\":\"%s\"}", e->is_partition ? "partition" : "disk");
        }
        put_text(list.count ? "\n]}\n" : "]}\n");
    } else {
        for (size_t i = 0; i < list.count && keep_listing(); ++i) {
            const deviceEntry *e = &list.items[i];
            put("%-20s %10s  %3u:%-3u  %s\n",
                e->path, e->size_str, e->dev_major, e->dev_minor,
                e->is_partition ? "part" : "disk");
        }
    }
    device_list_free(&list);
    return CLI_OK;
}

/* Undo one save to a block device. Naming the device and the journal is the
   confirmation that the viewer asks for. The restore is saved like any other edit, so
   it leaves a journal of its own. */
static int run_restore(const cliOptions *options) {
    const char *path = options->values[OPT_JOURNAL];
    if (!path)
        return report("restore needs --journal");
    deviceRollbackJournal journal;
    if (!device_journal_read(path, &journal))
        return report("cannot read journal '%s': %s", path, errno == EBADMSG
                      ? "it is damaged or from another version of LHiew" : strerror(errno));
    int status = CLI_ERROR;
    hexPatch *patches = calloc(journal.record_count ? journal.record_count : 1, sizeof(*patches));
    if (!patches) {
        report("not enough memory");
    } else if (!device_journal_matches_file(&journal)) {
        report_status();
    } else {
        for (size_t i = 0; i < journal.record_count; ++i)
            patches[i] = (hexPatch){(size_t)journal.records[i].offset,
                                    journal.records[i].original_bytes,
                                    journal.records[i].length};
        global_cfg.device_write_confirmed = 1;
        status = apply_patches(options, patches, journal.record_count);
    }
    free(patches);
    device_journal_free(&journal);
    return status;
}

/* --- Arguments --- */

#define LISTING (BIT(OPT_OFFSET) | BIT(OPT_COUNT) | BIT(OPT_WIDTH) | BIT(OPT_JSON))
#define EDITING (BIT(OPT_OFFSET) | BIT(OPT_DRY_RUN) | BIT(OPT_JSON))
#define PROGRAM (BIT(OPT_MZ) | BIT(OPT_SLICE))    /* Which one, in a file that holds several. */
#define DECODING (PROGRAM | BIT(OPT_ARCH) | BIT(OPT_BASE))

static const cliCommand commands[] = {
    {"info", run_info, HEX_MODE, PROGRAM | BIT(OPT_JSON), 0,
     "Show the size, detected format, architecture and entry point"},
    {"hex", run_bytes, HEX_MODE, LISTING | PROGRAM, 256,
     "Show bytes in hexadecimal and as text"},
    {"text", run_bytes, TEXT_MODE,
     LISTING | PROGRAM | BIT(OPT_WRAP) | BIT(OPT_EOL) | BIT(OPT_TABS) | BIT(OPT_TAB_SIZE), 1024,
     "Show bytes as text"},
    {"disasm", run_disasm, DISASSEMBLER_MODE,
     LISTING | DECODING | BIT(OPT_AROUND) | BIT(OPT_SYNTAX), 32,
     "Show instructions, by default from the entry point"},
    {"search", run_search, HEX_MODE,
     LISTING | BIT(OPT_HEX) | BIT(OPT_TEXT) | BIT(OPT_ENCODING) | BIT(OPT_BACKWARD) |
     BIT(OPT_IGNORE_CASE), 100,
     "Find bytes or text; each row starts at a match"},
    {"replace", run_replace, HEX_MODE,
     EDITING | BIT(OPT_COUNT) | BIT(OPT_HEX) | BIT(OPT_TEXT) | BIT(OPT_ENCODING) |
     BIT(OPT_REPLACE_HEX) | BIT(OPT_REPLACE_TEXT) | BIT(OPT_IGNORE_CASE), 0,
     "Find and replace equal-length byte or text occurrences"},
    {"strings", run_strings, HEX_MODE,
     BIT(OPT_OFFSET) | BIT(OPT_COUNT) | BIT(OPT_MIN_LEN) | BIT(OPT_FILTER) |
         BIT(OPT_UTF16) | BIT(OPT_JSON),
     100, "Extract printable ASCII or UTF-16LE strings"},
    {"xrefs", run_xrefs, DISASSEMBLER_MODE,
     DECODING | BIT(OPT_OFFSET) | BIT(OPT_COUNT) | BIT(OPT_SYNTAX) | BIT(OPT_JSON),
     100, "Find calls, jumps and pointer references to --offset"},
    {"offtbl", run_offtbl, HEX_MODE,
     PROGRAM | BIT(OPT_OFFSET) | BIT(OPT_COUNT) | BIT(OPT_BASE) | BIT(OPT_JSON),
     16, "Inspect consecutive 32/64-bit pointer slots starting at --offset"},
    {"disasm-search", run_disasm_search, DISASSEMBLER_MODE,
     DECODING | BIT(OPT_PATTERN) | BIT(OPT_OFFSET) | BIT(OPT_COUNT) | BIT(OPT_SYNTAX) |
         BIT(OPT_JSON),
     100, "Search instructions for a / wildcard sequence (1..16 instructions)"},
    {"imports", run_imports, HEX_MODE, PROGRAM | BIT(OPT_FILTER) | BIT(OPT_JSON), 0,
     "List imported modules and symbols (ELF, PE, TE, Mach-O, NE, LE, LX, MZ, NLM)"},
    {"headers", run_headers, HEX_MODE, PROGRAM | BIT(OPT_FILTER) | BIT(OPT_JSON), 0,
     "List headers, sections and segments (ELF, PE, TE, Mach-O, NE, LE, LX, MZ, NLM)"},
    {"exports", run_exports, HEX_MODE, BIT(OPT_MZ) | BIT(OPT_FILTER) | BIT(OPT_JSON), 0,
     "List exported symbols (PE, NE, LE, LX)"},
    {"resources", run_resources, HEX_MODE,
     BIT(OPT_EXTRACT_OFFSET) | BIT(OPT_OUTPUT) | BIT(OPT_MZ) | BIT(OPT_FILTER) | BIT(OPT_JSON), 0,
     "List PE resources or extract one with --extract-offset and --output"},
    {"exceptions", run_exceptions, HEX_MODE, BIT(OPT_MZ) | BIT(OPT_FILTER) | BIT(OPT_JSON), 0,
     "List PE exception handler records (.pdata RUNTIME_FUNCTION)"},
    {"patch", run_patch, HEX_MODE,
     EDITING | DECODING | BIT(OPT_HEX) | BIT(OPT_TEXT) | BIT(OPT_ASM), 0,
     "Overwrite bytes; repeat --offset, --hex, --text and --asm to write more"},
    {"edit-import", run_edit_import, HEX_MODE, EDITING | BIT(OPT_NAME) | BIT(OPT_ORDINAL), 0,
     "Rename or renumber the import that 'imports' lists at --offset"},
    {"calc", run_calc, HEX_MODE, BIT(OPT_EXPR) | BIT(OPT_OFFSET) | BIT(OPT_JSON), 0,
     "Evaluate a 64-bit integer expression, optionally with FILE context"},
    {"crypt", run_crypt, HEX_MODE,
     EDITING | BIT(OPT_COUNT) | BIT(OPT_PROGRAM) | BIT(OPT_SCRIPT) | BIT(OPT_XOR) | BIT(OPT_WIDTH),
     0, "Transform a byte range with a 64-bit Crypt VM program or repeating XOR key"},
    {"extract", run_extract, HEX_MODE,
     BIT(OPT_OFFSET) | BIT(OPT_COUNT) | BIT(OPT_OUTPUT) | BIT(OPT_DEST_OFFSET) |
     BIT(OPT_XOR) | BIT(OPT_JSON), 0,
     "Write a byte range to an output file, with optional offset, append or XOR"},
    {"print-block", run_print_block, HEX_MODE,
     LISTING | DECODING | BIT(OPT_OUTPUT) | BIT(OPT_MODE) | BIT(OPT_SYNTAX), 0,
     "Export a byte range as formatted hex or disassembly text"},
    {"insert", run_insert, HEX_MODE,
     EDITING | BIT(OPT_COUNT), 0,
     "Insert NUL bytes at --offset, growing FILE (with FILE.backup)"},
    {"delete", run_delete, HEX_MODE,
     EDITING | BIT(OPT_COUNT), 0,
     "Delete --count bytes at --offset, truncating FILE (with FILE.backup)"},
    {"copy-block", run_copy_block, HEX_MODE,
     EDITING | BIT(OPT_COUNT) | BIT(OPT_DEST_OFFSET) | BIT(OPT_INSERT), 0,
     "Copy a byte range within FILE (overwrite or --insert, with FILE.backup)"},
    {"move-block", run_move_block, HEX_MODE,
     EDITING | BIT(OPT_COUNT) | BIT(OPT_DEST_OFFSET) | BIT(OPT_INSERT), 0,
     "Move a byte range within FILE (overwrite or --insert, with FILE.backup)"},
    {"fill", run_fill, HEX_MODE,
     EDITING | DECODING | BIT(OPT_COUNT) | BIT(OPT_HEX) | BIT(OPT_TEXT) | BIT(OPT_NOP) |
     BIT(OPT_RANDOM), 0,
     "Fill a byte range with a hex/text pattern, architecture NOPs or random bytes"},
    {"plugin", run_plugin, HEX_MODE,
     BIT(OPT_MODULE) | BIT(OPT_OFFSET) | BIT(OPT_DRY_RUN) | BIT(OPT_JSON), 0,
     "Run a shared-object (.so) plugin against FILE"},
    {"devices", run_devices, HEX_MODE, BIT(OPT_JSON), 0,
     "List Linux block devices discovered from /proc/partitions"},
    {"restore", run_restore, HEX_MODE, BIT(OPT_JOURNAL) | BIT(OPT_DRY_RUN) | BIT(OPT_JSON), 0,
     "Undo a save to a block device, or to its image, from the journal it left"},
};

static const cliCommand *find_command(const char *name) {
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); ++i)
        if (!strcmp(commands[i].name, name))
            return &commands[i];
    return NULL;
}

static int show_help(void) {
    put_text("LHiew " EDITOR_VERSION ", a binary viewer and hex editor\n\n"
             "  lhiew [FILE]                  Open the interactive viewer\n"
             "  lhiew COMMAND FILE [OPTIONS]  Run one command; needs no terminal\n\n"
             "Commands:\n");
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); ++i) {
        put("  %-12s %s\n%-14s", commands[i].name, commands[i].help, "");
        size_t col = 14;
        for (unsigned option = 0; option < OPT_LIMIT; ++option) {
            if (commands[i].options & BIT(option)) {
                size_t len = strlen(option_table[option].name) + 1;
                if (col > 14 && col + len > 88) {
                    put("\n%-14s", "");
                    col = 14;
                }
                put(" %s", option_table[option].name);
                col += len;
            }
        }
        if (commands[i].count) {
            char count_note[32];
            int count_len = snprintf(count_note, sizeof(count_note), " (--count %zu)",
                                     commands[i].count);
            if (col > 14 && count_len > 0 && col + (size_t)count_len > 96) {
                put("\n%-14s", "");
                col = 14;
            }
            put_text(count_note);
        }
        put_text("\n");
    }
    put_text("\nOptions:\n");
    for (size_t i = 0; i < OPT_LIMIT; ++i) {
        const char *value = option_table[i].value ? option_table[i].value : "";
        put("  %-14s %-8s %s\n", option_table[i].name, value, option_table[i].help);
    }
    put_text("\nArchitecture IDs:");
    size_t column = HELP_COLUMNS;
    for (size_t i = 0; i < architecture_profile_count(); ++i) {
        const char *id = architecture_profile(i)->id;
        if (column + strlen(id) >= HELP_COLUMNS) {
            put_text("\n ");
            column = 1;
        }
        put(" %s", id);
        column += strlen(id) + 1;
    }
    put_text("\n\n"
             "Edits overwrite bytes in place and first keep the original in FILE.backup.\n"
             "Exit status: 0 success, 1 search found nothing, 2 error.\n\n"
             "Examples:\n"
             "  lhiew disasm a.out --offset entry --count 10\n"
             "  lhiew search a.out --text GLIBC --json\n"
             "  lhiew patch a.out --offset 0x10 --hex \"90 90\" --dry-run\n");
    return CLI_OK;
}

/* Read the argument at *next and step past it. Returns an option with its value,
   ARG_FILE for an operand, ARG_END, or ARG_INVALID after reporting why. */
static cliArgument read_argument(const cliCommand *command, char ***next, const char **value) {
    const char *argument = **next;
    if (!argument)
        return ARG_END;
    ++*next;
    *value = argument;
    if (argument[0] != '-')
        return ARG_FILE;
    size_t length = strcspn(argument, "=");
    const char *attached = argument[length] ? argument + length + 1 : NULL;
    cliArgument option = 0;
    while (option < OPT_LIMIT && (strncmp(option_table[option].name, argument, length) ||
                                  option_table[option].name[length]))
        option++;
    if (option == OPT_LIMIT || !((command->options | BIT(OPT_HELP)) & BIT(option))) {
        report("%s does not take '%s'; see 'lhiew help'", command->name, argument);
        return ARG_INVALID;
    }
    if (!option_table[option].value) {
        if (attached) {
            report("%s takes no value", option_table[option].name);
            return ARG_INVALID;
        }
        *value = "";
    } else if (attached) {
        *value = attached;
    } else if (**next) {
        *value = *(*next)++;
    } else {
        report("%s needs a value", option_table[option].name);
        return ARG_INVALID;
    }
    return option;
}

static int read_nonneg_number(const char *text, size_t *number) {
    char *end;
    if (!text || text[0] < '0' || text[0] > '9')
        return 0;
    errno = 0;
    unsigned long long value = strtoull(text, &end, 10);
    if (*end || errno || (size_t)value != value)
        return 0;
    *number = (size_t)value;
    return 1;
}

static int read_number(const char *text, size_t *number) {
    char *end;
    int hex = text[0] == '0' && (text[1] == 'x' || text[1] == 'X');
    errno = 0;
    unsigned long long value = strtoull(text, &end, hex ? 16 : 10);
    if (text[0] < '0' || text[0] > '9' || *end || errno || !value || (size_t)value != value)
        return 0;
    *number = (size_t)value;
    return 1;
}

static int read_options(cliOptions *options, const char **file) {
    char **next = options->arguments;
    const char *value;
    cliArgument argument;
    while ((argument = read_argument(options->command, &next, &value)) != ARG_END) {
        if (argument == ARG_INVALID)
            return 0;
        if (argument != ARG_FILE) {
            options->values[argument] = value;
        } else if (*file) {
            report("%s takes one FILE, not '%s' too", options->command->name, value);
            return 0;
        } else {
            *file = value;
        }
    }
    json = options->values[OPT_JSON] != NULL;
    options->count = options->command->count;
    value = options->values[OPT_COUNT];
    if (value && !read_number(value, &options->count)) {
        report("--count '%s' is not a positive number", value);
        return 0;
    }
    return 1;
}

/* The options that stand for settings of the text view. */
static int set_text_options(const cliOptions *options) {
    static const struct { cliArgument option; const char *setting, *values; } settings[] = {
        {OPT_WRAP, "Wrap", "on, off or auto"},
        {OPT_EOL, "LineFeed", "auto, crlf, lf, cr or none"},
        {OPT_TABS, "Tab", "on, off or auto"},
        {OPT_TAB_SIZE, "TabSize", "a number from 1 to 64"},
    };
    for (size_t i = 0; i < sizeof(settings) / sizeof(settings[0]); ++i) {
        const char *value = options->values[settings[i].option];
        if (value && !config_set_text_option(settings[i].setting, value)) {
            report("%s '%s' is not %s", option_table[settings[i].option].name, value,
                   settings[i].values);
            return 0;
        }
    }
    if (options->values[OPT_TABS] || options->values[OPT_TAB_SIZE]) {
        const char *reason = global_cfg.text_ending == TEXT_ENDING_NONE
            ? "--eol none has none"
            : global_cfg.text_ending == TEXT_ENDING_AUTO && global_cfg.text_rows == TEXT_ROWS_FIXED
            ? "add --wrap, or --eol with crlf, lf or cr" : NULL;
        if (reason) {
            report("tabs expand only in rows that start at line endings: %s", reason);
            return 0;
        }
    }
    return 1;
}

/* Reach the state the viewer has after opening file and choosing a view. */
static int open_view(const cliOptions *options, const char *file) {
    /* Instruction text is never cut by default. */
    size_t width = options->command->mode == DISASSEMBLER_MODE ? 256 : 80, profile = 0;
    if (!strcmp(options->command->name, "print-block") &&
        options->values[OPT_MODE] && !strcasecmp(options->values[OPT_MODE], "disasm"))
        width = 256;
    const char *value = options->values[OPT_WIDTH];
    if (value && strcmp(options->command->name, "crypt") != 0 &&
        (!read_number(value, &width) || width < SCREENCOLS_MIN || width > UINT16_MAX)) {
        report("--width '%s' is not from %d to %d", value, SCREENCOLS_MIN, UINT16_MAX);
        return 0;
    }
    const char *architecture = options->values[OPT_ARCH];
    if (architecture && !architecture_find(architecture, &profile)) {
        report("unknown architecture '%s'; 'lhiew help' lists the IDs", architecture);
        return 0;
    }
    int intel_syntax = 0;
    const char *syntax = options->values[OPT_SYNTAX];
    if (syntax) {
        if (!strcasecmp(syntax, "intel")) {
            intel_syntax = 1;
        } else if (strcasecmp(syntax, "att")) {
            report("unknown syntax '%s'; use att or intel", syntax);
            return 0;
        }
    }
    init_editor(24, width);
    global_cfg.full_offsets = 1;     /* No status bar shows the upper half. */
    global_cfg.intel_syntax = intel_syntax;
    if (!set_text_options(options))
        return 0;
    if (!open_file(file)) {
        report("cannot open '%s': %s", file,
               errno == EINVAL ? "Not a regular file or block device" : strerror(errno));
        return 0;
    }
    const char *slice_arg = options->values[OPT_SLICE];
    if (slice_arg) {
        size_t slice_index = 0;
        if (!read_nonneg_number(slice_arg, &slice_index)) {
            report("--slice '%s' is not a non-negative integer", slice_arg);
            return 0;
        }
        if (!architecture_select_slice(slice_index)) {
            report("--slice %zu: %s", slice_index, global_cfg.statusmsg);
            return 0;
        }
    }
    if (options->values[OPT_MZ]) {
        const binaryInfo *info = architecture_binary_info();
        if (!info || info->format != BINARY_FORMAT_MZ) {
            if (!architecture_toggle_mz_header()) {
                report("%s", global_cfg.statusmsg);
                return 0;
            }
        }
    }
    if (architecture)
        architecture_select(profile);
    editor_change_mode(options->command->mode);
    const char *base = options->values[OPT_BASE];
    int base_relative = base && base[0] == '*';
    if (base && !base_relative && !addressing_rebase(base, strlen(base))) {
        report("--base '%s': %s", base, global_cfg.statusmsg);
        return 0;
    }
    value = options->values[OPT_AROUND] ? options->values[OPT_AROUND]
                                        : options->values[OPT_OFFSET];
    if (value && !go_to(value))
        return 0;
    if (base && base_relative && !addressing_rebase(base, strlen(base))) {
        report("--base '%s': %s", base, global_cfg.statusmsg);
        return 0;
    }
    return 1;
}

static int run_command(int argc, char *argv[]) {
    const char *name = argc > 1 ? argv[1] : "";
    if (!strcmp(name, "help") || !strcmp(name, "--help") || !strcmp(name, "-h"))
        return show_help();
    if (!strcmp(name, "--version")) {
        put_text("LHiew " EDITOR_VERSION "\n");
        return CLI_OK;
    }
    cliOptions options = {.command = find_command(name)};
    if (!options.command) {
        if (argc < 2 || access(name, F_OK) == 0)
            return report("the viewer needs a terminal; 'lhiew help' lists commands that do not");
        return report("'%s' is not a command, and opening it as a file fails: %s; "
                      "see 'lhiew help'", name, strerror(errno));
    }
    const char *file = NULL;
    options.arguments = argv + 2;
    if (!read_options(&options, &file))
        return CLI_ERROR;
    if (options.values[OPT_HELP])
        return show_help();
    if (options.command->run == run_devices) {
        if (file)
            return report("devices does not take a FILE");
        init_editor(24, 80);
    } else if (!file) {
        if (options.command->run != run_calc)
            return report("%s needs a FILE; see 'lhiew help'", name);
        if (options.values[OPT_OFFSET])
            return report("calc --offset needs a FILE");
        init_editor(24, 80);
    } else if (!open_view(&options, file)) {
        return CLI_ERROR;
    }
    int status = options.command->run(&options);
    if (status != CLI_ERROR && file_report_error()) {
        flush_output();
        return report_status();
    }
    if (status != CLI_ERROR && !json) {
        flush_output();
        if (!output_error && architecture_report_archive())
            report_status();
    }
    return status;
}

int cli_requested(int argc, char *argv[]) {
    if (!isatty(STDIN_FILENO))
        return 1;
    if (argc < 2)
        return 0;
    if (!strcmp(argv[1], "help") || !strcmp(argv[1], "--help") ||
        !strcmp(argv[1], "-h") || !strcmp(argv[1], "--version"))
        return 1;
    if (config_is_viewer_flag(argv[1]))
        return 0;
    /* An existing file opens in the viewer even if it is named like a command,
       unless the arguments after it can only belong to that command. */
    return access(argv[1], F_OK) != 0 || (argc > 2 && find_command(argv[1]));
}

/* Occupy closed standard streams. A file opened for editing would otherwise get
   such a descriptor, and the output meant for the stream would overwrite it. */
static int reserve_standard_streams(void) {
    for (int stream = STDIN_FILENO; stream <= STDERR_FILENO; ++stream)
        if (fcntl(stream, F_GETFD) < 0 && open("/dev/null", O_RDONLY) != stream)
            return 0;
    return 1;
}

int cli_main(int argc, char *argv[]) {
    if (!reserve_standard_streams())
        return report("cannot open /dev/null: %s", strerror(errno));
    int status = run_command(argc, argv);
    if (status != CLI_ERROR)
        flush_output();
    executable_free(&records);
    free_append_buffer(&out);
    if (output_error)
        status = report("cannot write output: %s", strerror(output_error));
    return status;
}
