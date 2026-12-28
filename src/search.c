#include "lhiew/types.h"
#include "lhiew/search.h"
#include "lhiew/analysis.h"
#include "lhiew/block.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"
#include "lhiew/input.h"
#include "lhiew/macros.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"

#include <stdlib.h>
#include <string.h>

/* How many offsets a search tries at a time, at first and at most. Starting small
   keeps the step to a match nearby cheap. */
#define SEARCH_FIRST_BLOCK 4096
#define SEARCH_BLOCK (256 * 1024)

int search_compile_masked(const char *text, size_t text_length, int ascii,
                          uint8_t *pattern, uint8_t *mask, size_t *length) {
    if (!length)
        return 0;
    *length = 0;
    if (!text || !pattern)
        return 0;
    if (ascii) {
        if (text_length > SEARCH_PATTERN_MAX)
            return 0;
        if (text_length) {
            memcpy(pattern, text, text_length);
            if (mask)
                memset(mask, 1, text_length);
        }
        *length = text_length;
        return 1;
    }
    int high = -1; /* -1 = start of pair, -2 = first '?', 0..15 = first hex nibble */
    size_t parsed = 0;
    for (size_t i = 0; i < text_length; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (c == ' ' || c == '\t') {
            if (high != -1)
                return 0;
            continue;
        }
        if (c == '?') {
            if (!mask)
                return 0;
            if (high == -1) {
                high = -2;
                continue;
            }
            if (high == -2) {
                if (parsed == SEARCH_PATTERN_MAX)
                    return 0;
                pattern[parsed] = 0;
                mask[parsed] = 0;
                parsed++;
                high = -1;
                continue;
            }
            return 0;
        }
        int digit = editor_hex_digit(c);
        if (digit < 0 || high == -2)
            return 0;
        if (high == -1) {
            high = digit;
            continue;
        }
        if (parsed == SEARCH_PATTERN_MAX)
            return 0;
        pattern[parsed] = (uint8_t)((high << 4) | digit);
        if (mask)
            mask[parsed] = 1;
        parsed++;
        high = -1;
    }
    if (high != -1)
        return 0;
    *length = parsed;
    return 1;
}

int search_compile(const char *text, size_t text_length, int ascii,
                   uint8_t *pattern, size_t *length) {
    return search_compile_masked(text, text_length, ascii, pattern, NULL, length);
}

static uint8_t fold_ascii(uint8_t byte) {
    return (byte >= 'A' && byte <= 'Z') ? (uint8_t)(byte + ('a' - 'A')) : byte;
}

static int match_at(const uint8_t *data, const uint8_t *pattern, const uint8_t *mask,
                    size_t length, int ignore_case) {
    if (!mask && !ignore_case)
        return memcmp(data, pattern, length) == 0;
    for (size_t i = 0; i < length; ++i) {
        if (mask && !mask[i])
            continue;
        uint8_t a = data[i];
        uint8_t b = pattern[i];
        if (ignore_case) {
            a = fold_ascii(a);
            b = fold_ascii(b);
        }
        if (a != b)
            return 0;
    }
    return 1;
}

/* Find a match that starts from from on, or at or before it, in size bytes. The
   pattern must fit after from. */
static int find_in_block_masked(const uint8_t *data, size_t size, const uint8_t *pattern,
                                const uint8_t *mask, size_t length, size_t from,
                                int backward, int ignore_case, size_t *found) {
    size_t anchor = 0;
    if (mask) {
        while (anchor < length && !mask[anchor])
            anchor++;
        if (anchor == length) {
            /* All bytes are wildcards: the first candidate offset matches. */
            *found = from;
            return 1;
        }
    }

    if (backward) {
        uint8_t anchor_byte = ignore_case ? fold_ascii(pattern[anchor]) : pattern[anchor];
        for (size_t start = from + 1; start--;) {
            uint8_t candidate = ignore_case ? fold_ascii(data[start + anchor])
                                            : data[start + anchor];
            if (candidate == anchor_byte &&
                match_at(data + start, pattern, mask, length, ignore_case)) {
                *found = start;
                return 1;
            }
        }
        return 0;
    }

    size_t last = size - length;
    if (!ignore_case) {
        for (size_t start = from; start <= last;) {
            const uint8_t *hit = memchr(data + start + anchor, pattern[anchor],
                                        last - start + 1);
            if (!hit)
                return 0;
            start = (size_t)(hit - data) - anchor;
            if (match_at(data + start, pattern, mask, length, 0)) {
                *found = start;
                return 1;
            }
            start++;
        }
        return 0;
    }

    uint8_t anchor_folded = fold_ascii(pattern[anchor]);
    for (size_t start = from; start <= last; ++start) {
        if (fold_ascii(data[start + anchor]) == anchor_folded &&
            match_at(data + start, pattern, mask, length, 1)) {
            *found = start;
            return 1;
        }
    }
    return 0;
}

