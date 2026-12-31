#include "lhiew/types.h"
#include "test_harness.h"
#include "lhiew/analysis.h"
#include "test_bytes.h"
#include "lhiew/append_buffer.h"
#include "lhiew/disassembler.h"
#include "lhiew/editor.h"
#include "lhiew/executable.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"
#include "lhiew/input.h"
#include "lhiew/names.h"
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

static int copy_first_row(const disassemblerRow *row, void *context) {
    *(disassemblerRow *)context = *row;
    return 0;
}

/* Per the Intel SDM, only a 16-bit operand size cuts a branch target, to 16 bits.
   The operand size is 16 bits in 16-bit code, 66h switches it between 16 and 32
   bits, and 64-bit code always uses 64. The address size, 67h, does not matter. */
static void test_branch_targets_ignore_the_address_size(void) {
    static const struct {
        disassemblerMode mode;
        size_t offset;
        uint8_t code[8];
        size_t size;
        const char *text;
    } cases[] = {
        {MODE_LONG_COMPAT_32, 0x12300, {0x67, 0xe8, 0x10}, 6, "call 0x00012316"},
        {MODE_LONG_COMPAT_32, 0x12300, {0x67, 0xe9, 0x10}, 6, "jmp 0x00012316"},
        {MODE_LONG_COMPAT_32, 0x12300, {0x67, 0x0f, 0x85, 0x10}, 7, "jnz 0x00012317"},
        {MODE_LONG_COMPAT_32, 0x12300, {0x67, 0x75, 0x4a}, 3, "jnz 0x0001234D"},
        {MODE_LONG_COMPAT_32, 0x12300, {0x67, 0xe2, 0xf0}, 3, "loop 0x000122F3"},
        {MODE_LONG_COMPAT_32, 0x12300, {0x67, 0xe3, 0x05}, 3, "jcxz 0x00012308"},
        {MODE_LONG_COMPAT_32, 0x12300, {0xe8, 0x10}, 5, "call 0x00012315"},
        {MODE_LONG_COMPAT_32, 0x12300, {0x66, 0xe9, 0x10}, 4, "jmp 0x00002314"},
        {MODE_LONG_COMPAT_32, 0x12300, {0x66, 0x67, 0xe9, 0x10}, 5, "jmp 0x00002315"},
        /* The 32-bit instruction pointer wraps at 4 GiB. */
        {MODE_LONG_COMPAT_32, 0x20, {0x67, 0xeb, 0xa0}, 3, "jmp 0xFFFFFFC3"},
        {MODE_LONG_COMPAT_32, 0x20, {0xeb, 0xa0}, 2, "jmp 0xFFFFFFC2"},
        {MODE_LONG_COMPAT_64, 0x12300, {0x67, 0xe8, 0x10}, 6, "call 0x0000000000012316"},
        {MODE_LONG_COMPAT_64, 0x20, {0x67, 0xeb, 0xa0}, 3, "jmp 0xFFFFFFFFFFFFFFC3"},
        {MODE_LONG_COMPAT_64, 0x20, {0x67, 0xe3, 0xa0}, 3, "jecxz 0xFFFFFFFFFFFFFFC3"},
        {MODE_LONG_COMPAT_64, 0x20, {0xeb, 0xa0}, 2, "jmp 0xFFFFFFFFFFFFFFC2"},
        {REAL, 0x12300, {0x66, 0xe8, 0x10}, 6, "call 0x00012316"},
        {REAL, 0x300, {0x66, 0xe8, 0x10}, 6, "call 0x0316"},
        {REAL, 0x300, {0xe8, 0x10}, 3, "call 0x0313"},
        {REAL, 0x300, {0x67, 0xe8, 0x10}, 4, "call 0x0314"},
        {MODE_LONG_COMPAT_16, 0x12300, {0x66, 0x0f, 0x84, 0x10}, 7, "jz 0x00012317"},
        {MODE_LONG_COMPAT_16, 0x300, {0x74, 0x10}, 2, "jz 0x0312"},
        {MODE_LONG_COMPAT_16, 0x20, {0x67, 0xeb, 0xa0}, 3, "jmp 0xFFC3"},
        /* The exception: no operand size cuts the fallback address of XBEGIN. */
        {MODE_LONG_COMPAT_16, 0x12300, {0xc7, 0xf8, 0x10}, 4, "xbegin 0x00012314"},
        {MODE_LONG_COMPAT_16, 0x12300, {0x67, 0xc7, 0xf8, 0x10}, 5, "xbegin 0x00012315"},
        /* An address in memory does have the address size. */
        {MODE_LONG_COMPAT_32, 0x12300, {0x67, 0xa1, 0x34, 0x12}, 4, "mov 0x1234, %eax"},
        {MODE_LONG_COMPAT_32, 0x12300, {0xa1, 0x34, 0x12}, 5, "mov 0x00001234, %eax"},
    };
    static uint8_t file[0x12340];
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        memset(file, 0x90, sizeof(file));
        memcpy(file + cases[i].offset, cases[i].code, cases[i].size);
        setup_with_bytes(file, sizeof(file));
        global_cfg.disassembler_mode = cases[i].mode;
        disassemblerRow row = {0};
        disassemble_from(cases[i].offset, copy_first_row, &row);
        ASSERT_EQ(row.start_byte, cases[i].offset);
        ASSERT_STR_EQ(row.diss_str, cases[i].text);
        ASSERT_EQ(row.end_byte, cases[i].offset + cases[i].size);
        teardown();
    }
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

static void test_jump_table_sets_the_keys(void) {
    /* Forty times jmp +4, each to three rows below it. */
    uint8_t code[80];
    for (size_t i = 0; i < sizeof(code); i += 2) {
        code[i] = 0xeb;
        code[i + 1] = 0x04;
    }
    setup_with_bytes(code, sizeof(code));
    editor_resize(44, 80);
    global_cfg.mode = DISASSEMBLER_MODE;
    disassemble_block(0);
    char labels[41] = {0};
    for (size_t i = 0; i < 40; ++i)
        labels[i] = global_cfg.disassembler_buffer[i].jump_key;
    ASSERT_STR_EQ(labels, "123456789ABCDEFGHIJKLMOPQRSTUVWXYZ");

    ASSERT(!disassembler_set_jump_table("112"));
    ASSERT(!disassembler_set_jump_table(""));
    ASSERT(!disassembler_set_jump_table(NULL));
    ASSERT(disassembler_set_jump_table("Z2nA"));
    disassemble_block(0);
    memset(labels, 0, sizeof(labels));
    for (size_t i = 0; i < 40; ++i)
        labels[i] = global_cfg.disassembler_buffer[i].jump_key;
    ASSERT_STR_EQ(labels, "2NA");

    /* N labels the second branch, and Z instead of 0 returns. */
    editor_dispatch_key('N');
    ASSERT_EQ(global_cfg.cur_byte, 8u);
    ASSERT_STR_EQ(global_cfg.statusmsg, "Jumped [N] to 8 (Z/BkSp returns)");
    editor_dispatch_key('0');
    ASSERT_EQ(global_cfg.cur_byte, 8u);
    editor_dispatch_key('Z');
    ASSERT_EQ(global_cfg.cur_byte, 0u);
    disassemble_block(0);
    editor_dispatch_key('A');
    ASSERT_EQ(global_cfg.cur_byte, 10u);
    ASSERT_EQ(global_cfg.asm_prompt, 0);

    /* Without its label on screen, A assembles; other views have no labels. */
    ASSERT(disassembler_set_jump_table("0"));
    disassemble_block(10);
    editor_dispatch_key('A');
    ASSERT_EQ(global_cfg.asm_prompt, 1);
    global_cfg.asm_prompt = 0;
    editor_change_mode(HEX_MODE);
    editor_dispatch_key('0');
    ASSERT_EQ(global_cfg.cur_byte, 10u);
    ASSERT_EQ(global_cfg.jump_stack_count, 1u);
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

static void put16_le_d(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32_le_d(uint8_t *p, uint32_t v) {
    for (size_t i = 0; i < 4; ++i)
        p[i] = (uint8_t)(v >> (8 * i));
}

static void test_le_vxdcall_and_vmmcall_decoding(void) {
    /* Minimal LE executable (e_lfanew = 0x80, 1 page at datapage = 0x200). */
    const size_t datapage = 0x200;
    const size_t total = datapage + 0x100;
    uint8_t *le = calloc(total, 1);
    ASSERT_NE(le, NULL);
    memcpy(le, "MZ", 2);
    put16_le_d(le + 2, 0x80);
    put16_le_d(le + 4, 1);
    put16_le_d(le + 8, 4);
    put16_le_d(le + 20, 0);
    put16_le_d(le + 22, 0);
    put32_le_d(le + 60, 0x80);
    /* Put CD 20 00 00 01 00 inside the DOS MZ stub at 0x40 to verify MZ keeps int $0x20. */
    const uint8_t stub_int20[] = {0xCD, 0x20, 0x00, 0x00, 0x01, 0x00};
    memcpy(le + 0x40, stub_int20, sizeof(stub_int20));

    uint8_t *h = le + 0x80;
    memcpy(h, "LE", 2);
    put16_le_d(h + 8, 2);      /* 386 */
    put32_le_d(h + 0x14, 1);   /* 1 page */
    put32_le_d(h + 0x18, 1);   /* start_obj = 1 */
    put32_le_d(h + 0x1c, 0);   /* eip = 0 */
    put32_le_d(h + 0x28, 4096);
    put32_le_d(h + 0x2c, 0x100); /* last_page_size */
    put32_le_d(h + 0x40, 0xb0);
    put32_le_d(h + 0x44, 1);
    put32_le_d(h + 0x48, 0xc8);
    put32_le_d(h + 0x80, (uint32_t)datapage);
    put32_le_d(h + 0xb0, 0x50); /* virtual_size = 0x50 */
    put32_le_d(h + 0xb4, 0x10000);
    put32_le_d(h + 0xb8, 0x2005);
    put32_le_d(h + 0xbc, 1);
    put32_le_d(h + 0xc0, 1);
    h[0xca] = 1; /* LE page 1 */

    const uint8_t vxd_code[] = {
        0xCD, 0x20, 0x00, 0x00, 0x01, 0x00, /* VMMcall Get_VMM_Version */
        0xCD, 0x20, 0x53, 0x00, 0x01, 0x00, /* VMMcall _PageAllocate */
        0xCD, 0x20, 0x55, 0x80, 0x01, 0x00, /* VMMjmp _PageFree */
        0xCD, 0x20, 0x67, 0x00, 0x40, 0x00, /* VxDcall IFSMgr.InstallFileSystemApiHook */
        0xCD, 0x20, 0x00, 0x00, 0x0A, 0x00, /* VxDcall VDD.Get_Version */
        0xCD, 0x20, 0x01, 0x00, 0x0D, 0x00, /* VxDcall VKD.Define_Hot_Key */
        0xCD, 0x20, 0x00, 0x00, 0x0C, 0x00, /* VxDcall VMD.Get_Version */
        0xCD, 0x20, 0x04, 0x00, 0x10, 0x00, /* VxDcall IOS.SendCommand */
        0xCD, 0x20, 0x99, 0x00, 0x0A, 0x00, /* VxDcall VDD.0099h */
        0xCD, 0x20, 0x01, 0x00, 0x56, 0x04, /* VxDcall 0456h.0001h */
        0xCD, 0x20, 0xFF, 0x01, 0x01, 0x00, /* VMMcall 01FFh */
        0xC3,                               /* ret */
    };
    memcpy(le + datapage, vxd_code, sizeof(vxd_code));
    /* Place a truncated 4-byte CD 20 at end of object (0x4c..0x50). */
    le[datapage + 0x4c] = 0xCD;
    le[datapage + 0x4d] = 0x20;
    le[datapage + 0x4e] = 0x00;
    le[datapage + 0x4f] = 0x00;

    setup_with_bytes(le, total);
    free_disassembler_buffer();
    global_cfg.screenrows = 32;
    global_cfg.disassembler_buffer = calloc(global_cfg.screenrows, sizeof(disassemblerRow));
    architecture_detect_file();
    ASSERT_EQ(global_cfg.architecture, ARCH_X86);
    ASSERT_EQ(global_cfg.disassembler_mode, MODE_LONG_COMPAT_32);

    ASSERT_EQ(disassemble_block(datapage), EXIT_SUCCESS);
    const char *expected[] = {
        "VMMcall Get_VMM_Version",
        "VMMcall _PageAllocate",
        "VMMjmp _PageFree",
        "VxDcall IFSMgr.InstallFileSystemApiHook",
        "VxDcall VDD.Get_Version",
        "VxDcall VKD.Define_Hot_Key",
        "VxDcall VMD.Get_Version",
        "VxDcall IOS.SendCommand",
        "VxDcall VDD.0099h",
        "VxDcall 0456h.0001h",
        "VMMcall 01FFh",
    };
    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
        const disassemblerRow *row = &row_at(datapage)[i];
        ASSERT_EQ(row->start_byte, datapage + i * 6);
        ASSERT_EQ(row->end_byte, datapage + (i + 1) * 6);
        ASSERT_STR_EQ(row->diss_str, expected[i]);
    }
    ASSERT_EQ(row_at(datapage)[11].start_byte, datapage + 66);
    ASSERT_EQ(row_at(datapage)[11].end_byte, datapage + 67);
    ASSERT_STR_EQ(row_at(datapage)[11].diss_str, "ret");

    /* Truncated <6 bytes at region end stays ordinary 2-byte int 0x20. */
    disassemblerRow trunc_row = {0};
    disassemble_from(datapage + 0x4c, keep_row, &trunc_row);
    ASSERT_EQ(trunc_row.start_byte, datapage + 0x4c);
    ASSERT_EQ(trunc_row.end_byte, datapage + 0x4e);
    ASSERT(strstr(trunc_row.diss_str, "int") != NULL);
    ASSERT(strstr(trunc_row.diss_str, "VMM") == NULL);

    /* Toggling to DOS MZ stub keeps int $0x20 100% ordinary 2-byte decoding. */
    ASSERT(architecture_toggle_mz_header());
    disassemblerRow mz_row = {0};
    disassemble_from(0x40, keep_row, &mz_row);
    ASSERT_EQ(mz_row.start_byte, (size_t)0x40);
    ASSERT_EQ(mz_row.end_byte, (size_t)0x42);
    ASSERT(strstr(mz_row.diss_str, "int") != NULL);
    ASSERT(strstr(mz_row.diss_str, "VMM") == NULL);
    teardown();
    free(le);

    /* Raw x86-32 file leaves int $0x20 100% unchanged (2 bytes). */
    setup_with_bytes(stub_int20, sizeof(stub_int20));
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_32;
    architecture_detect_file();
    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].start_byte, (size_t)0);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].end_byte, (size_t)2);
    ASSERT(strstr(global_cfg.disassembler_buffer[0].diss_str, "int") != NULL);
    ASSERT(strstr(global_cfg.disassembler_buffer[0].diss_str, "VMM") == NULL);
    teardown();
}

