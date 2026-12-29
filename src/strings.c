#include "lhiew/types.h"
#include "lhiew/strings.h"
#include "lhiew/analysis.h"
#include "lhiew/block.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/input.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"
#include "lhiew/wildcard.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STRINGS_CHUNK_SIZE (64 * 1024)

typedef int (*stringRunVisitor)(size_t offset, size_t byte_length,
                                size_t char_length, stringEncoding encoding,
                                const char *preview, size_t preview_len,
                                void *ctx);

typedef struct saveStringsCtx {
    FILE  *out;
    size_t count;
    int    write_error;
    int    saved_errno;
} saveStringsCtx;

static stringList browser;
static int        browser_scoped;
static char       saved_filter[STRINGS_FILTER_MAX];
static size_t     saved_filter_len;
static int        filter_stashed;

static int is_printable_ascii(uint8_t byte) {
    return byte >= 0x20 && byte <= 0x7e;
}

static size_t effective_min_length(void) {
    return global_cfg.strings_min_length < STRINGS_MIN_LENGTH_DEFAULT
        ? STRINGS_MIN_LENGTH_DEFAULT : global_cfg.strings_min_length;
}

static void stash_filter(void) {
    if (filter_stashed)
        return;
    size_t len = global_cfg.strings_filter_length;
    if (len >= sizeof(saved_filter))
        len = sizeof(saved_filter) - 1;
    if (len)
        memcpy(saved_filter, global_cfg.strings_filter, len);
    saved_filter[len] = '\0';
    saved_filter_len = len;
    filter_stashed = 1;
    global_cfg.strings_filter[0] = '\0';
    global_cfg.strings_filter_length = 0;
}

static void restore_filter(void) {
    if (!filter_stashed)
        return;
    size_t len = saved_filter_len;
    if (len >= sizeof(global_cfg.strings_filter))
        len = sizeof(global_cfg.strings_filter) - 1;
    if (len)
        memcpy(global_cfg.strings_filter, saved_filter, len);
    global_cfg.strings_filter[len] = '\0';
    global_cfg.strings_filter_length = len;
    saved_filter[0] = '\0';
    saved_filter_len = 0;
    filter_stashed = 0;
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
   Returns 1 to continue scanning, 0 to stop (limit reached), or -1 on error. */
static int emit_run(size_t run_start, size_t run_chars,
                    size_t char_width, stringEncoding encoding,
                    char *preview, size_t min_len,
                    const char *filter, size_t filter_len,
                    size_t max_results, size_t end,
                    size_t *emitted, int *truncated, size_t *next_offset,
                    stringRunVisitor visit, void *ctx) {
    if (run_chars < min_len)
        return 1;
    size_t preview_len = run_chars < STRINGS_MAX_MATCH_CHARS
        ? run_chars : STRINGS_MAX_MATCH_CHARS;
    preview[preview_len] = '\0';
    if (filter && filter_len &&
        !wildcard_match_n(filter, filter_len, preview, preview_len, 1))
        return 1;
    size_t byte_length = run_chars * char_width;
    if (!visit(run_start, byte_length, run_chars, encoding,
               preview, preview_len, ctx))
        return -1;
    (*emitted)++;
    if (max_results && *emitted >= max_results) {
        size_t after = run_start + byte_length;
        if (next_offset)
            *next_offset = after;
        if (truncated)
            *truncated = after < end ? 1 : 0;
        return 0;
    }
    return 1;
}

static int scan_runs(byteSource *src, size_t start, size_t end,
                     size_t min_len, int utf16, const char *filter,
                     size_t max_results, stringRunVisitor visit, void *ctx,
                     int *truncated, size_t *next_offset) {
    if (truncated)
        *truncated = 0;
    if (next_offset)
        *next_offset = 0;
    if (!src || !visit)
        return 0;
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
    size_t emitted = 0;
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
                int step = emit_run(run_start, run_chars, char_width,
                                    encoding, preview, min_len,
                                    filter, filter_len, max_results, end,
                                    &emitted, truncated, next_offset,
                                    visit, ctx);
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
        int step = emit_run(run_start, run_chars, char_width,
                            encoding, preview, min_len,
                            filter, filter_len, max_results, end,
                            &emitted, truncated, next_offset,
                            visit, ctx);
        if (step < 0)
            ok = 0;
    }

    free(buf);
    return ok;
}

static int collect_visit(size_t offset, size_t byte_length,
                         size_t char_length, stringEncoding encoding,
                         const char *preview, size_t preview_len,
                         void *ctx) {
    stringList *out = ctx;
    return list_append(out, offset, byte_length, char_length,
                       encoding, preview, preview_len);
}

