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

/* Fill [offset, offset + length) in the active file with random bytes, staged
   via hex_edit_begin() + hex_edit_patch() in bounded chunks. When seeded is
   nonzero, uses a deterministic SplitMix64 PRNG seeded with seed; otherwise
   reads from /dev/urandom (falling back to time/pid-seeded SplitMix64).
   Returns 1 on success, 0 on error. */
int block_ops_fill_random(size_t offset, size_t length,
                          int seeded, uint64_t seed,
                          char *errbuf, size_t errbuf_size);

/* Interactive viewer prompts for F2 (PutBlk), Ctrl-F2 (GetBlk), Alt-F2 (Fill). */
void block_ops_open_put(void);
void block_ops_open_get(void);
void block_ops_open_fill(void);
void block_ops_keypress(int key);
void block_ops_draw_prompt(append_buffer *ab);
const char *block_ops_prompt_message(void);
