#pragma once

#include "lhiew/types.h"

/* Map a file offset to its local/runtime address (including manual rebase).
   Returns 1 on success, 0 if offset is outside the file. */
int addressing_offset_to_local(size_t offset, uint64_t *local);

/* Map a local/runtime address (VA/RVA, current-section short offset for PE/TE,
   or rebased raw offset) to a file offset. Returns 1 on success, 0 if unmapped. */
int addressing_local_to_offset(uint64_t local, size_t *offset);

/* Convert an address stored in the file, such as a pointer or an absolute operand,
   to a local one and back. A container holds the addresses it was linked for, which a
   manual base moves; the code of a raw file already uses the base it runs at. */
uint64_t addressing_stored_to_local(uint64_t stored);
uint64_t addressing_local_to_stored(uint64_t local);

/* Parse a rich F5 goto expression (hex, 0x, Nt decimal, +/- relative, .local,
   OEP/entry, END). On failure writes a diagnostic to error and returns 0. */
int addressing_parse_goto(const char *text, size_t length, size_t *target,
                          char *error, size_t error_size);

/* Apply manual rebasing: explicit hex base at offset 0, or *XX to map cur_byte
   to XX (empty input or *0 rebases cur_byte to 0). Returns 1 on success, 0 on error. */
int addressing_rebase(const char *text, size_t length);

/* Reset per-file addressing state (rebase and jump return stack). */
void addressing_reset_file_state(void);

/* Goto input history (last GOTO_HISTORY_MAX entries). */
void addressing_history_push(const char *text, size_t length);
const char *addressing_history_last(void);

/* Jump return stack (up to JUMP_STACK_MAX prior cur_byte offsets). */
void addressing_jump_push(size_t offset);
int addressing_jump_pop(void);
/* Follow a byte to its new offset after a resize. Zero if it was deleted. */
int addressing_remap(const offsetSpan *spans, size_t count, size_t *offset);
void addressing_jump_remap(const offsetSpan *spans, size_t count);
