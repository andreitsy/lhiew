#include "lhiew/types.h"
#include "lhiew/executable_browser.h"
#include "byte_reader.h"
#include "lhiew/architecture.h"
#include "lhiew/executable.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"
#include "lhiew/input.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"
#include "lhiew/wildcard.h"

#include <inttypes.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static executableInfo browser;
static int browser_show_slices;

static int file_ready(void) {
    if (!hex_edit_check_file()) return 0;
    if (global_cfg.fp) {
        struct stat st;
        if (fstat(fileno(global_cfg.fp), &st) || st.st_size < 0 ||
            (uintmax_t)st.st_size != global_cfg.num_bytes) {
            editor_set_status_message("File size changed; reopen before browsing");
            return 0;
        }
    }
    return 1;
}

int executable_row_is_header(const executableRow *row) {
    return row->kind == EXE_HEADER || row->kind == EXE_REGION;
}

int executable_row_is_import(const executableRow *row) {
    return row->kind == EXE_MODULE || row->kind == EXE_IMPORT;
}

int executable_row_is_export(const executableRow *row) {
    return row->kind == EXE_EXPORT;
}

int executable_row_is_resource(const executableRow *row) {
    return row->kind == EXE_RESOURCE;
}

int executable_row_is_exception(const executableRow *row) {
    return row->kind == EXE_EXCEPTION;
}

int executable_row_in_tab(const executableRow *row, executableTab tab) {
    switch (tab) {
        case EXE_TAB_HEADERS:    return executable_row_is_header(row);
        case EXE_TAB_IMPORTS:    return executable_row_is_import(row);
        case EXE_TAB_EXPORTS:    return executable_row_is_export(row);
        case EXE_TAB_RESOURCES:  return executable_row_is_resource(row);
        case EXE_TAB_EXCEPTIONS: return executable_row_is_exception(row);
    }
    return 0;
}

static executableTab current_tab(void) {
    if (global_cfg.executable_imports < EXE_TAB_HEADERS ||
        global_cfg.executable_imports > EXE_TAB_EXCEPTIONS)
        return EXE_TAB_IMPORTS;
    return (executableTab)global_cfg.executable_imports;
}

static const char *tab_title(executableTab tab) {
    switch (tab) {
        case EXE_TAB_HEADERS:    return "Headers/regions";
        case EXE_TAB_IMPORTS:    return "Imports";
        case EXE_TAB_EXPORTS:    return "Exports";
        case EXE_TAB_RESOURCES:  return "Resources";
        case EXE_TAB_EXCEPTIONS: return "Exceptions";
    }
    return "Imports";
}

const executableProblem *executable_tab_problem(const executableInfo *info, executableTab tab) {
    static const executableRowKind kinds[] = {
        [EXE_TAB_HEADERS] = EXE_HEADER, [EXE_TAB_IMPORTS] = EXE_IMPORT,
        [EXE_TAB_EXPORTS] = EXE_EXPORT, [EXE_TAB_RESOURCES] = EXE_RESOURCE,
        [EXE_TAB_EXCEPTIONS] = EXE_EXCEPTION,
    };
    const executableProblem *problem = &info->problems[kinds[tab]];
    return problem->status == EXE_OK ? NULL : problem;
}

static const char *tab_empty_message(executableTab tab) {
    switch (tab) {
        case EXE_TAB_HEADERS:    return "No header records";
        case EXE_TAB_IMPORTS:    return "No imports";
        case EXE_TAB_EXPORTS:    return "No exports";
        case EXE_TAB_RESOURCES:  return "No resources";
        case EXE_TAB_EXCEPTIONS: return "No exception handlers";
    }
    return "No records";
}

