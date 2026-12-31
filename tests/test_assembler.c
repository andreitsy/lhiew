#include "lhiew/types.h"
#include "lhiew/assembler.h"
#include "lhiew/addressing.h"
#include "lhiew/append_buffer.h"
#include "lhiew/bookmarks.h"
#include "lhiew/disassembler.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"
#include "lhiew/names.h"
#include "lhiew/terminal.h"

#include "test_harness.h"
#include "Zydis/Zydis.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static ZydisMachineMode zydis_mode_for(disassemblerMode m) {
    switch (m) {
        case REAL:                return ZYDIS_MACHINE_MODE_REAL_16;
        case MODE_LONG_COMPAT_16: return ZYDIS_MACHINE_MODE_LONG_COMPAT_16;
        case MODE_LONG_COMPAT_32: return ZYDIS_MACHINE_MODE_LONG_COMPAT_32;
        case MODE_LONG_COMPAT_64: return ZYDIS_MACHINE_MODE_LONG_64;
        default:                  return ZYDIS_MACHINE_MODE_LONG_COMPAT_32;
    }
}

static ZydisStackWidth zydis_stack_for(disassemblerMode m) {
    switch (m) {
        case REAL:
        case MODE_LONG_COMPAT_16: return ZYDIS_STACK_WIDTH_16;
        case MODE_LONG_COMPAT_32: return ZYDIS_STACK_WIDTH_32;
        case MODE_LONG_COMPAT_64: return ZYDIS_STACK_WIDTH_64;
        default:                  return ZYDIS_STACK_WIDTH_32;
    }
}

static void assert_asm_bytes(disassemblerMode mode, uint64_t addr,
                             const char *text,
                             const uint8_t *expected, size_t expected_len) {
    assemblerContext ctx = {
        .mode = mode,
        .runtime_address = addr,
    };
    uint8_t got[ASSEMBLER_MAX_BYTES];
    size_t got_len = 0;
    char err[ASSEMBLER_ERROR_MAX] = {0};
    if (!assembler_encode(&ctx, text, got, sizeof(got), &got_len, err, sizeof(err))) {
        fprintf(stderr, "  encode failed for \"%s\": %s\n", text, err);
        ASSERT(0);
    }
    if (got_len != expected_len || memcmp(got, expected, expected_len) != 0) {
        fprintf(stderr, "  mismatch for \"%s\": got (%zu):", text, got_len);
        for (size_t i = 0; i < got_len; ++i)
            fprintf(stderr, " %02x", got[i]);
        fprintf(stderr, ", expected (%zu):", expected_len);
        for (size_t i = 0; i < expected_len; ++i)
            fprintf(stderr, " %02x", expected[i]);
        fprintf(stderr, "\n");
        ASSERT(0);
    }
}

static void assert_roundtrip(disassemblerMode mode, uint64_t addr,
                             const char *text, ZydisMnemonic expected_mnem) {
    assemblerContext ctx = {
        .mode = mode,
        .runtime_address = addr,
    };
    uint8_t got[ASSEMBLER_MAX_BYTES];
    size_t got_len = 0;
    char err[ASSEMBLER_ERROR_MAX] = {0};
    if (!assembler_encode(&ctx, text, got, sizeof(got), &got_len, err, sizeof(err))) {
        fprintf(stderr, "  encode failed for \"%s\": %s\n", text, err);
        ASSERT(0);
    }
    ZydisDecoder dec;
    ASSERT(ZYAN_SUCCESS(ZydisDecoderInit(&dec, zydis_mode_for(mode), zydis_stack_for(mode))));
    ZydisDecodedInstruction insn;
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
    ASSERT(ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, got, got_len, &insn, ops)));
    ASSERT_EQ((size_t)insn.length, got_len);
    ASSERT_EQ(insn.mnemonic, expected_mnem);
}

static void assert_asm_error(disassemblerMode mode, uint64_t addr,
                             const char *text, const char *expected_err) {
    assemblerContext ctx = {
        .mode = mode,
        .runtime_address = addr,
    };
    uint8_t got[ASSEMBLER_MAX_BYTES];
    size_t got_len = 0;
    char err[ASSEMBLER_ERROR_MAX] = {0};
    if (assembler_encode(&ctx, text, got, sizeof(got), &got_len, err, sizeof(err))) {
        fprintf(stderr, "  expected error \"%s\" for \"%s\", but encoded %zu bytes\n",
                expected_err, text, got_len);
        ASSERT(0);
    }
    ASSERT_STR_EQ(err, expected_err);
}

