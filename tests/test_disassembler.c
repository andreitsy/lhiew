#include "lhiew/types.h"
#include "test_harness.h"
#include "test_bytes.h"
#include "lhiew/append_buffer.h"
#include "lhiew/disassembler.h"
#include "lhiew/editor.h"
#include "lhiew/architecture.h"
#include "lhiew/render.h"

static void setup_with_bytes(const uint8_t *data, size_t len) {
    RESET_GLOBAL_CFG();
    view_bytes(data, len);
    global_cfg.cur_screencols = 80;
    global_cfg.screencols = 80;
    global_cfg.screenrows = 10;
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_64;
    global_cfg.disassembler_buffer = calloc(global_cfg.screenrows, sizeof(disassemblerRow));
}

static void teardown(void) {
    free_disassembler_buffer();
}

static void test_disassemble_nops(void) {
    /* 0x90 = NOP in x86 */
    uint8_t nops[16];
    memset(nops, 0x90, sizeof(nops));
    setup_with_bytes(nops, sizeof(nops));

    int ret = disassemble_block(0);
    ASSERT_EQ(ret, EXIT_SUCCESS);

    /* First row should start at byte 0 */
    ASSERT_EQ(global_cfg.disassembler_buffer[0].start_byte, (size_t)0);
    /* NOP is 1 byte */
    ASSERT_EQ(global_cfg.disassembler_buffer[0].end_byte, (size_t)1);
    /* The disassembled string should contain "nop" */
    ASSERT(strstr(global_cfg.disassembler_buffer[0].diss_str, "nop") != NULL);

    teardown();
}

static int keep_row(const disassemblerRow *row, void *context) {
    *(disassemblerRow *)context = *row;
    return 0;
}

static void test_instruction_spans_two_windows(void) {
    /* movabs $0x1122334455667788, %rax: the longest common form, 10 bytes. */
    const uint8_t code[] = {0x48, 0xb8, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11};
    const size_t window = 64 * 1024;
    static uint8_t bytes[2 * 64 * 1024];
    for (size_t before = 1; before < sizeof(code); ++before) {
        disassemblerRow row = {0};
        memset(bytes, 0x90, sizeof(bytes));
        memcpy(bytes + window - before, code, sizeof(code));
        setup_with_bytes(bytes, sizeof(bytes));
        disassemble_from(window - before, keep_row, &row);
        teardown();
        ASSERT_EQ(row.start_byte, window - before);
        ASSERT_EQ(row.end_byte, window - before + sizeof(code));
        ASSERT(strstr(row.diss_str, "0x1122334455667788") != NULL);
    }
}

static void test_disassemble_fills_rows(void) {
    /* Fill with NOPs — should get screenrows entries */
    uint8_t nops[64];
    memset(nops, 0x90, sizeof(nops));
    setup_with_bytes(nops, sizeof(nops));

    disassemble_block(0);

    for (size_t i = 0; i < global_cfg.screenrows; i++) {
        ASSERT_EQ(global_cfg.disassembler_buffer[i].start_byte, i);
        ASSERT_EQ(global_cfg.disassembler_buffer[i].end_byte, i + 1);
    }

    teardown();
}

static void test_disassemble_32bit_mode(void) {
    uint8_t nops[16];
    memset(nops, 0x90, sizeof(nops));
    setup_with_bytes(nops, sizeof(nops));
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_32;

    int ret = disassemble_block(0);
    ASSERT_EQ(ret, EXIT_SUCCESS);
    ASSERT(strstr(global_cfg.disassembler_buffer[0].diss_str, "nop") != NULL);

    teardown();
}

static void test_disassemble_16bit_mode(void) {
    uint8_t nops[16];
    memset(nops, 0x90, sizeof(nops));
    setup_with_bytes(nops, sizeof(nops));
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_16;

    int ret = disassemble_block(0);
    ASSERT_EQ(ret, EXIT_SUCCESS);
    ASSERT(strstr(global_cfg.disassembler_buffer[0].diss_str, "nop") != NULL);

    teardown();
}

