#pragma once

#include "lhiew/types.h"

int  disassemble_block(size_t cur_byte);
/* List instructions forward, the first beginning at exactly start. visit gets each
   row and returns zero to stop; the listing also stops at the end of the file. */
void disassemble_from(size_t start, int (*visit)(const disassemblerRow *row, void *context),
                      void *context);
/* Bounds of the instruction that the code view shows at offset, end exclusive. Returns
   zero past the end of the file. */
int  disassembler_instruction_at(size_t offset, size_t *start, size_t *end);
void disassembler_clear_cache(void);
/* Forget where the shown instructions after offset start, because a change there can move
   them. The earlier ones still start where they did. */
void disassembler_bytes_changed(size_t offset);
void disassembler_toggle_syntax(void);
void disassembler_force_resync(size_t offset);
int  disassembler_jump_follow(char key);
int  disassembler_jump_back(void);
const char *disassembler_operand_name(const disassemblerRow *row);
void free_disassembler_buffer(void);
