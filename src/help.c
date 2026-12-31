#include "lhiew/types.h"
#include "lhiew/help.h"
#include "lhiew/block.h"
#include "lhiew/input.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define HELP_MAX_SECTIONS   128
#define HELP_MAX_FILE_BYTES (2u * 1024u * 1024u)
#define HELP_HISTORY_MAX    32

typedef struct helpDoc {
    helpSection *sections;
    size_t       count;
} helpDoc;

typedef struct helpHistoryEntry {
    size_t section;
    size_t line;
    size_t scroll;
} helpHistoryEntry;

static helpDoc active_doc;
static int doc_initialized;
static int atexit_registered;
static helpHistoryEntry history[HELP_HISTORY_MAX];
static size_t history_count;

static const char *const BUILTIN_HELP_PARTS[] = {
    "[HiewHelp 7.00]\n"
    "; Built-in LHiew interactive reference (Hiew 7.00+ help format)\n"
    "\n"
    "[General]\n"
    "LHiew - Linux Terminal Binary Viewer & Hex Editor\n"
    "\n"
    "View Modes:\n"
    "  m              Next view: Text -> Hex -> Disassembler\n"
    "  Enter / Ctrl-M Previous view\n"
    "  F4             Choose a view from a menu; F4 F4 is the next view\n"
    "                 A new view shows the cursor in the middle of the screen\n"
    "  F1             Open context-sensitive help\n"
    "  F3             Enter in-place hex edit mode\n"
    "  F5 / g         Go to file offset, .VA, +/-rel, OEP, or END\n"
    "  F7 / s         Search hex bytes, ASCII, or instructions\n"
    "  F8 / b         Open executable browser (ELF/PE/TE/Mach-O/NE/LE/LX/MZ/NLM)\n"
    "  F11            Open external .so plugin launcher\n"
    "  F12            Open user symbols & comments browser\n"
    "  $              Copy current offset or .VA to clipboard\n"
    "  Ctrl-Z         Suspend editor to shell\n"
    "  Ctrl-Q / ^C    Quit (prompts to save or discard pending edits)\n"
    "\n"
    "Text View:\n"
    "  F2             Wrap lines at the screen edge, or scroll them\n"
    "  F6             Next line ending: auto, CR LF, LF, CR, none\n"
    "  Ctrl-F6        Expand tabs, or show them in one column\n"
    "  Ctrl-Left/Right  Scroll long lines sideways\n"
    "  Alt-F8         Next character table\n"
    "\n"
    "Topics:\n"
    "  +[Navigation]  +[Hex Editing]  +[Blocks]  +[Search & Strings]\n"
    "  +[Disassembler]  +[Executables]  +[Tools & Macros]\n"
    "\n",

    "[Navigation]\n"
    "Cursor, Paging, Goto, Rebasing & Bookmarks:\n"
    "  Arrows / hjkl  Move cursor by byte or row/instruction\n"
    "  PgUp / PgDn    Scroll by one screen (instructions in Disasm)\n"
    "  Home / End     Jump to start or end of current row/instruction\n"
    "  Ctrl-Home/End  Jump to first or last byte of file\n"
    "  F5 / g         Goto prompt: hex, 0x..., Nt dec, +/-rel, .VA, OEP, END\n"
    "  Up / Down/PgDn Recall Goto input history inside F5 prompt\n"
    "  Ctrl-F5        Manual rebase (base at 0 or *XX for cursor; ^F5*2 = *0)\n"
    "  Backspace      Pop jump return stack\n"
    "  + / -          Save / restore active per-mode bookmark (slots 1..8)\n"
    "  Alt-1..Alt-8   Restore bookmark slot 1..8 for current mode\n"
    "  Alt-- / Alt-0  Delete active bookmark / clear mode bookmarks\n"
    "  Ctrl-Left/Rt   Horizontal scroll in Text mode (step 8)\n"
    "                 Wrap, Tab, TabSize, Utf8 in lhiew.ini shape its rows\n"
    "  Alt-F8         Cycle character translation table (XLT; XlatFile in ini)\n"
    "  $              Copy current offset (or .VA if mapped/rebased)\n"
    "\n"
    "See also: +[General]  +[Disassembler]  +[Blocks]\n"
    "\n",

    "[Hex Editing]\n"
    "In-Place Overwrite Editing (Mandatory <file>.backup):\n"
    "  F3             Begin edit session (creates/checks <file>.backup)\n"
    "  0-9 / a-f      Overwrite high/low nibble in HEX pane\n"
    "  Tab            Toggle HEX / ASCII pane (or inline assembler in Disasm)\n"
    "  Ctrl-U         Undo last single-byte or multi-byte patch\n"
    "  Ctrl-R         Redo undone edit\n"
    "  F9             Save pending changes to disk\n"
    "  Esc / F10      Leave edit mode (prompts s=save / d=discard if dirty)\n"
    "  F5 / F7 / F8   Goto, Search, and Executable browser remain active\n"
    "\n"
    "Note: These keys never change file size (see +[Blocks] for those that do);\n"
    "existing .backup files are kept.\n"
    "\n"
    "See also: +[General]  +[Blocks]  +[Disassembler]\n"
    "\n",

    "[Blocks]\n"
    "Block Selection, File I/O, Fill & Color Markers:\n"
    "  *              Set anchor / close block range / clear block\n"
    "  Ctrl-* / ^A    Select entire file\n"
    "  Alt-*          Resize nearest block boundary to cursor\n"
    "  [ / ]          Jump to start / end of marked block\n"
    "  Shift-Up/Down  Shift marked block by one row in Hex mode\n"
    "  F2             PutBlk: write block to file (offset, * append, XOR)\n"
    "  Ctrl-F2        GetBlk: import bytes from file into block (XOR)\n"
    "  Alt-F2         Fill block with hex/text pattern, NOPs, or random bytes;\n"
    "                 without a block in Code: turn the instruction into NOPs\n"
    "  Shift-F2       Delete block and shorten the file (outside editing)\n"
    "  Shift-F3       Insert NUL bytes at cursor (outside editing)\n"
    "  Shift-F5       Copy block; Ins switches overwrite / insert\n"
    "  Shift-F6       Move block to cursor (overwrite, or insert after Ins)\n"
    "  Shift-F4       Export block as formatted hex or disassembly text to a file,\n"
    "                 or to the clipboard with * as the path (up to 64 KiB)\n"
    "  Alt-M          Assign color marker to block (or remove under cursor)\n"
    "  Shift-Alt-M    Assign next palette color marker to block\n"
    "  Alt-N / S-A-N  Jump to next / previous color marker\n"
    "\n"
    "See also: +[General]  +[Hex Editing]  +[Search & Strings]\n"
    "\n",

    "[Search & Strings]\n"
    "Byte, Wildcard, Instruction Sequence Search & Strings:\n"
    "  F7 / s         Open search prompt\n"
    "  Tab            Switch Hex / ASCII text search mode\n"
    "  Alt-? / ??     Insert single-byte wildcard in hex search\n"
    "  F4             Toggle Whole File (F) / Marked Block (B) search scope\n"
    "  F6 / Alt-I     Toggle case-insensitive ASCII search\n"
    "  F7 (in prompt) Toggle Disassembler instruction sequence search (/ sep)\n"
    "  F10 (in prompt) Jump to last aborted search offset (F7-F10)\n"
    "  n / N          Repeat search forward (>) / backward (<)\n"
    "  Shift-F7       Repeat search in active direction\n"
    "  Ctrl-F7        FindOtherByte: skip identical bytes at cursor\n"
    "  Alt-S / S-A-S  Yank 16 / 48 bytes at cursor into search pattern\n"
    "  Alt-F6         Text Strings extractor (ASCII / UTF-16LE, wildcards)\n"
    "\n"
    "See also: +[General]  +[Blocks]  +[Disassembler]\n"
    "\n",

    "[Disassembler]\n"
    "Multi-Architecture Decoding, Analysis & Inline Assembler:\n"
    "  Shift-F1 / a   Open architecture selector (Auto + 32 CPU profiles)\n"
    "  o              Cycle x86 modes (real16 / 16 / 32 / 64)\n"
    "  e              Jump to detected executable entry point\n"
    "  i              Toggle x86 Intel / AT&T syntax\n"
    "  /              Force instruction resynchronization at cursor\n"
    "  1-9 / A-Z (!N) Follow one-touch direct branch target [1]..[Z]\n"
    "  0 / Backspace  Return from branch jump (64-entry stack)\n"
    "                 JumpTable in lhiew.ini sets these keys\n"
    "  Ctrl-G / G     Follow 32/64-bit pointer under cursor\n"
    "  F6 / Ctrl-F6   Find cross-references (Refer) / jump to next xref\n"
    "  A / F3+Tab     Inline x86-16/32/64 & AVX assembler (F4 picks variant)\n"
    "\n"
    "See also: +[General]  +[Navigation]  +[Executables]\n"
    "\n",

    "[Executables]\n"
    "Executable Header, Import, Export, Resource & Exception Browser:\n"
    "  F8 / b         Open browser (ELF, PE/PE32+, TE, Mach-O, NE/LE/LX/MZ/NLM)\n"
    "  Tab            Cycle Imports / Headers / Exports / Resources / Exceptions\n"
    "  F7 / /         Filter visible rows with Hiew wildcards (* ? {a-z} !)\n"
    "  Enter          Jump to selected table/header/symbol raw file offset\n"
    "  F3             Edit fixed-width import name, ordinal, or PE header field\n"
    "  F2             Extract selected PE resource to a file\n"
    "  F9             Save staged executable edits\n"
    "  Esc            Clear active filter or close browser\n"
    "\n"
    "See also: +[General]  +[Disassembler]  +[Hex Editing]\n"
    "\n",

    "[Tools & Macros]\n"
    "Calculator, Symbols, Macros, Plugins, Sessions & Mouse:\n"
    "  Alt-= / =      64-bit programmer calculator (@b/@w/@d/@q, #b..q, @o/@O)\n"
    "  Shift-F12 / :  Add/edit user symbol name at cursor (.names)\n"
    "  ;              Add/edit inline disassembly comment at cursor\n"
    "  F12            Open Names browser (filter, F6 shift offsets)\n"
    "                 Changes are saved to FILE.names at once\n"
    "  Ctrl-.         Start/stop recording keyboard Macro0\n"
    "  Ctrl-0..Ctrl-8 Replay Macro0..Macro8\n"
    "  Ctrl--         Open Macro Manager (F2/F4/F5/F8/F9/F10/Alt-F1/Alt-F2)\n"
    "  F11            Open external .so plugin launcher (hemkeys.ini)\n"
    "  Ctrl-F10       Save viewer session (.sav)\n"
    "  Mouse = On     Enable SGR terminal mouse (click & wheel) in lhiew.ini\n"
    "\n"
    "See also: +[General]  +[Navigation]  +[Hex Editing]\n"
    "[End]\n",
};