static void test_x86_16_encodings(void) {
    /* mov bx, [123+23-46h] => 0x123 + 0x23 - 0x46 = 0x100 => 8b 1e 00 01 */
    const uint8_t mov_bx_expr[] = {0x8b, 0x1e, 0x00, 0x01};
    assert_asm_bytes(REAL, 0, "mov bx, [123+23-46h]", mov_bx_expr, sizeof(mov_bx_expr));

    /* mov ax, 1234h => b8 34 12 */
    const uint8_t mov_ax[] = {0xb8, 0x34, 0x12};
    assert_asm_bytes(REAL, 0, "mov ax, 1234h", mov_ax, sizeof(mov_ax));

    /* 16-bit addressing [bx+si+10h] and swapped [si+bx+10h] */
    const uint8_t mov_bx_si[] = {0x8b, 0x40, 0x10};
    assert_asm_bytes(REAL, 0, "mov ax, [bx+si+10h]", mov_bx_si, sizeof(mov_bx_si));
    assert_asm_bytes(REAL, 0, "mov ax, [si+bx+10h]", mov_bx_si, sizeof(mov_bx_si));

    /* High-bit 16-bit absolute address [8000h] -> moffs a1 00 80 */
    const uint8_t mov_ax_8000[] = {0xa1, 0x00, 0x80};
    assert_asm_bytes(REAL, 0, "mov ax, [8000h]", mov_ax_8000, sizeof(mov_ax_8000));

    /* Hiew far jumps & calls: jmpf / callf / retf */
    const uint8_t jmpf_bytes[] = {0xea, 0x00, 0x20, 0x00, 0x10};
    assert_asm_bytes(REAL, 0, "jmpf 1000h:2000h", jmpf_bytes, sizeof(jmpf_bytes));
    const uint8_t callf_bytes[] = {0x9a, 0xf0, 0xff, 0x00, 0xf0};
    assert_asm_bytes(REAL, 0, "callf 0f000h:0fff0h", callf_bytes, sizeof(callf_bytes));
    const uint8_t retf_bytes[] = {0xcb};
    assert_asm_bytes(REAL, 0, "retf", retf_bytes, sizeof(retf_bytes));

    assert_roundtrip(MODE_LONG_COMPAT_16, 0x100, "push bp", ZYDIS_MNEMONIC_PUSH);
    assert_roundtrip(MODE_LONG_COMPAT_16, 0x100, "lea ax, [bx+di+4]", ZYDIS_MNEMONIC_LEA);
}

static void test_x86_32_encodings(void) {
    /* Hex by default: 100 == 0x100 == 100h */
    const uint8_t mov_eax_100[] = {0xb8, 0x00, 0x01, 0x00, 0x00};
    assert_asm_bytes(MODE_LONG_COMPAT_32, 0, "mov eax, 100", mov_eax_100, sizeof(mov_eax_100));
    assert_asm_bytes(MODE_LONG_COMPAT_32, 0, "mov eax, 0x100", mov_eax_100, sizeof(mov_eax_100));
    assert_asm_bytes(MODE_LONG_COMPAT_32, 0, "mov eax, 100h", mov_eax_100, sizeof(mov_eax_100));

    /* Leading zero hex with h suffix: 0aah */
    const uint8_t mov_al_aa[] = {0xb0, 0xaa};
    assert_asm_bytes(MODE_LONG_COMPAT_32, 0, "mov al, 0aah", mov_al_aa, sizeof(mov_al_aa));

    /* Decimal suffix t: mov al, 10t => b0 0a */
    const uint8_t mov_al_10t[] = {0xb0, 0x0a};
    assert_asm_bytes(MODE_LONG_COMPAT_32, 0, "mov al, 10t", mov_al_10t, sizeof(mov_al_10t));

    /* As in Hiew, the first character is the highest byte: mov eax, "sign" stores it last. */
    const uint8_t mov_sign[] = {0xb8, 'n', 'g', 'i', 's'};
    assert_asm_bytes(MODE_LONG_COMPAT_32, 0, "mov eax, \"sign\"", mov_sign, sizeof(mov_sign));
    const uint8_t mov_ax_ab[] = {0x66, 0xb8, 'B', 'A'};
    assert_asm_bytes(MODE_LONG_COMPAT_32, 0, "mov ax, 'AB'", mov_ax_ab, sizeof(mov_ax_ab));

    /* Constant arithmetic with parentheses and decimal/hex mixing */
    const uint8_t mov_eax_30[] = {0xb8, 0x1e, 0x00, 0x00, 0x00};
    assert_asm_bytes(MODE_LONG_COMPAT_32, 0, "mov eax, (10t + 5t) * 2",
                     mov_eax_30, sizeof(mov_eax_30));

    /* SIB memory operand with scale and displacement */
    const uint8_t add_sib[] = {0x03, 0x44, 0x8b, 0x10};
    assert_asm_bytes(MODE_LONG_COMPAT_32, 0, "add eax, [ebx + ecx*4 + 10h]",
                     add_sib, sizeof(add_sib));

    /* High-bit 32-bit unsigned immediate and displacement */
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "add eax, 0x80000000", ZYDIS_MNEMONIC_ADD);
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "mov eax, [0x80000000]", ZYDIS_MNEMONIC_MOV);

    /* Common x86-32 instructions round-trip */
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "int 80h", ZYDIS_MNEMONIC_INT);
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "int3", ZYDIS_MNEMONIC_INT3);
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "inc dword ptr [ebx]", ZYDIS_MNEMONIC_INC);
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "dec eax", ZYDIS_MNEMONIC_DEC);
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "neg ecx", ZYDIS_MNEMONIC_NEG);
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "not edx", ZYDIS_MNEMONIC_NOT);
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "shl eax, 4", ZYDIS_MNEMONIC_SHL);
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "shr eax, cl", ZYDIS_MNEMONIC_SHR);
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "sar ebx, 1", ZYDIS_MNEMONIC_SAR);
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "rol eax, 3", ZYDIS_MNEMONIC_ROL);
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "ror eax, 5", ZYDIS_MNEMONIC_ROR);
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "imul eax, ebx, 10t", ZYDIS_MNEMONIC_IMUL);
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "mul ecx", ZYDIS_MNEMONIC_MUL);
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "div edi", ZYDIS_MNEMONIC_DIV);
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "xchg eax, ebx", ZYDIS_MNEMONIC_XCHG);
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "movzx eax, byte ptr [esi]", ZYDIS_MNEMONIC_MOVZX);
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "movsx eax, word ptr [esi]", ZYDIS_MNEMONIC_MOVSX);
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "cmp byte ptr [eax+4], 0ffh", ZYDIS_MNEMONIC_CMP);
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "test eax, eax", ZYDIS_MNEMONIC_TEST);
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "push 1234h", ZYDIS_MNEMONIC_PUSH);
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "pop ebp", ZYDIS_MNEMONIC_POP);
    assert_roundtrip(MODE_LONG_COMPAT_32, 0, "ret 8", ZYDIS_MNEMONIC_RET);
}