static int search_find_masked_ex(byteSource *file, const uint8_t *pattern, const uint8_t *mask,
                                 size_t length, size_t from, size_t range_start, size_t range_end,
                                 int backward, int ignore_case, size_t *found,
                                 analysisProgressFn progress, void *progress_ctx,
                                 int *aborted, size_t *break_offset) {
    static uint8_t block[SEARCH_BLOCK + SEARCH_PATTERN_MAX];
    if (aborted)
        *aborted = 0;
    if (break_offset)
        *break_offset = 0;
    if (!file || !pattern || !found || !length || length > SEARCH_PATTERN_MAX)
        return 0;
    if (range_end > file->size)
        range_end = file->size;
    if (range_start >= range_end || range_end - range_start < length)
        return 0;
    size_t last = range_end - length;
    if (!backward) {
        if (from < range_start)
            from = range_start;
        if (from > last)
            return 0;
    } else {
        if (from < range_start)
            return 0;
        if (from > last)
            from = last;
    }
    /* Blocks overlap by one byte less than the pattern, so that each offset from
       which it could match is tried once, with all its bytes at hand. */
    size_t starts = SEARCH_FIRST_BLOCK;
    for (;;) {
        if (progress && !progress(from, file->size, progress_ctx)) {
            if (aborted)
                *aborted = 1;
            if (break_offset)
                *break_offset = from;
            analysis_record_break(from);
            return 0;
        }
        size_t begin;
        size_t end;
        if (!backward) {
            begin = from;
            end = last - begin < starts ? last : begin + starts - 1;
        } else {
            begin = from - range_start < starts ? range_start : from - starts + 1;
            end = from;
        }
        size_t size = end - begin + length, at;
        if (!source_read(file, begin, block, size)) {
            /* A match before the unreadable bytes counts, so approach them. */
            if (starts == 1)
                return 0;
            starts /= 2;
            continue;
        }
        if (find_in_block_masked(block, size, pattern, mask, length,
                                 backward ? from - begin : 0, backward,
                                 ignore_case, &at)) {
            *found = begin + at;
            return 1;
        }
        if (backward ? begin == range_start : end == last)
            return 0;
        from = backward ? begin - 1 : end + 1;
        if (!file->failed && starts < SEARCH_BLOCK)
            starts *= 2;
    }
}

int search_find_masked(byteSource *file, const uint8_t *pattern, const uint8_t *mask,
                       size_t length, size_t from, size_t range_start, size_t range_end,
                       int backward, int ignore_case, size_t *found) {
    return search_find_masked_ex(file, pattern, mask, length, from, range_start, range_end,
                                 backward, ignore_case, found, NULL, NULL, NULL, NULL);
}

int search_find(byteSource *file, const uint8_t *pattern, size_t length,
                size_t from, int backward, size_t *found) {
    if (!file)
        return 0;
    return search_find_masked(file, pattern, NULL, length, from, 0, file->size,
                              backward, 0, found);
}

/* The search that n repeats, as it was before the prompt opened. */
static struct {
    int disasm;
    int ascii;
    size_t length;
    char input[sizeof(((editorConfig *)0)->search_input)];
} previous_search;

