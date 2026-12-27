#include "lhiew/types.h"
#include "lhiew/search.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"
#include "lhiew/input.h"
#include "lhiew/render.h"

#include <string.h>

/* How many offsets a search tries at a time, at first and at most. Starting small
   keeps the step to a match nearby cheap. */
#define SEARCH_FIRST_BLOCK 4096
#define SEARCH_BLOCK (256 * 1024)

int search_compile(const char *text, size_t text_length, int ascii,
                   uint8_t *pattern, size_t *length) {
    if (!length)
        return 0;
    *length = 0;
    if (!text || !pattern)
        return 0;
    if (ascii) {
        if (text_length > SEARCH_PATTERN_MAX)
            return 0;
        memcpy(pattern, text, text_length);
        *length = text_length;
        return 1;
    }
    return editor_parse_hex(text, text_length, pattern, SEARCH_PATTERN_MAX, length);
}

/* Find a match that starts from from on, or at or before it, in size bytes. The
   pattern must fit after from. */
static int find_in_block(const uint8_t *data, size_t size, const uint8_t *pattern,
                         size_t length, size_t from, int backward, size_t *found) {
    if (backward) {
        for (size_t start = from + 1; start--;) {
            if (data[start] == pattern[0] &&
                !memcmp(data + start, pattern, length)) {
                *found = start;
                return 1;
            }
        }
        return 0;
    }
    size_t last = size - length;
    for (size_t start = from; start <= last;) {
        const uint8_t *hit = memchr(data + start, pattern[0], last - start + 1);
        if (!hit)
            return 0;
        start = (size_t)(hit - data);
        if (!memcmp(data + start, pattern, length)) {
            *found = start;
            return 1;
        }
        start++;
    }
    return 0;
}

int search_find(byteSource *file, const uint8_t *pattern, size_t length,
                size_t from, int backward, size_t *found) {
    static uint8_t block[SEARCH_BLOCK + SEARCH_PATTERN_MAX];
    if (!file || !pattern || !found || !length || length > SEARCH_PATTERN_MAX ||
        length > file->size)
        return 0;
    size_t last = file->size - length;
    if (from > last) {
        if (!backward)
            return 0;
        from = last;
    }
    /* Blocks overlap by one byte less than the pattern, so that each offset from
       which it could match is tried once, with all its bytes at hand. */
    size_t starts = SEARCH_FIRST_BLOCK;
    for (;;) {
        size_t begin = !backward ? from : from < starts ? 0 : from - starts + 1;
        size_t end = backward ? from : last - begin < starts ? last : begin + starts - 1;
        size_t size = end - begin + length, at;
        if (!source_read(file, begin, block, size)) {
            /* A match before the unreadable bytes counts, so approach them. */
            if (starts == 1)
                return 0;
            starts /= 2;
            continue;
        }
        if (find_in_block(block, size, pattern, length, backward ? from - begin : 0,
                          backward, &at)) {
            *found = begin + at;
            return 1;
        }
        if (backward ? !begin : end == last)
            return 0;
        from = backward ? begin - 1 : end + 1;
        if (!file->failed && starts < SEARCH_BLOCK)
            starts *= 2;
    }
}

void search_open_prompt(void) {
    global_cfg.search_prompt = 1;
    global_cfg.edit_nibble = 0;
    global_cfg.statusmsg[0] = '\0';
    /* Keep the previous text so a near-miss pattern can be corrected. */
    global_cfg.search_input[global_cfg.search_input_length] = '\0';
}

int search_set_pattern(const char *text, size_t length, int ascii) {
    uint8_t pattern[SEARCH_PATTERN_MAX];
    size_t pattern_length = 0;
    if (!search_compile(text, length, ascii, pattern, &pattern_length)) {
        editor_set_status_message(ascii ? "Text is longer than %d bytes"
                                        : "Enter complete hex byte pairs (max %d)",
                                  SEARCH_PATTERN_MAX);
        return 0;
    }
    if (!pattern_length) {
        editor_set_status_message("Enter bytes to search for");
        return 0;
    }
    memcpy(global_cfg.search_pattern, pattern, pattern_length);
    global_cfg.search_pattern_length = pattern_length;
    return 1;
}