static void test_ne_16bit_branch_target_uses_segment_address(void) {
    uint8_t ne[1024];
    memset(ne, 0, sizeof(ne));
    memcpy(ne, "MZ", 2);
    put32_le_d(ne + 60, 0x80);
    memcpy(ne + 0x80, "NE", 2);
    put16_le_d(ne + 0x80 + 20, 0);
    put16_le_d(ne + 0x80 + 22, 1);
    put16_le_d(ne + 0x80 + 28, 1);
    put16_le_d(ne + 0x80 + 34, 0x40);
    put16_le_d(ne + 0x80 + 50, 4);
    ne[0x80 + 54] = 2;
    put16_le_d(ne + 0xc0, 0x20);
    put16_le_d(ne + 0xc2, 0x10);
    put16_le_d(ne + 0xc4, 0x0000);
    put16_le_d(ne + 0xc6, 0x10);
    /* 0x200: eb 04 (jmp +4 -> seg1:0006 at file 0x206), 0x202..0x205: nop, 0x206: ret */
    ne[0x200] = 0xeb;
    ne[0x201] = 0x04;
    memset(ne + 0x202, 0x90, 4);
    ne[0x206] = 0xc3;

    setup_with_bytes(ne, sizeof(ne));
    architecture_detect_file();
    ASSERT_EQ(global_cfg.disassembler_mode, MODE_LONG_COMPAT_16);
    ASSERT_EQ(disassemble_block(0x200), EXIT_SUCCESS);
    ASSERT_EQ(row_at(0x200)[0].address, UINT64_C(0x00010000));
    ASSERT_EQ(row_at(0x200)[0].has_branch_target, 1);
    ASSERT_EQ(row_at(0x200)[0].branch_target, (size_t)0x206);
    ASSERT_EQ(row_at(0x200)[0].branch_target_addr, UINT64_C(0x00010006));
    ASSERT_EQ(row_at(0x200)[0].jump_key, '1');
    teardown();
}

static void test_16bit_branches_beyond_64k_keep_their_segment(void) {
    static uint8_t raw[0x30000];
    memset(raw, 0x90, sizeof(raw));
    memcpy(raw + 0x20000, "\xe9\x10\x00", 3);
    memcpy(raw + 0x1fff0, "\xe8\x20\x00", 3);
    setup_with_bytes(raw, sizeof(raw));
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_16;
    disassemblerRow row;
    disassemble_from(0x20000, keep_row, &row);
    ASSERT(row.has_branch_target);
    ASSERT_EQ(row.branch_target, (size_t)0x20013);
    ASSERT(strstr(row.diss_str, "20013") != NULL);
    disassemble_from(0x1fff0, keep_row, &row);
    ASSERT_EQ(row.branch_target, (size_t)0x20013);
    ASSERT(row.branch_is_call);
    teardown();
}

/* Object files give each section address zero. A branch stays in its own section. */
static void test_object_file_branches_stay_in_their_section(void) {
    uint8_t elf[1024] = {0};
    memcpy(elf, "\x7f" "ELF\2\1\1", 7);
    put16_le_d(elf + 16, 1);                    /* ET_REL */
    put16_le_d(elf + 18, 62);
    put32_le_d(elf + 20, 1);
    put32_le_d(elf + 40, 0x200);                /* e_shoff */
    put16_le_d(elf + 52, 64);
    put16_le_d(elf + 58, 64);
    put16_le_d(elf + 60, 3);
    for (size_t i = 1; i < 3; ++i) {
        uint8_t *section = elf + 0x200 + 64 * i;
        put32_le_d(section + 4, 1);             /* SHT_PROGBITS */
        put32_le_d(section + 8, 6);             /* SHF_ALLOC | SHF_EXECINSTR */
        put32_le_d(section + 24, (uint32_t)(0x40 * i));
        put32_le_d(section + 32, 0x40);
        memset(elf + 0x40 * i, 0x90, 0x40);
        memcpy(elf + 0x40 * i, "\xeb\x04", 2);  /* jmp to 6 in the same section */
    }
    setup_with_bytes(elf, sizeof(elf));
    architecture_detect_file();
    disassemblerRow row;
    for (size_t i = 1; i < 3; ++i) {
        disassemble_from(0x40 * i, keep_row, &row);
        ASSERT_EQ(row.address, UINT64_C(0));
        ASSERT(row.has_branch_target);
        ASSERT_EQ(row.branch_target, 0x40 * i + 6);
    }
    xrefList list = {0};
    ASSERT(analysis_find_xrefs(6, 0x86, &list, 10, NULL, NULL));
    ASSERT_EQ(list.count, 1u);
    ASSERT_EQ(list.items[0].offset, 0x80u);
    analysis_xref_list_free(&list);
    teardown();
}

static void put64_le_d(uint8_t *p, uint64_t v) {
    put32_le_d(p, (uint32_t)(v & 0xffffffffu));
    put32_le_d(p + 4, (uint32_t)(v >> 32));
}

static void test_executable_collect_symbols_priority_and_lookup(void) {
    executableInfo info = {0};
    info.rows = calloc(5, sizeof(executableRow));
    ASSERT(info.rows != NULL);
    info.count = 5;
    info.capacity = 5;

    info.rows[0] = (executableRow){
        .kind = EXE_IMPORT, .address = 0x402000, .has_address = 1,
        .label = "[dynsym] dyn_fn (GLOBAL FUNC val=402000)",
    };
    info.rows[1] = (executableRow){
        .kind = EXE_IMPORT, .address = 0x402000, .has_address = 1,
        .label = "[symtab] sym_fn (GLOBAL FUNC val=402000)",
    };
    info.rows[2] = (executableRow){
        .kind = EXE_EXPORT, .address = 0x401010, .has_address = 1,
        .label = "app.dll!MyExport (#1 RVA=00001010)",
    };
    info.rows[3] = (executableRow){
        .kind = EXE_IMPORT, .address = 0x403000, .has_address = 1,
        .label = "KERNEL32.dll!ExitProcess [bound/read-only]",
    };
    info.rows[4] = (executableRow){
        .kind = EXE_IMPORT, .address = 0x401010, .has_address = 1,
        .label = "[symtab] lower_prio (GLOBAL FUNC val=401010)",
    };

    executableSymbols syms = {0};
    ASSERT(executable_collect_symbols(&info, &syms));
    ASSERT_EQ(syms.count, (size_t)3);
    ASSERT_STR_EQ(executable_symbols_find(&syms, 0x401010), "app.dll!MyExport");
    ASSERT_STR_EQ(executable_symbols_find(&syms, 0x402000), "sym_fn");
    ASSERT_STR_EQ(executable_symbols_find(&syms, 0x403000), "KERNEL32.dll!ExitProcess");
    ASSERT(executable_symbols_find(&syms, 0x409999) == NULL);

    executable_symbols_free(&syms);
    executable_free(&info);
}