static int extract_primary_token(const char *label, const char **token, size_t *len) {
    const char *bang = strchr(label, '!');
    if (bang && bang[1]) {
        const char *start = bang + 1;
        const char *end = strchr(start, ' ');
        *token = start;
        *len = end ? (size_t)(end - start) : strlen(start);
        return *len > 0;
    }
    if (label[0] == '[') {
        const char *close = strchr(label, ']');
        if (close && close[1] == ' ' && close[2]) {
            const char *start = close + 2;
            const char *end = strchr(start, ' ');
            *token = start;
            *len = end ? (size_t)(end - start) : strlen(start);
            return *len > 0;
        }
    }
    static const char *const prefixes[] = {
        "Module ", "Needed ", "Dylib ", "Section ", "Segment ", "Field "
    };
    for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); ++i) {
        size_t plen = strlen(prefixes[i]);
        if (!strncmp(label, prefixes[i], plen) && label[plen]) {
            const char *start = label + plen;
            const char *end = strchr(start, ' ');
            *token = start;
            *len = end ? (size_t)(end - start) : strlen(start);
            return *len > 0;
        }
    }
    return 0;
}

int executable_row_matches_filter(const executableRow *row, const char *filter, size_t filter_len) {
    if (!row) return 0;
    if (!filter || !filter_len) return 1;
    int negate = 0;
    if (filter[0] == '!') {
        negate = 1;
        filter++;
        filter_len--;
    }
    size_t label_len = strlen(row->label);
    int matched = wildcard_match_n(filter, filter_len, row->label, label_len, 1);
    if (!matched) {
        const char *token = NULL;
        size_t token_len = 0;
        if (extract_primary_token(row->label, &token, &token_len))
            matched = wildcard_match_n(filter, filter_len, token, token_len, 1);
    }
    return negate ? !matched : matched;
}

static size_t tab_row_count(executableTab tab) {
    size_t count = 0;
    for (size_t i = 0; i < browser.count; ++i)
        if (executable_row_in_tab(&browser.rows[i], tab)) count++;
    return count;
}

static int tab_matches(const executableRow *row) {
    return executable_row_in_tab(row, current_tab());
}

static int visible(const executableRow *row) {
    if (!tab_matches(row)) return 0;
    return executable_row_matches_filter(row, global_cfg.executable_filter,
                                         global_cfg.executable_filter_length);
}

static size_t tab_count(void) {
    return tab_row_count(current_tab());
}

static size_t visible_count(void) {
    size_t count = 0;
    for (size_t i = 0; i < browser.count; ++i)
        if (visible(&browser.rows[i])) count++;
    return count;
}

static executableRow *selected(void) {
    size_t count = 0;
    for (size_t i = 0; i < browser.count; ++i) {
        if (visible(&browser.rows[i]) && count++ == global_cfg.executable_choice)
            return &browser.rows[i];
    }
    return NULL;
}

static executableTab next_tab(executableTab cur) {
    static const executableTab order[] = {
        EXE_TAB_IMPORTS, EXE_TAB_HEADERS, EXE_TAB_EXPORTS,
        EXE_TAB_RESOURCES, EXE_TAB_EXCEPTIONS
    };
    size_t n = sizeof(order) / sizeof(order[0]);
    size_t idx = 0;
    for (size_t i = 0; i < n; ++i) {
        if (order[i] == cur) { idx = i; break; }
    }
    for (size_t step = 1; step <= n; ++step) {
        executableTab cand = order[(idx + step) % n];
        if (cand == EXE_TAB_IMPORTS || cand == EXE_TAB_HEADERS ||
            tab_row_count(cand) > 0)
            return cand;
    }
    return EXE_TAB_IMPORTS;
}

static void switch_tab(executableTab tab) {
    global_cfg.executable_imports = (int)tab;
    global_cfg.executable_choice = 0;
    global_cfg.statusmsg[0] = '\0';
}

static int has_slice_rows(void) {
    for (size_t i = 0; i < browser.count; ++i)
        if (browser.rows[i].is_slice)
            return 1;
    return 0;
}

static void refresh(void) {
    byteSource file = file_source();
    if (global_cfg.macho_slice_selected && !browser_show_slices)
        executable_parse_slice(&file, global_cfg.macho_slice, &browser);
    else
        executable_parse(&file, &browser);
    size_t count = visible_count();
    if (global_cfg.executable_choice >= count)
        global_cfg.executable_choice = count ? count - 1 : 0;
}