void search_open_prompt(void) {
    previous_search.disasm = global_cfg.search_disasm;
    previous_search.ascii = global_cfg.search_ascii;
    previous_search.length = global_cfg.search_input_length;
    memcpy(previous_search.input, global_cfg.search_input, sizeof(previous_search.input));
    global_cfg.search_prompt = 1;
    global_cfg.edit_nibble = 0;
    global_cfg.statusmsg[0] = '\0';
    /* Keep the previous text so a near-miss pattern can be corrected. */
    global_cfg.search_input[global_cfg.search_input_length] = '\0';
}

int search_set_pattern(const char *text, size_t length, int ascii) {
    uint8_t pattern[SEARCH_PATTERN_MAX];
    uint8_t mask[SEARCH_PATTERN_MAX];
    size_t pattern_length = 0;
    if (!search_compile_masked(text, length, ascii, pattern, mask, &pattern_length)) {
        editor_set_status_message(ascii ? "Text is longer than %d bytes"
                                        : "Enter complete hex byte pairs or ?? (max %d)",
                                  SEARCH_PATTERN_MAX);
        return 0;
    }
    if (!pattern_length) {
        editor_set_status_message("Enter bytes to search for");
        return 0;
    }
    memcpy(global_cfg.search_pattern, pattern, pattern_length);
    memcpy(global_cfg.search_mask, mask, pattern_length);
    global_cfg.search_has_mask = 1;
    global_cfg.search_pattern_length = pattern_length;
    return 1;
}

int search_yank_cursor(size_t max_bytes) {
    static const char hex_digits[] = "0123456789abcdef";
    if (!max_bytes)
        return 0;
    if (max_bytes > SEARCH_PATTERN_MAX)
        max_bytes = SEARCH_PATTERN_MAX;
    if (global_cfg.editing && !hex_edit_check_file())
        return 0;
    if (!global_cfg.num_bytes || global_cfg.cur_byte >= global_cfg.num_bytes) {
        editor_set_status_message("No byte at cursor");
        return 0;
    }
    size_t avail = global_cfg.num_bytes - global_cfg.cur_byte;
    size_t count = avail < max_bytes ? avail : max_bytes;
    byteSource file = file_source();
    uint8_t buf[SEARCH_PATTERN_MAX];
    if (!source_read(&file, global_cfg.cur_byte, buf, count)) {
        file_report_error();
        return 0;
    }
    memcpy(global_cfg.search_pattern, buf, count);
    memset(global_cfg.search_mask, 1, count);
    global_cfg.search_has_mask = 1;
    global_cfg.search_pattern_length = count;
    global_cfg.search_ascii = 0;
    global_cfg.search_disasm = 0;
    for (size_t i = 0; i < count; ++i) {
        global_cfg.search_input[2 * i] = hex_digits[buf[i] >> 4];
        global_cfg.search_input[2 * i + 1] = hex_digits[buf[i] & 0x0f];
    }
    global_cfg.search_input_length = 2 * count;
    global_cfg.search_input[global_cfg.search_input_length] = '\0';
    editor_set_status_message("Yanked %zu byte%s to search", count, count == 1 ? "" : "s");
    return 1;
}