static void test_x86_64_encodings(void) {
    /* 64-bit string immediate */
    const uint8_t mov_rax_str[] = {
        0x48, 0xb8, '8', '7', '6', '5', '4', '3', '2', '1'
    };
    assert_asm_bytes(MODE_LONG_COMPAT_64, 0, "mov rax, \"12345678\"",
                     mov_rax_str, sizeof(mov_rax_str));

    /* RIP-relative memory operand with explicit displacement: mov rax, [rip + 10h] */
    const uint8_t mov_rip[] = {0x48, 0x8b, 0x05, 0x10, 0x00, 0x00, 0x00};
    assert_asm_bytes(MODE_LONG_COMPAT_64, 0x400000, "mov rax, [rip + 10h]",
                     mov_rip, sizeof(mov_rip));

    /* RIP-relative absolute target via [rel addr] */
    const uint8_t lea_rel[] = {0x48, 0x8d, 0x05, 0xf9, 0x00, 0x00, 0x00};
    /* runtime_address=0x400000, len=7, target=0x400100 => disp = 0x100 - 7 = 0xf9 */
    assert_asm_bytes(MODE_LONG_COMPAT_64, 0x400000, "lea rax, [rel 0x400100]",
                     lea_rel, sizeof(lea_rel));

    /* SIB in 64-bit + LEA with 64-bit and 32-bit addressing */
    const uint8_t mov_sib64[] = {0x48, 0x8b, 0x44, 0x98, 0x10};
    assert_asm_bytes(MODE_LONG_COMPAT_64, 0, "mov rax, [rax + rbx*4 + 10h]",
                     mov_sib64, sizeof(mov_sib64));
    assert_roundtrip(MODE_LONG_COMPAT_64, 0, "lea rax, [rbx + rcx*8 + 20h]", ZYDIS_MNEMONIC_LEA);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0, "lea eax, [rbx + 10h]", ZYDIS_MNEMONIC_LEA);

    /* syscall, movsx r64, r32 -> movsxd, segment prefix, lock/rep prefixes */
    const uint8_t syscall_bytes[] = {0x0f, 0x05};
    assert_asm_bytes(MODE_LONG_COMPAT_64, 0, "syscall", syscall_bytes, sizeof(syscall_bytes));
    assert_roundtrip(MODE_LONG_COMPAT_64, 0, "movsx rax, eax", ZYDIS_MNEMONIC_MOVSXD);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0, "movsxd rax, dword ptr [rbx]", ZYDIS_MNEMONIC_MOVSXD);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0, "mov qword ptr [rax], 1", ZYDIS_MNEMONIC_MOV);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0, "mov rax, qword ptr gs:[30h]", ZYDIS_MNEMONIC_MOV);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0, "lock xadd dword ptr [rdi], eax", ZYDIS_MNEMONIC_XADD);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0, "rep movsb", ZYDIS_MNEMONIC_MOVSB);

    /* ESP/RSP swapped to base when written as [rax + rsp] */
    assert_roundtrip(MODE_LONG_COMPAT_64, 0, "mov rax, [rcx + rsp + 8]", ZYDIS_MNEMONIC_MOV);
}