void executable_browser_open(void) {
    if (!file_ready()) return;
    browser_show_slices = 0;
    global_cfg.executable_imports = EXE_TAB_IMPORTS;
    global_cfg.executable_choice = 0;
    global_cfg.executable_prompt = 0;
    global_cfg.executable_filter[0] = '\0';
    global_cfg.executable_filter_length = 0;
    refresh();
    if (browser.status == EXE_OK && tab_row_count(EXE_TAB_IMPORTS) == 0 && has_slice_rows())
        global_cfg.executable_imports = EXE_TAB_HEADERS;
    global_cfg.executable_browser = 1;
    global_cfg.statusmsg[0] = '\0';
}

void executable_browser_close(void) {
    browser_show_slices = 0;
    global_cfg.executable_browser = 0;
    global_cfg.executable_prompt = 0;
    global_cfg.executable_filter[0] = '\0';
    global_cfg.executable_filter_length = 0;
    executable_free(&browser);
}

/* Parsing leaves no editable row in an unsupported or malformed table. */
static int can_edit(const executableRow *row) {
    if (row && row->editable) return 1;
    editor_set_status_message("This record is not available for editing");
    return 0;
}

static void start_edit(void) {
    if (!file_ready()) return;
    refresh();
    const executableRow *row = selected();
    if (!can_edit(row) || !hex_edit_begin()) return;
    global_cfg.mode = HEX_MODE;
    switch_mode();
    if (row->name_offset != SIZE_MAX) {
        file_read(row->name_offset, global_cfg.executable_input, row->name_length);
        global_cfg.executable_input[row->name_length] = '\0';
        global_cfg.executable_input_length = row->name_length;
        global_cfg.executable_prompt = 1;
    } else if (row->ordinal_offset != SIZE_MAX && row->is_hex_field) {
        snprintf(global_cfg.executable_input, sizeof(global_cfg.executable_input),
                 "0x%" PRIx64, row->field_value);
        global_cfg.executable_input_length = strlen(global_cfg.executable_input);
        global_cfg.executable_prompt = 4;
    } else if (row->ordinal_offset != SIZE_MAX) {
        snprintf(global_cfg.executable_input, sizeof(global_cfg.executable_input), "%u", row->ordinal);
        global_cfg.executable_input_length = strlen(global_cfg.executable_input);
        global_cfg.executable_prompt = 2;
    }
    global_cfg.statusmsg[0] = '\0';
}

static void start_extract(void) {
    const executableRow *row = selected();
    if (!row || row->kind != EXE_RESOURCE) {
        editor_set_status_message("Select a resource row to extract");
        return;
    }
    global_cfg.executable_input[0] = '\0';
    global_cfg.executable_input_length = 0;
    global_cfg.executable_prompt = 5;
    global_cfg.statusmsg[0] = '\0';
}

static int parse_hex_u64(const char *input, size_t length, uint64_t max_val, uint64_t *out) {
    size_t start = 0, end = length;
    while (start < end && (input[start] == ' ' || input[start] == '\t')) start++;
    while (end > start && (input[end - 1] == ' ' || input[end - 1] == '\t')) end--;
    if (end - start >= 2 && input[start] == '0' &&
        (input[start + 1] == 'x' || input[start + 1] == 'X'))
        start += 2;
    if (start >= end) return 0;
    uint64_t value = 0;
    for (size_t i = start; i < end; ++i) {
        int digit = editor_hex_digit((unsigned char)input[i]);
        if (digit < 0 || value > (max_val - (uint64_t)digit) / 16u)
            return 0;
        value = value * 16u + (uint64_t)digit;
    }
    *out = value;
    return 1;
}

static byteSource *patched_base;
static const executableEdit *patched_edit;

static int patched_read(size_t offset, void *bytes, size_t length) {
    if (!source_read(patched_base, offset, bytes, length))
        return 0;
    uint8_t *dst = bytes;
    for (size_t k = 0; k < patched_edit->count; ++k) {
        const hexPatch *p = &patched_edit->patches[k];
        if (!byte_overlap(offset, length, p->offset, p->length))
            continue;
        size_t start = p->offset > offset ? p->offset : offset;
        size_t end_a = offset + length;
        size_t end_b = p->offset + p->length;
        size_t end = end_a < end_b ? end_a : end_b;
        memcpy(dst + (start - offset), p->bytes + (start - p->offset), end - start);
    }
    return 1;
}