static void test_disassemble_real_mode(void) {
    uint8_t nops[16];
    memset(nops, 0x90, sizeof(nops));
    setup_with_bytes(nops, sizeof(nops));
    global_cfg.disassembler_mode = REAL;

    int ret = disassemble_block(0);
    ASSERT_EQ(ret, EXIT_SUCCESS);
    ASSERT(strstr(global_cfg.disassembler_buffer[0].diss_str, "nop") != NULL);

    teardown();
}

static void test_disassemble_ret_instruction(void) {
    /* 0xC3 = RET in x86 */
    uint8_t code[16];
    memset(code, 0xC3, sizeof(code));
    setup_with_bytes(code, sizeof(code));

    disassemble_block(0);

    ASSERT(strstr(global_cfg.disassembler_buffer[0].diss_str, "ret") != NULL);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].end_byte, (size_t)1);

    teardown();
}

static void test_disassemble_from_offset(void) {
    /* NOPs followed by RET */
    uint8_t code[16];
    memset(code, 0x90, sizeof(code));
    code[5] = 0xC3;
    setup_with_bytes(code, sizeof(code));

    disassemble_block(5);

    ASSERT_EQ(global_cfg.disassembler_buffer[0].start_byte, (size_t)0);
    ASSERT_EQ(global_cfg.disassembler_buffer[5].start_byte, (size_t)5);
    ASSERT(strstr(global_cfg.disassembler_buffer[5].diss_str, "ret") != NULL);

    teardown();
}

static void test_disassemble_one_row_with_lookback(void) {
    uint8_t code[300];
    memset(code, 0x90, sizeof(code));
    code[200] = 0xC3;
    setup_with_bytes(code, sizeof(code));
    global_cfg.screenrows = 1;

    ASSERT_EQ(disassemble_block(200), EXIT_SUCCESS);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].start_byte, (size_t)200);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].end_byte, (size_t)201);
    ASSERT(strstr(global_cfg.disassembler_buffer[0].diss_str, "ret") != NULL);

    teardown();
}

static void test_disassemble_clears_rows_at_end_of_file(void) {
    uint8_t code[16];
    memset(code, 0x90, sizeof(code));
    setup_with_bytes(code, sizeof(code));

    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
    ASSERT_EQ(disassemble_block(sizeof(code) - 1), EXIT_SUCCESS);
    size_t selected = global_cfg.screenrows / 2;
    ASSERT_EQ(global_cfg.disassembler_buffer[selected].start_byte, sizeof(code) - 1);
    ASSERT_EQ(global_cfg.disassembler_buffer[selected].end_byte, sizeof(code));
    for (size_t i = selected + 1; i < global_cfg.screenrows; ++i) {
        ASSERT_EQ(global_cfg.disassembler_buffer[i].start_byte, (size_t)0);
        ASSERT_EQ(global_cfg.disassembler_buffer[i].end_byte, (size_t)0);
        ASSERT_STR_EQ(global_cfg.disassembler_buffer[i].diss_str, "");
    }

    ASSERT_EQ(disassemble_block(sizeof(code)), EXIT_SUCCESS);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].end_byte, (size_t)0);
    ASSERT_STR_EQ(global_cfg.disassembler_buffer[0].diss_str, "");
    ASSERT_EQ(disassemble_block(SIZE_MAX), EXIT_SUCCESS);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].end_byte, (size_t)0);

    teardown();
}

static void test_disassemble_cursor_inside_instruction_after_resize(void) {
    const uint8_t code[] = {0x48, 0x89, 0xD8, 0x90, 0xC3};
    setup_with_bytes(code, sizeof(code));
    global_cfg.screenrows = 1;

    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].end_byte, (size_t)3);
    /* Rows beyond the former viewport are initialized when it grows. */
    global_cfg.screenrows = 10;
    ASSERT_EQ(disassemble_block(2), EXIT_SUCCESS);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].start_byte, (size_t)0);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].end_byte, (size_t)3);
    ASSERT(strstr(global_cfg.disassembler_buffer[0].diss_str, "mov") != NULL);
    ASSERT_EQ(global_cfg.disassembler_buffer[1].start_byte, (size_t)3);
    ASSERT_EQ(global_cfg.disassembler_buffer[2].start_byte, (size_t)4);
    ASSERT_EQ(global_cfg.disassembler_buffer[3].end_byte, (size_t)0);

    teardown();
}