static void test_avx_and_sse_encodings(void) {
    /* vpxor ymm0, ymm1, ymm2 => c5 f5 ef c2 */
    const uint8_t vpxor_ymm[] = {0xc5, 0xf5, 0xef, 0xc2};
    assert_asm_bytes(MODE_LONG_COMPAT_64, 0, "vpxor ymm0, ymm1, ymm2",
                     vpxor_ymm, sizeof(vpxor_ymm));

    /* vaddps ymm0, ymm1, ymm2 => c5 f4 58 c2 */
    const uint8_t vaddps_ymm[] = {0xc5, 0xf4, 0x58, 0xc2};
    assert_asm_bytes(MODE_LONG_COMPAT_64, 0, "vaddps ymm0, ymm1, ymm2",
                     vaddps_ymm, sizeof(vaddps_ymm));

    /* vmovdqu with explicit ymmword ptr and inferred size */
    const uint8_t vmovdqu_load[] = {0xc5, 0xfe, 0x6f, 0x44, 0x98, 0x10};
    assert_asm_bytes(MODE_LONG_COMPAT_64, 0, "vmovdqu ymm0, ymmword ptr [rax + rbx*4 + 10h]",
                     vmovdqu_load, sizeof(vmovdqu_load));
    assert_asm_bytes(MODE_LONG_COMPAT_64, 0, "vmovdqu ymm0, [rax + rbx*4 + 10h]",
                     vmovdqu_load, sizeof(vmovdqu_load));

    assert_roundtrip(MODE_LONG_COMPAT_64, 0, "vmovdqu [rax], ymm0", ZYDIS_MNEMONIC_VMOVDQU);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0, "vaddps ymm0, ymm1, ymmword ptr [rdx]", ZYDIS_MNEMONIC_VADDPS);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0, "vaddps ymm0, ymm1, [rdx]", ZYDIS_MNEMONIC_VADDPS);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0, "vpaddd xmm0, xmm1, xmmword ptr [rsi]", ZYDIS_MNEMONIC_VPADDD);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0, "vpaddd ymm0, ymm1, ymm2", ZYDIS_MNEMONIC_VPADDD);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0, "vfmadd213ps ymm0, ymm1, ymm2", ZYDIS_MNEMONIC_VFMADD213PS);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0, "vblendvps ymm0, ymm1, ymm2, ymm3", ZYDIS_MNEMONIC_VBLENDVPS);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0, "vaddps zmm0, zmm1, zmm2", ZYDIS_MNEMONIC_VADDPS);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0, "movss xmm0, [rax]", ZYDIS_MNEMONIC_MOVSS);
}

static void test_pc_relative_branches_and_jmps(void) {
    /* Forward short jmp: 0x401000 -> 0x401010 => eb 0e (len=2, 0x10 - 2 = 0x0e) */
    const uint8_t jmp_fwd[] = {0xeb, 0x0e};
    assert_asm_bytes(MODE_LONG_COMPAT_64, 0x401000, "jmp 0x401010", jmp_fwd, sizeof(jmp_fwd));
    assert_asm_bytes(MODE_LONG_COMPAT_64, 0x401000, "jmps 0x401010", jmp_fwd, sizeof(jmp_fwd));

    /* Backward short jmp to self ($): eb fe */
    const uint8_t jmp_self[] = {0xeb, 0xfe};
    assert_asm_bytes(MODE_LONG_COMPAT_64, 0x401000, "jmp $", jmp_self, sizeof(jmp_self));
    assert_asm_bytes(MODE_LONG_COMPAT_64, 0x401000, "jmps 0x401000", jmp_self, sizeof(jmp_self));

    /* Near call forward: 0x401000 -> 0x401100 => e8 fb 00 00 00 (0x100 - 5 = 0xfb) */
    const uint8_t call_fwd[] = {0xe8, 0xfb, 0x00, 0x00, 0x00};
    assert_asm_bytes(MODE_LONG_COMPAT_64, 0x401000, "call 0x401100", call_fwd, sizeof(call_fwd));

    /* Near call backward: 0x401010 -> 0x401000 => e8 eb ff ff ff (-0x15) */
    const uint8_t call_back[] = {0xe8, 0xeb, 0xff, 0xff, 0xff};
    assert_asm_bytes(MODE_LONG_COMPAT_64, 0x401010, "call 0x401000", call_back, sizeof(call_back));

    /* Conditional jump aliases: je, jne, jz, jnz, ja, jb, jg, jl, jge, jle */
    assert_roundtrip(MODE_LONG_COMPAT_64, 0x401000, "je 0x401010", ZYDIS_MNEMONIC_JZ);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0x401000, "jne 0x401010", ZYDIS_MNEMONIC_JNZ);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0x401000, "jz 0x401010", ZYDIS_MNEMONIC_JZ);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0x401000, "jnz 0x401010", ZYDIS_MNEMONIC_JNZ);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0x401000, "ja 0x401010", ZYDIS_MNEMONIC_JNBE);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0x401000, "jb 0x401010", ZYDIS_MNEMONIC_JB);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0x401000, "jg 0x401010", ZYDIS_MNEMONIC_JNLE);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0x401000, "jl 0x401010", ZYDIS_MNEMONIC_JL);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0x401000, "jge 0x401010", ZYDIS_MNEMONIC_JNL);
    assert_roundtrip(MODE_LONG_COMPAT_64, 0x401000, "jle 0x401010", ZYDIS_MNEMONIC_JLE);

    /* Out-of-range jmps fails cleanly */
    assert_asm_error(MODE_LONG_COMPAT_64, 0x401000, "jmps 0x402000", "invalid operand");
}

