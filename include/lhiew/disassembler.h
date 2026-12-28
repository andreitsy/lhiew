#pragma once

#include "lhiew/types.h"

int  disassemble_block(size_t cur_byte);
/* List instructions forward, the first beginning at exactly start. visit gets each
   row and returns zero to stop; the listing also stops at the end of the file. */
void disassemble_from(size_t start, int (*visit)(const disassemblerRow *row, void *context),
                      void *context);
/* The same for a search through a file, which is faster: a branch through a pointer gets no
   target, because the pointer is not read. */
void disassemble_scan(size_t start, int (*visit)(const disassemblerRow *row, void *context),
                      void *context);
void disassembler_clear_cache(void);
void disassembler_toggle_syntax(void);
void disassembler_force_resync(size_t offset);
int  disassembler_jump_follow(char key);
int  disassembler_jump_back(void);
/* Name of what the operand refers to, or NULL. For an indirect branch with a target, that
   is the pointer; the other function names the target. */
const char *disassembler_operand_name(const disassemblerRow *row);
const char *disassembler_indirect_target_name(const disassemblerRow *row);
void free_disassembler_buffer(void);