static void test_disassemble_centers_selection_across_redraws_and_resize(void) {
    /* Repeated 10-byte movabs instructions require more than 128 bytes of
       preceding context in tall windows. Immediate bytes are also valid NOPs. */
    uint8_t code[1000];
    memset(code, 0x90, sizeof(code));
    for (size_t i = 0; i < sizeof(code); i += 10) {
        code[i] = 0x48;
        code[i + 1] = 0xB8;
    }
    setup_with_bytes(code, sizeof(code));
    global_cfg.mode = DISASSEMBLER_MODE;
    global_cfg.cur_byte = 603;
    const size_t heights[] = {12, 62, 5, 24};
    for (size_t h = 0; h < sizeof(heights) / sizeof(heights[0]); ++h) {
        editor_resize(heights[h], 80);
        for (size_t redraw = 0; redraw < 3; ++redraw) {
            ASSERT_EQ(disassemble_block(global_cfg.cur_byte), EXIT_SUCCESS);
            ASSERT_EQ(global_cfg.cur_byte, (size_t)603);
            size_t middle = global_cfg.screenrows / 2;
            for (size_t row = 0; row < global_cfg.screenrows; ++row) {
                const disassemblerRow *instruction = &global_cfg.disassembler_buffer[row];
                ASSERT_EQ(instruction->start_byte, 600 - middle * 10 + row * 10);
                ASSERT_EQ(instruction->end_byte, instruction->start_byte + 10);
                ASSERT(strstr(instruction->diss_str, "mov") != NULL);
            }
        }
    }
    teardown();
}

static void test_disassemble_centers_near_start_and_with_invalid_bytes(void) {
    uint8_t code[64];
    memset(code, 0x06, sizeof(code)); /* Invalid in 64-bit mode. */
    setup_with_bytes(code, sizeof(code));
    ASSERT_EQ(disassemble_block(2), EXIT_SUCCESS);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].start_byte, (size_t)0);
    ASSERT_EQ(global_cfg.disassembler_buffer[2].start_byte, (size_t)2);

    ASSERT_EQ(disassemble_block(30), EXIT_SUCCESS);
    for (size_t row = 0; row < global_cfg.screenrows; ++row) {
        ASSERT_EQ(global_cfg.disassembler_buffer[row].start_byte, 25 + row);
        ASSERT_EQ(global_cfg.disassembler_buffer[row].end_byte, 26 + row);
        ASSERT_STR_EQ(global_cfg.disassembler_buffer[row].diss_str, "db 06");
    }
    teardown();
}

static void test_disassemble_invalid_and_truncated_bytes(void) {
    const uint8_t code[] = {0x06, 0x90, 0xE8};
    setup_with_bytes(code, sizeof(code));

    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].start_byte, (size_t)0);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].end_byte, (size_t)1);
    ASSERT_STR_EQ(global_cfg.disassembler_buffer[0].diss_str, "db 06");
    ASSERT(strstr(global_cfg.disassembler_buffer[1].diss_str, "nop") != NULL);
    ASSERT_EQ(global_cfg.disassembler_buffer[2].start_byte, (size_t)2);
    ASSERT_EQ(global_cfg.disassembler_buffer[2].end_byte, (size_t)3);
    ASSERT_STR_EQ(global_cfg.disassembler_buffer[2].diss_str, "db E8");
    ASSERT_EQ(global_cfg.disassembler_buffer[3].end_byte, (size_t)0);

    teardown();
}

