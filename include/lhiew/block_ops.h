#pragma once

#include "lhiew/append_buffer.h"
#include "lhiew/types.h"

#include <stddef.h>
#include <stdint.h>

#define BLOCK_OPS_NOP_MAX 8

typedef enum blockOpsPromptKind {
    BLOCK_OPS_PROMPT_NONE = 0,
    BLOCK_OPS_PROMPT_PUT,
    BLOCK_OPS_PROMPT_GET,
    BLOCK_OPS_PROMPT_FILL,
    BLOCK_OPS_PROMPT_PRINT,
    BLOCK_OPS_PROMPT_DELETE,
    BLOCK_OPS_PROMPT_INSERT,
    BLOCK_OPS_PROMPT_COPY,
    BLOCK_OPS_PROMPT_MOVE,
} blockOpsPromptKind;

typedef enum blockOpsFillMode {
    BLOCK_OPS_FILL_HEX = 0,
    BLOCK_OPS_FILL_TEXT,
    BLOCK_OPS_FILL_NOP,
    BLOCK_OPS_FILL_RANDOM,
} blockOpsFillMode;

/* Write the architecture-appropriate NOP encoding for (arch, big_endian) into
   out[0..capacity). Returns the byte length (1..BLOCK_OPS_NOP_MAX), or 0 if
   the architecture has no defined NOP encoding or capacity is too small. */
size_t block_ops_nop_bytes(architectureId arch, int big_endian,
                           uint8_t *out, size_t capacity);

/* Stream [offset, offset + length) from the active file to output_path in
   bounded chunks. If append is nonzero, append to output_path (ignoring
   dest_offset); otherwise write starting at dest_offset, creating the file if
   needed without truncating existing bytes outside the written span.
   When xor_key != NULL and xor_len > 0, apply repeating XOR key while
   streaming. Returns 1 on success, 0 on error. */
int block_ops_put(size_t offset, size_t length,
                  const char *output_path, size_t dest_offset, int append,
                  const uint8_t *xor_key, size_t xor_len,
                  char *errbuf, size_t errbuf_size);

/* Stream bytes from input_path starting at src_offset (at most max_length
   bytes, or until EOF when max_length == 0), optionally XORed with repeating
   xor_key[0..xor_len), and stage them into the active file at dst_offset via
   hex_edit_begin() + hex_edit_patch() in bounded chunks. Overwrites existing
   bytes within active file bounds without resizing. Stores staged byte count
   in *bytes_staged when non-NULL. Returns 1 on success, 0 on error. */
int block_ops_get(const char *input_path, size_t src_offset, size_t max_length,
                  size_t dst_offset, const uint8_t *xor_key, size_t xor_len,
                  size_t *bytes_staged, char *errbuf, size_t errbuf_size);

/* Fill [offset, offset + length) in the active file with repeating
   pattern[0..pattern_len), staged via hex_edit_begin() + hex_edit_patch() in
   bounded chunks. Returns 1 on success, 0 on error. */
int block_ops_fill_pattern(size_t offset, size_t length,
                           const uint8_t *pattern, size_t pattern_len,
                           char *errbuf, size_t errbuf_size);

/* Fill [offset, offset + length) in the active file with architecture NOPs for
   (arch, big_endian), staged via hex_edit_begin() + hex_edit_patch().
   Returns 1 on success, 0 on error. */
int block_ops_fill_nop(size_t offset, size_t length,
                       architectureId arch, int big_endian,
                       char *errbuf, size_t errbuf_size);

/* Write the NOP that fills an instruction of length bytes on the selected architecture
   into out. Returns its size, or 0 with a message if none fits exactly. */
size_t block_ops_instruction_nop(size_t length, uint8_t out[BLOCK_OPS_NOP_MAX],
                                 char *errbuf, size_t errbuf_size);

/* Replace the instruction at [offset, offset + length) with NOPs of the selected
   architecture, staged like block_ops_fill_nop(). Fails if no NOPs fit it exactly.
   Returns 1 on success, 0 on error. */
int block_ops_nop_instruction(size_t offset, size_t length,
                              char *errbuf, size_t errbuf_size);

