#include "lhiew/types.h"
#include "lhiew/executable_browser.h"
#include "lhiew/executable.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"
#include "lhiew/input.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"
#include "lhiew/wildcard.h"

#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static executableInfo browser;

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

int executable_row_is_import(const executableRow *row) {
    return row->kind == EXE_MODULE || row->kind == EXE_IMPORT;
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
        "Module ", "Needed ", "Dylib ", "Section ", "Segment "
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

static int tab_matches(const executableRow *row) {
    return executable_row_is_import(row) == global_cfg.executable_imports;
}

static int visible(const executableRow *row) {
    if (!tab_matches(row)) return 0;
    return executable_row_matches_filter(row, global_cfg.executable_filter,
                                         global_cfg.executable_filter_length);
}

static size_t tab_count(void) {
    size_t count = 0;
    for (size_t i = 0; i < browser.count; ++i)
        if (tab_matches(&browser.rows[i])) count++;
    return count;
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

static void refresh(void) {
    byteSource file = file_source();
    executable_parse(&file, &browser);
    size_t count = visible_count();
    if (global_cfg.executable_choice >= count)
        global_cfg.executable_choice = count ? count - 1 : 0;
}

void executable_browser_open(void) {
    if (!file_ready()) return;
    global_cfg.executable_imports = 1;
    global_cfg.executable_choice = 0;
    global_cfg.executable_prompt = 0;
    global_cfg.executable_filter[0] = '\0';
    global_cfg.executable_filter_length = 0;
    refresh();
    global_cfg.executable_browser = 1;
    global_cfg.statusmsg[0] = '\0';
}

void executable_browser_close(void) {
    global_cfg.executable_browser = 0;
    global_cfg.executable_prompt = 0;
    global_cfg.executable_filter[0] = '\0';
    global_cfg.executable_filter_length = 0;
    executable_free(&browser);
}

/* Parsing leaves no editable row in an unsupported or malformed table. */
static int can_edit(const executableRow *row) {
    if (row && row->editable) return 1;
    editor_set_status_message("This record is not available for import editing");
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
    } else if (row->ordinal_offset != SIZE_MAX) {
        snprintf(global_cfg.executable_input, sizeof(global_cfg.executable_input), "%u", row->ordinal);
        global_cfg.executable_input_length = strlen(global_cfg.executable_input);
        global_cfg.executable_prompt = 2;
    }
    global_cfg.statusmsg[0] = '\0';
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
        edit->patches[0] = (hexPatch){row->name_offset, (const uint8_t *)input, length};
        return 1;
    }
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
    uint64_t value = row->ordinal_flags | ordinal;
    for (size_t i = 0; i < sizeof(edit->ordinal); ++i)
        edit->ordinal[i] = (uint8_t)(value >> (8 * i));
    edit->patches[0] = (hexPatch){row->ordinal_offset, edit->ordinal, row->ordinal_width};
    if (row->mirror_offset != SIZE_MAX && row->mirror_offset != row->ordinal_offset)
        edit->patches[edit->count++] = (hexPatch){row->mirror_offset, edit->ordinal,
                                                  row->ordinal_width};
    return 1;
}

static void apply_edit(void) {
    if (!file_ready()) return;
    executableEdit edit;
    if (!executable_encode_edit(selected(), global_cfg.executable_input,
                                global_cfg.executable_input_length, &edit) ||
        !hex_edit_patch(edit.patches, edit.count)) return;
    global_cfg.executable_prompt = 0;
    refresh();
    editor_set_status_message("Import edit staged; F9 saves, Esc returns to hex");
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
            global_cfg.executable_imports = !global_cfg.executable_imports;
            global_cfg.executable_choice = 0;
            global_cfg.statusmsg[0] = '\0';
            return;
        case F7_KEY:
        case '/':
            start_filter();
            return;
        case F3_KEY:
            start_edit();
            return;
        case F9_KEY:
            if (hex_edit_save() && file_ready()) refresh();
            return;
        case '\r':
        case '\n': {
            if (!file_ready()) return;
            const executableRow *row = selected();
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
        if (global_cfg.executable_prompt == 1)
            snprintf(title, sizeof(title), "Edit name: exactly %zu bytes", edit ? edit->name_length : 0);
        else
            snprintf(title, sizeof(title), "Edit ordinal (decimal)");
        editor_draw_prompt(ab, title, global_cfg.executable_input, global_cfg.executable_input_length,
                           "Ctrl-U clears | Enter stages");
        return;
    }
    size_t count = visible_count();
    size_t total = tab_count();
    size_t visible_rows = global_cfg.screenrows > 1 ? global_cfg.screenrows - 1 : 1;
    size_t first = global_cfg.executable_choice / visible_rows * visible_rows;
    size_t position = 0, index = 0;
    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        char line[512] = "";
        const executableRow *row = NULL;
        if (!y) {
            if (global_cfg.executable_filter_length) {
                snprintf(line, sizeof(line), "%s %s %zu/%zu (matched %zu/%zu: %s)%s",
                         browser.format,
                         global_cfg.executable_imports ? "Imports" : "Headers/regions",
                         count ? global_cfg.executable_choice + 1 : 0, count,
                         count, total, global_cfg.executable_filter,
                         browser.status == EXE_OK ? "" : " [incomplete]");
            } else {
                snprintf(line, sizeof(line), "%s %s %zu/%zu%s", browser.format,
                         global_cfg.executable_imports ? "Imports" : "Headers/regions",
                         count ? global_cfg.executable_choice + 1 : 0, count,
                         browser.status == EXE_OK ? "" : " [incomplete]");
            }
        } else if (!count && y == 1) {
            if (global_cfg.executable_filter_length && total) {
                snprintf(line, sizeof(line), "No matching records (Esc clears filter)");
            } else {
                snprintf(line, sizeof(line), "%s", browser.status == EXE_OK
                         ? (global_cfg.executable_imports ? "No imports" : "No header records")
                         : browser.message);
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
    if (global_cfg.executable_prompt) return "Enter stage | ^U clear | Esc cancel";
    if (browser.message[0]) return browser.message;
    if (global_cfg.executable_filter_length)
        return global_cfg.screencols < 48 ? "F7 filter Esc clear filter"
            : "F7 or / filter | Tab view | Enter hex | Esc clear filter";
    return global_cfg.screencols < 48 ? "Tab view F7 filter F3 edit Esc back"
        : "Tab imports/headers | F7 or / filter | Enter hex | F3 edit | F9 save | Esc back";
}