int strings_scan(byteSource *src, size_t start, size_t end,
                 size_t min_len, int utf16, const char *filter,
                 size_t max_results, stringList *out) {
    if (!src || !out)
        return 0;
    *out = (stringList){0};
    return scan_runs(src, start, end, min_len, utf16, filter, max_results,
                     collect_visit, out, &out->truncated, &out->next_offset);
}

static int save_visit(size_t offset, size_t byte_length,
                      size_t char_length, stringEncoding encoding,
                      const char *preview, size_t preview_len,
                      void *ctx) {
    (void)byte_length;
    (void)char_length;
    saveStringsCtx *s = ctx;
    char offset_str[24];
    editor_format_offset(offset_str, sizeof(offset_str), offset, 0);
    if (fprintf(s->out, "%s  %s  ", offset_str,
                encoding == STRING_ENC_UTF16LE ? "U16" : "ASC") < 0 ||
        (preview_len && fwrite(preview, 1, preview_len, s->out) != preview_len) ||
        fputc('\n', s->out) == EOF) {
        s->write_error = 1;
        s->saved_errno = errno ? errno : EIO;
        return 0;
    }
    s->count++;
    return 1;
}

static int browser_rescan(void) {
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
    size_t min_len = effective_min_length();
    const char *filter = global_cfg.strings_filter_length ? global_cfg.strings_filter : NULL;
    int ok = strings_scan(&file, start, end, min_len, global_cfg.strings_utf16,
                          filter, STRINGS_BROWSER_MAX, &browser);
    if (!ok) {
        if (!file_report_error())
            editor_set_status_message("Failed to extract strings");
    }
    if (global_cfg.strings_choice >= browser.count)
        global_cfg.strings_choice = browser.count ? browser.count - 1 : 0;
    return ok;
}

void strings_browser_open(void) {
    saved_filter[0] = '\0';
    saved_filter_len = 0;
    filter_stashed = 0;
    global_cfg.strings_choice = 0;
    global_cfg.strings_prompt = 0;
    global_cfg.statusmsg[0] = '\0';
    browser_rescan();
    global_cfg.strings_browser = 1;
}

