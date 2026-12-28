#pragma once

#include "lhiew/append_buffer.h"
#include "lhiew/types.h"

#include <stddef.h>
#include <stdint.h>

#define NAMES_MAX_ENTRIES 65536

typedef enum nameKind {
    NAME_KIND_SYMBOL = 0,
    NAME_KIND_COMMENT = 1,
} nameKind;

typedef struct nameEntry {
    size_t   offset;
    nameKind kind;
    char     text[NAMES_INPUT_MAX];
} nameEntry;

/* Clear all stored user symbol names and inline comments. */
void names_clear(void);

/* Return the total number of stored entries (symbols and comments). */
size_t names_count(void);

/* Return the index-th sorted entry, or NULL if out of range. */
const nameEntry *names_get(size_t index);

/* Validate a symbol name (permits leading '$' and standard symbol characters). */
int names_is_valid_symbol(const char *name);

/* Set or clear (when NULL or empty) a symbol name at offset.
   Returns 1 on success, 0 on invalid name or capacity/allocation failure. */
int names_set_symbol(size_t offset, const char *name);

/* Set or clear (when NULL or empty) an inline comment at offset.
   Returns 1 on success, 0 on invalid comment or capacity/allocation failure. */
int names_set_comment(size_t offset, const char *comment);

/* Delete symbol, comment, or both at offset. Return 1 if an entry was removed. */
int names_delete_symbol(size_t offset);
int names_delete_comment(size_t offset);
int names_delete_at(size_t offset);

/* Look up symbol name or inline comment at offset, or NULL if absent. */
const char *names_get_symbol(size_t offset);
const char *names_get_comment(size_t offset);

/* Shift all stored entry offsets by signed delta, clamping to [0, SIZE_MAX]
   without signed/unsigned overflow and deduplicating colliding keys. */
void names_shift_offsets(int64_t delta);

/* Move names and comments with their bytes after a resize, dropping those on deleted
   bytes, and save the sidecar if anything changed. Zero if it cannot be saved. */
int names_remap(const offsetSpan *spans, size_t count);

/* Parse a signed hexadecimal delta (optional leading +/-, optional 0x prefix).
   Returns 1 on success and writes *out, 0 on invalid or overflowing input. */
int names_parse_signed_hex(const char *text, size_t length, int64_t *out);

/* Load / save plain-text .names files:
   - "<hex_offset> <name>"
   - "<hex_offset> ; <comment>"
   - nm-style "<hex_addr> <type> <name>", with a virtual address
   Load after format detection, which maps those addresses to offsets. Lines without
   a usable name are kept and written back. When path is NULL, uses
   "<global_cfg.filename>.names". The prompts save that file after each change, but
   not over one that could not be read completely.
   Returns 1 on success, 0 on I/O error. */
int names_load_file(const char *path);
int names_save_file(const char *path);

/* Interactive UI hooks for F12 browser, Shift-F12 / ':' symbol prompt,
   and ';' comment prompt. */
void names_open_symbol_prompt(void);
void names_open_comment_prompt(void);
void names_browser_open(void);
void names_browser_close(void);
void names_keypress(int key);
void names_draw(append_buffer *ab);
const char *names_message(void);
