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
/* Bounds of the instruction that the code view shows at offset, end exclusive. Returns
   zero past the end of the file. */
int  disassembler_instruction_at(size_t offset, size_t *start, size_t *end);
void disassembler_clear_cache(void);
/* Forget where the shown instructions after offset start, because a change there can move
   them. The earlier ones still start where they did. */
void disassembler_bytes_changed(size_t offset);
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
/* Name of what the operand refers to, or NULL. For an indirect branch with a target, that
   is the pointer; the other function names the target. */
const char *disassembler_operand_name(const disassemblerRow *row);
const char *disassembler_indirect_target_name(const disassemblerRow *row);
/* Load custom LE/LX VxD and VMM service names (hiew.vmm format). Atomic: a malformed
   input or I/O error returns zero and leaves the previous custom table intact. */
int  disassembler_load_vmm_bytes(const char *data, size_t size);
int  disassembler_load_vmm_file(const char *path);
void disassembler_reset_vmm(void);
void free_disassembler_buffer(void);