static void build_test_pe32(uint8_t *buf, size_t size) {
    memset(buf, 0, size);
    buf[0] = 'M'; buf[1] = 'Z';
    put32_le_d(buf + 60, 0x80);                 /* e_lfanew */
    memcpy(buf + 0x80, "PE\0\0", 4);
    put16_le_d(buf + 0x84, 0x014c);             /* IMAGE_FILE_MACHINE_I386 */
    put16_le_d(buf + 0x86, 2);                  /* NumberOfSections */
    put16_le_d(buf + 0x94, 0xE0);               /* SizeOfOptionalHeader (PE32) */
    uint8_t *opt = buf + 0x98;
    put16_le_d(opt + 0, 0x010b);                /* PE32 magic */
    put32_le_d(opt + 16, 0x1000);               /* AddressOfEntryPoint */
    put32_le_d(opt + 28, 0x00400000);           /* ImageBase */
    put32_le_d(opt + 32, 0x1000);               /* SectionAlignment */
    put32_le_d(opt + 36, 0x200);                /* FileAlignment */
    put32_le_d(opt + 56, 0x3000);               /* SizeOfImage */
    put32_le_d(opt + 60, 0x200);                /* SizeOfHeaders */
    put32_le_d(opt + 92, 16);                   /* NumberOfRvaAndSizes */
    /* Export directory (dir 0) at RVA 0x2100, size 0x40 */
    put32_le_d(opt + 96, 0x2100);
    put32_le_d(opt + 100, 0x40);
    /* Import directory (dir 1) at RVA 0x2040, size 0x28 */
    put32_le_d(opt + 104, 0x2040);
    put32_le_d(opt + 108, 0x28);

    uint8_t *sec = opt + 0xE0;
    /* .text: RVA 0x1000, raw 0x200, size 0x200 */
    memcpy(sec, ".text", 5);
    put32_le_d(sec + 8, 0x200);
    put32_le_d(sec + 12, 0x1000);
    put32_le_d(sec + 16, 0x200);
    put32_le_d(sec + 20, 0x200);
    put32_le_d(sec + 36, 0x60000020);
    /* .rdata: RVA 0x2000, raw 0x400, size 0x400 */
    memcpy(sec + 40, ".rdata", 6);
    put32_le_d(sec + 48, 0x400);
    put32_le_d(sec + 52, 0x2000);
    put32_le_d(sec + 56, 0x400);
    put32_le_d(sec + 60, 0x400);
    put32_le_d(sec + 76, 0x40000040);

    /* .text at file 0x200 (VA 0x00401000):
       0x401000: FF 15 00 20 40 00  call dword ptr [0x00402000]  (6 bytes)
       0x401006: E8 05 00 00 00     call 0x00401010              (5 bytes)
       0x40100b: 90 90 90 90 90
       0x401010: C3                 ret */
    const uint8_t code[] = {
        0xff, 0x15, 0x00, 0x20, 0x40, 0x00,
        0xe8, 0x05, 0x00, 0x00, 0x00,
        0x90, 0x90, 0x90, 0x90, 0x90,
        0xc3,
    };
    memcpy(buf + 0x200, code, sizeof(code));

    /* .rdata at file 0x400 (RVA 0x2000):
       0x2000: IAT[0] = RVA 0x2080 (hint/name), IAT[1] = 0
       0x2010: ILT[0] = RVA 0x2080, ILT[1] = 0
       0x2040: Import descriptor: ILT=0x2010, Name=0x2070, IAT=0x2000
       0x2070: "KERNEL32.dll\0"
       0x2080: hint=0x0000, "ExitProcess\0" */
    put32_le_d(buf + 0x400, 0x2080);
    put32_le_d(buf + 0x410, 0x2080);
    put32_le_d(buf + 0x440 + 0, 0x2010);
    put32_le_d(buf + 0x440 + 12, 0x2070);
    put32_le_d(buf + 0x440 + 16, 0x2000);
    strcpy((char *)(buf + 0x470), "KERNEL32.dll");
    strcpy((char *)(buf + 0x482), "ExitProcess");

    /* Export directory at RVA 0x2100 (file 0x500):
       DLL name at RVA 0x2140 ("app.dll"), EAT at 0x2150, ENPT at 0x2160, EOT at 0x2170,
       func name at 0x2180 ("MyExport"), func RVA = 0x1010. */
    put32_le_d(buf + 0x500 + 12, 0x2140);       /* Name RVA */
    put32_le_d(buf + 0x500 + 16, 1);            /* OrdinalBase */
    put32_le_d(buf + 0x500 + 20, 1);            /* NumberOfFunctions */
    put32_le_d(buf + 0x500 + 24, 1);            /* NumberOfNames */
    put32_le_d(buf + 0x500 + 28, 0x2150);       /* AddressOfFunctions */
    put32_le_d(buf + 0x500 + 32, 0x2160);       /* AddressOfNames */
    put32_le_d(buf + 0x500 + 36, 0x2170);       /* AddressOfNameOrdinals */
    strcpy((char *)(buf + 0x540), "app.dll");
    put32_le_d(buf + 0x550, 0x1010);
    put32_le_d(buf + 0x560, 0x2180);
    put16_le_d(buf + 0x570, 0);
    strcpy((char *)(buf + 0x580), "MyExport");
}

static void test_operand_names_pe32_import_export_and_user_override(void) {
    uint8_t pe[0x800];
    build_test_pe32(pe, sizeof(pe));
    TEST_PATH(pe_path);
    TEST_PATH(raw_path);
    test_path(pe_path, "opnames.exe");
    test_path(raw_path, "opnames_raw.bin");

    FILE *fp = fopen(pe_path, "wb");
    ASSERT(fp != NULL);
    ASSERT_EQ(fwrite(pe, 1, sizeof(pe), fp), sizeof(pe));
    fclose(fp);
    fp = fopen(raw_path, "wb");
    ASSERT(fp != NULL);
    ASSERT_EQ(fwrite("\x90\x90\x90\x90", 1, 4, fp), (size_t)4);
    fclose(fp);

    RESET_GLOBAL_CFG();
    init_editor(24, 120);
    ASSERT(open_file(pe_path));
    global_cfg.mode = DISASSEMBLER_MODE;
    ASSERT_EQ(disassemble_block(0x200), EXIT_SUCCESS);

    /* Row 0: call dword ptr [0x00402000] -> KERNEL32.dll!ExitProcess */
    const disassemblerRow *r0 = &row_at(0x200)[0];
    ASSERT_EQ(r0->start_byte, (size_t)0x200);
    ASSERT(r0->has_mem_target);
    ASSERT(r0->mem_is_call);
    ASSERT_EQ(r0->mem_target_addr, UINT64_C(0x00402000));
    ASSERT_STR_EQ(disassembler_operand_name(r0), "KERNEL32.dll!ExitProcess");

    /* Row 1: call 0x00401010 -> app.dll!MyExport */
    const disassemblerRow *r1 = &row_at(0x200)[1];
    ASSERT_EQ(r1->start_byte, (size_t)0x206);
    ASSERT(r1->has_branch_target);
    ASSERT_STR_EQ(disassembler_operand_name(r1), "app.dll!MyExport");

    /* Render check: both viewer and NO_CURSOR (CLI) include <name>. */
    append_buffer ab = ABUF_INIT;
    draw_instruction(&ab, r0, NO_CURSOR);
    ASSERT(strstr(ab.buffer, "<KERNEL32.dll!ExitProcess>") != NULL);
    free_append_buffer(&ab);
    draw_instruction(&ab, r1, 0x206);
    ASSERT(strstr(ab.buffer, "<app.dll!MyExport>") != NULL);
    free_append_buffer(&ab);

    /* User symbol overrides executable export name. */
    ASSERT(names_set_symbol(0x210, "custom_fn"));
    ASSERT_STR_EQ(disassembler_operand_name(r1), "custom_fn");

    /* Opening another file drops the previous PE's symbols. */
    ASSERT(open_file(raw_path));
    ASSERT(executable_symbol_at(0x00402000) == NULL);
    ASSERT(executable_symbol_at(0x00401010) == NULL);

    fclose(global_cfg.fp);
    global_cfg.fp = NULL;
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    teardown();
    unlink(pe_path);
    unlink(raw_path);
}

/* View a PE file in assembly mode; close_pe removes it and its backup. */
TEST_PATH(edited_path);

static int open_pe(const uint8_t *pe, size_t size, size_t columns) {
    test_path(edited_path, "opnames_edit.exe");
    FILE *file = fopen(edited_path, "wb");
    if (!file || fwrite(pe, 1, size, file) != size || fclose(file) != 0)
        return 0;
    RESET_GLOBAL_CFG();
    init_editor(24, columns);
    if (!open_file(edited_path))
        return 0;
    global_cfg.mode = DISASSEMBLER_MODE;
    return disassemble_block(0x200) == EXIT_SUCCESS;
}

static void close_pe(void) {
    char backup[sizeof(edited_path) + 8];
    hex_edit_cancel();
    names_clear();
    fclose(global_cfg.fp);
    global_cfg.fp = NULL;
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    teardown();
    unlink(edited_path);
    snprintf(backup, sizeof(backup), "%s.backup", edited_path);
    unlink(backup);
}

/* The name on the call at the start of the code. */
static const char *first_operand_name(void) {
    disassemble_block(0x200);
    const char *name = disassembler_operand_name(&row_at(0x200)[0]);
    return name ? name : "";
}

/* Decoding starts afresh at a region. The rows before it still fill the screen, so that
   the cursor is in the middle row there as it is elsewhere. */
static void test_rows_before_a_region_keep_the_cursor_centered(void) {
    uint8_t pe[0x800];
    build_test_pe32(pe, sizeof(pe));
    pe[0x1fd] = 0x90;
    pe[0x1fe] = 0x90;
    pe[0x1ff] = 0xb8;           /* mov takes 4 more bytes, but not those of the section. */
    memset(pe + 0x200, 0x90, 0x200);
    put32_le_d(pe + 0x98 + 16, 0x1010);     /* Rows never cross the entry: move it away. */
    ASSERT(open_pe(pe, sizeof(pe), 120));
    binaryRegion region;
    ASSERT(!architecture_region(0x1ff, &region));
    ASSERT(architecture_region(0x200, &region) && region.offset == 0x200);
    const size_t middle = global_cfg.screenrows / 2;
    ASSERT_EQ(row_at(0x200), &global_cfg.disassembler_buffer[middle]);
    ASSERT_STR_EQ(row_at(0x1ff)->diss_str, "db B8");
    ASSERT_EQ(row_at(0x1ff)->end_byte, (size_t)0x200);
    ASSERT_EQ(row_at(0x1fd), &global_cfg.disassembler_buffer[middle - 3]);

    /* Walking over the boundary leaves no gap between rows. */
    close_pe();
    put32_le_d(pe + 0x98 + 16, 0x1000);
    ASSERT(open_pe(pe, sizeof(pe), 120));
    for (size_t offset = 0x1f0; offset <= 0x200 + middle; ++offset) {
        disassembler_clear_cache();
        ASSERT_EQ(disassemble_block(offset), EXIT_SUCCESS);
        const disassemblerRow *rows = global_cfg.disassembler_buffer;
        ASSERT(rows[middle].start_byte <= offset && offset < rows[middle].end_byte);
        for (size_t i = 1; i < global_cfg.screenrows; ++i)
            ASSERT_EQ(rows[i].start_byte, rows[i - 1].end_byte);
        ASSERT_EQ(row_at(0x200)->end_byte, (size_t)0x201);
    }

    /* A long run of padding stays one row, though decoding starts in the middle of it. */
    memset(pe + 0x200, 0xcc, 0x1fe);
    close_pe();
    ASSERT(open_pe(pe, sizeof(pe), 120));
    editor_resize(12, 120);
    global_cfg.pack_int3 = 1;
    disassembler_clear_cache();
    ASSERT_EQ(disassemble_block(0x3fe), EXIT_SUCCESS);
    ASSERT_EQ(row_at(0x3fe), &global_cfg.disassembler_buffer[1]);
    ASSERT(strstr(global_cfg.disassembler_buffer[0].diss_str, "int3 (x") != NULL);
    close_pe();
}

