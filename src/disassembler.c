#include "lhiew/types.h"
#include "lhiew/disassembler.h"
#include "lhiew/architecture.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Zydis/Zydis.h"
#include <capstone/capstone.h>

#define DISASSEMBLY_LOOKBACK 128
#define MAX_INSTRUCTION_BYTES 24

typedef struct instructionDecoder {
    ZydisDecoder zydis;
    ZydisFormatter formatter;
    csh capstone;
    cs_insn *instruction;
    const binaryInfo *info;
    size_t alignment;
    int enabled;
} instructionDecoder;

static int decoder_init(instructionDecoder *decoder) {
    memset(decoder, 0, sizeof(*decoder));
    decoder->info = architecture_binary_info();
    decoder->alignment = architecture_alignment();
    if (global_cfg.architecture == ARCH_UNKNOWN)
        return 1;
    if (global_cfg.architecture == ARCH_X86) {
        static const ZydisMachineMode modes[] = {
            ZYDIS_MACHINE_MODE_REAL_16, ZYDIS_MACHINE_MODE_LONG_COMPAT_16,
            ZYDIS_MACHINE_MODE_LONG_COMPAT_32, ZYDIS_MACHINE_MODE_LONG_64
        };
        static const ZydisStackWidth widths[] = {
            ZYDIS_STACK_WIDTH_16, ZYDIS_STACK_WIDTH_16,
            ZYDIS_STACK_WIDTH_32, ZYDIS_STACK_WIDTH_64
        };
        if ((unsigned)global_cfg.disassembler_mode >= sizeof(modes) / sizeof(modes[0]))
            return 0;
        ZydisFormatterStyle style = global_cfg.intel_syntax
            ? ZYDIS_FORMATTER_STYLE_INTEL
            : ZYDIS_FORMATTER_STYLE_ATT;
        if (!ZYAN_SUCCESS(ZydisDecoderInit(&decoder->zydis,
                         modes[global_cfg.disassembler_mode], widths[global_cfg.disassembler_mode])) ||
            !ZYAN_SUCCESS(ZydisFormatterInit(&decoder->formatter, style)))
            return 0;
    } else {
        cs_arch arch;
        cs_mode mode = global_cfg.big_endian ? CS_MODE_BIG_ENDIAN : CS_MODE_LITTLE_ENDIAN;
        switch (global_cfg.architecture) {
            case ARCH_ARM: arch = CS_ARCH_ARM; mode |= CS_MODE_ARM; break;
            case ARCH_THUMB: arch = CS_ARCH_ARM; mode |= CS_MODE_THUMB; break;
            case ARCH_AARCH64: arch = CS_ARCH_ARM64; mode = CS_MODE_LITTLE_ENDIAN; break;
            case ARCH_MIPS32: arch = CS_ARCH_MIPS; mode |= CS_MODE_MIPS32; break;
            case ARCH_MIPS64: arch = CS_ARCH_MIPS; mode |= CS_MODE_MIPS64; break;
            case ARCH_PPC32: arch = CS_ARCH_PPC; mode |= CS_MODE_32; break;
            case ARCH_PPC64: arch = CS_ARCH_PPC; mode |= CS_MODE_64; break;
            case ARCH_SPARC32: arch = CS_ARCH_SPARC; break;
            case ARCH_SPARC64: arch = CS_ARCH_SPARC; mode |= CS_MODE_V9; break;
            case ARCH_SYSTEMZ: arch = CS_ARCH_SYSZ; break;
            case ARCH_M68K: arch = CS_ARCH_M68K; mode |= CS_MODE_M68K_040; break;
            case ARCH_RISCV32: arch = CS_ARCH_RISCV; mode |= CS_MODE_RISCV32 | CS_MODE_RISCVC; break;
            case ARCH_RISCV64: arch = CS_ARCH_RISCV; mode |= CS_MODE_RISCV64 | CS_MODE_RISCVC; break;
            case ARCH_EBPF: arch = CS_ARCH_BPF; mode |= CS_MODE_BPF_EXTENDED; break;
            case ARCH_SH: arch = CS_ARCH_SH; mode |= CS_MODE_SH4 | CS_MODE_SHFPU; break;
            case ARCH_TRICORE: arch = CS_ARCH_TRICORE; mode |= CS_MODE_TRICORE_162; break;
            case ARCH_XCORE: arch = CS_ARCH_XCORE; break;
            case ARCH_TMS320C64X: arch = CS_ARCH_TMS320C64X; break;
            case ARCH_M680X: arch = CS_ARCH_M680X; mode = CS_MODE_M680X_6809; break;
            case ARCH_MOS65XX: arch = CS_ARCH_MOS65XX; mode = CS_MODE_MOS65XX_6502; break;
            default: return 0;
        }
        if (cs_open(arch, mode, &decoder->capstone) != CS_ERR_OK)
            return 0;
        if (global_cfg.architecture == ARCH_ARM || global_cfg.architecture == ARCH_THUMB ||
            global_cfg.architecture == ARCH_AARCH64 || global_cfg.architecture == ARCH_RISCV32 ||
            global_cfg.architecture == ARCH_RISCV64) {
            (void)cs_option(decoder->capstone, CS_OPT_DETAIL, CS_OPT_ON);
        }
        decoder->instruction = cs_malloc(decoder->capstone);
        if (!decoder->instruction) {
            cs_close(&decoder->capstone);
            return 0;
        }
    }
    decoder->enabled = 1;
    return 1;
}