int search_replace_range(size_t range_start, size_t range_end,
                         const uint8_t *pat, const uint8_t *mask, size_t pat_len,
                         const uint8_t *repl, size_t repl_len, int ignore_case,
                         size_t max_replacements, size_t *replaced_count) {
    if (replaced_count)
        *replaced_count = 0;
    if (!pat || !repl || !pat_len || pat_len > SEARCH_PATTERN_MAX) {
        editor_set_status_message("Invalid search pattern");
        return 0;
    }
    if (repl_len != pat_len) {
        editor_set_status_message("Replacement length (%zu) must match pattern length (%zu)",
                                  repl_len, pat_len);
        return 0;
    }
    if (!global_cfg.fp) {
        editor_set_status_message("No file open");
        return 0;
    }
    if (global_cfg.editing && !hex_edit_check_file())
        return 0;

    byteSource file = file_source();
    if (range_end > file.size)
        range_end = file.size;
    if (range_start >= range_end || range_end - range_start < pat_len) {
        editor_set_status_message("Pattern not found");
        return 1;
    }

    hexPatch *patches = NULL;
    size_t count = 0;
    size_t capacity = 0;
    size_t pos = range_start;
    size_t found = 0;

    while (pos < range_end && range_end - pos >= pat_len &&
           (!max_replacements || count < max_replacements) &&
           search_find_masked(&file, pat, mask, pat_len, pos, range_start, range_end,
                              0, ignore_case, &found)) {
        if (count == capacity) {
            size_t next_cap = capacity ? capacity * 2 : 16;
            if (next_cap < capacity || next_cap > SIZE_MAX / sizeof(*patches)) {
                free(patches);
                editor_set_status_message("Too many replacements");
                return 0;
            }
            hexPatch *grown = realloc(patches, next_cap * sizeof(*patches));
            if (!grown) {
                free(patches);
                editor_set_status_message("Out of memory");
                return 0;
            }
            patches = grown;
            capacity = next_cap;
        }
        patches[count++] = (hexPatch){
            .offset = found,
            .bytes = repl,
            .length = repl_len,
        };
        pos = found + pat_len;
    }

    if (file.failed) {
        free(patches);
        file_report_error();
        return 0;
    }
    if (!count) {
        free(patches);
        editor_set_status_message("Pattern not found");
        return 1;
    }
    if (!hex_edit_begin()) {
        free(patches);
        return 0;
    }
    if (!hex_edit_patch(patches, count)) {
        free(patches);
        return 0;
    }
    free(patches);
    if (replaced_count)
        *replaced_count = count;
    editor_set_status_message("Replaced %zu occurrence%s", count, count == 1 ? "" : "s");
    return 1;
}

int search_run(size_t from, int backward) {
    if (!global_cfg.search_pattern_length) {
        editor_set_status_message("Enter bytes to search for");
        macros_notify_search_failed();
        return 0;
    }
    if (global_cfg.editing && !hex_edit_check_file()) {
        macros_notify_search_failed();
        return 0;
    }
    byteSource file = file_source();
    size_t range_start = 0;
    size_t range_end = file.size;
    if (global_cfg.search_block_only) {
        size_t bstart = 0, bend = 0;
        if (!block_bounds(&bstart, &bend)) {
            editor_set_status_message("No block marked for block-scoped search");
            macros_notify_search_failed();
            return 0;
        }
        range_start = bstart;
        range_end = bend + 1;
    }
    const uint8_t *mask = global_cfg.search_has_mask ? global_cfg.search_mask : NULL;
    size_t found = 0;
    int aborted = 0;
    size_t break_offset = 0;
    analysisProgressState prog = {.label = "Searching"};
    if (!search_find_masked_ex(&file, global_cfg.search_pattern, mask,
                               global_cfg.search_pattern_length, from,
                               range_start, range_end, backward,
                               global_cfg.search_ignore_case, &found,
                               analysis_interactive_progress, &prog,
                               &aborted, &break_offset)) {
        if (aborted) {
            editor_set_status_message("Search aborted at %zx (F7-F10 returns)", break_offset);
            macros_notify_search_failed();
            return 0;
        }
        if (file.failed && file_report_error()) {
            macros_notify_search_failed();
            return 0;
        }
        editor_set_status_message("Pattern not found %s offset %zx",
                                  backward ? "before" : "after", global_cfg.cur_byte);
        macros_notify_search_failed();
        return 0;
    }
    if (file.failed)
        file_refresh();          /* What lies beyond the match is no error. */
    global_cfg.cur_byte = found;
    global_cfg.search_backward = backward;
    switch_mode();
    editor_set_status_message("Found %zu byte%s at %zx", global_cfg.search_pattern_length,
                              global_cfg.search_pattern_length == 1 ? "" : "s", found);
    return 1;
}

int search_repeat_start(int backward, size_t *from) {
    size_t cursor = global_cfg.cur_byte;
    if (backward ? !cursor : cursor >= global_cfg.num_bytes)
        return 0;
    *from = backward ? cursor - 1 : cursor + 1;
    return 1;
}

