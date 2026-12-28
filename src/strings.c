#include "lhiew/types.h"
#include "lhiew/strings.h"
#include "lhiew/block.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/input.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"
#include "lhiew/wildcard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STRINGS_CHUNK_SIZE (64 * 1024)

static stringList browser;
static int browser_scoped;

static int is_printable_ascii(uint8_t byte) {
    return byte >= 0x20 && byte <= 0x7e;
}

void strings_list_free(stringList *list) {
    if (!list)
        return;
    for (size_t i = 0; i < list->count; ++i)
        free(list->items[i].text);
    free(list->items);
    *list = (stringList){0};
}

static int list_append(stringList *list, size_t offset, size_t byte_length,
                       size_t char_length, stringEncoding encoding,
                       const char *preview, size_t preview_len) {
    if (list->count == list->capacity) {
        size_t next_cap = list->capacity ? list->capacity * 2 : 32;
        if (next_cap < list->capacity || next_cap > SIZE_MAX / sizeof(*list->items))
            return 0;
        stringEntry *grown = realloc(list->items, next_cap * sizeof(*grown));
        if (!grown)
            return 0;
        list->items = grown;
        list->capacity = next_cap;
    }
    char *copy = malloc(preview_len + 1);
    if (!copy)
        return 0;
    memcpy(copy, preview, preview_len);
    copy[preview_len] = '\0';
    list->items[list->count++] = (stringEntry){
        .offset = offset,
        .byte_length = byte_length,
        .char_length = char_length,
        .encoding = encoding,
        .text = copy,
    };
    return 1;
}

/* Emit a completed run if it satisfies min_len and filter.
   Returns 1 to continue scanning, 0 to stop (limit reached), or -1 on OOM. */
static int emit_run(stringList *out, size_t run_start, size_t run_chars,
                    size_t char_width, stringEncoding encoding,
                    const char *preview, size_t min_len,
                    const char *filter, size_t filter_len,
                    size_t max_results, size_t end) {
    if (run_chars < min_len)
        return 1;
    size_t preview_len = run_chars < STRINGS_MAX_MATCH_CHARS
        ? run_chars : STRINGS_MAX_MATCH_CHARS;
    if (filter && filter_len &&
        !wildcard_match_n(filter, filter_len, preview, preview_len, 1))
        return 1;
    size_t byte_length = run_chars * char_width;
    if (!list_append(out, run_start, byte_length, run_chars, encoding,
                     preview, preview_len))
        return -1;
    if (max_results && out->count >= max_results) {
        size_t after = run_start + byte_length;
        out->next_offset = after;
        out->truncated = after < end ? 1 : 0;
        return 0;
    }
    return 1;
}

int strings_scan(byteSource *src, size_t start, size_t end,
                 size_t min_len, int utf16, const char *filter,
                 size_t max_results, stringList *out) {
    if (!src || !out)
        return 0;
    *out = (stringList){0};
    if (min_len < STRINGS_MIN_LENGTH_DEFAULT)
        min_len = STRINGS_MIN_LENGTH_DEFAULT;
    if (end > src->size)
        end = src->size;
    if (start >= end)
        return 1;

    uint8_t *buf = malloc(STRINGS_CHUNK_SIZE);
    if (!buf)
        return 0;

    size_t filter_len = filter ? strlen(filter) : 0;
    char preview[STRINGS_MAX_MATCH_CHARS + 1];
    size_t run_start = 0;
    size_t run_chars = 0;
    int in_run = 0;
    int ok = 1;

    size_t buf_offset = 0;
    size_t buf_len = 0;
    size_t pos = start;
    size_t char_width = utf16 ? 2 : 1;
    stringEncoding encoding = utf16 ? STRING_ENC_UTF16LE : STRING_ENC_ASCII;

    while (pos < end) {
        if (utf16 && end - pos < 2)
            break;
        if (pos < buf_offset || pos + char_width > buf_offset + buf_len) {
            size_t remain = end - pos;
            size_t to_read = remain < STRINGS_CHUNK_SIZE ? remain : STRINGS_CHUNK_SIZE;
            if (!source_read(src, pos, buf, to_read)) {
                ok = 0;
                break;
            }
            buf_offset = pos;
            buf_len = to_read;
        }
        size_t idx = pos - buf_offset;
        int match = utf16
            ? (is_printable_ascii(buf[idx]) && buf[idx + 1] == 0x00)
            : is_printable_ascii(buf[idx]);
        if (match) {
            if (!in_run) {
                in_run = 1;
                run_start = pos;
                run_chars = 0;
            }
            if (run_chars < STRINGS_MAX_MATCH_CHARS)
                preview[run_chars] = (char)buf[idx];
            run_chars++;
            pos += char_width;
        } else {
            if (in_run) {
                int step = emit_run(out, run_start, run_chars, char_width,
                                    encoding, preview, min_len,
                                    filter, filter_len, max_results, end);
                in_run = 0;
                run_chars = 0;
                if (step < 0) {
                    ok = 0;
                    break;
                }
                if (step == 0)
                    break;
            }
            pos++;
        }
    }

    if (ok && in_run) {
        int step = emit_run(out, run_start, run_chars, char_width,
                            encoding, preview, min_len,
                            filter, filter_len, max_results, end);
        if (step < 0)
            ok = 0;
    }

    free(buf);
    return ok;
}