static void free_doc(helpDoc *doc) {
    if (!doc)
        return;
    for (size_t i = 0; i < doc->count; ++i) {
        for (size_t j = 0; j < doc->sections[i].line_count; ++j)
            free(doc->sections[i].lines[j]);
        free(doc->sections[i].lines);
        free(doc->sections[i].links);
    }
    free(doc->sections);
    doc->sections = NULL;
    doc->count = 0;
}

void help_free(void) {
    free_doc(&active_doc);
    doc_initialized = 0;
    history_count = 0;
}

static int valid_version_header(const char *line, size_t len) {
    static const char prefix[] = "[HiewHelp ";
    const size_t prefix_len = sizeof(prefix) - 1;
    if (len <= prefix_len + 1 || strncmp(line, prefix, prefix_len) != 0 ||
        line[len - 1] != ']')
        return 0;
    size_t ver_len = len - prefix_len - 1;
    int has_digit = 0;
    for (size_t i = 0; i < ver_len; ++i) {
        unsigned char c = (unsigned char)line[prefix_len + i];
        if (isdigit(c))
            has_digit = 1;
        else if (c != '.')
            return 0;
    }
    return has_digit;
}

static int append_link(helpSection *sec, size_t line_idx, size_t col,
                       size_t span_len, const char *target, size_t target_len) {
    if (!target_len || target_len >= HELP_SECTION_NAME_MAX)
        return 1; /* Ignore empty or overlong bracket tokens. */
    helpLink *grown = realloc(sec->links, (sec->link_count + 1) * sizeof(*grown));
    if (!grown)
        return 0;
    sec->links = grown;
    helpLink *link = &sec->links[sec->link_count++];
    link->line = line_idx;
    link->col = col;
    link->length = span_len;
    memcpy(link->target, target, target_len);
    link->target[target_len] = '\0';
    return 1;
}