static void test_operand_names_follow_edits(void) {
    const char *old_name = "KERNEL32.dll!ExitProcess", *new_name = "KERNEL32.dll!BeepProcess";
    const hexPatch rename = {.offset = 0x482, .bytes = (const uint8_t *)"Beep", .length = 4};
    uint8_t pe[0x800];
    build_test_pe32(pe, sizeof(pe));
    ASSERT(open_pe(pe, sizeof(pe), 120));
    ASSERT_STR_EQ(first_operand_name(), old_name);

    ASSERT(hex_edit_begin());
    ASSERT(hex_edit_patch(&rename, 1));
    ASSERT_STR_EQ(first_operand_name(), new_name);
    ASSERT(hex_edit_undo());
    ASSERT_STR_EQ(first_operand_name(), old_name);
    ASSERT(hex_edit_redo());
    ASSERT_STR_EQ(first_operand_name(), new_name);
    hex_edit_cancel();
    ASSERT_STR_EQ(first_operand_name(), old_name);

    ASSERT(hex_edit_begin());
    ASSERT(hex_edit_patch(&rename, 1));
    ASSERT(hex_edit_save());
    ASSERT(global_cfg.editing);
    ASSERT_STR_EQ(first_operand_name(), new_name);
    hex_edit_cancel();
    ASSERT_STR_EQ(first_operand_name(), new_name);
    close_pe();
}

static void test_arm_exports_name_thumb_code(void) {
    uint8_t pe[0x800];
    build_test_pe32(pe, sizeof(pe));
    put16_le_d(pe + 0x84, 0x01c4);              /* IMAGE_FILE_MACHINE_ARMNT */
    put32_le_d(pe + 0x550, 0x1011);             /* Exported with the Thumb bit set. */
    ASSERT(open_pe(pe, sizeof(pe), 120));
    ASSERT_STR_EQ(executable_symbol_at(0x401010), "app.dll!MyExport");
    ASSERT(executable_symbol_at(0x401011) == NULL);
    close_pe();
}

static void test_long_operand_name_leaves_room_for_the_jump_key(void) {
    uint8_t pe[0x800];
    build_test_pe32(pe, sizeof(pe));
    memset(pe + 0x580, 'M', 200);
    memcpy(pe + 0x580, "?Long", 5);
    append_buffer ab = ABUF_INIT;
    for (size_t columns = 24; columns <= 300; ++columns) {
        ASSERT(open_pe(pe, sizeof(pe), columns));
        const disassemblerRow *call = &row_at(0x200)[1];
        ASSERT_EQ(call->start_byte, (size_t)0x206);
        ASSERT_EQ(call->jump_key, '1');
        draw_instruction(&ab, call, 0);
        ASSERT(ab.len <= columns);
        ASSERT(!memcmp(ab.buffer + ab.len - 4, " [1]", 4));
        free_append_buffer(&ab);
        close_pe();
    }

    ASSERT(open_pe(pe, sizeof(pe), 120));
    const disassemblerRow *call = &row_at(0x200)[1];
    ASSERT(names_set_comment(0x206, "frees it"));
    draw_instruction(&ab, call, 0);
    ASSERT_EQ(ab.len, (size_t)120);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "0x00401010 <app.dll!?LongM") != NULL);
    ASSERT(strstr(ab.buffer, "M~> [1] ; frees it") != NULL);
    free_append_buffer(&ab);

    /* A long comment must not hide the name or the key either. */
    char comment[200];
    memset(comment, 'c', sizeof(comment) - 1);
    comment[sizeof(comment) - 1] = '\0';
    ASSERT(names_set_comment(0x206, comment));
    draw_instruction(&ab, call, 0);
    ASSERT_EQ(ab.len, (size_t)120);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, " <app.dll!?Lon~> [1] ; ccc") != NULL);
    ASSERT_EQ(ab.buffer[119], '~');
    free_append_buffer(&ab);
    close_pe();
}

/* A PE32+ of 0x800 bytes whose import slot for ExitProcess is at 0x140002000. */
static void build_test_pe64(uint8_t *pe) {
    memset(pe, 0, 0x800);
    pe[0] = 'M'; pe[1] = 'Z';
    put32_le_d(pe + 60, 0x80);
    memcpy(pe + 0x80, "PE\0\0", 4);
    put16_le_d(pe + 0x84, 0x8664);              /* AMD64 */
    put16_le_d(pe + 0x86, 2);                   /* 2 sections */
    put16_le_d(pe + 0x94, 0xF0);                /* SizeOfOptionalHeader (PE32+) */
    uint8_t *opt = pe + 0x98;
    put16_le_d(opt + 0, 0x020b);                /* PE32+ magic */
    put32_le_d(opt + 16, 0x1000);               /* AddressOfEntryPoint */
    put64_le_d(opt + 24, UINT64_C(0x140000000));/* ImageBase */
    put32_le_d(opt + 32, 0x1000);               /* SectionAlignment */
    put32_le_d(opt + 36, 0x200);                /* FileAlignment */
    put32_le_d(opt + 56, 0x3000);               /* SizeOfImage */
    put32_le_d(opt + 60, 0x200);                /* SizeOfHeaders */
    put32_le_d(opt + 108, 16);                  /* NumberOfRvaAndSizes */
    put32_le_d(opt + 120, 0x2040);              /* Import dir RVA */
    put32_le_d(opt + 124, 0x28);                /* Import dir size */

    uint8_t *sec = opt + 0xF0;
    memcpy(sec, ".text", 5);
    put32_le_d(sec + 8, 0x200);
    put32_le_d(sec + 12, 0x1000);
    put32_le_d(sec + 16, 0x200);
    put32_le_d(sec + 20, 0x200);
    put32_le_d(sec + 36, 0x60000020);

    memcpy(sec + 40, ".rdata", 6);
    put32_le_d(sec + 48, 0x400);
    put32_le_d(sec + 52, 0x2000);
    put32_le_d(sec + 56, 0x400);
    put32_le_d(sec + 60, 0x400);
    put32_le_d(sec + 76, 0x40000040);

    /* At VA 0x140001000 (file 0x200): FF 15 FA 0F 00 00 = call [rip + 0xFFA] -> 0x140002000 */
    const uint8_t code[] = { 0xff, 0x15, 0xfa, 0x0f, 0x00, 0x00, 0xc3 };
    memcpy(pe + 0x200, code, sizeof(code));

    /* .rdata at file 0x400 (RVA 0x2000): 64-bit IAT/ILT */
    put64_le_d(pe + 0x400, 0x2080);
    put64_le_d(pe + 0x410, 0x2080);
    put32_le_d(pe + 0x440 + 0, 0x2010);
    put32_le_d(pe + 0x440 + 12, 0x2070);
    put32_le_d(pe + 0x440 + 16, 0x2000);
    strcpy((char *)(pe + 0x470), "KERNEL32.dll");
    strcpy((char *)(pe + 0x482), "ExitProcess");
}

static void test_operand_names_pe64_rip_relative_import(void) {
    uint8_t pe[0x800];
    build_test_pe64(pe);

    TEST_PATH(pe_path);
    test_path(pe_path, "opnames64.exe");
    FILE *fp = fopen(pe_path, "wb");
    ASSERT(fp != NULL);
    ASSERT_EQ(fwrite(pe, 1, sizeof(pe), fp), sizeof(pe));
    fclose(fp);

    RESET_GLOBAL_CFG();
    init_editor(24, 120);
    ASSERT(open_file(pe_path));
    ASSERT_EQ(disassemble_block(0x200), EXIT_SUCCESS);
    const disassemblerRow *r0 = &row_at(0x200)[0];
    ASSERT(r0->has_mem_target && r0->mem_is_call);
    ASSERT_EQ(r0->mem_target_addr, UINT64_C(0x140002000));
    ASSERT_STR_EQ(disassembler_operand_name(r0), "KERNEL32.dll!ExitProcess");

    fclose(global_cfg.fp);
    global_cfg.fp = NULL;
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    teardown();
    unlink(pe_path);
}

static void open_image(const char *path, const uint8_t *image, size_t size) {
    FILE *fp = fopen(path, "wb");
    ASSERT(fp != NULL);
    ASSERT_EQ(fwrite(image, 1, size, fp), size);
    fclose(fp);
    RESET_GLOBAL_CFG();
    init_editor(24, 120);
    ASSERT(open_file(path));
    global_cfg.mode = DISASSEMBLER_MODE;
    ASSERT_EQ(disassemble_block(0x200), EXIT_SUCCESS);
}

static void close_image(void) {
    fclose(global_cfg.fp);
    global_cfg.fp = NULL;
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    teardown();
}

static void test_import_names_on_data_operands_and_stubs(void) {
    static const char import[] = "KERNEL32.dll!ExitProcess";
    const disassemblerRow *rows;
    uint8_t pe[0x800];
    TEST_PATH(path);
    test_path(path, "stubs.exe");

    build_test_pe32(pe, sizeof(pe));
    static const uint8_t code_32[] = {
        0x8b, 0x1d, 0x00, 0x20, 0x40, 0x00,             /* mov ebx, [0x402000] */
        0xa1, 0x00, 0x20, 0x40, 0x00,                   /* mov eax, [0x402000] */
        0xa1, 0x04, 0x20, 0x40, 0x00,                   /* mov eax, [0x402004] */
        0x64, 0xa1, 0x00, 0x20, 0x40, 0x00,             /* mov eax, fs:[0x402000] */
        0xe8, 0x05, 0x00, 0x00, 0x00,                   /* call 0x401020 */
        0xe8, 0x06, 0x00, 0x00, 0x00,                   /* call 0x401026 */
        0xff, 0x25, 0x00, 0x20, 0x40, 0x00,             /* jmp [0x402000] */
        0xff, 0x25, 0x04, 0x20, 0x40, 0x00,             /* jmp [0x402004] */
    };
    memcpy(pe + 0x200, code_32, sizeof(code_32));
    open_image(path, pe, sizeof(pe));
    rows = row_at(0x200);
    ASSERT_STR_EQ(disassembler_operand_name(&rows[0]), import);
    ASSERT_STR_EQ(disassembler_operand_name(&rows[1]), import);
    ASSERT(!rows[0].has_mem_target);        /* A scan for pointers finds these references. */
    ASSERT(disassembler_operand_name(&rows[2]) == NULL);
    ASSERT(disassembler_operand_name(&rows[3]) == NULL);
    ASSERT_EQ(rows[4].branch_target_addr, UINT64_C(0x401020));
    ASSERT_STR_EQ(disassembler_operand_name(&rows[4]), import);
    ASSERT(disassembler_operand_name(&rows[5]) == NULL);

    /* The names stay when the file is shown at another base, and a name of one's own wins. */
    global_cfg.has_rebase = 1;
    global_cfg.rebase_delta = 0x10000;
    ASSERT_EQ(disassemble_block(0x200), EXIT_SUCCESS);
    ASSERT_STR_EQ(disassembler_operand_name(&rows[0]), import);
    ASSERT_STR_EQ(disassembler_operand_name(&rows[4]), import);
    ASSERT(names_set_symbol(0x220, "exit_stub"));
    ASSERT_STR_EQ(disassembler_operand_name(&rows[4]), "exit_stub");
    close_image();

    build_test_pe64(pe);
    static const uint8_t code_64[] = {
        0x48, 0x8b, 0x35, 0xf9, 0x0f, 0x00, 0x00,       /* mov rsi, [0x140002000] */
        0xe8, 0x14, 0x00, 0x00, 0x00,                   /* call 0x140001020 */
        0xe8, 0x1f, 0x00, 0x00, 0x00,                   /* call 0x140001030 */
        0xe8, 0x2a, 0x00, 0x00, 0x00,                   /* call 0x140001040 */
    };
    static const uint8_t rex_stub[] = {0x48, 0xff, 0x25, 0xd9, 0x0f, 0x00, 0x00};
    static const uint8_t cet_stub[] = {0xf3, 0x0f, 0x1e, 0xfa, 0xf2, 0xff, 0x25,
                                       0xc5, 0x0f, 0x00, 0x00};
    memset(pe + 0x200, 0x90, 0x200);
    memcpy(pe + 0x200, code_64, sizeof(code_64));
    memcpy(pe + 0x220, rex_stub, sizeof(rex_stub));
    memcpy(pe + 0x230, cet_stub, sizeof(cet_stub));
    open_image(path, pe, sizeof(pe));
    rows = row_at(0x200);
    for (size_t i = 0; i < 3; ++i)
        ASSERT_STR_EQ(disassembler_operand_name(&rows[i]), import);
    ASSERT(disassembler_operand_name(&rows[3]) == NULL);
    close_image();
    unlink(path);
}

