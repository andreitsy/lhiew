#pragma once

#include "lhiew/types.h"

int  disassemble_block(size_t cur_byte);
/* List instructions forward, the first beginning at exactly start. visit gets each
   row and returns zero to stop; the listing also stops at the end of the file. */
void disassemble_from(size_t start, int (*visit)(const disassemblerRow *row, void *context),
                      void *context);
void disassembler_clear_cache(void);
void disassembler_toggle_syntax(void);
void disassembler_force_resync(size_t offset);
/* Set the keys of the JumpTable setting: the first returns from a jump, the others label
   branches. Returns zero, changing nothing, unless they are different digits or letters. */
int  disassembler_set_jump_table(const char *keys);
/* Return from a jump, or follow the branch that key labels. Returns zero if key does
   neither, so that it keeps its other meaning. */
int  disassembler_jump_key(int key);
int  disassembler_jump_follow(char key);
int  disassembler_jump_back(void);
const char *disassembler_operand_name(const disassemblerRow *row);
void free_disassembler_buffer(void);