static int scan_line_links(helpSection *sec, size_t line_idx, const char *line, size_t len) {
    for (size_t i = 0; i + 3 < len; ++i) {
        if (line[i] == '+' && line[i + 1] == '[') {
            size_t start = i + 2;
            size_t close = start;
            while (close < len && line[close] != ']' && line[close] != '[')
                close++;
            if (close < len && line[close] == ']' && close > start) {
                if (!append_link(sec, line_idx, i, close - i + 1,
                                 line + start, close - start))
                    return 0;
                i = close;
            }
        }
    }
    return 1;
}

static int append_section(helpDoc *doc, const char *name, size_t name_len) {
    if (!name_len || name_len >= HELP_SECTION_NAME_MAX || doc->count >= HELP_MAX_SECTIONS)
        return 0;
    helpSection *grown = realloc(doc->sections, (doc->count + 1) * sizeof(*grown));
    if (!grown)
        return 0;
    doc->sections = grown;
    helpSection *sec = &doc->sections[doc->count++];
    memset(sec, 0, sizeof(*sec));
    memcpy(sec->name, name, name_len);
    sec->name[name_len] = '\0';
    return 1;
}

static int append_section_line(helpSection *sec, const char *line, size_t len) {
    char *copy = malloc(len + 1);
    if (!copy)
        return 0;
    if (len)
        memcpy(copy, line, len);
    copy[len] = '\0';

    char **grown = realloc(sec->lines, (sec->line_count + 1) * sizeof(*grown));
    if (!grown) {
        free(copy);
        return 0;
    }
    sec->lines = grown;
    size_t idx = sec->line_count++;
    sec->lines[idx] = copy;
    return scan_line_links(sec, idx, copy, len);
}