static void test_disassemble_tall_window(void) {
    const uint8_t code[] = {0x90, 0xC3};
    setup_with_bytes(code, sizeof(code));
    free_disassembler_buffer();
    global_cfg.screenrows = 65535;
    global_cfg.disassembler_buffer = calloc(global_cfg.screenrows, sizeof(disassemblerRow));
    ASSERT_NE(global_cfg.disassembler_buffer, NULL);

    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].end_byte, (size_t)1);
    ASSERT_EQ(global_cfg.disassembler_buffer[1].end_byte, (size_t)2);
    for (size_t i = 2; i < global_cfg.screenrows; ++i) {
        ASSERT_EQ(global_cfg.disassembler_buffer[i].end_byte, (size_t)0);
        ASSERT_STR_EQ(global_cfg.disassembler_buffer[i].diss_str, "");
    }

    teardown();
}

static void test_disassemble_empty_or_unreadable_file(void) {
    setup_with_bytes(NULL, 0);
    global_cfg.disassembler_buffer[0].end_byte = 1;
    strcpy(global_cfg.disassembler_buffer[0].diss_str, "stale instruction");

    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].end_byte, (size_t)0);
    ASSERT_STR_EQ(global_cfg.disassembler_buffer[0].diss_str, "");
    ASSERT(!file_report_error());
    /* The file lost its bytes after it was opened: none may pass for code. */
    global_cfg.num_bytes = 2;
    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
    ASSERT_STR_EQ(global_cfg.disassembler_buffer[0].diss_str, "db 00");
    ASSERT_STR_EQ(global_cfg.disassembler_buffer[1].diss_str, "db 00");
    ASSERT_EQ(global_cfg.disassembler_buffer[2].end_byte, (size_t)0);
    ASSERT(file_report_error());

    teardown();
}

static void test_disassemble_without_visible_rows_or_buffer(void) {
    const uint8_t code[] = {0x90};
    setup_with_bytes(code, sizeof(code));
    global_cfg.screenrows = 0;
    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
    free_disassembler_buffer();
    global_cfg.screenrows = 10;
    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);

    teardown();
}

static void test_free_disassembler_buffer_null_safe(void) {
    RESET_GLOBAL_CFG();
    global_cfg.disassembler_buffer = NULL;
    /* free(NULL) is safe per C standard */
    free_disassembler_buffer();
    ASSERT_EQ(global_cfg.disassembler_buffer, NULL);
}

static void test_disassemble_respects_nested_section_mapping(void) {
    /* ELF32 segment maps the whole image at 0x10000. Its six-byte code section
       maps offset 0x100 at 0x5000 instead. The E8 just before that section must
       not consume its bytes, even when rendering forward from the segment. */
    uint8_t file[272] = {
        [0] = 0x7f, [1] = 'E', [2] = 'L', [3] = 'F',
        [4] = 1, [5] = 1, [6] = 1,
        [16] = 2, [18] = 3, [20] = 1,
        [24] = 250, [26] = 1, [28] = 52, [32] = 96,
        [40] = 52, [42] = 32, [44] = 1, [46] = 40, [48] = 2,
        [52] = 1, [62] = 1, [68] = 16, [69] = 1,
        [72] = 16, [73] = 1, [76] = 5,
        [140] = 1, [144] = 6, [149] = 0x50, [153] = 1, [156] = 6,
        [250] = 0x90, [251] = 0x90, [252] = 0x90,
        [253] = 0x90, [254] = 0x90, [255] = 0xe8,
        [256] = 0xe8, [261] = 0xc3,
    };
    for (int manual = 0; manual < 2; ++manual) {
        if (manual)
            file[18] = 0xff; /* Unknown CPU, but the mapping is still valid. */
        setup_with_bytes(file, sizeof(file));
        architecture_detect_file();
        if (manual) {
            ASSERT_EQ(global_cfg.architecture, ARCH_UNKNOWN);
            for (size_t i = 1; i < architecture_profile_count(); ++i) {
                const architectureSpec *spec = &architecture_profile(i)->spec;
                if (spec->id == ARCH_X86 && spec->x86_mode == MODE_LONG_COMPAT_32) {
                    architecture_select(i);
                    break;
                }
            }
        }
        ASSERT_EQ(disassemble_block(254), EXIT_SUCCESS);
        ASSERT_EQ(global_cfg.disassembler_buffer[6].start_byte, (size_t)255);
        ASSERT_STR_EQ(global_cfg.disassembler_buffer[6].diss_str, "db E8");
        ASSERT_EQ(global_cfg.disassembler_buffer[7].start_byte, (size_t)256);
        ASSERT_EQ(global_cfg.disassembler_buffer[7].end_byte, (size_t)261);
        ASSERT(strstr(global_cfg.disassembler_buffer[7].diss_str, "5005") != NULL);
        ASSERT_STR_EQ(global_cfg.disassembler_buffer[8].diss_str, "ret");
        teardown();
    }
}