int executable_validate_edit_source(byteSource *base, int slice_selected,
                                    size_t slice_index, const executableEdit *edit) {
    if (!base || !edit)
        return 0;
    for (size_t k = 0; k < edit->count; ++k) {
        if (!byte_span(base->size, edit->patches[k].offset, edit->patches[k].length)) {
            editor_set_status_message("Invalid edit: patch exceeds file size");
            return 0;
        }
    }
    executableInfo before = {0}, after = {0};
    if (slice_selected)
        executable_parse_slice(base, slice_index, &before);
    else
        executable_parse(base, &before);

    patched_base = base;
    patched_edit = edit;
    byteSource patched = {.size = base->size, .read = patched_read, .failed = 0};
    if (slice_selected)
        executable_parse_slice(&patched, slice_index, &after);
    else
        executable_parse(&patched, &after);
    patched_base = NULL;
    patched_edit = NULL;

    if (patched.failed || after.status != EXE_OK) {
        editor_set_status_message("Invalid edit: %s",
                                  after.message[0] ? after.message : "edited header is invalid");
        executable_free(&before);
        executable_free(&after);
        return 0;
    }
    for (size_t k = 0; k < EXE_KIND_COUNT; ++k) {
        if (after.problems[k].status != EXE_OK && before.problems[k].status == EXE_OK) {
            editor_set_status_message("Invalid edit: %s",
                                      after.problems[k].message[0]
                                          ? after.problems[k].message
                                          : "edited table is invalid");
            executable_free(&before);
            executable_free(&after);
            return 0;
        }
    }
    executable_free(&before);
    executable_free(&after);
    return 1;
}

int executable_encode_edit(const executableRow *row, const char *input, size_t length,
                           executableEdit *edit) {
    if (!can_edit(row))
        return 0;
    edit->count = 1;
    if (row->name_offset != SIZE_MAX) {
        if (length != row->name_length) {
            editor_set_status_message("Name must contain exactly %zu bytes", row->name_length);
            return 0;
        }
        if (memchr(input, 0, length) != NULL) {
            editor_set_status_message("Name cannot contain NUL bytes");
            return 0;
        }
        edit->patches[0] = (hexPatch){row->name_offset, (const uint8_t *)input, length};
    } else {
        if (row->ordinal_offset == SIZE_MAX ||
            (row->ordinal_width != 1 && row->ordinal_width != 2 &&
             row->ordinal_width != 4 && row->ordinal_width != 8)) {
            editor_set_status_message("This record is not available for editing");
            return 0;
        }
        uint64_t value = 0;
        if (row->is_hex_field) {
            if (!parse_hex_u64(input, length, row->field_max, &value)) {
                editor_set_status_message("Field must be hex 0..0x%" PRIx64, row->field_max);
                return 0;
            }
        } else {
            uint32_t ordinal = 0;
            int valid = length != 0;
            for (size_t i = 0; valid && i < length; ++i) {
                unsigned digit = (unsigned char)input[i] - '0';
                if (digit > 9 || digit > row->ordinal_max ||
                    ordinal > (row->ordinal_max - digit) / 10)
                    valid = 0;
                else
                    ordinal = ordinal * 10 + digit;
            }
            if (!valid) {
                editor_set_status_message("Ordinal must be decimal 0..%u", row->ordinal_max);
                return 0;
            }
            value = row->ordinal_flags | ordinal;
        }
        memset(edit->ordinal, 0, sizeof(edit->ordinal));
        if (row->big_endian_field) {
            for (unsigned i = 0; i < row->ordinal_width; ++i)
                edit->ordinal[i] = (uint8_t)(value >> (8u * (row->ordinal_width - 1u - i)));
        } else {
            for (unsigned i = 0; i < row->ordinal_width; ++i)
                edit->ordinal[i] = (uint8_t)(value >> (8u * i));
        }
        edit->patches[0] = (hexPatch){row->ordinal_offset, edit->ordinal, row->ordinal_width};
        if (row->mirror_offset != SIZE_MAX && row->mirror_offset != row->ordinal_offset)
            edit->patches[edit->count++] = (hexPatch){row->mirror_offset, edit->ordinal,
                                                      row->ordinal_width};
    }
    if (global_cfg.fp && global_cfg.num_bytes) {
        byteSource src = file_source();
        if (!executable_validate_edit_source(&src, global_cfg.macho_slice_selected && !browser_show_slices,
                                             global_cfg.macho_slice, edit))
            return 0;
    }
    return 1;
}