static void test_bookmarks_and_symbols(void) {
    RESET_GLOBAL_CFG();
    init_editor(24, 80);
    global_cfg.mode = DISASSEMBLER_MODE;
    global_cfg.num_bytes = 0x200;

    /* Set bookmarks $1 at offset 0x40 and $2 at offset 0x80 with rebase +0x400000. */
    global_cfg.cur_byte = 0x40;
    ASSERT_EQ(bookmarks_push(), 1u);
    global_cfg.cur_byte = 0x80;
    ASSERT_EQ(bookmarks_push(), 2u);
    ASSERT(addressing_rebase("0x400000", 8));

    /* $1 resolves to 0x400040, $2 resolves to 0x400080. */
    const uint8_t mov_b1[] = {0xb8, 0x40, 0x00, 0x40, 0x00};
    assert_asm_bytes(MODE_LONG_COMPAT_64, 0x400010, "mov eax, $1", mov_b1, sizeof(mov_b1));

    /* jmp $1 from 0x400030 => target 0x400040 => rel = 0x400040 - 0x400032 = 0x0e */
    const uint8_t jmp_b1[] = {0xeb, 0x0e};
    assert_asm_bytes(MODE_LONG_COMPAT_64, 0x400030, "jmp $1", jmp_b1, sizeof(jmp_b1));

    /* call $2 from 0x400020 => target 0x400080 => rel = 0x400080 - 0x400025 = 0x5b */
    const uint8_t call_b2[] = {0xe8, 0x5b, 0x00, 0x00, 0x00};
    assert_asm_bytes(MODE_LONG_COMPAT_64, 0x400020, "call $2", call_b2, sizeof(call_b2));

    /* Unset bookmark $3 fails cleanly */
    assert_asm_error(MODE_LONG_COMPAT_64, 0x400020, "jmp $3", "invalid operand");

    /* User symbol in names resolves via addressing_offset_to_local */
    ASSERT(names_set_symbol(0x50, "helper_fn"));
    const uint8_t jmp_sym[] = {0xeb, 0x0e};
    /* from 0x400040 to 0x400050: rel = 0x10 - 2 = 0x0e */
    assert_asm_bytes(MODE_LONG_COMPAT_64, 0x400040, "jmp helper_fn", jmp_sym, sizeof(jmp_sym));

    names_clear();
    bookmarks_clear_all();
    addressing_reset_file_state();
    free_disassembler_buffer();
}