static void decoder_free(instructionDecoder *decoder) {
    if (decoder->instruction)
        cs_free(decoder->instruction, 1);
    if (decoder->capstone)
        cs_close(&decoder->capstone);
}

static size_t count_packed_run(size_t offset, size_t limit_len, uint8_t target) {
    uint8_t chunk[256];
    size_t count = 0;
    while (count < limit_len) {
        size_t want = limit_len - count;
        if (want > sizeof(chunk))
            want = sizeof(chunk);
        if (!file_read(offset + count, chunk, want))
            break;
        size_t i = 0;
        while (i < want && chunk[i] == target)
            ++i;
        count += i;
        if (i < want)
            break;
    }
    return count;
}

static int resolve_disasm_target(uint64_t target_addr, size_t *target_offset) {
    uint64_t unbased = global_cfg.has_rebase
        ? target_addr - (uint64_t)global_cfg.rebase_delta : target_addr;
    return architecture_address_to_offset(unbased, target_offset);
}

static void extract_capstone_branch(const instructionDecoder *decoder, disassemblerRow *row) {
    const cs_insn *insn = decoder->instruction;
    if (!insn || !insn->detail)
        return;
    int is_call = cs_insn_group(decoder->capstone, insn, CS_GRP_CALL) != 0;
    if (!is_call &&
        !cs_insn_group(decoder->capstone, insn, CS_GRP_JUMP) &&
        !cs_insn_group(decoder->capstone, insn, CS_GRP_BRANCH_RELATIVE))
        return;

    int found = 0;
    uint64_t target_addr = 0;
    if (global_cfg.architecture == ARCH_ARM || global_cfg.architecture == ARCH_THUMB) {
        const cs_arm *arm = &insn->detail->arm;
        for (uint8_t i = 0; i < arm->op_count; ++i) {
            if (arm->operands[i].type == ARM_OP_IMM) {
                target_addr = (uint32_t)arm->operands[i].imm;
                found = 1;
            }
        }
        if (found && global_cfg.architecture == ARCH_THUMB)
            target_addr &= ~(uint64_t)1;
    } else if (global_cfg.architecture == ARCH_AARCH64) {
        const cs_arm64 *arm64 = &insn->detail->arm64;
        for (uint8_t i = 0; i < arm64->op_count; ++i) {
            if (arm64->operands[i].type == ARM64_OP_IMM) {
                target_addr = (uint64_t)arm64->operands[i].imm;
                found = 1;
            }
        }
    } else if (global_cfg.architecture == ARCH_RISCV32 ||
               global_cfg.architecture == ARCH_RISCV64) {
        if (insn->id == RISCV_INS_JALR || insn->id == RISCV_INS_C_JR ||
            insn->id == RISCV_INS_C_JALR)
            return;
        const cs_riscv *riscv = &insn->detail->riscv;
        if (insn->id == RISCV_INS_C_JAL ||
            (insn->id == RISCV_INS_JAL && riscv->op_count >= 2 &&
             riscv->operands[0].type == RISCV_OP_REG &&
             riscv->operands[0].reg != RISCV_REG_X0))
            is_call = 1;
        for (uint8_t i = 0; i < riscv->op_count; ++i) {
            if (riscv->operands[i].type == RISCV_OP_IMM) {
                target_addr = row->address + (uint64_t)riscv->operands[i].imm;
                if (global_cfg.architecture == ARCH_RISCV32)
                    target_addr &= UINT32_MAX;
                found = 1;
            }
        }
    }

    size_t target_offset = 0;
    if (found) {
        row->branch_target_addr = target_addr;
        row->branch_is_call = is_call;
        if (resolve_disasm_target(target_addr, &target_offset)) {
            row->has_branch_target = 1;
            row->branch_target = target_offset;
        }
    }
}