/* Fill [offset, offset + length) in the active file with random bytes, staged
   via hex_edit_begin() + hex_edit_patch() in bounded chunks. When seeded is
   nonzero, uses a deterministic SplitMix64 PRNG seeded with seed; otherwise
   reads from /dev/urandom (falling back to time/pid-seeded SplitMix64).
   Returns 1 on success, 0 on error. */
int block_ops_fill_random(size_t offset, size_t length,
                          int seeded, uint64_t seed,
                          char *errbuf, size_t errbuf_size);

/* Stream [start, end] (inclusive) formatted as plain text into output_path:
   - HEX_MODE: rows via draw_hex_at(..., NO_CURSOR)
   - DISASSEMBLER_MODE: rows via disassemble_from + draw_instruction(..., NO_CURSOR),
     prepending "<symbol>:\n" from names_get_symbol(row->start_byte) and appending
     " ; <comment>" from names_get_comment(row->start_byte)
   - TEXT_MODE: rows via draw_text_at
   Sets global_cfg.statusmsg on error or success. Returns 1 on success, 0 on error. */
int block_ops_export_formatted(size_t start, size_t end, editorMode mode,
                               const char *output_path);

/* Copy the same rows to the clipboard. Rows of more than CLIPBOARD_MAX_BYTES together
   are refused, not cut. Sets global_cfg.statusmsg. Returns 1 on success, 0 on error. */
int block_ops_copy_formatted(size_t start, size_t end, editorMode mode);

/* Check whether the currently open regular file can undergo a structural rewrite
   (open regular file, no pending unsaved hex edits, writable, unchanged since open)
   without creating a backup or modifying disk state. Sets statusmsg on failure. */
int block_ops_can_modify(void);

/* Remove inclusive byte range [start, end] and truncate the file by
   (end - start + 1) bytes via a bounded-memory transactional temp-file rebuild.
   Secures <filename>.backup first and refuses when unsaved hex edits exist. */
int block_ops_delete_range(size_t start, size_t end);

/* Insert count NUL bytes at offset (0 <= offset <= num_bytes), growing the file
   by count via a bounded-memory transactional temp-file rebuild.
   Secures <filename>.backup first and refuses when unsaved hex edits exist. */
int block_ops_insert_zeros(size_t offset, size_t count);

/* Copy inclusive byte range [start, end] to dest:
   - insert != 0: inserts the copied bytes at dest (0 <= dest <= num_bytes),
     growing the file by (end - start + 1)
   - insert == 0: overwrites [dest, dest + (end - start + 1)) in place
   Handles overlapping source and destination safely via streamed temp file.
   Secures <filename>.backup first and refuses when unsaved hex edits exist. */
int block_ops_copy_range(size_t start, size_t end, size_t dest, int insert);

/* Move inclusive byte range [start, end] to dest, an offset in the file as it is now.
   When insert is nonzero, the block goes before the byte at dest and the file keeps its
   length. When insert is zero, it covers the bytes from dest on
   (dest + (end - start + 1) <= num_bytes), and the file shrinks by what is left of the
   source. Handles overlaps safely via streamed temp file.
   Secures <filename>.backup first and refuses when unsaved hex edits exist. */
int block_ops_move_range(size_t start, size_t end, size_t dest, int insert);
/* Where that puts the block, in the new file. */
size_t block_ops_move_landing(size_t start, size_t end, size_t dest);

/* Interactive viewer prompts for F2 (PutBlk), Ctrl-F2 (GetBlk), Alt-F2 (Fill),
   Shift-F4 (Print), Shift-F2 (Delete), Shift-F3 (Insert), Shift-F5 (Copy),
   and Shift-F6 (Move). */
void block_ops_open_put(void);
void block_ops_open_get(void);
void block_ops_open_fill(void);
void block_ops_open_print(void);
void block_ops_open_delete(void);
void block_ops_open_insert(void);
void block_ops_open_copy(void);
void block_ops_open_move(void);
void block_ops_keypress(int key);
void block_ops_draw_prompt(append_buffer *ab);
const char *block_ops_prompt_message(void);