static void test_nop_and_instruction_variants(void) {
    assemblerContext ctx64 = {
        .mode = MODE_LONG_COMPAT_64,
        .runtime_address = 0x401000,
    };
    assemblerResult res;
    char err[ASSEMBLER_ERROR_MAX] = {0};

    /* nop enumerates all 1-to-9-byte canonical NOPs, shortest first, all round-trip as NOP. */
    ASSERT(assembler_encode_variants(&ctx64, "nop", &res, err, sizeof(err)));
    ASSERT_EQ(res.count, 9u);

    ZydisDecoder dec;
    ASSERT(ZYAN_SUCCESS(ZydisDecoderInit(&dec, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64)));
    for (size_t i = 0; i < 9; ++i) {
        ASSERT_EQ(res.variants[i].length, i + 1);
        ZydisDecodedInstruction insn;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        ASSERT(ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, res.variants[i].bytes,
                                                   res.variants[i].length, &insn, ops)));
        ASSERT_EQ((size_t)insn.length, i + 1);
        ASSERT_EQ(insn.mnemonic, ZYDIS_MNEMONIC_NOP);
    }
    ASSERT_EQ(res.variants[0].bytes[0], 0x90);

    /* jmp nearby offers both short (2B) and near (5B) variants, shortest first. */
    ASSERT(assembler_encode_variants(&ctx64, "jmp 0x401010", &res, err, sizeof(err)));
    ASSERT_EQ(res.count, 2u);
    ASSERT_EQ(res.variants[0].length, 2u);
    ASSERT_EQ(res.variants[0].bytes[0], 0xeb);
    ASSERT_EQ(res.variants[1].length, 5u);
    ASSERT_EQ(res.variants[1].bytes[0], 0xe9);

    /* jmps forces short only (1 variant). */
    ASSERT(assembler_encode_variants(&ctx64, "jmps 0x401010", &res, err, sizeof(err)));
    ASSERT_EQ(res.count, 1u);
    ASSERT_EQ(res.variants[0].length, 2u);

    /* je nearby offers short (2B) and near (6B). */
    ASSERT(assembler_encode_variants(&ctx64, "je 0x401010", &res, err, sizeof(err)));
    ASSERT_EQ(res.count, 2u);
    ASSERT_EQ(res.variants[0].length, 2u);
    ASSERT_EQ(res.variants[1].length, 6u);

    /* vaddps ymm0, ymm1, ymm2 offers VEX (4B) and EVEX (6B), both decoding as VADDPS. */
    ASSERT(assembler_encode_variants(&ctx64, "vaddps ymm0, ymm1, ymm2", &res, err, sizeof(err)));
    ASSERT_GT(res.count, 1u);
    ASSERT_EQ(res.variants[0].length, 4u);
    ASSERT_EQ(res.variants[0].bytes[0], 0xc5);
    ASSERT_EQ(res.variants[1].length, 6u);
    ASSERT_EQ(res.variants[1].bytes[0], 0x62);

    /* xor eax, eax offers 31 c0 and 33 c0 direction variants first (shortest). */
    ASSERT(assembler_encode_variants(&ctx64, "xor eax, eax", &res, err, sizeof(err)));
    ASSERT(res.count >= 2u);
    ASSERT_EQ(res.variants[0].length, 2u);
    ASSERT_EQ(res.variants[1].length, 2u);
    ASSERT_EQ(res.variants[0].bytes[0], 0x31);
    ASSERT_EQ(res.variants[1].bytes[0], 0x33);

    /* xchg takes the short accumulator form in either operand order. */
    static const uint8_t xchg_rax_rdx[] = {0x48, 0x92};
    assert_asm_bytes(MODE_LONG_COMPAT_64, 0, "xchg rax, rdx", xchg_rax_rdx, sizeof(xchg_rax_rdx));
    assert_asm_bytes(MODE_LONG_COMPAT_64, 0, "xchg rdx, rax", xchg_rax_rdx, sizeof(xchg_rax_rdx));
    /* 90 would be a NOP here and leave the upper half of rax alone. */
    /* Only 16-bit code may use the 16-bit near form, which cuts EIP elsewhere. */
    static const uint8_t call_near[] = {0xe8, 0xfb, 0x06, 0x00, 0x00};
    assert_asm_bytes(MODE_LONG_COMPAT_32, 0x401100, "call 0x401800", call_near, sizeof(call_near));
    static const uint8_t jump_near[] = {0xe9, 0xfb, 0x06, 0x00, 0x00};
    assert_asm_bytes(MODE_LONG_COMPAT_32, 0x401100, "jmp 0x401800", jump_near, sizeof(jump_near));
    static const uint8_t call_16[] = {0xe8, 0xfd, 0x06};
    assert_asm_bytes(MODE_LONG_COMPAT_16, 0x1100, "call 0x1800", call_16, sizeof(call_16));
    assert_asm_bytes(MODE_LONG_COMPAT_16, 0x21100, "call 0x21800", call_16, sizeof(call_16));

    static const uint8_t xchg_eax_eax[] = {0x87, 0xc0};
    assert_asm_bytes(MODE_LONG_COMPAT_64, 0, "xchg eax, eax", xchg_eax_eax, sizeof(xchg_eax_eax));
}

#define ASSERT_ASM(mode, address, text, ...) do { \
        const uint8_t bytes_[] = {__VA_ARGS__}; \
        assert_asm_bytes(mode, address, text, bytes_, sizeof(bytes_)); \
    } while (0)