static void test_operand_names_elf64_symtab_and_rebase(void) {
    uint8_t elf[0x500] = {0};
    memcpy(elf, "\x7f" "ELF\2\1\1", 7);
    put16_le_d(elf + 16, 2);                    /* ET_EXEC */
    put16_le_d(elf + 18, 62);                   /* EM_X86_64 */
    put32_le_d(elf + 20, 1);
    put64_le_d(elf + 24, 0x401000);             /* e_entry */
    put64_le_d(elf + 32, 0x40);                 /* e_phoff */
    put64_le_d(elf + 40, 0x300);                /* e_shoff */
    put16_le_d(elf + 52, 64);                   /* e_ehsize */
    put16_le_d(elf + 54, 56);                   /* e_phentsize */
    put16_le_d(elf + 56, 1);                    /* e_phnum */
    put16_le_d(elf + 58, 64);                   /* e_shentsize */
    put16_le_d(elf + 60, 4);                    /* e_shnum */

    /* PT_LOAD: off 0x100, vaddr 0x401000, size 0x100 */
    uint8_t *ph = elf + 0x40;
    put32_le_d(ph + 0, 1);                      /* PT_LOAD */
    put32_le_d(ph + 4, 5);                      /* PF_R | PF_X */
    put64_le_d(ph + 8, 0x100);
    put64_le_d(ph + 16, 0x401000);
    put64_le_d(ph + 32, 0x100);
    put64_le_d(ph + 40, 0x100);

    /* .text at 0x100 (VA 0x401000): call 0x401010 (e8 0b 00 00 00), ret at 0x110 */
    const uint8_t code[] = { 0xe8, 0x0b, 0x00, 0x00, 0x00, 0xc3 };
    memcpy(elf + 0x100, code, sizeof(code));
    elf[0x110] = 0xc3;

    /* .symtab at 0x200 (2 entries * 24 = 48 bytes), .strtab at 0x280 */
    uint8_t *sym1 = elf + 0x200 + 24;
    put32_le_d(sym1 + 0, 1);                    /* st_name -> "helper" */
    sym1[4] = (1 << 4) | 2;                     /* STB_GLOBAL | STT_FUNC */
    put16_le_d(sym1 + 6, 1);                    /* st_shndx = .text */
    put64_le_d(sym1 + 8, 0x401010);             /* st_value */
    strcpy((char *)(elf + 0x281), "helper");

    /* Section headers at 0x300: 0=NULL, 1=.text, 2=.symtab, 3=.strtab */
    uint8_t *sh1 = elf + 0x300 + 64;
    put32_le_d(sh1 + 4, 1);                     /* SHT_PROGBITS */
    put64_le_d(sh1 + 8, 6);                     /* SHF_ALLOC | SHF_EXECINSTR */
    put64_le_d(sh1 + 16, 0x401000);
    put64_le_d(sh1 + 24, 0x100);
    put64_le_d(sh1 + 32, 0x100);

    uint8_t *sh2 = elf + 0x300 + 128;
    put32_le_d(sh2 + 4, 2);                     /* SHT_SYMTAB */
    put64_le_d(sh2 + 24, 0x200);
    put64_le_d(sh2 + 32, 48);
    put32_le_d(sh2 + 40, 3);                    /* sh_link = .strtab */
    put64_le_d(sh2 + 56, 24);

    uint8_t *sh3 = elf + 0x300 + 192;
    put32_le_d(sh3 + 4, 3);                     /* SHT_STRTAB */
    put64_le_d(sh3 + 24, 0x280);
    put64_le_d(sh3 + 32, 0x40);

    TEST_PATH(elf_path);
    test_path(elf_path, "opnames_elf64.elf");
    FILE *fp = fopen(elf_path, "wb");
    ASSERT(fp != NULL);
    ASSERT_EQ(fwrite(elf, 1, sizeof(elf), fp), sizeof(elf));
    fclose(fp);

    RESET_GLOBAL_CFG();
    init_editor(24, 120);
    ASSERT(open_file(elf_path));
    ASSERT_EQ(disassemble_block(0x100), EXIT_SUCCESS);
    ASSERT_STR_EQ(disassembler_operand_name(&row_at(0x100)[0]), "helper");

    /* Rebasing preserves operand symbol lookup. */
    global_cfg.has_rebase = 1;
    global_cfg.rebase_delta = 0x10000;
    disassembler_clear_cache();
    ASSERT_EQ(disassemble_block(0x100), EXIT_SUCCESS);
    ASSERT_STR_EQ(disassembler_operand_name(&row_at(0x100)[0]), "helper");

    fclose(global_cfg.fp);
    global_cfg.fp = NULL;
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    teardown();
    unlink(elf_path);
}

static void test_indirect_branch_rip_relative_x86_64(void) {
    uint8_t elf[0x600] = {0};
    memcpy(elf, "\x7f" "ELF\2\1\1", 7);
    put16_le_d(elf + 16, 2);                    /* ET_EXEC */
    put16_le_d(elf + 18, 62);                   /* EM_X86_64 */
    put32_le_d(elf + 20, 1);
    put64_le_d(elf + 24, 0x401000);             /* e_entry */
    put64_le_d(elf + 32, 0x40);                 /* e_phoff */
    put64_le_d(elf + 40, 0x400);                /* e_shoff */
    put16_le_d(elf + 52, 64);
    put16_le_d(elf + 54, 56);
    put16_le_d(elf + 56, 1);
    put16_le_d(elf + 58, 64);
    put16_le_d(elf + 60, 4);

    /* PT_LOAD: off 0x100, vaddr 0x401000, size 0x100 */
    uint8_t *ph = elf + 0x40;
    put32_le_d(ph + 0, 1);
    put32_le_d(ph + 4, 7);                      /* PF_R | PF_W | PF_X */
    put64_le_d(ph + 8, 0x100);
    put64_le_d(ph + 16, 0x401000);
    put64_le_d(ph + 32, 0x100);
    put64_le_d(ph + 40, 0x100);

    /* .text at 0x100 (VA 0x401000):
       0x401000 (off 0x100): FF 15 7A 00 00 00  call [rip + 0x7a] -> slot 0x401080 -> 0x401040 (helper)
       0x401006 (off 0x106): FF 25 7C 00 00 00  jmp  [rip + 0x7c] -> slot 0x401088 -> 0x401044 (unnamed)
       0x40100c (off 0x10c): FF 15 7E 00 00 00  call [rip + 0x7e] -> slot 0x401090 -> 0 (NULL)
       0x401012 (off 0x112): FF 15 80 00 00 00  call [rip + 0x80] -> slot 0x401098 -> 0xdeadbeef (unmapped)
       0x401040 (off 0x140): C3 ret
       0x401044 (off 0x144): C3 ret */
    const uint8_t code[] = {
        0xff, 0x15, 0x7a, 0x00, 0x00, 0x00,
        0xff, 0x25, 0x7c, 0x00, 0x00, 0x00,
        0xff, 0x15, 0x7e, 0x00, 0x00, 0x00,
        0xff, 0x15, 0x80, 0x00, 0x00, 0x00,
    };
    memcpy(elf + 0x100, code, sizeof(code));
    elf[0x140] = 0xc3;
    elf[0x144] = 0xc3;
    put64_le_d(elf + 0x180, 0x401040);
    put64_le_d(elf + 0x188, 0x401044);
    put64_le_d(elf + 0x190, 0);
    put64_le_d(elf + 0x198, 0xdeadbeef);

    /* .symtab at 0x200, .strtab at 0x280 */
    uint8_t *sym1 = elf + 0x200 + 24;
    put32_le_d(sym1 + 0, 1);
    sym1[4] = (1 << 4) | 2;                     /* STB_GLOBAL | STT_FUNC */
    put16_le_d(sym1 + 6, 1);
    put64_le_d(sym1 + 8, 0x401040);
    strcpy((char *)(elf + 0x281), "helper");

    uint8_t *sh1 = elf + 0x400 + 64;
    put32_le_d(sh1 + 4, 1);
    put64_le_d(sh1 + 8, 6);
    put64_le_d(sh1 + 16, 0x401000);
    put64_le_d(sh1 + 24, 0x100);
    put64_le_d(sh1 + 32, 0x100);

    uint8_t *sh2 = elf + 0x400 + 128;
    put32_le_d(sh2 + 4, 2);
    put64_le_d(sh2 + 24, 0x200);
    put64_le_d(sh2 + 32, 48);
    put32_le_d(sh2 + 40, 3);
    put64_le_d(sh2 + 56, 24);

    uint8_t *sh3 = elf + 0x400 + 192;
    put32_le_d(sh3 + 4, 3);
    put64_le_d(sh3 + 24, 0x280);
    put64_le_d(sh3 + 32, 0x40);

    TEST_PATH(elf_path);
    test_path(elf_path, "indirect64.elf");
    FILE *fp = fopen(elf_path, "wb");
    ASSERT(fp != NULL);
    ASSERT_EQ(fwrite(elf, 1, sizeof(elf), fp), sizeof(elf));
    fclose(fp);

    RESET_GLOBAL_CFG();
    init_editor(24, 120);
    ASSERT(open_file(elf_path));
    global_cfg.mode = DISASSEMBLER_MODE;
    global_cfg.cur_byte = 0x100;
    ASSERT_EQ(disassemble_block(0x100), EXIT_SUCCESS);

    const disassemblerRow *r0 = &row_at(0x100)[0];
    ASSERT(r0->has_branch_target && r0->branch_is_indirect && r0->branch_is_call);
    ASSERT_EQ(r0->branch_target, (size_t)0x140);
    ASSERT_EQ(r0->branch_target_addr, UINT64_C(0x401040));
    ASSERT_EQ(r0->jump_key, '1');
    ASSERT(disassembler_operand_name(r0) == NULL);          /* The pointer has no name. */
    ASSERT_STR_EQ(disassembler_indirect_target_name(r0), "helper");

    append_buffer ab = ABUF_INIT;
    draw_instruction(&ab, r0, 0x100);
    ASSERT(strstr(ab.buffer, "-> 0x401040 <helper>") != NULL);
    ASSERT(strstr(ab.buffer, "[1]") != NULL);
    free_append_buffer(&ab);

    const disassemblerRow *r1 = &row_at(0x100)[1];
    ASSERT(r1->has_branch_target && r1->branch_is_indirect && !r1->branch_is_call);
    ASSERT_EQ(r1->branch_target, (size_t)0x144);
    ASSERT_EQ(r1->branch_target_addr, UINT64_C(0x401044));
    ASSERT_EQ(r1->jump_key, '2');
    ASSERT(disassembler_operand_name(r1) == NULL);
    ASSERT(disassembler_indirect_target_name(r1) == NULL);

    draw_instruction(&ab, r1, NO_CURSOR);
    ASSERT(strstr(ab.buffer, "-> 0x401044") != NULL);
    free_append_buffer(&ab);

    /* NULL and unmapped slots must not get branch targets or jump keys. */
    ASSERT(!row_at(0x100)[2].has_branch_target);
    ASSERT(!row_at(0x100)[2].branch_is_indirect);
    ASSERT_EQ(row_at(0x100)[2].jump_key, '\0');
    ASSERT(!row_at(0x100)[3].has_branch_target);
    ASSERT(!row_at(0x100)[3].branch_is_indirect);
    ASSERT_EQ(row_at(0x100)[3].jump_key, '\0');

    /* Following jump key '1' jumps to 0x140 and jump back returns to 0x100. */
    ASSERT(disassembler_jump_follow('1'));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x140);
    ASSERT(disassembler_jump_back());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x100);

    fclose(global_cfg.fp);
    global_cfg.fp = NULL;
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    teardown();
    unlink(elf_path);
}