static int parse_help_doc(const char *text, size_t length, helpDoc *out) {
    *out = (helpDoc){0};
    if (!text || !length || length > HELP_MAX_FILE_BYTES)
        return 0;
    if (memchr(text, '\0', length) != NULL)
        return 0;

    int seen_header = 0;
    size_t pos = 0;

    while (pos < length) {
        size_t line_start = pos;
        while (pos < length && text[pos] != '\n')
            pos++;
        size_t line_len = pos - line_start;
        if (pos < length && text[pos] == '\n')
            pos++;
        if (line_len > 0 && text[line_start + line_len - 1] == '\r')
            line_len--;

        const char *line = text + line_start;

        /* Trim trailing spaces when inspecting directives/comments. */
        size_t trimmed_end = line_len;
        while (trimmed_end > 0 && (line[trimmed_end - 1] == ' ' || line[trimmed_end - 1] == '\t'))
            trimmed_end--;

        if (!seen_header) {
            size_t lead = 0;
            while (lead < trimmed_end && (line[lead] == ' ' || line[lead] == '\t'))
                lead++;
            if (lead == trimmed_end || line[lead] == ';')
                continue;
            if (!valid_version_header(line + lead, trimmed_end - lead)) {
                free_doc(out);
                return 0;
            }
            seen_header = 1;
            continue;
        }

        /* Comment lines start with ';' at column 0 (preserving indented ';' help text). */
        if (line_len > 0 && line[0] == ';')
            continue;

        /* Hiew's own file has a remark after [End]. */
        if (line_len >= 5 && strncasecmp(line, "[End]", 5) == 0 &&
            (line_len == 5 || line[5] == ' ' || line[5] == '\t'))
            break;

        /* Section headers start with '[' at column 0 and end with ']'. */
        if (trimmed_end >= 3 && line[0] == '[' && line[trimmed_end - 1] == ']') {
            size_t name_len = trimmed_end - 2;
            const char *name = line + 1;
            if (!append_section(out, name, name_len)) {
                free_doc(out);
                return 0;
            }
            continue;
        }

        /* What precedes the first section describes the file. */
        if (!out->count)
            continue;

        if (!append_section_line(&out->sections[out->count - 1], line, line_len)) {
            free_doc(out);
            return 0;
        }
    }

    if (!seen_header || !out->count) {
        free_doc(out);
        return 0;
    }
    /* Trim trailing blank lines from each section so END lands on content. */
    for (size_t i = 0; i < out->count; ++i) {
        helpSection *sec = &out->sections[i];
        while (sec->line_count > 1 && sec->lines[sec->line_count - 1][0] == '\0') {
            free(sec->lines[--sec->line_count]);
        }
    }
    return 1;
}