static void apply_edit(void) {
    if (!file_ready()) return;
    const executableRow *row = selected();
    const char *what = !row ? "Import"
        : (row->kind == EXE_HEADER || row->kind == EXE_REGION) ? "Header"
        : row->kind == EXE_EXPORT ? "Export" : "Import";
    executableEdit edit;
    if (!executable_encode_edit(row, global_cfg.executable_input,
                                global_cfg.executable_input_length, &edit) ||
        !hex_edit_patch(edit.patches, edit.count)) return;
    executable_symbols_clear();
    global_cfg.executable_prompt = 0;
    refresh();
    editor_set_status_message("%s edit staged; F9 saves, Esc returns to hex", what);
}

static void apply_extract(void) {
    if (!file_ready()) return;
    const executableRow *row = selected();
    if (!row || row->kind != EXE_RESOURCE) {
        global_cfg.executable_prompt = 0;
        return;
    }
    if (!global_cfg.executable_input_length) {
        editor_set_status_message("Enter an output file path");
        return;
    }
    if (!executable_extract_resource(row->offset, row->length, global_cfg.executable_input))
        return;
    global_cfg.executable_prompt = 0;
}

static void start_filter(void) {
    size_t len = global_cfg.executable_filter_length;
    if (len >= sizeof(global_cfg.executable_input))
        len = sizeof(global_cfg.executable_input) - 1;
    memcpy(global_cfg.executable_input, global_cfg.executable_filter, len);
    global_cfg.executable_input[len] = '\0';
    global_cfg.executable_input_length = len;
    global_cfg.executable_prompt = 3;
    global_cfg.statusmsg[0] = '\0';
}

static void apply_filter(void) {
    size_t len = global_cfg.executable_input_length;
    if (len >= sizeof(global_cfg.executable_filter))
        len = sizeof(global_cfg.executable_filter) - 1;
    memcpy(global_cfg.executable_filter, global_cfg.executable_input, len);
    global_cfg.executable_filter[len] = '\0';
    global_cfg.executable_filter_length = len;
    global_cfg.executable_prompt = 0;
    global_cfg.executable_choice = 0;
    global_cfg.statusmsg[0] = '\0';
}

static void prompt_key(int key) {
    if (key == '\x1b') {
        global_cfg.executable_prompt = 0;
        global_cfg.statusmsg[0] = '\0';
    } else if (key == '\r' || key == '\n') {
        if (global_cfg.executable_prompt == 3)
            apply_filter();
        else if (global_cfg.executable_prompt == 5)
            apply_extract();
        else
            apply_edit();
    } else if (editor_prompt_key(global_cfg.executable_input, &global_cfg.executable_input_length,
                                 sizeof(global_cfg.executable_input), key) > 0) {
        global_cfg.statusmsg[0] = '\0';
    }
}