static size_t decode_instruction(instructionDecoder *decoder, size_t offset,
                                 size_t anchor, disassemblerRow *row) {
    char *text = row->diss_str;
    row->has_branch_target = 0;
    row->branch_is_call = 0;
    row->branch_target = 0;
    row->branch_target_addr = 0;
    row->has_mem_target = 0;
    row->mem_is_call = 0;
    row->mem_is_jump = 0;
    row->mem_target_addr = 0;
    row->mem_target_offset = SIZE_MAX;
    row->jump_key = '\0';
    size_t limit_len = global_cfg.num_bytes - offset;
    if (offset < anchor && anchor - offset < limit_len)
        limit_len = anchor - offset;
    const binaryInfo *info = decoder->info;
    if (info && info->has_entry && offset < info->entry_offset &&
        info->entry_offset - offset < limit_len)
        limit_len = info->entry_offset - offset;
    /* A section can start inside a broader mapped segment. Resolve each row
       so it gets the tighter boundary and its own runtime address. */
    binaryRegion region;
    uint64_t address = offset;
    if (architecture_region(offset, &region)) {
        size_t within = offset - region.offset;
        address = region.address + within;
        if (region.size - within < limit_len)
            limit_len = region.size - within;
    }
    if (global_cfg.has_rebase)
        address += (uint64_t)global_cfg.rebase_delta;
    row->address = address;
    size_t length = limit_len;
    uint8_t code[MAX_INSTRUCTION_BYTES];
    if (length > sizeof(code))
        length = sizeof(code);
    if (!file_read(offset, code, length) || !decoder->enabled || address % decoder->alignment)
        goto invalid;

    if (global_cfg.architecture == ARCH_X86) {
        if ((global_cfg.pack_nops && code[0] == 0x90) ||
            (global_cfg.pack_int3 && code[0] == 0xCC)) {
            size_t run = count_packed_run(offset, limit_len, code[0]);
            if (run > 1) {
                snprintf(text, DISASSEMBLED_BUFFER_SIZE, "%s (x%zu)",
                         code[0] == 0x90 ? "nop" : "int3", run);
                return run;
            }
        }
        ZydisDecodedInstruction instruction;
        ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder->zydis, code,
                                                 length, &instruction, operands)))
            goto invalid;
        if (!ZYAN_SUCCESS(ZydisFormatterFormatInstruction(
                &decoder->formatter, &instruction, operands, instruction.operand_count_visible,
                text, DISASSEMBLED_BUFFER_SIZE, address, ZYAN_NULL)))
            goto invalid;
        if ((instruction.meta.category == ZYDIS_CATEGORY_CALL ||
             instruction.meta.category == ZYDIS_CATEGORY_COND_BR ||
             instruction.meta.category == ZYDIS_CATEGORY_UNCOND_BR) &&
            instruction.operand_count_visible > 0 &&
            operands[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE &&
            operands[0].imm.is_relative) {
            ZyanU64 target_addr = 0;
            size_t target_offset = 0;
            if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&instruction, &operands[0],
                                                      row->address, &target_addr))) {
                row->branch_target_addr = (uint64_t)target_addr;
                row->branch_is_call = (instruction.meta.category == ZYDIS_CATEGORY_CALL);
                if (resolve_disasm_target((uint64_t)target_addr, &target_offset)) {
                    row->has_branch_target = 1;
                    row->branch_target = target_offset;
                }
            }
        }
        for (ZyanU8 op_i = 0; op_i < instruction.operand_count_visible; ++op_i) {
            if (operands[op_i].type == ZYDIS_OPERAND_TYPE_MEMORY &&
                (operands[op_i].mem.base == ZYDIS_REGISTER_RIP ||
                 operands[op_i].mem.base == ZYDIS_REGISTER_EIP)) {
                ZyanU64 mem_addr = 0;
                if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&instruction, &operands[op_i],
                                                          row->address, &mem_addr))) {
                    size_t mem_off = SIZE_MAX;
                    row->has_mem_target = 1;
                    row->mem_is_call = (instruction.meta.category == ZYDIS_CATEGORY_CALL);
                    row->mem_is_jump = (instruction.meta.category == ZYDIS_CATEGORY_COND_BR ||
                                        instruction.meta.category == ZYDIS_CATEGORY_UNCOND_BR);
                    row->mem_target_addr = (uint64_t)mem_addr;
                    if (resolve_disasm_target((uint64_t)mem_addr, &mem_off))
                        row->mem_target_offset = mem_off;
                }
                break;
            }
        }
        return instruction.length;
    }

    const uint8_t *bytes = code;
    size_t available = length;
    if (cs_disasm_iter(decoder->capstone, &bytes, &length, &address, decoder->instruction) &&
        decoder->instruction->size && decoder->instruction->size <= available) {
        snprintf(text, DISASSEMBLED_BUFFER_SIZE, "%s%s%.94s",
                 decoder->instruction->mnemonic, decoder->instruction->op_str[0] ? " " : "",
                 decoder->instruction->op_str);
        extract_capstone_branch(decoder, row);
        return decoder->instruction->size;
    }