static void register_cleanup(void) {
    if (!atexit_registered) {
        atexit(help_free);
        atexit_registered = 1;
    }
}

static int parse_builtin_doc(helpDoc *out) {
    append_buffer ab = ABUF_INIT;
    for (size_t i = 0; i < sizeof(BUILTIN_HELP_PARTS) / sizeof(BUILTIN_HELP_PARTS[0]); ++i) {
        size_t part_len = strlen(BUILTIN_HELP_PARTS[i]);
        append_to_buffer(&ab, BUILTIN_HELP_PARTS[i], part_len);
    }
    int ok = ab.buffer && parse_help_doc(ab.buffer, ab.len, out);
    free_append_buffer(&ab);
    return ok;
}

static void ensure_loaded(void) {
    if (doc_initialized && active_doc.count)
        return;
    helpDoc builtin;
    if (parse_builtin_doc(&builtin)) {
        free_doc(&active_doc);
        active_doc = builtin;
        doc_initialized = 1;
        register_cleanup();
    }
}

int help_load_buffer(const char *text, size_t length) {
    helpDoc parsed;
    if (!parse_help_doc(text, length, &parsed))
        return 0;
    free_doc(&active_doc);
    active_doc = parsed;
    doc_initialized = 1;
    history_count = 0;
    if (global_cfg.help_section >= active_doc.count) {
        global_cfg.help_section = 0;
        global_cfg.help_line = 0;
        global_cfg.help_scroll = 0;
        global_cfg.help_link_index = 0;
    }
    register_cleanup();
    return 1;
}

int help_load_file(const char *path) {
    if (!path || !path[0])
        return 0;
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return 0;

    char *buf = malloc(HELP_MAX_FILE_BYTES + 1);
    if (!buf) {
        fclose(fp);
        return 0;
    }
    size_t nread = fread(buf, 1, HELP_MAX_FILE_BYTES + 1, fp);
    int io_err = ferror(fp);
    fclose(fp);

    if (io_err || !nread || nread > HELP_MAX_FILE_BYTES) {
        free(buf);
        return 0;
    }
    int ok = help_load_buffer(buf, nread);
    free(buf);
    return ok;
}

void help_reset_builtin(void) {
    helpDoc builtin;
    if (parse_builtin_doc(&builtin)) {
        free_doc(&active_doc);
        active_doc = builtin;
        doc_initialized = 1;
        history_count = 0;
        global_cfg.help_section = 0;
        global_cfg.help_line = 0;
        global_cfg.help_scroll = 0;
        global_cfg.help_link_index = 0;
        register_cleanup();
    }
}

size_t help_section_count(void) {
    ensure_loaded();
    return active_doc.count;
}

const helpSection *help_section(size_t index) {
    ensure_loaded();
    return index < active_doc.count ? &active_doc.sections[index] : NULL;
}

int help_find_section(const char *name, size_t *index) {
    ensure_loaded();
    if (!name || !name[0])
        return 0;
    for (size_t i = 0; i < active_doc.count; ++i) {
        if (strcasecmp(active_doc.sections[i].name, name) == 0) {
            if (index)
                *index = i;
            return 1;
        }
    }
    return 0;
}

const char *help_context_section_name(void) {
    if (global_cfg.executable_browser)
        return "Executables";
    if (global_cfg.search_prompt || global_cfg.strings_browser)
        return "Search & Strings";
    if (global_cfg.block_ops_prompt || global_cfg.color_picker)
        return "Blocks";
    if (global_cfg.macro_manager || global_cfg.calc_prompt ||
        global_cfg.plugin_menu || global_cfg.names_browser || global_cfg.names_prompt)
        return "Tools & Macros";
    if (global_cfg.goto_prompt || global_cfg.rebase_prompt)
        return "Navigation";
    if (global_cfg.asm_prompt || global_cfg.refer_browser || global_cfg.architecture_menu)
        return "Disassembler";
    if (global_cfg.editing)
        return "Hex Editing";
    if (global_cfg.mode == DISASSEMBLER_MODE)
        return "Disassembler";
    if (global_cfg.mode == HEX_MODE && block_has_selection())
        return "Blocks";
    return "General";
}