void strings_browser_close(void) {
    restore_filter();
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

static void save_prompt_commit(void) {
    const char *raw = global_cfg.strings_filter;
    size_t len = global_cfg.strings_filter_length;
    while (len && (raw[0] == ' ' || raw[0] == '\t')) {
        raw++;
        len--;
    }
    while (len && (raw[len - 1] == ' ' || raw[len - 1] == '\t'))
        len--;
    if (!len) {
        editor_set_status_message("Enter output file path");
        return;
    }

    char path[STRINGS_FILTER_MAX];
    if (len >= sizeof(path))
        len = sizeof(path) - 1;
    memcpy(path, raw, len);
    path[len] = '\0';

    if (file_is_open_file(path)) {
        editor_set_status_message("%s is the open file", path);
        return;
    }

    file_refresh();
    byteSource file = file_source();
    size_t start = 0;
    size_t end = file.size;
    size_t bstart = 0, bend = 0;
    if (browser_scoped && block_bounds(&bstart, &bend)) {
        start = bstart;
        end = bend + 1;
    }
    size_t min_len = effective_min_length();
    const char *filter = (filter_stashed && saved_filter_len) ? saved_filter : NULL;

    FILE *out = fopen(path, "w");
    if (!out) {
        editor_set_status_message("Cannot save strings: %s", strerror(errno));
        return;
    }

    saveStringsCtx sctx = {.out = out};
    int ok = scan_runs(&file, start, end, min_len, global_cfg.strings_utf16,
                       filter, 0, save_visit, &sctx, NULL, NULL);
    int file_error = file.failed;
    int flush_err = 0;
    if (fflush(out) != 0)
        flush_err = errno ? errno : EIO;
    int f_err = ferror(out);
    int close_err = 0;
    if (fclose(out) != 0)
        close_err = errno ? errno : EIO;

    if (!ok || file_error || sctx.write_error || flush_err || f_err || close_err) {
        if (file_error && file_report_error())
            return;
        int err = sctx.write_error ? sctx.saved_errno
                : flush_err ? flush_err
                : close_err ? close_err
                : (errno ? errno : EIO);
        editor_set_status_message("Cannot save strings: %s", strerror(err));
        return;
    }

    restore_filter();
    global_cfg.strings_prompt = 0;
    editor_set_status_message("Saved %zu string%s to %s",
                              sctx.count, sctx.count == 1 ? "" : "s", path);
}

static void save_prompt_key(int key) {
    if (key == '\x1b') {
        restore_filter();
        global_cfg.strings_prompt = 0;
        global_cfg.statusmsg[0] = '\0';
    } else if (key == '\r' || key == '\n') {
        save_prompt_commit();
    } else if (editor_prompt_key(global_cfg.strings_filter,
                                 &global_cfg.strings_filter_length,
                                 sizeof(global_cfg.strings_filter), key) < 0) {
        editor_set_status_message("Path too long; Backspace to correct");
    } else {
        global_cfg.statusmsg[0] = '\0';
    }
}

void strings_browser_keypress(int key) {
    if (global_cfg.strings_prompt == 1) {
        filter_prompt_key(key);
        return;
    }
    if (global_cfg.strings_prompt == 2) {
        save_prompt_key(key);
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
        case '+': {
            size_t min_len = effective_min_length();
            if (min_len < STRINGS_MAX_MATCH_CHARS) {
                global_cfg.strings_min_length = min_len + 1;
                global_cfg.strings_choice = 0;
                if (browser_rescan()) {
                    editor_set_status_message("Minimum string length: %zu",
                                              global_cfg.strings_min_length);
                }
            } else {
                editor_set_status_message("Minimum string length is %d",
                                          STRINGS_MAX_MATCH_CHARS);
            }
            return;
        }
        case '-': {
            size_t min_len = effective_min_length();
            if (min_len > STRINGS_MIN_LENGTH_DEFAULT) {
                global_cfg.strings_min_length = min_len - 1;
                global_cfg.strings_choice = 0;
                if (browser_rescan()) {
                    editor_set_status_message("Minimum string length: %zu",
                                              global_cfg.strings_min_length);
                }
            } else {
                editor_set_status_message("Minimum string length is %d",
                                          STRINGS_MIN_LENGTH_DEFAULT);
            }
            return;
        }
        case 'f':
        case '/':
            global_cfg.strings_prompt = 1;
            global_cfg.statusmsg[0] = '\0';
            return;
        case F10_KEY:
        case F2_KEY:
            stash_filter();
            global_cfg.strings_prompt = 2;
            global_cfg.statusmsg[0] = '\0';
            return;
        case F6_KEY:
            if (!browser.count || global_cfg.strings_choice >= browser.count) {
                editor_set_status_message("No string selected");
                return;
            }
            {
                size_t target = browser.items[global_cfg.strings_choice].offset;
                strings_browser_close();
                if (global_cfg.mode != DISASSEMBLER_MODE)
                    editor_change_mode(DISASSEMBLER_MODE);
                analysis_refer_open_at(target);
            }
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
    if (global_cfg.strings_prompt == 1) {
        editor_draw_prompt(ab, "Strings wildcard filter (*, ?, {a-z}, !negate)",
                           global_cfg.strings_filter, global_cfg.strings_filter_length,
                           "Ctrl-U clears | Enter applies | Esc cancels");
        return;
    }
    if (global_cfg.strings_prompt == 2) {
        editor_draw_prompt(ab, "Save strings list to file",
                           global_cfg.strings_filter, global_cfg.strings_filter_length,
                           "Enter save | Ctrl-U clears | Esc cancels");
        return;
    }
    size_t count = browser.count;
    size_t visible_rows = global_cfg.screenrows > 1 ? global_cfg.screenrows - 1 : 1;
    size_t choice = global_cfg.strings_choice;
    if (count && choice >= count)
        choice = count - 1;
    size_t first = choice / visible_rows * visible_rows;
    size_t min_len = effective_min_length();

    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        if (!y) {
            char title[384];
            const char *enc = global_cfg.strings_utf16 ? "UTF-16LE" : "ASCII";
            const char *scope = browser_scoped ? "BLK" : "FILE";
            if (global_cfg.strings_filter_length) {
                snprintf(title, sizeof(title),
                         "Strings (%s, %s, min %zu) %zu/%zu%s | filter: %s",
                         enc, scope, min_len, count ? choice + 1 : 0, count,
                         browser.truncated ? "+" : "", global_cfg.strings_filter);
            } else {
                snprintf(title, sizeof(title),
                         "Strings (%s, %s, min %zu) %zu/%zu%s",
                         enc, scope, min_len, count ? choice + 1 : 0, count,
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
    if (global_cfg.strings_prompt == 1)
        return "Enter apply | ^U clear | Esc cancel";
    if (global_cfg.strings_prompt == 2)
        return "Enter save | ^U clear | Esc cancel";
    return global_cfg.screencols < 48
        ? "Tab +/- len f F6 refs F10 save Esc"
        : "Tab enc | +/- len | f filter | F6 refs | F10 save | Enter go | Esc close";
}
