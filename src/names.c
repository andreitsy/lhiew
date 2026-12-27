#include "lhiew/types.h"
#include "lhiew/names.h"
#include "lhiew/editor.h"
#include "lhiew/input.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"
#include "lhiew/wildcard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum namesPromptKind {
    NAMES_PROMPT_NONE = 0,
    NAMES_PROMPT_SYMBOL = 1,
    NAMES_PROMPT_COMMENT = 2,
    NAMES_PROMPT_FILTER = 3,
    NAMES_PROMPT_SHIFT = 4,
};

static nameEntry *entries;
static size_t entry_count;
static size_t entry_capacity;
static int atexit_registered;

static int compare_key(size_t offset_a, nameKind kind_a,
                       size_t offset_b, nameKind kind_b) {
    if (offset_a < offset_b)
        return -1;
    if (offset_a > offset_b)
        return 1;
    if ((int)kind_a < (int)kind_b)
        return -1;
    if ((int)kind_a > (int)kind_b)
        return 1;
    return 0;
}

static size_t lower_bound(size_t offset, nameKind kind, int *found) {
    size_t lo = 0;
    size_t hi = entry_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int cmp = compare_key(entries[mid].offset, entries[mid].kind, offset, kind);
        if (cmp < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (found) {
        *found = lo < entry_count &&
                 entries[lo].offset == offset &&
                 entries[lo].kind == kind;
    }
    return lo;
}

void names_clear(void) {
    free(entries);
    entries = NULL;
    entry_count = 0;
    entry_capacity = 0;
}

size_t names_count(void) {
    return entry_count;
}

const nameEntry *names_get(size_t index) {
    if (index >= entry_count)
        return NULL;
    return &entries[index];
}

static int is_ascii_alpha(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static int is_ascii_digit(unsigned char c) {
    return c >= '0' && c <= '9';
}

static int is_symbol_start(unsigned char c) {
    return is_ascii_alpha(c) || c == '$' || c == '_' || c == '.' || c == '?' || c == '@';
}

static int is_symbol_char(unsigned char c) {
    return is_symbol_start(c) || is_ascii_digit(c) ||
           c == ':' || c == '~' || c == '-' || c == '+';
}

int names_is_valid_symbol(const char *name) {
    if (!name || !name[0])
        return 0;
    size_t len = strlen(name);
    if (len >= NAMES_INPUT_MAX)
        return 0;
    if (!is_symbol_start((unsigned char)name[0]))
        return 0;
    for (size_t i = 1; i < len; ++i) {
        if (!is_symbol_char((unsigned char)name[i]))
            return 0;
    }
    return 1;
}

static int is_valid_comment(const char *comment, size_t *out_len) {
    if (!comment)
        return 0;
    size_t len = strlen(comment);
    if (!len || len >= NAMES_INPUT_MAX)
        return 0;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)comment[i];
        if (c < 0x20 || c >= 0x7f)
            return 0;
    }
    if (out_len)
        *out_len = len;
    return 1;
}

static int ensure_capacity(size_t needed) {
    if (needed <= entry_capacity)
        return 1;
    if (needed > NAMES_MAX_ENTRIES)
        return 0;
    size_t next_cap = entry_capacity ? entry_capacity * 2 : 16;
    if (next_cap < needed)
        next_cap = needed;
    if (next_cap > NAMES_MAX_ENTRIES)
        next_cap = NAMES_MAX_ENTRIES;
    if (next_cap > SIZE_MAX / sizeof(*entries))
        return 0;
    nameEntry *grown = realloc(entries, next_cap * sizeof(*entries));
    if (!grown)
        return 0;
    entries = grown;
    entry_capacity = next_cap;
    if (!atexit_registered) {
        atexit(names_clear);
        atexit_registered = 1;
    }
    return 1;
}

static int delete_entry(size_t offset, nameKind kind) {
    int found = 0;
    size_t pos = lower_bound(offset, kind, &found);
    if (!found)
        return 0;
    if (pos + 1 < entry_count) {
        memmove(&entries[pos], &entries[pos + 1],
                (entry_count - pos - 1) * sizeof(*entries));
    }
    entry_count--;
    return 1;
}