int search_repeat(int backward) {
    if (global_cfg.search_disasm) {
        if (backward) {
            editor_set_status_message("Instruction sequence search is forward-only");
            return 0;
        }
        return analysis_repeat_insn_search();
    }
    global_cfg.search_backward = backward != 0;
    if (!global_cfg.search_pattern_length) {
        editor_set_status_message("No previous search; F7 enters a pattern");
        macros_notify_search_failed();
        return 0;
    }
    size_t from;
    if (!search_repeat_start(backward, &from)) {
        editor_set_status_message("Pattern not found %s offset %zx",
                                  backward ? "before" : "after", global_cfg.cur_byte);
        macros_notify_search_failed();
        return 0;
    }
    return search_run(from, backward);
}

static int find_other_in_source(byteSource *file, uint8_t target, size_t from,
                                int backward, size_t *found, uint8_t *found_byte) {
    static uint8_t block[SEARCH_BLOCK];
    if (!file || !found || !file->size || from >= file->size)
        return 0;
    size_t starts = SEARCH_FIRST_BLOCK;
    for (;;) {
        size_t begin = !backward ? from : from < starts ? 0 : from - starts + 1;
        size_t end = backward ? from : (file->size - 1) - begin < starts ? file->size - 1
                                                                          : begin + starts - 1;
        size_t size = end - begin + 1;
        if (!source_read(file, begin, block, size)) {
            if (starts == 1)
                return 0;
            starts /= 2;
            continue;
        }
        if (backward) {
            for (size_t i = size; i--;) {
                if (block[i] != target) {
                    *found = begin + i;
                    *found_byte = block[i];
                    return 1;
                }
            }
            if (!begin)
                return 0;
            from = begin - 1;
        } else {
            for (size_t i = 0; i < size; ++i) {
                if (block[i] != target) {
                    *found = begin + i;
                    *found_byte = block[i];
                    return 1;
                }
            }
            if (end == file->size - 1)
                return 0;
            from = end + 1;
        }
        if (!file->failed && starts < SEARCH_BLOCK)
            starts *= 2;
    }
}

int search_find_other_byte(int backward) {
    global_cfg.search_backward = backward != 0;
    if (global_cfg.editing && !hex_edit_check_file()) {
        macros_notify_search_failed();
        return 0;
    }
    if (!global_cfg.num_bytes || global_cfg.cur_byte >= global_cfg.num_bytes) {
        editor_set_status_message("No byte at cursor");
        macros_notify_search_failed();
        return 0;
    }
    byteSource file = file_source();
    uint8_t current = 0;
    if (!source_read(&file, global_cfg.cur_byte, &current, 1)) {
        file_report_error();
        macros_notify_search_failed();
        return 0;
    }
    size_t from = 0;
    if (!search_repeat_start(backward, &from) || from >= global_cfg.num_bytes) {
        editor_set_status_message("No byte != %02x %s offset %zx", current,
                                  backward ? "before" : "after", global_cfg.cur_byte);
        macros_notify_search_failed();
        return 0;
    }
    size_t found = 0;
    uint8_t other = 0;
    if (!find_other_in_source(&file, current, from, backward, &found, &other)) {
        if (file.failed && file_report_error()) {
            macros_notify_search_failed();
            return 0;
        }
        editor_set_status_message("No byte != %02x %s offset %zx", current,
                                  backward ? "before" : "after", global_cfg.cur_byte);
        macros_notify_search_failed();
        return 0;
    }
    if (file.failed)
        file_refresh();
    global_cfg.cur_byte = found;
    switch_mode();
    editor_set_status_message("Found byte %02x (!= %02x) at %zx", other, current, found);
    return 1;
}

static void cancel_prompt(void) {
    global_cfg.search_prompt = 0;
    global_cfg.search_disasm = previous_search.disasm;
    global_cfg.search_ascii = previous_search.ascii;
    global_cfg.search_input_length = previous_search.length;
    memcpy(global_cfg.search_input, previous_search.input, sizeof(previous_search.input));
}