void executable_browser_keypress(int key) {
    if (global_cfg.executable_prompt) {
        prompt_key(key);
        return;
    }
    switch (key) {
        case '\x1b':
            if (global_cfg.executable_filter_length) {
                global_cfg.executable_filter[0] = '\0';
                global_cfg.executable_filter_length = 0;
                global_cfg.executable_choice = 0;
                global_cfg.statusmsg[0] = '\0';
                return;
            }
            if (!file_ready()) return;
            executable_browser_close();
            return;
        case F8_KEY:
            if (!file_ready()) return;
            executable_browser_close();
            return;
        case '\t':
            switch_tab(next_tab(current_tab()));
            return;
        case F7_KEY:
        case '/':
            start_filter();
            return;
        case F2_KEY:
            if (current_tab() == EXE_TAB_RESOURCES)
                start_extract();
            return;
        case F3_KEY:
            start_edit();
            return;
        case 'H':
            if (architecture_toggle_mz_header()) {
                global_cfg.executable_choice = 0;
                refresh();
                if (browser.status == EXE_OK && !tab_count() &&
                    tab_row_count(EXE_TAB_HEADERS) > 0)
                    global_cfg.executable_imports = EXE_TAB_HEADERS;
            }
            return;
        case F9_KEY:
            if (global_cfg.editing) {
                if (hex_edit_save() && file_ready()) refresh();
            } else {
                switch_tab(EXE_TAB_EXPORTS);
            }
            return;
        case F12_KEY:
            switch_tab(EXE_TAB_RESOURCES);
            return;
        case ALT_F4:
            switch_tab(EXE_TAB_EXCEPTIONS);
            return;
        case 's':
        case 'S': {
            if (!file_ready()) return;
            const executableRow *row = selected();
            if (row && row->is_slice) {
                if (architecture_select_slice(row->slice_index)) {
                    browser_show_slices = 0;
                    global_cfg.executable_imports = EXE_TAB_HEADERS;
                    global_cfg.executable_choice = 0;
                    refresh();
                }
                return;
            }
            if (global_cfg.macho_slice_selected && !browser_show_slices) {
                browser_show_slices = 1;
                global_cfg.executable_imports = EXE_TAB_HEADERS;
                global_cfg.executable_choice = 0;
                refresh();
                editor_set_status_message("Universal Mach-O slices: Enter decode, s inspect");
            }
            return;
        }
        case '\r':
        case '\n': {
            if (!file_ready()) return;
            const executableRow *row = selected();
            if (row && row->is_slice) {
                if (architecture_select_slice(row->slice_index)) {
                    global_cfg.mode = DISASSEMBLER_MODE;
                    if (!architecture_jump_to_entry()) {
                        global_cfg.cur_byte = row->offset;
                        switch_mode();
                    }
                    executable_browser_close();
                }
                return;
            }
            if (row && row->offset < global_cfg.num_bytes) {
                global_cfg.cur_byte = row->offset;
                global_cfg.mode = HEX_MODE;
                switch_mode();
                executable_browser_close();
            }
            return;
        }
    }
    global_cfg.executable_choice = editor_menu_choice(global_cfg.executable_choice,
                                                     visible_count(), key);
}

static void append_line(append_buffer *ab, const char *text, size_t width) {
    size_t length = strlen(text);
    for (size_t i = 0; i < length && i < width; ++i) {
        unsigned char byte = (unsigned char)text[i];
        char cell = byte >= 32 && byte < 127 ? (char)byte : '?';
        if (i + 1 == width && length > width) cell = '~';
        append_to_buffer(ab, &cell, 1);
    }
}

void executable_draw_row(append_buffer *ab, const executableRow *row, size_t width) {
    char offset[24], line[640];
    editor_format_offset(offset, sizeof(offset), row->offset, 0);
    snprintf(line, sizeof(line), "%s %s", offset, row->label);
    append_line(ab, line, width);
}