int search_run(size_t from, int backward) {
    if (!global_cfg.search_pattern_length) {
        editor_set_status_message("Enter bytes to search for");
        return 0;
    }
    if (global_cfg.editing && !hex_edit_check_file())
        return 0;
    byteSource file = file_source();
    size_t found = 0;
    if (!search_find(&file, global_cfg.search_pattern, global_cfg.search_pattern_length,
                     from, backward, &found)) {
        if (file.failed && file_report_error())
            return 0;
        editor_set_status_message("Pattern not found %s offset %zx",
                                  backward ? "before" : "after", global_cfg.cur_byte);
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
    global_cfg.search_backward = backward != 0;
    if (!global_cfg.search_pattern_length) {
        editor_set_status_message("No previous search; F7 enters a pattern");
        return 0;
    }
    size_t from;
    if (!search_repeat_start(backward, &from)) {
        editor_set_status_message("Pattern not found %s offset %zx",
                                  backward ? "before" : "after", global_cfg.cur_byte);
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
    if (global_cfg.editing && !hex_edit_check_file())
        return 0;
    if (!global_cfg.num_bytes || global_cfg.cur_byte >= global_cfg.num_bytes) {
        editor_set_status_message("No byte at cursor");
        return 0;
    }
    byteSource file = file_source();
    uint8_t current = 0;
    if (!source_read(&file, global_cfg.cur_byte, &current, 1)) {
        file_report_error();
        return 0;
    }
    size_t from = 0;
    if (!search_repeat_start(backward, &from) || from >= global_cfg.num_bytes) {
        editor_set_status_message("No byte != %02x %s offset %zx", current,
                                  backward ? "before" : "after", global_cfg.cur_byte);
        return 0;
    }
    size_t found = 0;
    uint8_t other = 0;
    if (!find_other_in_source(&file, current, from, backward, &found, &other)) {
        if (file.failed && file_report_error())
            return 0;
        editor_set_status_message("No byte != %02x %s offset %zx", current,
                                  backward ? "before" : "after", global_cfg.cur_byte);
        return 0;
    }
    if (file.failed)
        file_refresh();
    global_cfg.cur_byte = found;
    switch_mode();
    editor_set_status_message("Found byte %02x (!= %02x) at %zx", other, current, found);
    return 1;
}

void search_keypress(int key) {
    if (key == '\x1b') {
        global_cfg.search_prompt = 0;
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == '\t') {
        global_cfg.search_ascii = !global_cfg.search_ascii;
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == '\r' || key == '\n') {
        if (!search_set_pattern(global_cfg.search_input, global_cfg.search_input_length,
                                global_cfg.search_ascii))
            return;
        global_cfg.search_prompt = 0;
        /* Search from the cursor so a pattern under it is reported in place. */
        search_run(global_cfg.cur_byte, global_cfg.search_backward);
        return;
    }
    size_t room = global_cfg.search_ascii ? SEARCH_PATTERN_MAX
        : sizeof(global_cfg.search_input) - 1;
    int edited = editor_prompt_key(global_cfg.search_input, &global_cfg.search_input_length,
                                   room + 1, key);
    if (edited < 0)
        editor_set_status_message("Pattern is limited to %d bytes", SEARCH_PATTERN_MAX);
    else if (edited)
        global_cfg.statusmsg[0] = '\0';
}

void search_draw_prompt(append_buffer *ab) {
    char title[64];
    snprintf(title, sizeof(title), "Search %s (%s)",
             global_cfg.search_ascii ? "text" : "hex bytes",
             global_cfg.search_backward ? "backward" : "forward");
    editor_draw_prompt(ab, title, global_cfg.search_input, global_cfg.search_input_length,
                       "Tab hex/text | Ctrl-U clears");
}

const char *search_prompt_message(void) {
    return global_cfg.screencols < 40 ? "Enter find | Esc cancel"
        : "Enter find | Tab hex/text | Esc cancel";
}