static void test_indirect_branch_x86_32_absolute_and_guards(void) {
    uint8_t elf[0x400] = {0};
    memcpy(elf, "\x7f" "ELF\1\1\1", 7);
    put16_le_d(elf + 16, 2);                    /* ET_EXEC */
    put16_le_d(elf + 18, 3);                    /* EM_386 */
    put32_le_d(elf + 20, 1);
    put32_le_d(elf + 24, 0x00401000);           /* e_entry */
    put32_le_d(elf + 28, 52);                   /* e_phoff */
    put16_le_d(elf + 40, 52);
    put16_le_d(elf + 42, 32);
    put16_le_d(elf + 44, 1);

    /* PT_LOAD: off 0x100, vaddr 0x00401000, size 0x100 */
    put32_le_d(elf + 52 + 0, 1);
    put32_le_d(elf + 52 + 4, 0x100);
    put32_le_d(elf + 52 + 8, 0x00401000);
    put32_le_d(elf + 52 + 12, 0x00401000);
    put32_le_d(elf + 52 + 16, 0x100);
    put32_le_d(elf + 52 + 20, 0x100);
    put32_le_d(elf + 52 + 24, 7);

    /* Code at off 0x100 (VA 0x00401000):
       0: FF 15 80 10 40 00     call dword ptr [0x00401080] -> 0x00401040 (near)
       1: FF 25 84 10 40 00     jmp  dword ptr [0x00401084] -> 0x00401044 (near)
       2: FF 1D 80 10 40 00     call far fword ptr [0x00401080] (far -> ignored)
       3: 66 FF 1D 80 10 40 00  call far dword ptr [0x00401080] (m16:16 far -> ignored)
       4: 64 FF 15 80 10 40 00  call dword ptr fs:[0x00401080] (FS segment -> ignored) */
    const uint8_t code[] = {
        0xff, 0x15, 0x80, 0x10, 0x40, 0x00,
        0xff, 0x25, 0x84, 0x10, 0x40, 0x00,
        0xff, 0x1d, 0x80, 0x10, 0x40, 0x00,
        0x66, 0xff, 0x1d, 0x80, 0x10, 0x40, 0x00,
        0x64, 0xff, 0x15, 0x80, 0x10, 0x40, 0x00,
    };
    memcpy(elf + 0x100, code, sizeof(code));
    elf[0x140] = 0xc3;
    elf[0x144] = 0xc3;
    put32_le_d(elf + 0x180, 0x00401040);
    put32_le_d(elf + 0x184, 0x00401044);

    setup_with_bytes(elf, sizeof(elf));
    architecture_detect_file();
    ASSERT_EQ(disassemble_block(0x100), EXIT_SUCCESS);

    ASSERT(row_at(0x100)[0].has_branch_target);
    ASSERT(row_at(0x100)[0].branch_is_indirect);
    ASSERT(row_at(0x100)[0].branch_is_call);
    ASSERT_EQ(row_at(0x100)[0].branch_target, (size_t)0x140);
    ASSERT_EQ(row_at(0x100)[0].jump_key, '1');

    ASSERT(row_at(0x100)[1].has_branch_target);
    ASSERT(row_at(0x100)[1].branch_is_indirect);
    ASSERT(!row_at(0x100)[1].branch_is_call);
    ASSERT_EQ(row_at(0x100)[1].branch_target, (size_t)0x144);
    ASSERT_EQ(row_at(0x100)[1].jump_key, '2');

    /* Far calls and FS-segmented calls must never be dereferenced. */
    ASSERT(!row_at(0x100)[2].has_branch_target);
    ASSERT(!row_at(0x100)[3].has_branch_target);
    ASSERT(!row_at(0x100)[4].has_branch_target);

    /* Rebasing keeps indirect resolution working and shifts branch_target_addr. */
    global_cfg.has_rebase = 1;
    global_cfg.rebase_delta = 0x100000;
    disassembler_clear_cache();
    ASSERT_EQ(disassemble_block(0x100), EXIT_SUCCESS);
    ASSERT(row_at(0x100)[0].has_branch_target);
    ASSERT_EQ(row_at(0x100)[0].branch_target, (size_t)0x140);
    ASSERT_EQ(row_at(0x100)[0].branch_target_addr, UINT64_C(0x00501040));
    teardown();
}

static void test_indirect_branch_raw_file_and_pie_null_slot(void) {
    /* Raw x86-32 file with pointer slot at 0x20 -> 0x30 and NULL slot at 0x24 -> 0. */
    uint8_t raw[0x40];
    memset(raw, 0x90, sizeof(raw));
    const uint8_t code[] = {
        0xff, 0x15, 0x20, 0x00, 0x00, 0x00,     /* call [0x20] -> 0x30 */
        0xff, 0x15, 0x24, 0x00, 0x00, 0x00,     /* call [0x24] -> NULL */
    };
    memcpy(raw, code, sizeof(code));
    put32_le_d(raw + 0x20, 0x30);
    put32_le_d(raw + 0x24, 0);
    raw[0x30] = 0xc3;

    setup_with_bytes(raw, sizeof(raw));
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_32;
    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
    ASSERT(global_cfg.disassembler_buffer[0].has_branch_target);
    ASSERT(global_cfg.disassembler_buffer[0].branch_is_indirect);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].branch_target, (size_t)0x30);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].jump_key, '1');
    ASSERT(!global_cfg.disassembler_buffer[1].has_branch_target);
    teardown();

    /* Rebased raw file: pointers in raw code already include the base. */
    const uint8_t rebased_code[] = { 0xff, 0x15, 0x20, 0x00, 0x01, 0x00 }; /* call [0x10020] */
    memcpy(raw, rebased_code, sizeof(rebased_code));
    put32_le_d(raw + 0x20, 0x10030);
    setup_with_bytes(raw, sizeof(raw));
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_32;
    global_cfg.has_rebase = 1;
    global_cfg.rebase_delta = 0x10000;
    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
    ASSERT(global_cfg.disassembler_buffer[0].has_branch_target);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].branch_target, (size_t)0x30);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].branch_target_addr, UINT64_C(0x10030));
    teardown();

    /* ELF64 PIE (ET_DYN mapped at vaddr 0): NULL GOT slot must not point to offset 0! */
    uint8_t pie[0x200] = {0};
    memcpy(pie, "\x7f" "ELF\2\1\1", 7);
    put16_le_d(pie + 16, 3);                    /* ET_DYN */
    put16_le_d(pie + 18, 62);                   /* EM_X86_64 */
    put32_le_d(pie + 20, 1);
    put64_le_d(pie + 24, 0x100);                /* e_entry */
    put64_le_d(pie + 32, 0x40);                 /* e_phoff */
    put16_le_d(pie + 52, 64);
    put16_le_d(pie + 54, 56);
    put16_le_d(pie + 56, 1);
    put32_le_d(pie + 0x40 + 0, 1);              /* PT_LOAD vaddr=0 off=0 size=0x200 */
    put32_le_d(pie + 0x40 + 4, 7);
    put64_le_d(pie + 0x40 + 32, 0x200);
    put64_le_d(pie + 0x40 + 40, 0x200);
    /* 0x100: call [rip+0x7a] -> slot 0x180 (NULL)
       0x106: call [rip+0x7c] -> slot 0x188 (0x140) */
    const uint8_t pie_code[] = {
        0xff, 0x15, 0x7a, 0x00, 0x00, 0x00,
        0xff, 0x15, 0x7c, 0x00, 0x00, 0x00,
    };
    memcpy(pie + 0x100, pie_code, sizeof(pie_code));
    pie[0x140] = 0xc3;
    put64_le_d(pie + 0x180, 0);
    put64_le_d(pie + 0x188, 0x140);

    setup_with_bytes(pie, sizeof(pie));
    architecture_detect_file();
    ASSERT_EQ(disassemble_block(0x100), EXIT_SUCCESS);
    const disassemblerRow *pie_null = NULL, *pie_valid = NULL;
    for (size_t i = 0; i < global_cfg.screenrows; ++i) {
        if (global_cfg.disassembler_buffer[i].start_byte == 0x100)
            pie_null = &global_cfg.disassembler_buffer[i];
        else if (global_cfg.disassembler_buffer[i].start_byte == 0x106)
            pie_valid = &global_cfg.disassembler_buffer[i];
    }
    ASSERT(pie_null != NULL && pie_valid != NULL);
    ASSERT(!pie_null->has_branch_target);
    ASSERT(pie_valid->has_branch_target);
    ASSERT(pie_valid->branch_is_indirect);
    ASSERT_EQ(pie_valid->branch_target, (size_t)0x140);
    ASSERT_EQ(pie_valid->jump_key, '1');
    teardown();

    /* Mach-O 64 MH_OBJECT: a call without a relocation has its operand, but the linker has
       yet to fill in the pointer there. */
    uint8_t macho[0x200] = {0};
    put32_le_d(macho + 0, 0xfeedfacfu);         /* MH_MAGIC_64 */
    put32_le_d(macho + 4, 0x01000007u);         /* CPU_TYPE_X86_64 */
    put32_le_d(macho + 12, 1u);                 /* MH_OBJECT */
    put32_le_d(macho + 16, 1u);                 /* ncmds = 1 */
    put32_le_d(macho + 20, 72u + 80u);          /* sizeofcmds */
    /* LC_SEGMENT_64 (0x19), 1 section (__TEXT,__text at off 0x100, addr 0, size 0x40) */
    put32_le_d(macho + 32, 0x19u);
    put32_le_d(macho + 36, 72u + 80u);
    put64_le_d(macho + 32 + 24, 0);             /* vmaddr */
    put64_le_d(macho + 32 + 32, 0x40);          /* vmsize */
    put64_le_d(macho + 32 + 40, 0x100);         /* fileoff */
    put64_le_d(macho + 32 + 48, 0x40);          /* filesize */
    put32_le_d(macho + 32 + 64, 1u);            /* nsects */
    memcpy(macho + 32 + 72, "__text", 6);
    memcpy(macho + 32 + 72 + 16, "__TEXT", 6);
    put64_le_d(macho + 32 + 72 + 32, 0);        /* addr */
    put64_le_d(macho + 32 + 72 + 40, 0x40);     /* size */
    put32_le_d(macho + 32 + 72 + 48, 0x100);    /* offset */
    put32_le_d(macho + 32 + 72 + 64, 0x80000400u); /* S_ATTR_PURE_INSTRUCTIONS */
    /* At off 0x100: call [rip + 0x10] -> slot at off 0x116 holding 0x20 (mapped!) */
    const uint8_t obj_call[] = { 0xff, 0x15, 0x10, 0x00, 0x00, 0x00 };
    memcpy(macho + 0x100, obj_call, sizeof(obj_call));
    put64_le_d(macho + 0x116, 0x20);
    setup_with_bytes(macho, sizeof(macho));
    architecture_detect_file();
    ASSERT_EQ(disassemble_block(0x100), EXIT_SUCCESS);
    ASSERT(!row_at(0x100)[0].has_branch_target);
    ASSERT(!row_at(0x100)[0].branch_is_indirect);
    ASSERT(row_at(0x100)[0].has_mem_target);
    ASSERT_EQ(row_at(0x100)[0].mem_target_offset, (size_t)0x116);
    teardown();
}