static int upsert_entry(size_t offset, nameKind kind, const char *text, size_t len) {
    int found = 0;
    size_t pos = lower_bound(offset, kind, &found);
    if (found) {
        memcpy(entries[pos].text, text, len);
        entries[pos].text[len] = '\0';
        return 1;
    }
    if (!ensure_capacity(entry_count + 1))
        return 0;
    if (pos < entry_count) {
        memmove(&entries[pos + 1], &entries[pos],
                (entry_count - pos) * sizeof(*entries));
    }
    entries[pos].offset = offset;
    entries[pos].kind = kind;
    memcpy(entries[pos].text, text, len);
    entries[pos].text[len] = '\0';
    entry_count++;
    return 1;
}

int names_set_symbol(size_t offset, const char *name) {
    if (!name || !name[0]) {
        delete_entry(offset, NAME_KIND_SYMBOL);
        return 1;
    }
    if (!names_is_valid_symbol(name))
        return 0;
    return upsert_entry(offset, NAME_KIND_SYMBOL, name, strlen(name));
}

int names_set_comment(size_t offset, const char *comment) {
    if (!comment || !comment[0]) {
        delete_entry(offset, NAME_KIND_COMMENT);
        return 1;
    }
    size_t len = 0;
    if (!is_valid_comment(comment, &len))
        return 0;
    return upsert_entry(offset, NAME_KIND_COMMENT, comment, len);
}

int names_delete_symbol(size_t offset) {
    return delete_entry(offset, NAME_KIND_SYMBOL);
}

int names_delete_comment(size_t offset) {
    return delete_entry(offset, NAME_KIND_COMMENT);
}

int names_delete_at(size_t offset) {
    int removed = 0;
    removed |= delete_entry(offset, NAME_KIND_SYMBOL);
    removed |= delete_entry(offset, NAME_KIND_COMMENT);
    return removed;
}

const char *names_get_symbol(size_t offset) {
    int found = 0;
    size_t pos = lower_bound(offset, NAME_KIND_SYMBOL, &found);
    return found ? entries[pos].text : NULL;
}

const char *names_get_comment(size_t offset) {
    int found = 0;
    size_t pos = lower_bound(offset, NAME_KIND_COMMENT, &found);
    return found ? entries[pos].text : NULL;
}

void names_shift_offsets(int64_t delta) {
    if (!delta || !entry_count)
        return;
    for (size_t i = 0; i < entry_count; ++i) {
        if (delta > 0) {
            uint64_t mag = (uint64_t)delta;
            if (mag > (uint64_t)(SIZE_MAX - entries[i].offset))
                entries[i].offset = SIZE_MAX;
            else
                entries[i].offset += (size_t)mag;
        } else {
            uint64_t mag = delta == INT64_MIN
                ? ((uint64_t)INT64_MAX + 1u)
                : (uint64_t)(-delta);
            if ((uint64_t)entries[i].offset <= mag)
                entries[i].offset = 0;
            else
                entries[i].offset -= (size_t)mag;
        }
    }
    /* Clamping is monotonic in offset, but two entries at different offsets
       with different kinds can now share offset 0 or SIZE_MAX; insertion-sort
       the small ties and deduplicate identical (offset, kind) keys. */
    for (size_t i = 1; i < entry_count; ++i) {
        nameEntry cur = entries[i];
        size_t j = i;
        while (j > 0 && compare_key(entries[j - 1].offset, entries[j - 1].kind,
                                    cur.offset, cur.kind) > 0) {
            entries[j] = entries[j - 1];
            j--;
        }
        entries[j] = cur;
    }
    size_t out = 0;
    for (size_t i = 0; i < entry_count; ++i) {
        if (out > 0 &&
            entries[out - 1].offset == entries[i].offset &&
            entries[out - 1].kind == entries[i].kind) {
            entries[out - 1] = entries[i];
        } else {
            entries[out++] = entries[i];
        }
    }
    entry_count = out;
}

