#pragma once

#include "lhiew/types.h"

#define CTRL_KEY(k) ((k) & 0x1f)

int editor_hex_digit(int key);
/* Read complete byte pairs, with spaces or tabs only between pairs. Zero, with
   *count zero, for any other text or for more than capacity bytes. */
int editor_parse_hex(const char *text, size_t length, uint8_t *bytes,
                     size_t capacity, size_t *count);
/* Capacity limits new input, including the NUL. Retained text may exceed this
   limit after switching prompt modes; the buffer must still cover *length + 1.
   Return -1 for a full input, zero for ignored keys, one for edits. */
int editor_prompt_key(char *text, size_t *length, size_t capacity, int key);
/* Like editor_prompt_key, also accepting UTF-8 high bytes (0x80..0xff) and
   deleting one whole UTF-8 character on Backspace. */
int editor_prompt_key_utf8(char *text, size_t *length, size_t capacity, int key);
size_t editor_menu_choice(size_t choice, size_t count, int key);
void editor_move_cursor(int key);
/* Show a view; disassembly opened at offset zero starts at the entry point. */
void editor_change_mode(editorMode mode);
/* Move the cursor to a typed hexadecimal offset, with optional 0x, or to the
   entry point. Zero, with a status message, if there is no such position. */
int editor_goto(const char *text, size_t length);
int editor_goto_entry(void);
void editor_dispatch_key(int key);
void editor_dispatch_macro_key(int key);
void editor_process_keypress(void);
