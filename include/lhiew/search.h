#pragma once

#include "lhiew/append_buffer.h"
#include "lhiew/byte_source.h"
#include "lhiew/types.h"

/* Translate typed prompt text into pattern bytes. Hexadecimal input accepts
   spaces or tabs between complete byte pairs and needs complete pairs; text input is literal.
   Returns nonzero and sets *length on success, leaving *length zero for empty
   or invalid input. Writes at most SEARCH_PATTERN_MAX bytes. */
int search_compile(const char *text, size_t text_length, int ascii,
                   uint8_t *pattern, size_t *length);
/* Like search_compile, and writes a per-byte match mask when mask is non-NULL:
   mask[i] == 1 means exact byte match, mask[i] == 0 means single-byte wildcard
   (entered as "??" in hexadecimal input). */
int search_compile_masked(const char *text, size_t text_length, int ascii,
                          uint8_t *pattern, uint8_t *mask, size_t *length);
/* Scan for a match starting at or after from (forward), or at or before from
   (backward), for a pattern of at most SEARCH_PATTERN_MAX bytes. Returns nonzero
   and sets *found on a match. A scan ends at bytes that cannot be read; without a
   match before them, file->failed tells. */
int search_find(byteSource *file, const uint8_t *pattern, size_t length,
                size_t from, int backward, size_t *found);
/* Scan within [range_start, range_end) with optional per-byte mask (NULL means
   all exact) and optional ASCII case-insensitivity. */
int search_find_masked(byteSource *file, const uint8_t *pattern, const uint8_t *mask,
                       size_t length, size_t from, size_t range_start, size_t range_end,
                       int backward, int ignore_case, size_t *found);

/* Store the pattern that later searches use. Zero, with a status message and
   the previous pattern kept, if the text is empty or cannot be compiled. */
int  search_set_pattern(const char *text, size_t length, int ascii);
/* Copy up to max_bytes at cur_byte into search_pattern and hex search_input.
   Returns nonzero on success. */
int  search_yank_cursor(size_t max_bytes);
/* Find non-overlapping matches in [range_start, range_end) and stage equal-length
   replacements via hex_edit_begin() + hex_edit_patch(). max_replacements == 0
   replaces all matches. Returns nonzero on success (including 0 matches) and
   writes the number of matches staged into *replaced_count when non-NULL. */
int  search_replace_range(size_t range_start, size_t range_end,
                          const uint8_t *pat, const uint8_t *mask, size_t pat_len,
                          const uint8_t *repl, size_t repl_len, int ignore_case,
                          size_t max_replacements, size_t *replaced_count);
/* Move the cursor to the first match at or beyond from. Nonzero when found;
   the status message reports the outcome. */
int  search_run(size_t from, int backward);
void search_open_prompt(void);
void search_keypress(int key);
/* Where a repeat starts: one byte beyond the match under the cursor. Zero if that
   is outside the file. */
int  search_repeat_start(int backward, size_t *from);
/* Repeat the stored pattern from the cursor. Nonzero when the cursor moved. */
int  search_repeat(int backward);
/* Scan from cur_byte in the given direction for the first byte != file_byte(cur_byte)
   and move cur_byte there. Nonzero when found. */
int  search_find_other_byte(int backward);
void search_draw_prompt(append_buffer *ab);
const char *search_prompt_message(void);