invalid:
    snprintf(text, DISASSEMBLED_BUFFER_SIZE, "db %02X", code[0]);
    return 1;
}

/* Decode the row at *offset and advance past it. */
static void decode_row(instructionDecoder *decoder, size_t *offset, size_t anchor,
                       disassemblerRow *row) {
    row->start_byte = *offset;
    *offset += decode_instruction(decoder, *offset, anchor, row);
    row->end_byte = *offset;
}

/* Find where to decode from to reach position with at least rows instructions,
   and the state they leave, before it. Variable-length backward decoding is
   heuristic; stay in the mapped region and align fixed-width architectures. */
static size_t lookback_offset(const instructionDecoder *decoder, size_t position, size_t rows) {
    size_t offset = position > DISASSEMBLY_LOOKBACK ? position - DISASSEMBLY_LOOKBACK : 0;
    size_t maximum = global_cfg.architecture == ARCH_X86
        ? ZYDIS_MAX_INSTRUCTION_LENGTH : MAX_INSTRUCTION_BYTES;
    offset = rows > offset / maximum ? 0 : offset - rows * maximum;
    binaryRegion region;
    if (architecture_region(position, &region) && offset < region.offset)
        offset = region.offset;
    size_t alignment = decoder->alignment;
    if (architecture_region(offset, &region)) {
        size_t remainder = (region.address % alignment +
                            (offset - region.offset) % alignment) % alignment;
        if (remainder <= offset - region.offset)
            offset -= remainder;
    } else {
        offset -= offset % alignment;
    }
    return offset;
}

void disassemble_from(size_t start, int (*visit)(const disassemblerRow *row, void *context),
                      void *context) {
    if (start >= global_cfg.num_bytes)
        return;
    instructionDecoder decoder;
    if (!decoder_init(&decoder))
        die_safely("Failed to initialize disassembler");
    disassemblerRow row;
    /* Start may lie in a Thumb IT block, which only earlier rows reveal. */
    for (size_t offset = lookback_offset(&decoder, start, 0); offset < start;)
        decode_row(&decoder, &offset, start, &row);
    do {
        decode_row(&decoder, &start, global_cfg.num_bytes, &row);
    } while (visit(&row, context) && start < global_cfg.num_bytes);
    decoder_free(&decoder);
}

void disassembler_clear_cache(void) {
    if (global_cfg.disassembler_buffer && global_cfg.screenrows) {
        memset(global_cfg.disassembler_buffer, 0,
               global_cfg.screenrows * sizeof(disassemblerRow));
    }
}

void disassembler_toggle_syntax(void) {
    global_cfg.intel_syntax = !global_cfg.intel_syntax;
    disassembler_clear_cache();
    editor_set_status_message("x86 syntax: %s", global_cfg.intel_syntax ? "Intel" : "AT&T");
}

void disassembler_force_resync(size_t offset) {
    if (!global_cfg.num_bytes || offset >= global_cfg.num_bytes)
        return;
    global_cfg.disasm_sync_active = 1;
    global_cfg.disasm_sync_offset = offset;
    disassembler_clear_cache();
    editor_set_status_message("Resynced at %zx", offset);
}

int disassembler_jump_follow(char key) {
    if (!global_cfg.disassembler_buffer || !key)
        return 0;
    for (size_t i = 0; i < global_cfg.screenrows; ++i) {
        const disassemblerRow *row = &global_cfg.disassembler_buffer[i];
        if (row->start_byte < row->end_byte && row->has_branch_target &&
            row->jump_key == key && row->branch_target < global_cfg.num_bytes) {
            if (global_cfg.jump_stack_count >= JUMP_STACK_MAX) {
                memmove(global_cfg.jump_stack, global_cfg.jump_stack + 1,
                        (JUMP_STACK_MAX - 1) * sizeof(global_cfg.jump_stack[0]));
                global_cfg.jump_stack_count = JUMP_STACK_MAX - 1;
            }
            global_cfg.jump_stack[global_cfg.jump_stack_count++] = global_cfg.cur_byte;
            global_cfg.disasm_sync_active = 0;
            global_cfg.cur_byte = row->branch_target;
            switch_mode();
            editor_set_status_message("Jumped [%c] to %zx (0/BkSp returns)",
                                      key, row->branch_target);
            return 1;
        }
    }
    return 0;
}