static void test_disassemble_intel_vs_att_syntax(void) {
    /* mov eax, 0x3c (Intel) / mov $0x3C, %eax (AT&T) */
    const uint8_t code[] = {0xb8, 0x3c, 0x00, 0x00, 0x00, 0xc3};
    setup_with_bytes(code, sizeof(code));

    ASSERT_EQ(global_cfg.intel_syntax, 0);
    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
    ASSERT(strstr(global_cfg.disassembler_buffer[0].diss_str, "%eax") != NULL);
    ASSERT(strstr(global_cfg.disassembler_buffer[0].diss_str, "$0x3C") != NULL);

    disassembler_toggle_syntax();
    ASSERT_EQ(global_cfg.intel_syntax, 1);
    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
    ASSERT(strstr(global_cfg.disassembler_buffer[0].diss_str, "eax") != NULL);
    ASSERT(strstr(global_cfg.disassembler_buffer[0].diss_str, "%eax") == NULL);
    ASSERT(strstr(global_cfg.disassembler_buffer[0].diss_str, "$") == NULL);

    disassembler_toggle_syntax();
    ASSERT_EQ(global_cfg.intel_syntax, 0);
    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
    ASSERT(strstr(global_cfg.disassembler_buffer[0].diss_str, "%eax") != NULL);

    teardown();
}

static void test_disassemble_forced_resync(void) {
    /* 10-byte movabs $0x9090909090909090, %rax followed by ret */
    const uint8_t code[] = {0x48, 0xb8, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xc3};
    setup_with_bytes(code, sizeof(code));

    /* Without resync, cur_byte = 2 sits inside the 0..10 movabs instruction. */
    ASSERT_EQ(disassemble_block(2), EXIT_SUCCESS);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].start_byte, (size_t)0);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].end_byte, (size_t)10);

    /* Forced resync at offset 2 anchors decoding cleanly at byte 2 (nop). */
    disassembler_force_resync(2);
    ASSERT_EQ(global_cfg.disasm_sync_active, 1);
    ASSERT_EQ(global_cfg.disasm_sync_offset, (size_t)2);
    ASSERT_EQ(disassemble_block(2), EXIT_SUCCESS);
    size_t row = 0;
    while (row < global_cfg.screenrows &&
           !(global_cfg.disassembler_buffer[row].start_byte <= 2 &&
             2 < global_cfg.disassembler_buffer[row].end_byte))
        ++row;
    ASSERT(row < global_cfg.screenrows);
    ASSERT_EQ(global_cfg.disassembler_buffer[row].start_byte, (size_t)2);
    ASSERT_EQ(global_cfg.disassembler_buffer[row].end_byte, (size_t)3);
    ASSERT(strstr(global_cfg.disassembler_buffer[row].diss_str, "nop") != NULL);

    /* Navigating away clears the forced resync anchor. */
    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
    ASSERT_EQ(global_cfg.disasm_sync_active, 0);

    teardown();
}