/* The bytes are those of Hiew 8.71, but for the shorter jump. */
static void test_hiew_sizes_and_local_addresses(void) {
    ASSERT_ASM(MODE_LONG_COMPAT_64, 0, "mov b,[rax],-1", 0xc6, 0x00, 0xff);
    ASSERT_ASM(MODE_LONG_COMPAT_64, 0, "mov B , [rax],5", 0xc6, 0x00, 0x05);
    ASSERT_ASM(MODE_LONG_COMPAT_64, 0, "cmp w,[rax],5", 0x66, 0x83, 0x38, 0x05);
    ASSERT_ASM(MODE_LONG_COMPAT_64, 0, "lock inc d,[rax]", 0xf0, 0xff, 0x00);
    ASSERT_ASM(MODE_LONG_COMPAT_64, 0, "call q,[rax]", 0xff, 0x10);
    ASSERT_ASM(MODE_LONG_COMPAT_64, 0, "movzx eax,b,[rcx]", 0x0f, 0xb6, 0x01);
    ASSERT_ASM(MODE_LONG_COMPAT_32, 0, "fld t,[eax]", 0xdb, 0x28);
    ASSERT_ASM(MODE_LONG_COMPAT_32, 0, "les eax,f,[ebx]", 0xc4, 0x03);
    ASSERT_ASM(MODE_LONG_COMPAT_32, 0, "inc d,gs:[eax]", 0x65, 0xff, 0x00);
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "mov b[rax],5", "invalid operand");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "mov b,5", "invalid operand");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "mov z,[rax],5", "invalid operand");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "mov eax,b,[rax]", "missing/invalid size");

    ASSERT_ASM(MODE_LONG_COMPAT_32, 0x401000, "call .401000", 0xe8, 0xfb, 0xff, 0xff, 0xff);
    ASSERT_ASM(MODE_LONG_COMPAT_32, 0x401000, "jmp .401000", 0xeb, 0xfe);
    ASSERT_ASM(MODE_LONG_COMPAT_32, 0x401000, "jcxz .401020", 0x67, 0xe3, 0x1d);
    ASSERT_ASM(MODE_LONG_COMPAT_32, 0x401000, "push .401000", 0x68, 0x00, 0x10, 0x40, 0x00);
    ASSERT_ASM(MODE_LONG_COMPAT_32, 0x401000, "mov eax,[.401000]", 0xa1, 0x00, 0x10, 0x40, 0x00);
    ASSERT_ASM(MODE_LONG_COMPAT_64, 0x140001000, "mov rax,.140001000",
               0x48, 0xb8, 0x00, 0x10, 0x00, 0x40, 0x01, 0x00, 0x00, 0x00);
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "mov eax,.zz", "syntax error");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "mov eax,.", "invalid operand");

    ASSERT_ASM(MODE_LONG_COMPAT_32, 0, "int 3", 0xcc);
    ASSERT_ASM(MODE_LONG_COMPAT_64, 0, "int 03", 0xcc);
    ASSERT_ASM(MODE_LONG_COMPAT_32, 0, "int 13", 0xcd, 0x13);
}

/* 64-bit code reaches most data relative to RIP, and the disassembly shows the address. */
static void test_addresses_in_64_bit_code(void) {
    /* No 32-bit displacement reaches these. */
    ASSERT_ASM(MODE_LONG_COMPAT_64, 0x140001000, "mov rsi, [0x000000014000D810]",
               0x48, 0x8b, 0x35, 0x09, 0xc8, 0x00, 0x00);
    ASSERT_ASM(MODE_LONG_COMPAT_64, 0x140001000, "cmp byte ptr [0x000000014000D810], 0xFF",
               0x80, 0x3d, 0x09, 0xc8, 0x00, 0x00, 0xff);
    ASSERT_ASM(MODE_LONG_COMPAT_64, 0x140001000, "mov eax, [0x000000014000D810]",
               0x8b, 0x05, 0x0a, 0xc8, 0x00, 0x00);
    /* A dot says that this is an address in the program. */
    ASSERT_ASM(MODE_LONG_COMPAT_64, 0x1000, "lea rcx, [.2000]",
               0x48, 0x8d, 0x0d, 0xf9, 0x0f, 0x00, 0x00);
    /* Without a file, nothing says so about these. */
    ASSERT_ASM(MODE_LONG_COMPAT_64, 0x1000, "lea rcx, [0x2000]",
               0x48, 0x8d, 0x0c, 0x25, 0x00, 0x20, 0x00, 0x00);
    ASSERT_ASM(MODE_LONG_COMPAT_64, 0x1000, "mov ecx, gs:[30]",
               0x65, 0x8b, 0x0c, 0x25, 0x30, 0x00, 0x00, 0x00);
    ASSERT_ASM(MODE_LONG_COMPAT_64, 0x1000, "mov ecx, [abs 0x7ffe0320]",
               0x8b, 0x0c, 0x25, 0x20, 0x03, 0xfe, 0x7f);
    assert_asm_error(MODE_LONG_COMPAT_64, 0x1000, "mov ecx, [abs rax]", "invalid operand");
    /* Out of reach both ways, except for the accumulator. */
    assert_asm_error(MODE_LONG_COMPAT_64, 0x1000, "mov ecx, [0x000000014000D810]",
                     "invalid operand");
    ASSERT_ASM(MODE_LONG_COMPAT_64, 0x1000, "mov eax, [0x000000014000D810]",
               0xa1, 0x10, 0xd8, 0x00, 0x40, 0x01, 0x00, 0x00, 0x00);
}