int disassembler_jump_back(void) {
    if (!global_cfg.jump_stack_count) {
        editor_set_status_message("Jump stack is empty");
        return 0;
    }
    size_t target = global_cfg.jump_stack[--global_cfg.jump_stack_count];
    if (target > global_cfg.num_bytes)
        target = global_cfg.num_bytes;
    global_cfg.disasm_sync_active = 0;
    global_cfg.cur_byte = target;
    switch_mode();
    editor_set_status_message("Returned to %zx", target);
    return 1;
}

void free_disassembler_buffer(void) {
    free(global_cfg.disassembler_buffer);
    global_cfg.disassembler_buffer = NULL;
}

static void reverse_rows(size_t start, size_t end) {
    while (start < end && start < --end) {
        disassemblerRow temporary = global_cfg.disassembler_buffer[start];
        global_cfg.disassembler_buffer[start++] = global_cfg.disassembler_buffer[end];
        global_cfg.disassembler_buffer[end] = temporary;
    }
}

int disassemble_block(size_t cur_byte) {
    if (!global_cfg.disassembler_buffer || !global_cfg.screenrows)
        return EXIT_SUCCESS;
    if (cur_byte >= global_cfg.num_bytes) {
        memset(global_cfg.disassembler_buffer, 0,
               global_cfg.screenrows * sizeof(disassemblerRow));
        return EXIT_SUCCESS;
    }

    int synced = 0;
    if (global_cfg.disasm_sync_active) {
        if (cur_byte == global_cfg.disasm_sync_offset)
            synced = 1;
        else
            global_cfg.disasm_sync_active = 0;
    }

    instructionDecoder decoder;
    if (!decoder_init(&decoder))
        die_safely("Failed to initialize disassembler");
    size_t context_rows = global_cfg.screenrows / 2;
    size_t read_offset = lookback_offset(&decoder, cur_byte, context_rows);
    /* Preserve known entry and cached instruction boundaries. */
    size_t anchor = synced ? cur_byte : global_cfg.num_bytes;
    if (!synced) {
        const binaryInfo *info = decoder.info;
        if (info && info->has_entry && read_offset <= info->entry_offset &&
            info->entry_offset <= cur_byte)
            anchor = info->entry_offset;
        for (size_t row = 0; row < global_cfg.screenrows; ++row) {
            const disassemblerRow *cached = &global_cfg.disassembler_buffer[row];
            if (cached->start_byte <= cur_byte && read_offset < cached->end_byte &&
                cached->start_byte < cached->end_byte && cached->end_byte <= global_cfg.num_bytes) {
                if (cached->start_byte < anchor)
                    anchor = cached->start_byte;
                if (read_offset > anchor)
                    read_offset = anchor;
                break;
            }
        }
    }

    size_t history_rows = context_rows + 1;
    size_t history_count = 0;
    size_t history_next = 0;
    memset(global_cfg.disassembler_buffer, 0,
           global_cfg.screenrows * sizeof(disassemblerRow));
    /* Decode once in order: Thumb IT blocks carry decoder state between rows. */
    while (read_offset <= cur_byte) {
        decode_row(&decoder, &read_offset, anchor, &global_cfg.disassembler_buffer[history_next]);
        history_next = (history_next + 1) % history_rows;
        if (history_count < history_rows)
            history_count++;
    }
    if (history_count == history_rows && history_next) {
        reverse_rows(0, history_next);
        reverse_rows(history_next, history_rows);
        reverse_rows(0, history_rows);
    }

    size_t output_row = history_count;
    while (read_offset < global_cfg.num_bytes && output_row < global_cfg.screenrows)
        decode_row(&decoder, &read_offset, anchor, &global_cfg.disassembler_buffer[output_row++]);
    decoder_free(&decoder);

    /* Assign one-touch jump keys ('1'..'9', 'A'..'Z' excluding 'N') to visible branches. */
    static const char jump_keys[] = "123456789ABCDEFGHIJKLMOPQRSTUVWXYZ";
    size_t next_key = 0;
    for (size_t i = 0; i < global_cfg.screenrows; ++i) {
        disassemblerRow *row = &global_cfg.disassembler_buffer[i];
        if (row->start_byte < row->end_byte && row->has_branch_target &&
            next_key < sizeof(jump_keys) - 1)
            row->jump_key = jump_keys[next_key++];
        else
            row->jump_key = '\0';
    }
    return EXIT_SUCCESS;
}