int names_parse_signed_hex(const char *text, size_t length, int64_t *out) {
    if (!text || !out)
        return 0;
    size_t i = 0;
    while (i < length && (text[i] == ' ' || text[i] == '\t'))
        i++;
    while (length > i && (text[length - 1] == ' ' || text[length - 1] == '\t'))
        length--;
    if (i >= length)
        return 0;

    int neg = 0;
    if (text[i] == '+') {
        i++;
    } else if (text[i] == '-') {
        neg = 1;
        i++;
    }
    if (i + 1 < length && text[i] == '0' && (text[i + 1] == 'x' || text[i + 1] == 'X'))
        i += 2;
    if (i >= length)
        return 0;

    uint64_t limit = neg ? ((uint64_t)INT64_MAX + 1u) : (uint64_t)INT64_MAX;
    uint64_t value = 0;
    for (; i < length; ++i) {
        int digit = editor_hex_digit((unsigned char)text[i]);
        if (digit < 0)
            return 0;
        if (value > (limit - (uint64_t)digit) / 16u)
            return 0;
        value = value * 16u + (uint64_t)digit;
    }
    if (neg) {
        if (value == (uint64_t)INT64_MAX + 1u)
            *out = INT64_MIN;
        else
            *out = -(int64_t)value;
    } else {
        *out = (int64_t)value;
    }
    return 1;
}

static char *default_names_path(void) {
    if (!global_cfg.filename || !global_cfg.filename[0])
        return NULL;
    size_t len = strlen(global_cfg.filename);
    if (len > SIZE_MAX - 7)
        return NULL;
    char *path = malloc(len + 7);
    if (!path)
        return NULL;
    memcpy(path, global_cfg.filename, len);
    memcpy(path + len, ".names", 7);
    return path;
}

static void parse_names_line(char *line) {
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r' ||
                       line[len - 1] == ' ' || line[len - 1] == '\t')) {
        line[--len] = '\0';
    }
    size_t i = 0;
    while (line[i] == ' ' || line[i] == '\t')
        i++;
    if (!line[i] || line[i] == '#' || line[i] == ';')
        return;

    /* Parse leading hexadecimal offset (optional 0x prefix). */
    size_t off_start = i;
    if (line[i] == '0' && (line[i + 1] == 'x' || line[i + 1] == 'X'))
        i += 2;
    size_t digits = 0;
    size_t offset = 0;
    while (line[i] && line[i] != ' ' && line[i] != '\t') {
        int digit = editor_hex_digit((unsigned char)line[i]);
        if (digit < 0)
            return;
        if (offset > (SIZE_MAX - (size_t)digit) / 16u)
            return;
        offset = offset * 16u + (size_t)digit;
        digits++;
        i++;
    }
    if (!digits || i == off_start || (line[i] != ' ' && line[i] != '\t'))
        return;

    while (line[i] == ' ' || line[i] == '\t')
        i++;
    if (!line[i])
        return;

    /* "<hex_offset> ; <comment>" */
    if (line[i] == ';') {
        i++;
        while (line[i] == ' ' || line[i] == '\t')
            i++;
        if (line[i])
            names_set_comment(offset, line + i);
        return;
    }

    /* Read first token. */
    size_t tok1_start = i;
    while (line[i] && line[i] != ' ' && line[i] != '\t')
        i++;
    size_t tok1_len = i - tok1_start;
    while (line[i] == ' ' || line[i] == '\t')
        i++;

    /* "<hex_offset> <name>" */
    if (!line[i]) {
        line[tok1_start + tok1_len] = '\0';
        names_set_symbol(offset, line + tok1_start);
        return;
    }

    /* "<hex_offset> <name> ; <comment>" */
    if (line[i] == ';') {
        line[tok1_start + tok1_len] = '\0';
        names_set_symbol(offset, line + tok1_start);
        i++;
        while (line[i] == ' ' || line[i] == '\t')
            i++;
        if (line[i])
            names_set_comment(offset, line + i);
        return;
    }

    /* nm-style "<hex_addr> <type> <name>" where <type> is a single letter or '?'. */
    if (tok1_len == 1 && (is_ascii_alpha((unsigned char)line[tok1_start]) ||
                          line[tok1_start] == '?')) {
        size_t tok2_start = i;
        while (line[i] && line[i] != ' ' && line[i] != '\t')
            i++;
        line[i] = '\0';
        names_set_symbol(offset, line + tok2_start);
        return;
    }

    /* Fallback: treat token 1 as the symbol name. */
    line[tok1_start + tok1_len] = '\0';
    names_set_symbol(offset, line + tok1_start);
}

int names_load_file(const char *path) {
    char *owned = NULL;
    if (!path) {
        owned = default_names_path();
        path = owned;
    }
    if (!path)
        return 0;

    FILE *f = fopen(path, "r");
    free(owned);
    if (!f)
        return 0;

    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        if (len == sizeof(line) - 1 && line[len - 1] != '\n') {
            int ch;
            while ((ch = fgetc(f)) != EOF && ch != '\n') {
            }
        }
        parse_names_line(line);
    }
    int err = ferror(f);
    fclose(f);
    return !err;
}