void search_keypress(int key) {
    if (key == '\x1b') {
        cancel_prompt();
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == F7_KEY) {
        global_cfg.search_disasm = !global_cfg.search_disasm;
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == F10_KEY) {
        cancel_prompt();
        analysis_goto_last_break();
        return;
    }
    if (key == '\t') {
        if (global_cfg.search_disasm)
            global_cfg.search_disasm = 0;
        else
            global_cfg.search_ascii = !global_cfg.search_ascii;
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == F4_KEY && !global_cfg.search_disasm) {
        global_cfg.search_block_only = !global_cfg.search_block_only;
        if (global_cfg.search_block_only && !block_has_selection())
            editor_set_status_message("Block scope selected (no block marked)");
        else
            global_cfg.statusmsg[0] = '\0';
        return;
    }
    if ((key == F6_KEY || key == ALT_I) && !global_cfg.search_disasm) {
        global_cfg.search_ignore_case = !global_cfg.search_ignore_case;
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == ALT_QUESTION) {
        if (global_cfg.search_ascii || global_cfg.search_disasm) {
            editor_set_status_message("Wildcard ?? is available in hex mode");
            return;
        }
        size_t room = sizeof(global_cfg.search_input) - 1;
        if (global_cfg.search_input_length + 2 > room) {
            editor_set_status_message("Pattern is limited to %d bytes", SEARCH_PATTERN_MAX);
            return;
        }
        global_cfg.search_input[global_cfg.search_input_length++] = '?';
        global_cfg.search_input[global_cfg.search_input_length++] = '?';
        global_cfg.search_input[global_cfg.search_input_length] = '\0';
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == '\r' || key == '\n') {
        if (global_cfg.search_disasm) {
            if (!global_cfg.search_input_length) {
                editor_set_status_message("Enter instruction pattern (e.g. push * / call *)");
                return;
            }
            global_cfg.search_prompt = 0;
            analysis_run_insn_search(global_cfg.cur_byte, global_cfg.search_input);
            return;
        }
        if (!search_set_pattern(global_cfg.search_input, global_cfg.search_input_length,
                                global_cfg.search_ascii))
            return;
        global_cfg.search_prompt = 0;
        /* Search from the cursor so a pattern under it is reported in place. */
        search_run(global_cfg.cur_byte, global_cfg.search_backward);
        return;
    }
    size_t room = (global_cfg.search_ascii || global_cfg.search_disasm) ? SEARCH_PATTERN_MAX
        : sizeof(global_cfg.search_input) - 1;
    int edited = editor_prompt_key(global_cfg.search_input, &global_cfg.search_input_length,
                                   room + 1, key);
    if (edited < 0)
        editor_set_status_message("Pattern is limited to %d bytes", SEARCH_PATTERN_MAX);
    else if (edited)
        global_cfg.statusmsg[0] = '\0';
}

void search_draw_prompt(append_buffer *ab) {
    if (global_cfg.search_disasm) {
        editor_draw_prompt(ab, "Search instructions (/ sequence, * ? wildcards)",
                           global_cfg.search_input, global_cfg.search_input_length,
                           "Enter find | F7 hex/text | F10 last break | Ctrl-U clear | Esc cancel");
        return;
    }
    char title[96];
    snprintf(title, sizeof(title), "Search %s (%s%s%s)",
             global_cfg.search_ascii ? "text" : "hex bytes",
             global_cfg.search_backward ? "backward" : "forward",
             global_cfg.search_ignore_case ? ", nocase" : "",
             global_cfg.search_block_only ? ", block" : "");
    editor_draw_prompt(ab, title, global_cfg.search_input, global_cfg.search_input_length,
                       "Tab hex/text | F4 scope | F6 case | F7 insn | F10 break | Alt-? ??");
}

const char *search_prompt_message(void) {
    if (global_cfg.search_disasm) {
        return global_cfg.screencols < 48 ? "Enter find | F7 bytes | Esc cancel"
            : "Enter find | F7 byte search | F10 last break | Esc cancel";
    }
    return global_cfg.screencols < 48 ? "Enter find | Tab | Esc cancel"
        : "Enter find | Tab hex/text | F4 scope | F6 case | F7 insn | F10 break | Esc";
}