static void test_error_messages(void) {
    /* invalid command */
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "foobar", "invalid command");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "1234", "invalid command");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "notaninsn eax, ebx", "invalid command");

    /* syntax error */
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "", "syntax error");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "   ", "syntax error");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "mov eax, ", "syntax error");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "mov eax, [rbx", "syntax error");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "mov eax, []", "syntax error");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "mov eax, (1+2", "syntax error");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "mov eax, \"unterminated", "syntax error");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "mov eax, \"\"", "syntax error");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "mov eax, 0x", "syntax error");

    /* missing/invalid size */
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "mov [rax], 1", "missing/invalid size");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "inc [rax]", "missing/invalid size");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "movzx eax, [rbx]", "missing/invalid size");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "shl [rax], cl", "missing/invalid size");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "mov eax, byte ptr [rbx]", "missing/invalid size");

    /* invalid operand */
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "mov eax, rbx", "invalid operand");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "mov eax, xmm0", "invalid operand");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "mov eax, ebx, ecx", "invalid operand");
    assert_asm_error(MODE_LONG_COMPAT_32, 0, "add eax, ebx, ecx", "invalid operand");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "mov eax, [rax*3]", "invalid operand");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "mov eax, 1/0", "invalid operand");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "mov eax, \"123456789\"", "invalid operand");
    assert_asm_error(MODE_LONG_COMPAT_64, 0, "mov eax, eac", "invalid operand");
}

static void test_interactive_prompt_and_variant_patching(void) {
    char tmpl[] = "/tmp/lhiew-asm-test-XXXXXX";
    int fd = mkstemp(tmpl);
    ASSERT(fd >= 0);
    uint8_t initial[16];
    memset(initial, 0xcc, sizeof(initial));
    ASSERT_EQ(write(fd, initial, sizeof(initial)), (ssize_t)sizeof(initial));
    close(fd);

    char backup[sizeof(tmpl) + 8];
    snprintf(backup, sizeof(backup), "%s.backup", tmpl);

    RESET_GLOBAL_CFG();
    init_editor(24, 80);
    ASSERT(open_file(tmpl));
    global_cfg.architecture = ARCH_X86;
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_64;
    global_cfg.mode = DISASSEMBLER_MODE;
    global_cfg.cur_byte = 0;

    assembler_open_prompt();
    ASSERT_EQ(global_cfg.asm_prompt, 1);

    /* Type "nop", press F4 to enable variant selection, Down twice to pick 3-byte NOP. */
    assembler_keypress('n');
    assembler_keypress('o');
    assembler_keypress('p');
    ASSERT_STR_EQ(global_cfg.asm_input, "nop");

    assembler_keypress(F4_KEY);
    ASSERT_EQ(global_cfg.asm_choose_variant, 1);
    assembler_keypress(ARROW_DOWN);
    assembler_keypress(ARROW_DOWN);
    ASSERT_EQ(global_cfg.asm_variant_choice, 2u);

    /* Draw prompt to ensure append_buffer rendering works without issues. */
    append_buffer ab = ABUF_INIT;
    assembler_draw_prompt(&ab);
    ASSERT(ab.len > 0);
    ASSERT(strstr(ab.buffer, "0f 1f 00") != NULL);
    free_append_buffer(&ab);

    /* Commit with Enter: stages 3-byte NOP (0f 1f 00) and advances cur_byte to 3. */
    assembler_keypress('\r');
    ASSERT_EQ(global_cfg.asm_prompt, 0);
    ASSERT_EQ(global_cfg.editing, 1);
    ASSERT_EQ(global_cfg.cur_byte, 3u);
    ASSERT_EQ(file_byte(0), 0x0f);
    ASSERT_EQ(file_byte(1), 0x1f);
    ASSERT_EQ(file_byte(2), 0x00);
    ASSERT_EQ(file_byte(3), 0xcc);

    /* Save and verify on disk. */
    ASSERT(hex_edit_save());
    hex_edit_cancel();
    ASSERT_EQ(global_cfg.editing, 0);

    FILE *check = fopen(tmpl, "rb");
    ASSERT(check != NULL);
    uint8_t on_disk[16] = {0};
    ASSERT_EQ(fread(on_disk, 1, sizeof(on_disk), check), sizeof(on_disk));
    fclose(check);
    ASSERT_EQ(on_disk[0], 0x0f);
    ASSERT_EQ(on_disk[1], 0x1f);
    ASSERT_EQ(on_disk[2], 0x00);
    ASSERT_EQ(on_disk[3], 0xcc);

    if (global_cfg.fp) {
        fclose(global_cfg.fp);
        global_cfg.fp = NULL;
    }
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    free_disassembler_buffer();
    unlink(tmpl);
    unlink(backup);
}

int main(void) {
    printf("test_assembler:\n");
    RUN_TEST(test_x86_16_encodings);
    RUN_TEST(test_x86_32_encodings);
    RUN_TEST(test_x86_64_encodings);
    RUN_TEST(test_avx_and_sse_encodings);
    RUN_TEST(test_pc_relative_branches_and_jmps);
    RUN_TEST(test_bookmarks_and_symbols);
    RUN_TEST(test_nop_and_instruction_variants);
    RUN_TEST(test_hiew_sizes_and_local_addresses);
    RUN_TEST(test_addresses_in_64_bit_code);
    RUN_TEST(test_error_messages);
    RUN_TEST(test_interactive_prompt_and_variant_patching);
    TEST_REPORT();
}