/* Until a PE file is loaded, its import slots hold the RVAs of names. With a low image base
   such an RVA, here 0x2080, can be taken for an address inside the file. */
static void test_import_slots_give_no_branch_target(void) {
    uint8_t pe[0x800];
    build_test_pe32(pe, sizeof(pe));
    put32_le_d(pe + 0x98 + 28, 0x1000);                 /* ImageBase */
    const uint8_t code[] = {
        0xff, 0x15, 0x00, 0x30, 0x00, 0x00,             /* call [0x3000], the import slot */
        0xff, 0x15, 0x08, 0x30, 0x00, 0x00,             /* call [0x3008], a pointer */
    };
    memcpy(pe + 0x200, code, sizeof(code));
    put32_le_d(pe + 0x408, 0x2010);
    for (int rebased = 0; rebased < 2; ++rebased) {
        ASSERT(open_pe(pe, sizeof(pe), 120));
        if (rebased) {
            global_cfg.has_rebase = 1;
            global_cfg.rebase_delta = 0x500000;
            disassembler_clear_cache();
            ASSERT_EQ(disassemble_block(0x200), EXIT_SUCCESS);
        }
        const disassemblerRow *rows = row_at(0x200);
        ASSERT(!rebased || rows[0].address == 0x502000);
        ASSERT(!rows[0].has_branch_target && !rows[0].jump_key);
        ASSERT(disassembler_operand_name(&rows[0]) != NULL);
        ASSERT(rows[1].has_branch_target && rows[1].branch_is_indirect);
        ASSERT_EQ(rows[1].branch_target, (size_t)0x210);
        close_pe();
    }
}

/* A row shows the whole target address or none of it, always the key, and a comment before
   names. The instruction itself comes first in a narrow window. */
static void test_indirect_branch_row_keeps_comment_and_key(void) {
    static const char text[] = "call *0x00000020", address[] = " -> 0x30";
    static const char note[] = " ; map the shared section";
    uint8_t raw[0x40] = {0xff, 0x15, 0x20};
    raw[0x20] = 0x30;
    append_buffer ab = ABUF_INIT;
    for (int names = 0; names < 4; ++names) {
        for (size_t columns = 24; columns <= 200; ++columns) {
            setup_with_bytes(raw, sizeof(raw));
            global_cfg.screencols = columns;
            global_cfg.disassembler_mode = MODE_LONG_COMPAT_32;
            ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
            if (names & 1)
                ASSERT(names_set_symbol(0x20, "pointer_to_the_function"));
            if (names & 2)
                ASSERT(names_set_symbol(0x30, "function_that_maps"));
            ASSERT(names_set_comment(0, note + 3));
            draw_instruction(&ab, &global_cfg.disassembler_buffer[0], 0);
            ASSERT(ab.len <= columns + 32);             /* The escapes of the cursor row. */
            append_to_buffer(&ab, "", 1);
            ASSERT(strstr(ab.buffer, " [1]") != NULL);
            const char *start = strstr(ab.buffer, text), *arrow = strstr(ab.buffer, " ->");
            size_t cells = columns - 10 - (columns >= 10 + 56 ? 32 : 0) - 4;
            size_t used = sizeof(text) - 1 + sizeof(address) - 1;
            if (cells > sizeof(text) - 1)
                ASSERT(start != NULL);
            ASSERT_EQ(arrow != NULL, cells >= used);
            if (arrow)
                ASSERT(!strncmp(arrow, address, sizeof(address) - 1));
            if (cells >= used + sizeof(note) - 1)
                ASSERT(strstr(ab.buffer, note) != NULL);
            else if (cells > used + 4)
                ASSERT(strstr(ab.buffer, " ; ") != NULL);
            if (columns == 200) {
                ASSERT_EQ(strstr(ab.buffer, " <pointer_to_the_function> -> 0x30") != NULL, names & 1);
                ASSERT_EQ(strstr(ab.buffer, " -> 0x30 <function_that_maps>") != NULL, names >> 1);
            }
            free_append_buffer(&ab);
            names_clear();
            teardown();
        }
    }
}

static void test_indirect_branch_pending_hex_edit(void) {
    uint8_t raw[0x40];
    memset(raw, 0x90, sizeof(raw));
    const uint8_t code[] = { 0xff, 0x15, 0x20, 0x00, 0x00, 0x00 }; /* call [0x20] */
    memcpy(raw, code, sizeof(code));
    put32_le_d(raw + 0x20, 0x30);
    raw[0x30] = 0xc3;
    raw[0x34] = 0xc3;

    TEST_PATH(raw_path);
    test_path(raw_path, "indirect_edit.bin");
    FILE *fp = fopen(raw_path, "wb");
    ASSERT(fp != NULL);
    ASSERT_EQ(fwrite(raw, 1, sizeof(raw), fp), sizeof(raw));
    fclose(fp);

    RESET_GLOBAL_CFG();
    init_editor(10, 80);
    ASSERT(open_file(raw_path));
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_32;
    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].branch_target, (size_t)0x30);

    /* Stage a pending hex edit changing the pointer from 0x30 to 0x34. */
    ASSERT(hex_edit_preview());
    ASSERT(hex_edit_set_byte(0x20, 0x34));
    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].branch_target, (size_t)0x34);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].branch_target_addr, UINT64_C(0x34));

    hex_edit_cancel();
    ASSERT_EQ(disassemble_block(0), EXIT_SUCCESS);
    ASSERT_EQ(global_cfg.disassembler_buffer[0].branch_target, (size_t)0x30);

    fclose(global_cfg.fp);
    global_cfg.fp = NULL;
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    teardown();
    unlink(raw_path);
}

static void build_test_le_vxd(uint8_t *le, size_t total, size_t datapage,
                              const uint8_t *code, size_t code_len) {
    memset(le, 0, total);
    memcpy(le, "MZ", 2);
    put16_le_d(le + 2, 0x80);
    put16_le_d(le + 4, 1);
    put16_le_d(le + 8, 4);
    put32_le_d(le + 60, 0x80);

    uint8_t *h = le + 0x80;
    memcpy(h, "LE", 2);
    put16_le_d(h + 8, 2);      /* 386 */
    put32_le_d(h + 0x14, 1);   /* 1 page */
    put32_le_d(h + 0x18, 1);   /* start_obj = 1 */
    put32_le_d(h + 0x1c, 0);   /* eip = 0 */
    put32_le_d(h + 0x28, 4096);
    put32_le_d(h + 0x2c, (uint32_t)(total - datapage));
    put32_le_d(h + 0x40, 0xb0);
    put32_le_d(h + 0x44, 1);
    put32_le_d(h + 0x48, 0xc8);
    put32_le_d(h + 0x80, (uint32_t)datapage);
    put32_le_d(h + 0xb0, (uint32_t)(total - datapage));
    put32_le_d(h + 0xb4, 0x10000);
    put32_le_d(h + 0xb8, 0x2005);
    put32_le_d(h + 0xbc, 1);
    put32_le_d(h + 0xc0, 1);
    h[0xca] = 1;               /* LE page 1 */
    memcpy(le + datapage, code, code_len);
}