int names_save_file(const char *path) {
    char *owned = NULL;
    if (!path) {
        owned = default_names_path();
        path = owned;
    }
    if (!path)
        return 0;

    FILE *f = fopen(path, "w");
    free(owned);
    if (!f)
        return 0;

    for (size_t i = 0; i < entry_count; ++i) {
        const nameEntry *entry = &entries[i];
        int ok;
        if (entry->kind == NAME_KIND_SYMBOL)
            ok = fprintf(f, "%08zx %s\n", entry->offset, entry->text) >= 0;
        else
            ok = fprintf(f, "%08zx ; %s\n", entry->offset, entry->text) >= 0;
        if (!ok) {
            fclose(f);
            return 0;
        }
    }
    int err = ferror(f);
    if (fclose(f) != 0 || err)
        return 0;
    return 1;
}

static int entry_matches_filter(const nameEntry *entry) {
    if (!global_cfg.names_filter_length)
        return 1;
    return wildcard_match_n(global_cfg.names_filter, global_cfg.names_filter_length,
                            entry->text, strlen(entry->text), 1);
}

static size_t filtered_count(void) {
    if (!global_cfg.names_filter_length)
        return entry_count;
    size_t count = 0;
    for (size_t i = 0; i < entry_count; ++i) {
        if (entry_matches_filter(&entries[i]))
            count++;
    }
    return count;
}

static const nameEntry *filtered_get(size_t visible_index) {
    if (!global_cfg.names_filter_length)
        return names_get(visible_index);
    size_t seen = 0;
    for (size_t i = 0; i < entry_count; ++i) {
        if (entry_matches_filter(&entries[i])) {
            if (seen == visible_index)
                return &entries[i];
            seen++;
        }
    }
    return NULL;
}

static void load_prompt_input(const char *value) {
    if (!value) {
        global_cfg.names_input[0] = '\0';
        global_cfg.names_input_length = 0;
        return;
    }
    size_t len = strlen(value);
    if (len >= sizeof(global_cfg.names_input))
        len = sizeof(global_cfg.names_input) - 1;
    memcpy(global_cfg.names_input, value, len);
    global_cfg.names_input[len] = '\0';
    global_cfg.names_input_length = len;
}

void names_open_symbol_prompt(void) {
    global_cfg.names_browser = 0;
    global_cfg.names_prompt = NAMES_PROMPT_SYMBOL;
    load_prompt_input(names_get_symbol(global_cfg.cur_byte));
    global_cfg.edit_nibble = 0;
    global_cfg.statusmsg[0] = '\0';
}

void names_open_comment_prompt(void) {
    global_cfg.names_browser = 0;
    global_cfg.names_prompt = NAMES_PROMPT_COMMENT;
    load_prompt_input(names_get_comment(global_cfg.cur_byte));
    global_cfg.edit_nibble = 0;
    global_cfg.statusmsg[0] = '\0';
}

void names_browser_open(void) {
    global_cfg.names_browser = 1;
    global_cfg.names_prompt = NAMES_PROMPT_NONE;
    size_t count = filtered_count();
    if (count && global_cfg.names_choice >= count)
        global_cfg.names_choice = count - 1;
    else if (!count)
        global_cfg.names_choice = 0;
    global_cfg.statusmsg[0] = '\0';
}

void names_browser_close(void) {
    global_cfg.names_browser = 0;
    global_cfg.names_prompt = NAMES_PROMPT_NONE;
}

static void handle_symbol_prompt_key(int key) {
    if (key == '\x1b') {
        global_cfg.names_prompt = NAMES_PROMPT_NONE;
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == '\r' || key == '\n') {
        if (!global_cfg.names_input_length) {
            int had = names_delete_symbol(global_cfg.cur_byte);
            global_cfg.names_prompt = NAMES_PROMPT_NONE;
            editor_set_status_message("%s", had ? "Symbol cleared" : "No symbol at offset");
            return;
        }
        if (!names_set_symbol(global_cfg.cur_byte, global_cfg.names_input)) {
            editor_set_status_message("Invalid symbol name");
            return;
        }
        global_cfg.names_prompt = NAMES_PROMPT_NONE;
        editor_set_status_message("Symbol set at %zx", global_cfg.cur_byte);
        return;
    }
    if (editor_prompt_key(global_cfg.names_input, &global_cfg.names_input_length,
                          sizeof(global_cfg.names_input), key) < 0)
        editor_set_status_message("Symbol too long; Backspace to correct");
    else
        global_cfg.statusmsg[0] = '\0';
}