static void clamp_help_view(void) {
    ensure_loaded();
    if (!active_doc.count) {
        global_cfg.help_section = 0;
        global_cfg.help_line = 0;
        global_cfg.help_scroll = 0;
        global_cfg.help_link_index = 0;
        return;
    }
    if (global_cfg.help_section >= active_doc.count)
        global_cfg.help_section = 0;
    const helpSection *sec = &active_doc.sections[global_cfg.help_section];
    if (!sec->line_count) {
        global_cfg.help_line = 0;
        global_cfg.help_scroll = 0;
        global_cfg.help_link_index = 0;
        return;
    }
    if (global_cfg.help_line >= sec->line_count)
        global_cfg.help_line = sec->line_count - 1;
    size_t visible = global_cfg.screenrows > 1 ? global_cfg.screenrows - 1 : 1;
    if (global_cfg.help_line < global_cfg.help_scroll)
        global_cfg.help_scroll = global_cfg.help_line;
    if (global_cfg.help_line >= global_cfg.help_scroll + visible)
        global_cfg.help_scroll = global_cfg.help_line - visible + 1;
    size_t max_scroll = sec->line_count > visible ? sec->line_count - visible : 0;
    if (global_cfg.help_scroll > max_scroll)
        global_cfg.help_scroll = max_scroll;
}

static size_t links_on_line(const helpSection *sec, size_t line_idx) {
    size_t n = 0;
    for (size_t i = 0; i < sec->link_count; ++i) {
        if (sec->links[i].line == line_idx)
            n++;
    }
    return n;
}

static const helpLink *nth_link_on_line(const helpSection *sec, size_t line_idx, size_t nth) {
    size_t seen = 0;
    for (size_t i = 0; i < sec->link_count; ++i) {
        if (sec->links[i].line == line_idx) {
            if (seen == nth)
                return &sec->links[i];
            seen++;
        }
    }
    return NULL;
}

static void push_history(void) {
    if (history_count == HELP_HISTORY_MAX) {
        memmove(&history[0], &history[1], (HELP_HISTORY_MAX - 1) * sizeof(history[0]));
        history_count = HELP_HISTORY_MAX - 1;
    }
    history[history_count++] = (helpHistoryEntry){
        .section = global_cfg.help_section,
        .line = global_cfg.help_line,
        .scroll = global_cfg.help_scroll,
    };
}

static void switch_section(size_t target, int record_history) {
    if (target >= active_doc.count)
        return;
    if (record_history && target != global_cfg.help_section)
        push_history();
    global_cfg.help_section = target;
    global_cfg.help_line = 0;
    global_cfg.help_scroll = 0;
    global_cfg.help_link_index = 0;
    global_cfg.statusmsg[0] = '\0';
}

void help_open_section(const char *section_name) {
    ensure_loaded();
    size_t idx = 0;
    if (!section_name || !help_find_section(section_name, &idx))
        idx = 0;
    history_count = 0;
    global_cfg.help_viewer = 1;
    global_cfg.help_section = idx;
    global_cfg.help_line = 0;
    global_cfg.help_scroll = 0;
    global_cfg.help_link_index = 0;
    global_cfg.statusmsg[0] = '\0';
}

void help_open(void) {
    help_open_section(help_context_section_name());
}

void help_close(void) {
    global_cfg.help_viewer = 0;
    history_count = 0;
    global_cfg.statusmsg[0] = '\0';
}

static void follow_link(const helpLink *link) {
    size_t target = 0;
    if (!link) {
        editor_set_status_message("No +[Section] link on this line (Tab switches topic)");
        return;
    }
    if (!help_find_section(link->target, &target)) {
        editor_set_status_message("Help topic [%s] not found", link->target);
        return;
    }
    switch_section(target, 1);
}