static void test_disassemble_pack_nops_and_int3(void) {
    uint8_t code[27];
    memset(code, 0x90, 16);        /* 0..16: 16 NOPs */
    memset(code + 16, 0xCC, 8);    /* 16..24: 8 INT3s */
    code[24] = 0xC3;               /* 24..25: ret */
    code[25] = 0x90;               /* 25..26: single nop */
    code[26] = 0xCC;               /* 26..27: single int3 */
    setup_with_bytes(code, sizeof(code));
    global_cfg.pack_nops = 1;
    global_cfg.pack_int3 = 1;

    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].start_byte, (size_t)0);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].end_byte, (size_t)16);
    ASSERT_STR_EQ(global_cfg.disassembler_buffer[0].diss_str, "nop (x16)");

    ASSERT_EQ(global_cfg.disassembler_buffer[1].start_byte, (size_t)16);
    ASSERT_EQ(global_cfg.disassembler_buffer[1].end_byte, (size_t)24);
    ASSERT_STR_EQ(global_cfg.disassembler_buffer[1].diss_str, "int3 (x8)");

    ASSERT_EQ(global_cfg.disassembler_buffer[2].start_byte, (size_t)24);
    ASSERT_EQ(global_cfg.disassembler_buffer[2].end_byte, (size_t)25);
    ASSERT(strstr(global_cfg.disassembler_buffer[2].diss_str, "ret") != NULL);

    /* Single NOP / INT3 are not collapsed with (x1). */
    ASSERT_EQ(global_cfg.disassembler_buffer[3].start_byte, (size_t)25);
    ASSERT_EQ(global_cfg.disassembler_buffer[3].end_byte, (size_t)26);
    ASSERT_STR_EQ(global_cfg.disassembler_buffer[3].diss_str, "nop");

    ASSERT_EQ(global_cfg.disassembler_buffer[4].start_byte, (size_t)26);
    ASSERT_EQ(global_cfg.disassembler_buffer[4].end_byte, (size_t)27);
    ASSERT_STR_EQ(global_cfg.disassembler_buffer[4].diss_str, "int3");

    teardown();
}

static void test_disassemble_direct_branch_x86_and_jump_stack(void) {
    /* 0x00: e8 07 00 00 00  call +7 -> target 0x0c (valid)
       0x05: eb 06           jmp +6  -> target 0x0d (valid)
       0x07: e9 00 10 00 00  jmp +0x1000 -> out of file (no target)
       0x0c: 90              nop
       0x0d: c3              ret */
    const uint8_t code[] = {
        0xe8, 0x07, 0x00, 0x00, 0x00,
        0xeb, 0x06,
        0xe9, 0x00, 0x10, 0x00, 0x00,
        0x90,
        0xc3,
    };
    setup_with_bytes(code, sizeof(code));
    global_cfg.mode = DISASSEMBLER_MODE;
    global_cfg.cur_byte = 0;

    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].has_branch_target, 1);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].branch_target, (size_t)0x0c);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].jump_key, '1');

    ASSERT_EQ(global_cfg.disassembler_buffer[1].has_branch_target, 1);
    ASSERT_EQ(global_cfg.disassembler_buffer[1].branch_target, (size_t)0x0d);
    ASSERT_EQ(global_cfg.disassembler_buffer[1].jump_key, '2');

    /* Out-of-file jump has no target or jump key. */
    ASSERT_EQ(global_cfg.disassembler_buffer[2].has_branch_target, 0);
    ASSERT_EQ(global_cfg.disassembler_buffer[2].jump_key, '\0');

    /* Rendering shows [1] only when cursor != NO_CURSOR. */
    append_buffer ab_ui = ABUF_INIT;
    draw_instruction(&ab_ui, &global_cfg.disassembler_buffer[0], 0);
    append_to_buffer(&ab_ui, "", 1);
    ASSERT(ab_ui.buffer != NULL && strstr(ab_ui.buffer, " [1]") != NULL);
    free_append_buffer(&ab_ui);

    append_buffer ab_cli = ABUF_INIT;
    draw_instruction(&ab_cli, &global_cfg.disassembler_buffer[0], NO_CURSOR);
    append_to_buffer(&ab_cli, "", 1);
    ASSERT(ab_cli.buffer != NULL && strstr(ab_cli.buffer, "[1]") == NULL);
    free_append_buffer(&ab_cli);

    /* One-touch follow and undo stack. */
    ASSERT(disassembler_jump_follow('1'));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x0c);
    ASSERT_EQ(global_cfg.jump_stack_count, (size_t)1);

    ASSERT(disassembler_jump_back());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);
    ASSERT_EQ(global_cfg.jump_stack_count, (size_t)0);
    ASSERT(!disassembler_jump_back());

    teardown();
}

