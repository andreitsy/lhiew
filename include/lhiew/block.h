#pragma once

#include <stddef.h>

typedef enum blockState {
    BLOCK_NONE = 0,
    BLOCK_ANCHORED,
    BLOCK_MARKED,
} blockState;

/* Return one when a valid byte block is currently anchored or marked. */
int block_has_selection(void);

/* Write inclusive [start, end] bounds (start <= end < num_bytes) into non-NULL
   outputs and return one; return zero without modifying outputs if no block is
   active. */
int block_bounds(size_t *start, size_t *end);

/* Return one if offset lies within the active block, else zero. */
int block_contains(size_t offset);

/* Toggle block marking at cur_byte:
   - BLOCK_NONE     -> anchor a 1-byte block at cur_byte (BLOCK_ANCHORED)
   - BLOCK_ANCHORED -> close block [min(anchor, cur_byte), max(anchor, cur_byte)]
                       (BLOCK_MARKED)
   - BLOCK_MARKED   -> clear the block (BLOCK_NONE)
   Clamps cur_byte to num_bytes - 1 when at EOF. Returns one on state change,
   zero on an empty file. */
int block_toggle_mark(void);

/* Select the entire file [0, num_bytes - 1] (BLOCK_MARKED). Returns one on
   success, zero on an empty file. */
int block_select_all(void);

/* Move the nearer block bound (start on ties) to cur_byte (clamped to
   num_bytes - 1) and mark the block closed. Returns one on success, zero when
   no block is active. */
int block_resize_to_cursor(void);

/* Move cur_byte to the block start via switch_mode(). Returns one on success,
   zero when no block is active. */
int block_goto_start(void);

/* Move cur_byte to the block end via switch_mode(). Returns one on success,
   zero when no block is active. */
int block_goto_end(void);

/* Shift the marked block by delta bytes (negative moves toward offset 0,
   positive toward EOF), clamping at file bounds while preserving block length.
   Returns one when a block is active, zero otherwise. */
int block_shift(ptrdiff_t delta);

/* Clear any active block selection. */
void block_clear(void);