static void test_le_vmm_file_formats_overrides_and_errors(void) {
    const size_t datapage = 0x200;
    const size_t total = datapage + 0x100;
    const uint8_t vxd_code[] = {
        0xCD, 0x20, 0x00, 0x00, 0x01, 0x00, /* 0: VMMcall 0001.0000 (overridden) */
        0xCD, 0x20, 0x53, 0x00, 0x01, 0x00, /* 1: VMMcall 0001.0053 (builtin fallback) */
        0xCD, 0x20, 0x02, 0x80, 0x01, 0x00, /* 2: VMMjmp  0001.0002 (overridden via VMM.0002) */
        0xCD, 0x20, 0x01, 0x00, 0x56, 0x04, /* 3: VxDcall 0456.0001 ([0x0456 CustomDrv]) */
        0xCD, 0x20, 0x02, 0x80, 0x56, 0x04, /* 4: VxDjmp  0456.0002 (CustomDrv.0002) */
        0xCD, 0x20, 0x03, 0x00, 0x57, 0x04, /* 5: VxDcall 0457.0003 ([0457:ColonDrv]) */
        0xCD, 0x20, 0x04, 0x00, 0x58, 0x04, /* 6: VxDcall 0458.0004 ([0458] unnamed VxD) */
        0xCD, 0x20, 0x01, 0x00, 0x59, 0x04, /* 7: VxDcall 0459.0001 (VxD 0459 + dot) */
        0xCD, 0x20, 0x02, 0x00, 0x5A, 0x04, /* 8: VxDcall 045A.0002 (0x045A = EqDrv + colon) */
        0xCD, 0x20, 0x03, 0x00, 0x5B, 0x04, /* 9: VxDcall 045B.0003 (045Bh: ColDrv + 3-token) */
        0xCD, 0x20, 0x00, 0x00, 0x0A, 0x00, /* 10: VxDcall 000A.0000 (VDD override) */
        0xCD, 0x20, 0x03, 0x00, 0x0A, 0x00, /* 11: VxDcall 000A.0003 (VDD builtin fallback) */
        0xCD, 0x20, 0x01, 0x00, 0x00, 0x05, /* 12: VxDcall 0500.0001 (classic HIEW.VMM style) */
        0xCD, 0x20, 0x02, 0x80, 0x01, 0x05, /* 13: VxDjmp  0501.0002 (classic HIEW.VMM style) */
    };
    uint8_t *le = malloc(total);
    ASSERT_NE(le, NULL);
    build_test_le_vxd(le, total, datapage, vxd_code, sizeof(vxd_code));

    setup_with_bytes(le, total);
    free_disassembler_buffer();
    global_cfg.screenrows = 32;
    global_cfg.disassembler_buffer = calloc(global_cfg.screenrows, sizeof(disassemblerRow));
    ASSERT_NE(global_cfg.disassembler_buffer, NULL);
    architecture_detect_file();
    disassembler_reset_vmm();

    /* First load classic unindented-VxD + indented-service format, plus CRLF & comments. */
    const char *classic_vmm =
        "; Classic HIEW.VMM format\r\n"
        "# Hash comment\r\n"
        "\r\n"
        "0500 ClassicDrv ; trailing comment\r\n"
        "    0001 Classic_First\r\n"
        "    0001 Classic_Final # later entry overrides earlier\r\n"
        "0501 SecondDrv\r\n"
        "\t0002h Second_Op\r\n";
    ASSERT(disassembler_load_vmm_bytes(classic_vmm, strlen(classic_vmm)));
    ASSERT_EQ(disassemble_block(datapage), EXIT_SUCCESS);
    ASSERT_STR_EQ(row_at(datapage)[12].diss_str, "VxDcall ClassicDrv.Classic_Final");
    ASSERT_STR_EQ(row_at(datapage)[13].diss_str, "VxDjmp SecondDrv.Second_Op");
    /* Built-ins still work when not overridden. */
    ASSERT_STR_EQ(row_at(datapage)[0].diss_str, "VMMcall Get_VMM_Version");
    ASSERT_STR_EQ(row_at(datapage)[1].diss_str, "VMMcall _PageAllocate");

    /* Load comprehensive file exercising section, explicit, dot/colon, name-ref, and 3-token forms. */
    const char *full_vmm =
        "; Mixed hiew.vmm syntax test\n"
        "0500 ClassicDrv\n"
        "  0001 Classic_FromFile\n"
        "0501 SecondDrv\n"
        "  0002 Second_FromFile\n"
        "VxD 0459 ExplicitDrv\n"
        "0x045A = EqDrv\n"
        "045Bh: ColDrv\n"
        "0459.0001 DotSvc\n"
        "0x045A:0002h ColonSvc\n"
        "045B 0003 ThreeTokSvc\n"
        "[VMM]\n"
        "0000 Custom_VMM_Version\n"
        "vmm.0002 Custom_Test_Cur_VM\n"
        "[0x0456 CustomDrv]\n"
        "0001 First_Svc\n"
        "customdrv.0002 ByName_Svc\n"
        "[0457:ColonDrv]\n"
        "0003 Colon_Sec_Svc\n"
        "[0458]\n"
        "0004 Unnamed_Vxd_Svc\n"
        "[000A VDD]\n"
        "0000 Custom_VDD_Ver\n";
    TEST_PATH(vmm_path);
    test_path(vmm_path, "custom.vmm");
    FILE *fp = fopen(vmm_path, "wb");
    ASSERT(fp != NULL);
    ASSERT_EQ(fwrite(full_vmm, 1, strlen(full_vmm), fp), strlen(full_vmm));
    ASSERT_EQ(fclose(fp), 0);

    ASSERT(disassembler_load_vmm_file(vmm_path));
    ASSERT_EQ(disassemble_block(datapage), EXIT_SUCCESS);
    const char *expected[] = {
        "VMMcall Custom_VMM_Version",
        "VMMcall _PageAllocate",
        "VMMjmp Custom_Test_Cur_VM",
        "VxDcall CustomDrv.First_Svc",
        "VxDjmp CustomDrv.ByName_Svc",
        "VxDcall ColonDrv.Colon_Sec_Svc",
        "VxDcall 0458h.Unnamed_Vxd_Svc",
        "VxDcall ExplicitDrv.DotSvc",
        "VxDcall EqDrv.ColonSvc",
        "VxDcall ColDrv.ThreeTokSvc",
        "VxDcall VDD.Custom_VDD_Ver",
        "VxDcall VDD.Hide_Cursor",
        "VxDcall ClassicDrv.Classic_FromFile",
        "VxDjmp SecondDrv.Second_FromFile",
    };
    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i)
        ASSERT_STR_EQ(row_at(datapage)[i].diss_str, expected[i]);

    /* Reject malformed inputs, NUL bytes, and oversized files while keeping prior names intact. */
    static const char *const bad_inputs[] = {
        "[0001 VMM\n",                     /* unclosed bracket */
        "[]\n",                            /* empty bracket */
        "[NoSuchVxD]\n0001 Svc\n",         /* unknown section name */
        "[0000 ZeroVxD]\n",                /* vxd_id == 0 */
        "0000 ZeroVxD\n",                  /* unindented vxd_id == 0 */
        "VxD 0000 ZeroVxD\n",              /* explicit vxd_id == 0 */
        "0001.8000 HighBitSvc\n",          /* service_id > 0x7FFF */
        "[0001]\n8000 HighBitSvc\n",       /* section service_id > 0x7FFF */
        "  0001 OrphanSvc\n",              /* indented service without current VxD */
        "0001 0002 Svc ExtraToken\n",      /* too many tokens */
        "garbage\n",                       /* unrecognized single token */
        "0001.0001 \x01""BadCtrl\n",       /* control char in name */
        "0001.0001 "
        "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\n", /* 64-char name */
    };
    for (size_t i = 0; i < sizeof(bad_inputs) / sizeof(bad_inputs[0]); ++i)
        ASSERT(!disassembler_load_vmm_bytes(bad_inputs[i], strlen(bad_inputs[i])));

    ASSERT(!disassembler_load_vmm_bytes(NULL, 0));
    const char with_nul[] = "0001.0000 Good\0\n";
    ASSERT(!disassembler_load_vmm_bytes(with_nul, sizeof(with_nul) - 1));
    ASSERT(!disassembler_load_vmm_file("/tmp/lhiew-nonexistent-vmm-file-999999.vmm"));

    /* Oversized file (> 2 MiB) is rejected cleanly. */
    TEST_PATH(big_path);
    test_path(big_path, "oversized.vmm");
    const size_t over_size = 2u * 1024u * 1024u + 1u;
    char *big_buf = malloc(over_size);
    ASSERT_NE(big_buf, NULL);
    memset(big_buf, '\n', over_size);
    ASSERT(!disassembler_load_vmm_bytes(big_buf, over_size));
    fp = fopen(big_path, "wb");
    ASSERT(fp != NULL);
    ASSERT_EQ(fwrite(big_buf, 1, over_size, fp), over_size);
    ASSERT_EQ(fclose(fp), 0);
    free(big_buf);
    ASSERT(!disassembler_load_vmm_file(big_path));
    unlink(big_path);

    /* Previous valid custom VMM table remained completely untouched after all failures. */
    ASSERT_EQ(disassemble_block(datapage), EXIT_SUCCESS);
    ASSERT_STR_EQ(row_at(datapage)[0].diss_str, "VMMcall Custom_VMM_Version");
    ASSERT_STR_EQ(row_at(datapage)[3].diss_str, "VxDcall CustomDrv.First_Svc");

    /* 63-char name (exact max) is accepted. */
    const char *max_name_vmm =
        "0001.0000 AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\n";
    ASSERT(disassembler_load_vmm_bytes(max_name_vmm, strlen(max_name_vmm)));
    ASSERT_EQ(disassemble_block(datapage), EXIT_SUCCESS);
    ASSERT_STR_EQ(row_at(datapage)[0].diss_str,
                  "VMMcall AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");

    /* Reset restores built-in names and forgets custom VxDs. */
    disassembler_reset_vmm();
    ASSERT_EQ(disassemble_block(datapage), EXIT_SUCCESS);
    ASSERT_STR_EQ(row_at(datapage)[0].diss_str, "VMMcall Get_VMM_Version");
    ASSERT_STR_EQ(row_at(datapage)[3].diss_str, "VxDcall 0456h.0001h");
    ASSERT_STR_EQ(row_at(datapage)[10].diss_str, "VxDcall VDD.Get_Version");

    unlink(vmm_path);
    teardown();
    free(le);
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
    RUN_TEST(test_branch_targets_ignore_the_address_size);
    RUN_TEST(test_disassemble_tall_window);
    RUN_TEST(test_disassemble_empty_or_unreadable_file);
    RUN_TEST(test_disassemble_without_visible_rows_or_buffer);
    RUN_TEST(test_free_disassembler_buffer_null_safe);
    RUN_TEST(test_disassemble_respects_nested_section_mapping);
    RUN_TEST(test_disassemble_intel_vs_att_syntax);
    RUN_TEST(test_disassemble_forced_resync);
    RUN_TEST(test_disassemble_pack_nops_and_int3);
    RUN_TEST(test_disassemble_direct_branch_x86_and_jump_stack);
    RUN_TEST(test_jump_table_sets_the_keys);
    RUN_TEST(test_disassemble_direct_branch_arm_aarch64_riscv);
    RUN_TEST(test_le_vxdcall_and_vmmcall_decoding);
    RUN_TEST(test_le_vmm_file_formats_overrides_and_errors);
    RUN_TEST(test_ne_16bit_branch_target_uses_segment_address);
    RUN_TEST(test_16bit_branches_beyond_64k_keep_their_segment);
    RUN_TEST(test_object_file_branches_stay_in_their_section);
    RUN_TEST(test_executable_collect_symbols_priority_and_lookup);
    RUN_TEST(test_operand_names_pe32_import_export_and_user_override);
    RUN_TEST(test_rows_before_a_region_keep_the_cursor_centered);
    RUN_TEST(test_operand_names_follow_edits);
    RUN_TEST(test_arm_exports_name_thumb_code);
    RUN_TEST(test_long_operand_name_leaves_room_for_the_jump_key);
    RUN_TEST(test_operand_names_pe64_rip_relative_import);
    RUN_TEST(test_import_names_on_data_operands_and_stubs);
    RUN_TEST(test_operand_names_elf64_symtab_and_rebase);
    RUN_TEST(test_indirect_branch_rip_relative_x86_64);
    RUN_TEST(test_indirect_branch_x86_32_absolute_and_guards);
    RUN_TEST(test_indirect_branch_raw_file_and_pie_null_slot);
    RUN_TEST(test_import_slots_give_no_branch_target);
    RUN_TEST(test_indirect_branch_row_keeps_comment_and_key);
    RUN_TEST(test_indirect_branch_pending_hex_edit);
    TEST_REPORT();
}