static void handle_comment_prompt_key(int key) {
    if (key == '\x1b') {
        global_cfg.names_prompt = NAMES_PROMPT_NONE;
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == '\r' || key == '\n') {
        if (!global_cfg.names_input_length) {
            int had = names_delete_comment(global_cfg.cur_byte);
            global_cfg.names_prompt = NAMES_PROMPT_NONE;
            editor_set_status_message("%s", had ? "Comment cleared" : "No comment at offset");
            return;
        }
        if (!names_set_comment(global_cfg.cur_byte, global_cfg.names_input)) {
            editor_set_status_message("Invalid comment");
            return;
        }
        global_cfg.names_prompt = NAMES_PROMPT_NONE;
        editor_set_status_message("Comment set at %zx", global_cfg.cur_byte);
        return;
    }
    if (editor_prompt_key(global_cfg.names_input, &global_cfg.names_input_length,
                          sizeof(global_cfg.names_input), key) < 0)
        editor_set_status_message("Comment too long; Backspace to correct");
    else
        global_cfg.statusmsg[0] = '\0';
}

static void handle_filter_prompt_key(int key) {
    if (key == '\x1b') {
        global_cfg.names_prompt = NAMES_PROMPT_NONE;
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == '\r' || key == '\n') {
        global_cfg.names_prompt = NAMES_PROMPT_NONE;
        global_cfg.names_choice = 0;
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (editor_prompt_key(global_cfg.names_filter, &global_cfg.names_filter_length,
                          sizeof(global_cfg.names_filter), key) < 0)
        editor_set_status_message("Filter too long; Backspace to correct");
    else
        global_cfg.statusmsg[0] = '\0';
}

static void handle_shift_prompt_key(int key) {
    if (key == '\x1b') {
        global_cfg.names_prompt = NAMES_PROMPT_NONE;
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == '\r' || key == '\n') {
        int64_t delta = 0;
        if (!names_parse_signed_hex(global_cfg.names_input,
                                    global_cfg.names_input_length, &delta)) {
            editor_set_status_message("Invalid signed hex delta");
            return;
        }
        names_shift_offsets(delta);
        global_cfg.names_prompt = NAMES_PROMPT_NONE;
        editor_set_status_message("Shifted %zu entries", entry_count);
        return;
    }
    if (editor_prompt_key(global_cfg.names_input, &global_cfg.names_input_length,
                          sizeof(global_cfg.names_input), key) < 0)
        editor_set_status_message("Delta too long; Backspace to correct");
    else
        global_cfg.statusmsg[0] = '\0';
}

void names_keypress(int key) {
    switch (global_cfg.names_prompt) {
        case NAMES_PROMPT_SYMBOL:
            handle_symbol_prompt_key(key);
            return;
        case NAMES_PROMPT_COMMENT:
            handle_comment_prompt_key(key);
            return;
        case NAMES_PROMPT_FILTER:
            handle_filter_prompt_key(key);
            return;
        case NAMES_PROMPT_SHIFT:
            handle_shift_prompt_key(key);
            return;
        default:
            break;
    }

    size_t count = filtered_count();
    switch (key) {
        case '\x1b':
        case F12_KEY:
            names_browser_close();
            return;
        case '/':
        case 'f':
            global_cfg.names_prompt = NAMES_PROMPT_FILTER;
            global_cfg.statusmsg[0] = '\0';
            return;
        case F6_KEY:
            global_cfg.names_prompt = NAMES_PROMPT_SHIFT;
            load_prompt_input(NULL);
            global_cfg.statusmsg[0] = '\0';
            return;
        case '\r':
        case '\n':
            if (count && global_cfg.names_choice < count) {
                const nameEntry *entry = filtered_get(global_cfg.names_choice);
                if (entry) {
                    if (entry->offset <= global_cfg.num_bytes) {
                        global_cfg.cur_byte = entry->offset;
                        switch_mode();
                        names_browser_close();
                    } else {
                        editor_set_status_message("Offset %zx past end of file", entry->offset);
                    }
                }
            }
            return;
    }
    global_cfg.names_choice = editor_menu_choice(global_cfg.names_choice, count, key);
}

static void append_line(append_buffer *ab, const char *text, size_t width) {
    size_t length = strlen(text);
    for (size_t i = 0; i < length && i < width; ++i) {
        unsigned char byte = (unsigned char)text[i];
        char cell = byte >= 32 && byte < 127 ? (char)byte : '?';
        if (i + 1 == width && length > width)
            cell = '~';
        append_to_buffer(ab, &cell, 1);
    }
}

void names_draw(append_buffer *ab) {
    if (global_cfg.names_prompt == NAMES_PROMPT_SYMBOL) {
        char title[64];
        snprintf(title, sizeof(title), "Symbol name at %zx", global_cfg.cur_byte);
        editor_draw_prompt(ab, title, global_cfg.names_input,
                           global_cfg.names_input_length,
                           "Empty clears | leading $ allowed | Enter apply | Esc cancel");
        return;
    }
    if (global_cfg.names_prompt == NAMES_PROMPT_COMMENT) {
        char title[64];
        snprintf(title, sizeof(title), "Comment at %zx", global_cfg.cur_byte);
        editor_draw_prompt(ab, title, global_cfg.names_input,
                           global_cfg.names_input_length,
                           "Empty clears | Enter apply | Esc cancel");
        return;
    }
    if (global_cfg.names_prompt == NAMES_PROMPT_FILTER) {
        editor_draw_prompt(ab, "Names wildcard filter (*, ?, {a-z}, !negate)",
                           global_cfg.names_filter, global_cfg.names_filter_length,
                           "Ctrl-U clears | Enter applies | Esc cancels");
        return;
    }
    if (global_cfg.names_prompt == NAMES_PROMPT_SHIFT) {
        editor_draw_prompt(ab, "Shift all name offsets (signed hex delta)",
                           global_cfg.names_input, global_cfg.names_input_length,
                           "e.g. +100, -20, 0x40 | Enter apply | Esc cancel");
        return;
    }

    size_t count = filtered_count();
    size_t visible_rows = global_cfg.screenrows > 1 ? global_cfg.screenrows - 1 : 1;
    size_t choice = global_cfg.names_choice;
    if (count && choice >= count)
        choice = count - 1;
    size_t first = choice / visible_rows * visible_rows;

    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        if (!y) {
            char title[384];
            if (global_cfg.names_filter_length) {
                snprintf(title, sizeof(title), "Names %zu/%zu | filter: %s",
                         count ? choice + 1 : 0, count, global_cfg.names_filter);
            } else {
                snprintf(title, sizeof(title), "Names %zu/%zu",
                         count ? choice + 1 : 0, count);
            }
            append_line(ab, title, global_cfg.screencols);
        } else if (!count && y == 1) {
            append_line(ab, global_cfg.names_filter_length
                        ? "No matching names" : "No names or comments",
                        global_cfg.screencols);
        } else if (first + y - 1 < count) {
            size_t idx = first + y - 1;
            const nameEntry *entry = filtered_get(idx);
            if (entry) {
                int highlight = idx == choice;
                char offset_str[24];
                editor_format_offset(offset_str, sizeof(offset_str), entry->offset, 0);
                char prefix[40];
                snprintf(prefix, sizeof(prefix), "%s%s %s ",
                         highlight ? "> " : "  ",
                         offset_str,
                         entry->kind == NAME_KIND_SYMBOL ? "SYM" : "CMT");
                size_t prefix_len = strlen(prefix);
                if (highlight)
                    append_to_buffer(ab, "\x1b[7m", 4);
                append_line(ab, prefix, global_cfg.screencols);
                if (global_cfg.screencols > prefix_len)
                    append_line(ab, entry->text, global_cfg.screencols - prefix_len);
                if (highlight)
                    append_to_buffer(ab, "\x1b[m", 3);
            }
        }
        append_to_buffer(ab, "\r\n", 2);
    }
}

const char *names_message(void) {
    if (global_cfg.names_prompt)
        return "Enter apply | ^U clear | Esc cancel";
    return global_cfg.screencols < 48
        ? "f filter F6 shift Enter go Esc"
        : "f or / filter | F6 shift offsets | Enter jump | Esc close";
}