void help_keypress(int key) {
    ensure_loaded();
    if (!active_doc.count) {
        if (key == '\x1b' || key == F1_KEY)
            help_close();
        return;
    }
    clamp_help_view();
    const helpSection *sec = &active_doc.sections[global_cfg.help_section];
    size_t visible = global_cfg.screenrows > 1 ? global_cfg.screenrows - 1 : 1;

    if (key == MOUSE_EVENT) {
        if (global_cfg.last_mouse_release)
            return;
        int base = global_cfg.last_mouse_button & ~28;
        if (base == 64) {
            if (global_cfg.help_line > 0) {
                global_cfg.help_line--;
                global_cfg.help_link_index = 0;
            }
            clamp_help_view();
            return;
        }
        if (base == 65) {
            if (sec->line_count && global_cfg.help_line + 1 < sec->line_count) {
                global_cfg.help_line++;
                global_cfg.help_link_index = 0;
            }
            clamp_help_view();
            return;
        }
        if (base == 0 && global_cfg.last_mouse_row >= 2 &&
            global_cfg.last_mouse_row <= global_cfg.screenrows) {
            size_t clicked_line = global_cfg.help_scroll + (global_cfg.last_mouse_row - 2);
            if (clicked_line < sec->line_count) {
                global_cfg.help_line = clicked_line;
                global_cfg.help_link_index = 0;
                size_t col = global_cfg.last_mouse_col ? global_cfg.last_mouse_col - 1 : 0;
                for (size_t i = 0; i < sec->link_count; ++i) {
                    const helpLink *lnk = &sec->links[i];
                    if (lnk->line == clicked_line &&
                        col >= lnk->col && col < lnk->col + lnk->length) {
                        follow_link(lnk);
                        return;
                    }
                }
            }
        }
        return;
    }

    switch (key) {
        case '\x1b':
        case F1_KEY:
            help_close();
            return;
        case '\t':
            switch_section((global_cfg.help_section + 1) % active_doc.count, 1);
            return;
        case SHIFT_TAB:
            switch_section((global_cfg.help_section + active_doc.count - 1) % active_doc.count, 1);
            return;
        case 127:
        case CTRL_KEY('h'):
            if (history_count > 0) {
                helpHistoryEntry prev = history[--history_count];
                global_cfg.help_section = prev.section;
                global_cfg.help_line = prev.line;
                global_cfg.help_scroll = prev.scroll;
                global_cfg.help_link_index = 0;
                global_cfg.statusmsg[0] = '\0';
                clamp_help_view();
            }
            return;
        case ARROW_UP:
        case 'k':
            if (global_cfg.help_line > 0) {
                global_cfg.help_line--;
                global_cfg.help_link_index = 0;
                clamp_help_view();
            }
            return;
        case ARROW_DOWN:
        case 'j':
            if (sec->line_count && global_cfg.help_line + 1 < sec->line_count) {
                global_cfg.help_line++;
                global_cfg.help_link_index = 0;
                clamp_help_view();
            }
            return;
        case PAGE_UP:
            global_cfg.help_line = global_cfg.help_line > visible
                ? global_cfg.help_line - visible : 0;
            global_cfg.help_link_index = 0;
            clamp_help_view();
            return;
        case PAGE_DOWN:
            if (sec->line_count) {
                size_t last = sec->line_count - 1;
                global_cfg.help_line = last - global_cfg.help_line < visible
                    ? last : global_cfg.help_line + visible;
                global_cfg.help_link_index = 0;
                clamp_help_view();
            }
            return;
        case HOME_KEY:
        case CTRL_HOME:
            global_cfg.help_line = 0;
            global_cfg.help_scroll = 0;
            global_cfg.help_link_index = 0;
            return;
        case END_KEY:
        case CTRL_END:
            if (sec->line_count) {
                global_cfg.help_line = sec->line_count - 1;
                global_cfg.help_link_index = 0;
                clamp_help_view();
            }
            return;
        case ARROW_LEFT:
        case 'h': {
            size_t count = links_on_line(sec, global_cfg.help_line);
            if (count > 1) {
                global_cfg.help_link_index = global_cfg.help_link_index
                    ? global_cfg.help_link_index - 1 : count - 1;
            }
            return;
        }
        case ARROW_RIGHT:
        case 'l': {
            size_t count = links_on_line(sec, global_cfg.help_line);
            if (count > 1)
                global_cfg.help_link_index = (global_cfg.help_link_index + 1) % count;
            return;
        }
        case '\r':
        case '\n': {
            size_t count = links_on_line(sec, global_cfg.help_line);
            size_t idx = count ? (global_cfg.help_link_index % count) : 0;
            follow_link(nth_link_on_line(sec, global_cfg.help_line, idx));
            return;
        }
    }
}