static void test_disassemble_direct_branch_arm_aarch64_riscv(void) {
    /* AArch64: 0x00: bl +8 (0x94000002), 0x04: nop (0xd503201f), 0x08: ret (0xd65f03c0) */
    const uint8_t aarch64_code[] = {
        0x02, 0x00, 0x00, 0x94,
        0x1f, 0x20, 0x03, 0xd5,
        0xc0, 0x03, 0x5f, 0xd6,
    };
    setup_with_bytes(aarch64_code, sizeof(aarch64_code));
    global_cfg.architecture = ARCH_AARCH64;
    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].has_branch_target, 1);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].branch_target, (size_t)8);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].jump_key, '1');
    teardown();

    /* ARM LE: 0x00: b +8 (0xea000000 -> PC+8 = 8), 0x04: nop, 0x08: nop */
    const uint8_t arm_code[] = {
        0x00, 0x00, 0x00, 0xea,
        0x00, 0xf0, 0x20, 0xe3,
        0x00, 0xf0, 0x20, 0xe3,
    };
    setup_with_bytes(arm_code, sizeof(arm_code));
    global_cfg.architecture = ARCH_ARM;
    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].has_branch_target, 1);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].branch_target, (size_t)8);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].jump_key, '1');
    teardown();

    /* RISC-V64: 0x00: jal x0, +8 (0x0080006f), 0x04: nop (0x00000013), 0x08: ret (0x00008067) */
    const uint8_t riscv_code[] = {
        0x6f, 0x00, 0x80, 0x00,
        0x13, 0x00, 0x00, 0x00,
        0x67, 0x80, 0x00, 0x00,
    };
    setup_with_bytes(riscv_code, sizeof(riscv_code));
    global_cfg.architecture = ARCH_RISCV64;
    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].has_branch_target, 1);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].branch_target, (size_t)8);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].jump_key, '1');
    /* ret (jalr x0, x1, 0) is indirect, must not get a direct branch target. */
    ASSERT_EQ(global_cfg.disassembler_buffer[2].has_branch_target, 0);
    teardown();
}

int main(void) {
    printf("test_disassembler:\n");
    RUN_TEST(test_disassemble_nops);
    RUN_TEST(test_instruction_spans_two_windows);
    RUN_TEST(test_disassemble_fills_rows);
    RUN_TEST(test_disassemble_32bit_mode);
    RUN_TEST(test_disassemble_16bit_mode);
    RUN_TEST(test_disassemble_real_mode);
    RUN_TEST(test_disassemble_ret_instruction);
    RUN_TEST(test_disassemble_from_offset);
    RUN_TEST(test_disassemble_one_row_with_lookback);
    RUN_TEST(test_disassemble_clears_rows_at_end_of_file);
    RUN_TEST(test_disassemble_cursor_inside_instruction_after_resize);
    RUN_TEST(test_disassemble_centers_selection_across_redraws_and_resize);
    RUN_TEST(test_disassemble_centers_near_start_and_with_invalid_bytes);
    RUN_TEST(test_disassemble_invalid_and_truncated_bytes);
    RUN_TEST(test_disassemble_tall_window);
    RUN_TEST(test_disassemble_empty_or_unreadable_file);
    RUN_TEST(test_disassemble_without_visible_rows_or_buffer);
    RUN_TEST(test_free_disassembler_buffer_null_safe);
    RUN_TEST(test_disassemble_respects_nested_section_mapping);
    RUN_TEST(test_disassemble_intel_vs_att_syntax);
    RUN_TEST(test_disassemble_forced_resync);
    RUN_TEST(test_disassemble_pack_nops_and_int3);
    RUN_TEST(test_disassemble_direct_branch_x86_and_jump_stack);
    RUN_TEST(test_disassemble_direct_branch_arm_aarch64_riscv);
    TEST_REPORT();
}