void executable_browser_draw(append_buffer *ab) {
    if (global_cfg.executable_prompt) {
        if (global_cfg.executable_prompt == 3) {
            editor_draw_prompt(ab, "Filter wildcard (*, ?, {a-z}, !negate)",
                               global_cfg.executable_input, global_cfg.executable_input_length,
                               "Ctrl-U clears | Enter applies | Esc cancels");
            return;
        }
        const executableRow *edit = selected();
        char title[80];
        if (global_cfg.executable_prompt == 5) {
            snprintf(title, sizeof(title), "Extract resource (%zu bytes) to path",
                     edit ? edit->length : 0);
            editor_draw_prompt(ab, title, global_cfg.executable_input,
                               global_cfg.executable_input_length,
                               "Ctrl-U clears | Enter writes file | Esc cancels");
            return;
        }
        if (global_cfg.executable_prompt == 1)
            snprintf(title, sizeof(title), "Edit name: exactly %zu bytes", edit ? edit->name_length : 0);
        else if (global_cfg.executable_prompt == 4)
            snprintf(title, sizeof(title), "Edit hex field (%u bytes)", edit ? edit->ordinal_width : 4u);
        else
            snprintf(title, sizeof(title), "Edit ordinal (decimal)");
        editor_draw_prompt(ab, title, global_cfg.executable_input, global_cfg.executable_input_length,
                           "Ctrl-U clears | Enter stages");
        return;
    }
    executableTab tab = current_tab();
    size_t count = visible_count();
    size_t total = tab_count();
    size_t visible_rows = global_cfg.screenrows > 1 ? global_cfg.screenrows - 1 : 1;
    size_t first = global_cfg.executable_choice / visible_rows * visible_rows;
    size_t position = 0, index = 0;
    const executableProblem *problem = executable_tab_problem(&browser, tab);
    const char *incomplete = browser.status == EXE_OK && !problem ? "" : " [incomplete]";
    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        char line[512] = "";
        const executableRow *row = NULL;
        if (!y) {
            if (global_cfg.executable_filter_length) {
                snprintf(line, sizeof(line), "%s %s %zu/%zu (matched %zu/%zu: %s)%s",
                         browser.format, tab_title(tab),
                         count ? global_cfg.executable_choice + 1 : 0, count,
                         count, total, global_cfg.executable_filter, incomplete);
            } else {
                snprintf(line, sizeof(line), "%s %s %zu/%zu%s", browser.format,
                         tab_title(tab),
                         count ? global_cfg.executable_choice + 1 : 0, count, incomplete);
            }
        } else if (!count && y == 1) {
            if (global_cfg.executable_filter_length && total) {
                snprintf(line, sizeof(line), "No matching records (Esc clears filter)");
            } else {
                snprintf(line, sizeof(line), "%s", browser.status != EXE_OK ? browser.message
                         : problem ? problem->message : tab_empty_message(tab));
            }
        } else {
            while (!row && index < browser.count) {
                const executableRow *next = &browser.rows[index++];
                if (visible(next) && position++ >= first) row = next;
            }
        }
        if (row) {
            int highlight = position - 1 == global_cfg.executable_choice;
            size_t width = global_cfg.screencols > 2 ? global_cfg.screencols - 2 : 0;
            if (highlight) append_to_buffer(ab, "\x1b[7m", 4);
            append_line(ab, highlight ? "> " : "  ", global_cfg.screencols);
            executable_draw_row(ab, row, width);
            if (highlight) append_to_buffer(ab, "\x1b[m", 3);
        } else {
            append_line(ab, line, global_cfg.screencols);
        }
        append_to_buffer(ab, "\r\n", 2);
    }
}

const char *executable_browser_message(void) {
    if (global_cfg.executable_prompt == 3) return "Enter apply | ^U clear | Esc cancel";
    if (global_cfg.executable_prompt == 5) return "Enter extract | ^U clear | Esc cancel";
    if (global_cfg.executable_prompt) return "Enter stage | ^U clear | Esc cancel";
    const executableProblem *problem = executable_tab_problem(&browser, current_tab());
    if (browser.status == EXE_OK && problem) return problem->message;
    if (browser.message[0]) return browser.message;
    const executableRow *row = selected();
    if (row && row->is_slice)
        return global_cfg.screencols < 48 ? "Enter decode s inspect Esc back"
            : "Enter decode slice | s inspect slice | F7 filter | Esc back";
    if (global_cfg.executable_filter_length)
        return global_cfg.screencols < 48 ? "F7 filter Esc clear filter"
            : "F7 or / filter | Tab view | Enter hex | Esc clear filter";
    if (global_cfg.macho_slice_selected && !browser_show_slices)
        return global_cfg.screencols < 48 ? "Tab view s slices Enter hex Esc"
            : "Tab view | s slices | F7 filter | Enter hex | Esc back";
    if (current_tab() == EXE_TAB_RESOURCES)
        return global_cfg.screencols < 48 ? "Tab view F2 extract Enter hex Esc"
            : "Tab view | F2 extract | F7 filter | Enter hex | Esc back";
    if (global_cfg.editing)
        return global_cfg.screencols < 48 ? "Tab view F3 edit F9 save Esc back"
            : "Tab view | F7 filter | Enter hex | F3 edit | F9 save | Esc back";
    const binaryInfo *bin = architecture_binary_info();
    if (bin && bin->is_dual_header)
        return global_cfg.screencols < 48 ? "Tab H hdr F7 filter F3 edit Esc"
            : "Tab view | H MZ/hdr | F9 exp | F12 rsrc | Alt-F4 pdata | F7 filter | F3 edit | Esc back";
    return global_cfg.screencols < 48 ? "Tab view F7 filter F3 edit Esc back"
        : "Tab view | F9 exp | F12 rsrc | Alt-F4 pdata | F7 filter | F3 edit | Esc back";
}