static char sanitize_help_char(unsigned char byte) {
    if (byte >= 32 && byte < 127)
        return (char)byte;
    if (byte == '\t')
        return ' ';
    return '?';
}

static void append_plain_clipped(append_buffer *ab, const char *text, size_t width) {
    size_t len = strlen(text);
    size_t count = len < width ? len : width;
    for (size_t i = 0; i < count; ++i) {
        char ch = (len > width && i + 1 == width)
            ? '~' : sanitize_help_char((unsigned char)text[i]);
        append_to_buffer(ab, &ch, 1);
    }
}

static void draw_help_content_line(append_buffer *ab, const helpSection *sec,
                                   size_t line_idx, int is_active, size_t width) {
    const char *text = sec->lines[line_idx];
    size_t len = strlen(text);
    size_t count = len < width ? len : width;

    size_t link_count = links_on_line(sec, line_idx);
    const helpLink *focused = (is_active && link_count)
        ? nth_link_on_line(sec, line_idx, global_cfg.help_link_index % link_count)
        : NULL;

    int cur_style = 0; /* 0 = normal, 1 = inverse, 2 = underline, 3 = focused link */
    for (size_t i = 0; i < count; ++i) {
        int desired = is_active ? 1 : 0;
        if (focused && i >= focused->col && i < focused->col + focused->length) {
            desired = 3;
        } else if (!is_active && link_count) {
            for (size_t k = 0; k < sec->link_count; ++k) {
                const helpLink *lnk = &sec->links[k];
                if (lnk->line == line_idx && i >= lnk->col && i < lnk->col + lnk->length) {
                    desired = 2;
                    break;
                }
            }
        }

        if (desired != cur_style) {
            if (cur_style)
                append_to_buffer(ab, "\x1b[m", 3);
            if (desired == 1)
                append_to_buffer(ab, "\x1b[7m", 4);
            else if (desired == 2)
                append_to_buffer(ab, "\x1b[4m", 4);
            else if (desired == 3)
                append_to_buffer(ab, "\x1b[1;7;36m", 9);
            cur_style = desired;
        }

        char ch = (len > width && i + 1 == width)
            ? '~' : sanitize_help_char((unsigned char)text[i]);
        append_to_buffer(ab, &ch, 1);
    }

    if (is_active && count < width) {
        if (cur_style != 1) {
            if (cur_style)
                append_to_buffer(ab, "\x1b[m", 3);
            append_to_buffer(ab, "\x1b[7m", 4);
            cur_style = 1;
        }
        for (size_t i = count; i < width; ++i)
            append_to_buffer(ab, " ", 1);
    }

    if (cur_style)
        append_to_buffer(ab, "\x1b[m", 3);
}

void help_draw(append_buffer *ab) {
    ensure_loaded();
    clamp_help_view();
    size_t width = global_cfg.screencols;
    const helpSection *sec = active_doc.count ? &active_doc.sections[global_cfg.help_section] : NULL;

    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        if (!y) {
            char title[160];
            if (sec) {
                snprintf(title, sizeof(title), "Help [%s] (%zu/%zu) | line %zu/%zu",
                         sec->name, global_cfg.help_section + 1, active_doc.count,
                         sec->line_count ? global_cfg.help_line + 1 : 0, sec->line_count);
            } else {
                snprintf(title, sizeof(title), "Help (empty)");
            }
            append_plain_clipped(ab, title, width);
        } else if (sec && global_cfg.help_scroll + (y - 1) < sec->line_count) {
            size_t line_idx = global_cfg.help_scroll + (y - 1);
            draw_help_content_line(ab, sec, line_idx,
                                   line_idx == global_cfg.help_line, width);
        }
        append_to_buffer(ab, "\r\n", 2);
    }
}

const char *help_message(void) {
    if (global_cfg.screencols < 44)
        return "Tab topic Enter link Esc";
    if (global_cfg.screencols < 72)
        return "Up/Dn scroll | Tab/S-Tab topic | Enter link | Esc/F1";
    return "Arrows/jk/PgUp/PgDn scroll | Tab/Shift-Tab topic | Enter +[link] | BkSp back | Esc/F1 close";
}