static void browser_rescan(void) {
    strings_list_free(&browser);
    file_refresh();
    byteSource file = file_source();
    size_t start = 0;
    size_t end = file.size;
    size_t bstart = 0, bend = 0;
    browser_scoped = block_bounds(&bstart, &bend);
    if (browser_scoped) {
        start = bstart;
        end = bend + 1;
    }
    size_t min_len = global_cfg.strings_min_length;
    if (min_len < STRINGS_MIN_LENGTH_DEFAULT)
        min_len = STRINGS_MIN_LENGTH_DEFAULT;
    const char *filter = global_cfg.strings_filter_length ? global_cfg.strings_filter : NULL;
    int ok = strings_scan(&file, start, end, min_len, global_cfg.strings_utf16,
                          filter, STRINGS_BROWSER_MAX, &browser);
    if (!ok) {
        if (!file_report_error())
            editor_set_status_message("Failed to extract strings");
    }
    if (global_cfg.strings_choice >= browser.count)
        global_cfg.strings_choice = browser.count ? browser.count - 1 : 0;
}

void strings_browser_open(void) {
    global_cfg.strings_choice = 0;
    global_cfg.strings_prompt = 0;
    global_cfg.statusmsg[0] = '\0';
    browser_rescan();
    global_cfg.strings_browser = 1;
}

void strings_browser_close(void) {
    global_cfg.strings_browser = 0;
    global_cfg.strings_prompt = 0;
    strings_list_free(&browser);
}

static void filter_prompt_key(int key) {
    if (key == '\x1b') {
        global_cfg.strings_prompt = 0;
        global_cfg.statusmsg[0] = '\0';
    } else if (key == '\r' || key == '\n') {
        global_cfg.strings_prompt = 0;
        global_cfg.strings_choice = 0;
        global_cfg.statusmsg[0] = '\0';
        browser_rescan();
    } else if (editor_prompt_key(global_cfg.strings_filter,
                                 &global_cfg.strings_filter_length,
                                 sizeof(global_cfg.strings_filter), key) < 0) {
        editor_set_status_message("Filter too long; Backspace to correct");
    } else {
        global_cfg.statusmsg[0] = '\0';
    }
}

void strings_browser_keypress(int key) {
    if (global_cfg.strings_prompt) {
        filter_prompt_key(key);
        return;
    }
    switch (key) {
        case '\x1b':
        case ALT_F6:
            strings_browser_close();
            return;
        case '\t':
            global_cfg.strings_utf16 = !global_cfg.strings_utf16;
            global_cfg.strings_choice = 0;
            global_cfg.statusmsg[0] = '\0';
            browser_rescan();
            return;
        case 'f':
        case '/':
            global_cfg.strings_prompt = 1;
            global_cfg.statusmsg[0] = '\0';
            return;
        case '\r':
        case '\n':
            if (browser.count && global_cfg.strings_choice < browser.count) {
                size_t target = browser.items[global_cfg.strings_choice].offset;
                if (target < global_cfg.num_bytes) {
                    global_cfg.cur_byte = target;
                    switch_mode();
                }
                strings_browser_close();
            }
            return;
    }
    global_cfg.strings_choice = editor_menu_choice(global_cfg.strings_choice,
                                                   browser.count, key);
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

void strings_browser_draw(append_buffer *ab) {
    if (global_cfg.strings_prompt) {
        editor_draw_prompt(ab, "Strings wildcard filter (*, ?, {a-z}, !negate)",
                           global_cfg.strings_filter, global_cfg.strings_filter_length,
                           "Ctrl-U clears | Enter applies | Esc cancels");
        return;
    }
    size_t count = browser.count;
    size_t visible_rows = global_cfg.screenrows > 1 ? global_cfg.screenrows - 1 : 1;
    size_t choice = global_cfg.strings_choice;
    if (count && choice >= count)
        choice = count - 1;
    size_t first = choice / visible_rows * visible_rows;

    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        if (!y) {
            char title[384];
            const char *enc = global_cfg.strings_utf16 ? "UTF-16LE" : "ASCII";
            const char *scope = browser_scoped ? "BLK" : "FILE";
            if (global_cfg.strings_filter_length) {
                snprintf(title, sizeof(title), "Strings (%s, %s) %zu/%zu%s | filter: %s",
                         enc, scope, count ? choice + 1 : 0, count,
                         browser.truncated ? "+" : "", global_cfg.strings_filter);
            } else {
                snprintf(title, sizeof(title), "Strings (%s, %s) %zu/%zu%s",
                         enc, scope, count ? choice + 1 : 0, count,
                         browser.truncated ? "+" : "");
            }
            append_line(ab, title, global_cfg.screencols);
        } else if (!count && y == 1) {
            append_line(ab, global_cfg.strings_filter_length
                        ? "No matching strings" : "No strings found",
                        global_cfg.screencols);
        } else if (first + y - 1 < count) {
            size_t idx = first + y - 1;
            const stringEntry *entry = &browser.items[idx];
            int highlight = idx == choice;
            char offset_str[24];
            editor_format_offset(offset_str, sizeof(offset_str), entry->offset, 0);
            char prefix[40];
            snprintf(prefix, sizeof(prefix), "%s%s %s ",
                     highlight ? "> " : "  ",
                     offset_str,
                     entry->encoding == STRING_ENC_UTF16LE ? "U16" : "ASC");
            size_t prefix_len = strlen(prefix);
            if (highlight)
                append_to_buffer(ab, "\x1b[7m", 4);
            append_line(ab, prefix, global_cfg.screencols);
            if (global_cfg.screencols > prefix_len)
                append_line(ab, entry->text, global_cfg.screencols - prefix_len);
            if (highlight)
                append_to_buffer(ab, "\x1b[m", 3);
        }
        append_to_buffer(ab, "\r\n", 2);
    }
}

const char *strings_browser_message(void) {
    if (global_cfg.strings_prompt)
        return "Enter apply | ^U clear | Esc cancel";
    return global_cfg.screencols < 48
        ? "Tab enc f filter Enter go Esc back"
        : "Tab ASCII/UTF-16 | f or / filter | Enter jump | Esc close";
}
