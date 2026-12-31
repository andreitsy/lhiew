#include "lhiew/types.h"
#include "lhiew/crypt.h"
#include "lhiew/append_buffer.h"
#include "lhiew/block.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"
#include "lhiew/input.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"

#include "test_harness.h"

#include <string.h>
#include <unistd.h>

static void test_compile_cry_header_comments_and_numbers(void) {
    const char *src =
        "; Leading comment\n"
        "\n"
        "[HiewCrypt 6.70]\n"
        "; Rolling key decryptor\n"
        "1. mov dx, 0       ; init counter\n"
        "2. XOR ax, dx      ; mask word\n"
        "3. add dx, 1t      ; decimal increment\n"
        "4. loop 2          ; repeat from line 2\n"
        "; trailing comment\n";
    cryptProgram prog;
    char err[128] = {0};
    ASSERT(crypt_compile(src, strlen(src), &prog, err, sizeof(err)));
    ASSERT_EQ((size_t)4, prog.count);
    ASSERT_EQ(CRYPT_OP_MOV, prog.instrs[0].op);
    ASSERT_EQ(CRYPT_OP_XOR, prog.instrs[1].op);
    ASSERT_EQ(CRYPT_OP_ADD, prog.instrs[2].op);
    ASSERT_EQ((uint64_t)1, prog.instrs[2].imm);
    ASSERT_EQ(CRYPT_OP_LOOP, prog.instrs[3].op);
    ASSERT_EQ((uint64_t)1, prog.instrs[3].imm); /* 0-based index of line 2 */
}

static void test_immediate_formats(void) {
    /* 0x10 = 16, 10h = 16, 10 = 16 (Hiew hex default), 10t = 10 (decimal) */
    const char *src =
        "ADD eax, 0x10\n"
        "ADD eax, 10h\n"
        "ADD eax, 10\n"
        "ADD eax, 10t\n"
        "LOOP 1\n";
    cryptProgram prog;
    char err[128] = {0};
    ASSERT(crypt_compile(src, strlen(src), &prog, err, sizeof(err)));

    uint8_t buf[4] = {0, 0, 0, 0};
    ASSERT(crypt_apply_buffer(&prog, buf, sizeof(buf), 4, err, sizeof(err)));
    /* 16 + 16 + 16 + 10 = 58 = 0x3A */
    ASSERT_EQ((uint8_t)58, buf[0]);
    ASSERT_EQ((uint8_t)0, buf[1]);
    ASSERT_EQ((uint8_t)0, buf[2]);
    ASSERT_EQ((uint8_t)0, buf[3]);
}

static void test_widths_1_2_4_8_and_trailing_bytes(void) {
    cryptProgram prog;
    char err[128] = {0};

    /* Width 1: XOR al, 0aah */
    const char *p1 = "XOR al, 0aah\nLOOP 1\n";
    ASSERT(crypt_compile(p1, strlen(p1), &prog, err, sizeof(err)));
    uint8_t b1[3] = {0x00, 0x55, 0xAA};
    ASSERT(crypt_apply_buffer(&prog, b1, sizeof(b1), 1, err, sizeof(err)));
    ASSERT_EQ((uint8_t)0xAA, b1[0]);
    ASSERT_EQ((uint8_t)0xFF, b1[1]);
    ASSERT_EQ((uint8_t)0x00, b1[2]);

    /* Width 2: ADD ax, 0x0102 with 1 trailing byte untouched */
    const char *p2 = "ADD ax, 0x0102\nLOOP 1\n";
    ASSERT(crypt_compile(p2, strlen(p2), &prog, err, sizeof(err)));
    uint8_t b2[5] = {0x10, 0x20, 0xFE, 0xFF, 0x77};
    ASSERT(crypt_apply_buffer(&prog, b2, sizeof(b2), 2, err, sizeof(err)));
    /* 0x2010 + 0x0102 = 0x2112 -> LE {0x12, 0x21} */
    /* 0xFFFE + 0x0102 = 0x0100 (mod 2^16) -> LE {0x00, 0x01} */
    /* trailing 0x77 untouched */
    ASSERT_EQ((uint8_t)0x12, b2[0]);
    ASSERT_EQ((uint8_t)0x21, b2[1]);
    ASSERT_EQ((uint8_t)0x00, b2[2]);
    ASSERT_EQ((uint8_t)0x01, b2[3]);
    ASSERT_EQ((uint8_t)0x77, b2[4]);

    /* Width 4: XOR eax, 0x11223344 with 2 trailing bytes untouched */
    const char *p4 = "XOR eax, 0x11223344\nLOOP 1\n";
    ASSERT(crypt_compile(p4, strlen(p4), &prog, err, sizeof(err)));
    uint8_t b4[6] = {0x44, 0x33, 0x22, 0x11, 0xDE, 0xAD};
    ASSERT(crypt_apply_buffer(&prog, b4, sizeof(b4), 4, err, sizeof(err)));
    ASSERT_EQ((uint8_t)0x00, b4[0]);
    ASSERT_EQ((uint8_t)0x00, b4[1]);
    ASSERT_EQ((uint8_t)0x00, b4[2]);
    ASSERT_EQ((uint8_t)0x00, b4[3]);
    ASSERT_EQ((uint8_t)0xDE, b4[4]);
    ASSERT_EQ((uint8_t)0xAD, b4[5]);

    /* Width 8: ADD rax, 0x0102030405060708 with 3 trailing bytes untouched */
    const char *p8 = "ADD rax, 0x0102030405060708\nLOOP 1\n";
    ASSERT(crypt_compile(p8, strlen(p8), &prog, err, sizeof(err)));
    uint8_t b8[11] = {0, 0, 0, 0, 0, 0, 0, 0, 0xAA, 0xBB, 0xCC};
    ASSERT(crypt_apply_buffer(&prog, b8, sizeof(b8), 8, err, sizeof(err)));
    const uint8_t exp8[11] = {0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01, 0xAA, 0xBB, 0xCC};
    ASSERT(!memcmp(b8, exp8, sizeof(b8)));
}

static void test_rolling_key_loop_example(void) {
    const char *src =
        "1. MOV dx, 0\n"
        "2. XOR ax, dx\n"
        "3. ADD dx, 1\n"
        "4. LOOP 2\n";
    cryptProgram prog;
    char err[128] = {0};
    ASSERT(crypt_compile(src, strlen(src), &prog, err, sizeof(err)));

    uint8_t buf[8] = {0x10, 0x00, 0x10, 0x00, 0x10, 0x00, 0x10, 0x00};
    ASSERT(crypt_apply_buffer(&prog, buf, sizeof(buf), 2, err, sizeof(err)));
    /* words: 0x0010^0=0x0010, 0x0010^1=0x0011, 0x0010^2=0x0012, 0x0010^3=0x0013 */
    const uint8_t expected[8] = {0x10, 0x00, 0x11, 0x00, 0x12, 0x00, 0x13, 0x00};
    ASSERT(!memcmp(buf, expected, sizeof(buf)));

    /* Applying the same symmetric rolling XOR decrypts back to original. */
    ASSERT(crypt_apply_buffer(&prog, buf, sizeof(buf), 2, err, sizeof(err)));
    const uint8_t orig[8] = {0x10, 0x00, 0x10, 0x00, 0x10, 0x00, 0x10, 0x00};
    ASSERT(!memcmp(buf, orig, sizeof(buf)));
}

static void test_all_instructions_and_extended_regs(void) {
    /* Exercise MOV, XOR, ADD, SUB, AND, OR, ROL, ROR, XCHG, NEG, and R8..R15 + subregs */
    const char *src =
        "MOV r8, rax\n"
        "ADD r8, 5\n"
        "SUB r8, 2\n"
        "MOV r9d, 0x0f0f0f0f\n"
        "AND r8d, r9d\n"
        "OR  r8d, 0x10\n"
        "MOV r10b, 3\n"
        "ROL r8b, r10b\n"
        "ROR r8b, 1\n"
        "XCHG r8b, al\n"
        "NEG al\n"
        "LOOP 1\n";
    cryptProgram prog;
    char err[128] = {0};
    ASSERT(crypt_compile(src, strlen(src), &prog, err, sizeof(err)));

    /* Start with byte 0x04:
       r8 = 4 + 5 - 2 = 7
       r8d = (7 & 0x0f0f0f0f) | 0x10 = 0x17
       ROL8(0x17, 3) = 0xB8
       ROR8(0xB8, 1) = 0x5C
       XCHG -> al = 0x5C
       NEG(0x5C) = 0xA4 */
    uint8_t buf[1] = {0x04};
    ASSERT(crypt_apply_buffer(&prog, buf, 1, 1, err, sizeof(err)));
    ASSERT_EQ((uint8_t)0xA4, buf[0]);

    /* Test AH/BH 8-bit high registers and XCHG al, ah (byte swap of 16-bit word) */
    const char *swap_src =
        "XCHG al, ah\n"
        "LOOP 1\n";
    ASSERT(crypt_compile(swap_src, strlen(swap_src), &prog, err, sizeof(err)));
    uint8_t wbuf[4] = {0x12, 0x34, 0x56, 0x78};
    ASSERT(crypt_apply_buffer(&prog, wbuf, 4, 2, err, sizeof(err)));
    const uint8_t wexp[4] = {0x34, 0x12, 0x78, 0x56};
    ASSERT(!memcmp(wbuf, wexp, 4));
}

static void test_mul_and_div_with_rdx_remainder(void) {
    /* MUL imm, DIV imm, and check remainder in RDX */
    const char *src =
        "MUL 10t\n"
        "DIV 7t\n"
        "MOV rbx, rdx\n"     /* save remainder */
        "MUL 100t\n"
        "ADD rax, rbx\n"     /* encode quotient*100 + remainder */
        "LOOP 1\n";
    cryptProgram prog;
    char err[128] = {0};
    ASSERT(crypt_compile(src, strlen(src), &prog, err, sizeof(err)));

    /* Input = 5: 5*10 = 50; 50/7 = 7 rem 1; 7*100 + 1 = 701 = 0x02BD */
    uint8_t buf[2] = {5, 0};
    ASSERT(crypt_apply_buffer(&prog, buf, 2, 2, err, sizeof(err)));
    ASSERT_EQ((uint8_t)0xBD, buf[0]);
    ASSERT_EQ((uint8_t)0x02, buf[1]);

    /* MUL reg and DIV reg */
    const char *reg_src =
        "MOV r11, 6t\n"
        "MOV r12, 4t\n"
        "MUL r11\n"
        "DIV r12\n"
        "MOV rax, rdx\n"     /* output remainder only */
        "LOOP 3\n";
    ASSERT(crypt_compile(reg_src, strlen(reg_src), &prog, err, sizeof(err)));
    /* Input = 3: 3*6=18, 18%4=2. Input = 5: 5*6=30, 30%4=2. Input = 2: 2*6=12, 12%4=0 */
    uint8_t rbuf[3] = {3, 5, 2};
    ASSERT(crypt_apply_buffer(&prog, rbuf, 3, 1, err, sizeof(err)));
    ASSERT_EQ((uint8_t)2, rbuf[0]);
    ASSERT_EQ((uint8_t)2, rbuf[1]);
    ASSERT_EQ((uint8_t)0, rbuf[2]);
}

static void test_div_by_zero_detected(void) {
    cryptProgram prog;
    char err[128] = {0};
    uint8_t buf[4] = {10, 20, 30, 40};

    /* Immediate DIV 0 */
    const char *src1 = "DIV 0\nLOOP 1\n";
    ASSERT(crypt_compile(src1, strlen(src1), &prog, err, sizeof(err)));
    ASSERT(!crypt_apply_buffer(&prog, buf, sizeof(buf), 1, err, sizeof(err)));
    ASSERT(strstr(err, "division by zero") != NULL);

    /* Register DIV with zero value */
    const char *src2 = "MOV rbx, 0\nDIV rbx\nLOOP 2\n";
    ASSERT(crypt_compile(src2, strlen(src2), &prog, err, sizeof(err)));
    err[0] = '\0';
    ASSERT(!crypt_apply_buffer(&prog, buf, sizeof(buf), 1, err, sizeof(err)));
    ASSERT(strstr(err, "division by zero") != NULL);
}

static void test_rol_ror_width_enforcement(void) {
    cryptProgram prog;
    char err[128] = {0};

    /* Mismatched widths must fail */
    const char *bad1 = "ROL ax, cl\nLOOP 1\n";
    ASSERT(!crypt_compile(bad1, strlen(bad1), &prog, err, sizeof(err)));
    ASSERT(strstr(err, "width mismatch") != NULL);

    const char *bad2 = "ROR eax, cl\nLOOP 1\n";
    ASSERT(!crypt_compile(bad2, strlen(bad2), &prog, err, sizeof(err)));

    const char *bad3 = "ROL rax, cl\nLOOP 1\n";
    ASSERT(!crypt_compile(bad3, strlen(bad3), &prog, err, sizeof(err)));

    /* Same-width reg-reg ROL/ROR must succeed */
    const char *good = "MOV cx, 4\nROL ax, cx\nROR ax, cx\nLOOP 2\n";
    ASSERT(crypt_compile(good, strlen(good), &prog, err, sizeof(err)));
    uint8_t buf[2] = {0x34, 0x12};
    ASSERT(crypt_apply_buffer(&prog, buf, 2, 2, err, sizeof(err)));
    ASSERT_EQ((uint8_t)0x34, buf[0]);
    ASSERT_EQ((uint8_t)0x12, buf[1]);
}

/* Every expected byte here is what Hiew 8.71 writes for the same program and input. */
static void test_registers_keep_what_a_write_leaves_alone(void) {
    static const struct {
        unsigned width;
        const char *source;
        uint8_t expected[16];
    } cases[] = {
        /* AH carries over from byte to byte. */
        {1, "add al,ah\nmov ah,al\nloop 1\n",
         {0x20, 0x41, 0x63, 0x86, 0xaa, 0xcf, 0xf5, 0x1c,
          0x44, 0x6d, 0x97, 0xc2, 0xee, 0x1b, 0x49, 0x78}},
        /* So does the part of RAX above a dword. */
        {4, "rol rax,20\nadd rax,11\nmov rbx,rax\nrol rax,20\nxor rax,rbx\nloop 1\n",
         {0x31, 0x21, 0x22, 0x23, 0x66, 0x04, 0x04, 0x04,
          0x5f, 0x2d, 0x2e, 0x2f, 0x5c, 0x00, 0x00, 0x00}},
        /* A 32-bit write does not clear the upper half. */
        {1, "mov rbx,5\nrol rbx,20\nadd rbx,1\nmov ebx,1\nror rbx,20\nxor al,bl\nloop 1\n",
         {0x25, 0x24, 0x27, 0x26, 0x21, 0x20, 0x23, 0x22,
          0x2d, 0x2c, 0x2f, 0x2e, 0x29, 0x28, 0x2b, 0x2a}},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        cryptProgram program;
        char err[128] = {0};
        uint8_t data[16];
        for (size_t k = 0; k < sizeof(data); ++k)
            data[k] = (uint8_t)(0x20 + k);
        ASSERT(crypt_compile(cases[i].source, strlen(cases[i].source), &program,
                             err, sizeof(err)));
        ASSERT(crypt_apply_buffer(&program, data, sizeof(data), cases[i].width,
                                  err, sizeof(err)));
        ASSERT(!memcmp(data, cases[i].expected, sizeof(data)));
    }
}

static void test_round_trip_encrypt_decrypt(void) {
    /* Encrypt: rolling XOR + ROL 3 + ADD 0x1337 (dword width) */
    const char *enc_src =
        "MOV r15d, 0x12345678\n"
        "XOR eax, r15d\n"
        "ROL eax, 3\n"
        "ADD eax, 0x1337\n"
        "ADD r15d, 0x9e3779b9\n"
        "LOOP 2\n";
    /* Decrypt: reverse order */
    const char *dec_src =
        "MOV r15d, 0x12345678\n"
        "SUB eax, 0x1337\n"
        "ROR eax, 3\n"
        "XOR eax, r15d\n"
        "ADD r15d, 0x9e3779b9\n"
        "LOOP 2\n";

    cryptProgram enc, dec;
    char err[128] = {0};
    ASSERT(crypt_compile(enc_src, strlen(enc_src), &enc, err, sizeof(err)));
    ASSERT(crypt_compile(dec_src, strlen(dec_src), &dec, err, sizeof(err)));

    const uint8_t plain[16] = {
        'H', 'e', 'l', 'l', 'o', ',', ' ', 'C',
        'r', 'y', 'p', 't', ' ', 'V', 'M', '!'
    };
    uint8_t buf[16];
    memcpy(buf, plain, sizeof(buf));

    ASSERT(crypt_apply_buffer(&enc, buf, sizeof(buf), 4, err, sizeof(err)));
    ASSERT(memcmp(buf, plain, sizeof(buf)) != 0);
    ASSERT(crypt_apply_buffer(&dec, buf, sizeof(buf), 4, err, sizeof(err)));
    ASSERT(!memcmp(buf, plain, sizeof(buf)));
}

static void test_invalid_syntax_rejected(void) {
    static const char *const bad_programs[] = {
        "",
        "; only comment\n",
        "XOR al, 1\n",                        /* missing LOOP */
        "LOOP 1\n",                           /* LOOP with no prior instruction */
        "XOR al, 1\nLOOP 0\n",                /* target 0 */
        "XOR al, 1\nLOOP 2\n",                /* target points to LOOP itself */
        "XOR al, 1\nLOOP 1\nXOR al, 2\n",     /* instruction after LOOP */
        "FOO al, 1\nLOOP 1\n",                /* unknown mnemonic */
        "XOR zz, 1\nLOOP 1\n",                /* invalid dst reg */
        "MOV eax, ax\nLOOP 1\n",              /* width mismatch */
        "XCHG al, 5\nLOOP 1\n",               /* XCHG with immediate */
        "NEG 5\nLOOP 1\n",                    /* NEG with immediate */
        "MOV al, 0x100\nLOOP 1\n",            /* immediate overflow for 8-bit reg */
        "XOR al 1\nLOOP 1\n",                 /* missing comma */
        "XOR al, 1, 2\nLOOP 1\n",             /* extra comma/token */
        "NEG al, bl\nLOOP 1\n",               /* extra operand on 1-op */
        "[OtherHeader]\nXOR al, 1\nLOOP 1\n", /* unknown header */
        "XOR al, 1\n[HiewCrypt 6.70]\nLOOP 1\n", /* header after instruction */
    };
    cryptProgram prog;
    char err[128];
    for (size_t i = 0; i < sizeof(bad_programs) / sizeof(bad_programs[0]); ++i) {
        err[0] = '\0';
        ASSERT(!crypt_compile(bad_programs[i], strlen(bad_programs[i]), &prog, err, sizeof(err)));
        ASSERT(err[0] != '\0');
    }

    /* Exceeding CRYPT_MAX_LINES (32) instructions must fail */
    char too_long[1024];
    size_t pos = 0;
    for (int i = 0; i < CRYPT_MAX_LINES; ++i)
        pos += (size_t)snprintf(too_long + pos, sizeof(too_long) - pos, "XOR al, 1\n");
    pos += (size_t)snprintf(too_long + pos, sizeof(too_long) - pos, "LOOP 1\n");
    ASSERT(!crypt_compile(too_long, pos, &prog, err, sizeof(err)));
    ASSERT(strstr(err, "exceeds 32") != NULL);

    /* Invalid unit width in crypt_apply_buffer */
    const char *ok = "XOR al, 1\nLOOP 1\n";
    ASSERT(crypt_compile(ok, strlen(ok), &prog, err, sizeof(err)));
    uint8_t buf[4] = {0};
    ASSERT(!crypt_apply_buffer(&prog, buf, sizeof(buf), 3, err, sizeof(err)));
}

static void test_load_file(void) {
    char path[] = "/tmp/lhiew_test_crypt_XXXXXX";
    int fd = mkstemp(path);
    ASSERT(fd >= 0);
    const char *content =
        "[HiewCrypt 6.70]\n"
        "; Invert bytes\n"
        "1. XOR al, 0ffh\n"
        "2. LOOP 1\n";
    ASSERT(write(fd, content, strlen(content)) == (ssize_t)strlen(content));
    close(fd);

    cryptProgram prog;
    char err[128] = {0};
    ASSERT(crypt_load_file(path, &prog, err, sizeof(err)));
    unlink(path);

    uint8_t buf[2] = {0x0F, 0xF0};
    ASSERT(crypt_apply_buffer(&prog, buf, 2, 1, err, sizeof(err)));
    ASSERT_EQ((uint8_t)0xF0, buf[0]);
    ASSERT_EQ((uint8_t)0x0F, buf[1]);

    ASSERT(!crypt_load_file("/tmp/lhiew_does_not_exist_12345.cry", &prog, err, sizeof(err)));
}

static void test_quick_xor_bytes(void) {
    uint8_t buf[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
    const uint8_t key[2] = {0xAA, 0x55};
    ASSERT(crypt_xor_bytes(buf, sizeof(buf), key, sizeof(key)));
    const uint8_t exp[6] = {0xAA, 0x44, 0x88, 0x66, 0xEE, 0x00};
    ASSERT(!memcmp(buf, exp, sizeof(buf)));

    /* Second pass restores original */
    ASSERT(crypt_xor_bytes(buf, sizeof(buf), key, sizeof(key)));
    const uint8_t orig[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
    ASSERT(!memcmp(buf, orig, sizeof(buf)));

    /* Empty key fails */
    ASSERT(!crypt_xor_bytes(buf, sizeof(buf), key, 0));
}

static void test_apply_and_xor_range_staging(void) {
    RESET_GLOBAL_CFG();
    init_editor(24, 80);

    char path[] = "/tmp/lhiew_test_range_XXXXXX";
    int fd = mkstemp(path);
    ASSERT(fd >= 0);
    const uint8_t data[8] = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80};
    ASSERT(write(fd, data, sizeof(data)) == (ssize_t)sizeof(data));
    close(fd);

    ASSERT(open_file(path));
    ASSERT(hex_edit_preview());

    cryptProgram prog;
    char err[128] = {0};
    const char *src = "XOR al, 0ffh\nLOOP 1\n";
    ASSERT(crypt_compile(src, strlen(src), &prog, err, sizeof(err)));
    ASSERT(crypt_apply_range(&prog, 2, 4, 1, err, sizeof(err)));

    uint8_t out[8] = {0};
    ASSERT(file_read(0, out, sizeof(out)));
    const uint8_t exp1[8] = {0x10, 0x20, 0xCF, 0xBF, 0xAF, 0x9F, 0x70, 0x80};
    ASSERT(!memcmp(out, exp1, sizeof(out)));

    const uint8_t key[2] = {0xFF, 0xFF};
    ASSERT(crypt_xor_range(2, 4, key, 2, err, sizeof(err)));
    ASSERT(file_read(0, out, sizeof(out)));
    ASSERT(!memcmp(out, data, sizeof(out)));

    /* Out-of-bounds range rejected */
    ASSERT(!crypt_apply_range(&prog, 6, 4, 1, err, sizeof(err)));
    ASSERT(!crypt_xor_range(6, 4, key, 2, err, sizeof(err)));

    hex_edit_cancel();
    if (global_cfg.fp)
        fclose(global_cfg.fp);
    free(global_cfg.filename);
    free(global_cfg.disassembler_buffer);
    unlink(path);
    RESET_GLOBAL_CFG();
}

static void dispatch_text(const char *s) {
    for (size_t i = 0; s[i] != '\0'; ++i)
        editor_dispatch_key((unsigned char)s[i]);
}

static void render_to_string(char *out, size_t out_size) {
    append_buffer ab = ABUF_INIT;
    editor_draw_screen(&ab);
    size_t copy = ab.len < out_size - 1 ? ab.len : out_size - 1;
    if (ab.buffer && copy > 0)
        memcpy(out, ab.buffer, copy);
    out[copy] = '\0';
    free_append_buffer(&ab);
}

static void test_viewer_editor_trace_run_undo_and_alt_f3(void) {
    RESET_GLOBAL_CFG();
    init_editor(24, 80);

    char path[] = "/tmp/lhiew_test_crypt_ui_XXXXXX";
    int fd = mkstemp(path);
    ASSERT(fd >= 0);
    const uint8_t orig[8] = {0x10, 0x00, 0x10, 0x00, 0x10, 0x00, 0x10, 0x00};
    ASSERT(write(fd, orig, sizeof(orig)) == (ssize_t)sizeof(orig));
    close(fd);

    char backup_path[128];
    snprintf(backup_path, sizeof(backup_path), "%s.backup", path);

    ASSERT(open_file(path));

    /* Outside edit mode, Ctrl-F7 runs FindOtherByte and does not open Crypt editor. */
    editor_dispatch_key(CTRL_F7);
    ASSERT(!crypt_viewer_is_open());

    /* Mark all 8 bytes in hex view, then enter F3 edit mode. */
    editor_change_mode(HEX_MODE);
    ASSERT(block_select_all());
    editor_dispatch_key(F3_KEY);
    ASSERT(global_cfg.editing);

    /* Alt-F3 with empty program opens the Crypt editor instead of running. */
    editor_dispatch_key(ALT_F3);
    ASSERT(crypt_viewer_is_open());
    editor_dispatch_key('\x1b');
    ASSERT(!crypt_viewer_is_open());

    /* Open Crypt editor with Ctrl-F7 and cycle Tab width: 1 -> 2 -> 4 -> 8 -> 1 -> 2 (Word). */
    editor_dispatch_key(CTRL_F7);
    ASSERT(crypt_viewer_is_open());
    editor_dispatch_key('\t');
    editor_dispatch_key('\t');
    editor_dispatch_key('\t');
    editor_dispatch_key('\t');
    editor_dispatch_key('\t');

    /* Type a multi-line rolling-XOR word program, exercising Backspace and line merge. */
    dispatch_text("mov dx, 0x");
    editor_dispatch_key(127); /* Delete 'x' -> "mov dx, 0" */
    editor_dispatch_key('\r');
    editor_dispatch_key('\r');
    editor_dispatch_key(127); /* Merge extra empty line */
    dispatch_text("xor ax, dx");
    editor_dispatch_key('\r');
    dispatch_text("add dx, 1");
    editor_dispatch_key('\r');
    dispatch_text("loop 2");

    /* Reset trace with F5 and verify rendered frame shows Crypt Editor & initial RAX=0x10. */
    char frame[8192];
    editor_dispatch_key(F5_KEY);
    render_to_string(frame, sizeof(frame));
    ASSERT(strstr(frame, "Crypt Editor [width=2 Word") != NULL);
    ASSERT(strstr(frame, "=> 1. mov dx, 0") != NULL);
    ASSERT(strstr(frame, "RAX=0000000000000010") != NULL);
    ASSERT(strstr(frame, "RDX=0000000000000000") != NULL);

    /* Step through instructions 1..4 with F8 and verify live register trace updates. */
    editor_dispatch_key(F8_KEY); /* 1. mov dx, 0 */
    editor_dispatch_key(F8_KEY); /* 2. xor ax, dx */
    editor_dispatch_key(F8_KEY); /* 3. add dx, 1 -> RDX becomes 1, next is => 4. loop 2 */
    render_to_string(frame, sizeof(frame));
    ASSERT(strstr(frame, "=> 4. loop 2") != NULL);
    ASSERT(strstr(frame, "RDX=0000000000000001") != NULL);

    editor_dispatch_key(F8_KEY); /* 4. loop 2 -> advances to word 1, jumps to => 2. xor ax, dx */
    render_to_string(frame, sizeof(frame));
    ASSERT(strstr(frame, "=> 2. xor ax, dx") != NULL);

    /* Tracing never modifies staged bytes before F7 run. */
    uint8_t cur[8] = {0};
    ASSERT(file_read(0, cur, sizeof(cur)));
    ASSERT(!memcmp(cur, orig, sizeof(orig)));

    /* Run over marked block with F7: closes Crypt editor and stages transformed words. */
    editor_dispatch_key(F7_KEY);
    ASSERT(!crypt_viewer_is_open());
    const uint8_t expected[8] = {0x10, 0x00, 0x11, 0x00, 0x12, 0x00, 0x13, 0x00};
    ASSERT(file_read(0, cur, sizeof(cur)));
    ASSERT(!memcmp(cur, expected, sizeof(expected)));
    ASSERT_EQ((size_t)1, hex_edit_undo_count());

    /* Single Ctrl-U undoes the entire block transformation atomically. */
    editor_dispatch_key(CTRL_KEY('u'));
    ASSERT(file_read(0, cur, sizeof(cur)));
    ASSERT(!memcmp(cur, orig, sizeof(orig)));

    /* Alt-F3 while editing immediately re-runs the retained program over the block. */
    editor_dispatch_key(ALT_F3);
    ASSERT(!crypt_viewer_is_open());
    ASSERT(file_read(0, cur, sizeof(cur)));
    ASSERT(!memcmp(cur, expected, sizeof(expected)));

    /* Also verify minimum 24x5 window drawing does not crash or overflow. */
    editor_resize(5, 24);
    editor_dispatch_key(CTRL_F7);
    ASSERT(crypt_viewer_is_open());
    render_to_string(frame, sizeof(frame));
    ASSERT(strstr(frame, "Crypt [2B]") != NULL);
    editor_dispatch_key('\x1b');

    hex_edit_cancel();
    if (global_cfg.fp)
        fclose(global_cfg.fp);
    free(global_cfg.filename);
    free(global_cfg.disassembler_buffer);
    unlink(backup_path);
    unlink(path);
    RESET_GLOBAL_CFG();
}

static void test_viewer_save_load_cry_and_multichunk_undo(void) {
    RESET_GLOBAL_CFG();
    init_editor(24, 80);

    char bin_path[] = "/tmp/lhiew_test_crypt_bin_XXXXXX";
    int bin_fd = mkstemp(bin_path);
    ASSERT(bin_fd >= 0);

    /* 70000 bytes (> 64 KiB chunk size) to test multi-chunk atomic undo as well. */
    const size_t total = 70000;
    uint8_t *orig = malloc(total);
    uint8_t *check = malloc(total);
    ASSERT(orig != NULL && check != NULL);
    for (size_t i = 0; i < total; ++i)
        orig[i] = (uint8_t)(i & 0xFFu);
    ASSERT(write(bin_fd, orig, total) == (ssize_t)total);
    close(bin_fd);

    char cry_path[] = "/tmp/lhiew_test_script_XXXXXX";
    int cry_fd = mkstemp(cry_path);
    ASSERT(cry_fd >= 0);
    close(cry_fd);

    char backup_path[128];
    snprintf(backup_path, sizeof(backup_path), "%s.backup", bin_path);

    ASSERT(open_file(bin_path));
    editor_dispatch_key(F3_KEY);
    ASSERT(global_cfg.editing);

    /* Open Crypt editor, enter 2-line program: xor al, 5a / loop 1 */
    editor_dispatch_key(CTRL_F7);
    ASSERT(crypt_viewer_is_open());
    dispatch_text("; key");
    editor_dispatch_key('\r');
    dispatch_text("1. xor al, 5a ; flip");
    editor_dispatch_key('\r');
    dispatch_text("loop 1");

    /* Press F2 (save .cry) and verify file_is_open_file refuses overwriting bin_path. */
    editor_dispatch_key(F2_KEY);
    dispatch_text(bin_path);
    editor_dispatch_key('\r');
    ASSERT(strstr(global_cfg.statusmsg, "overwrite") != NULL);

    /* Clear with Ctrl-U and save to cry_path. */
    editor_dispatch_key(CTRL_KEY('u'));
    dispatch_text(cry_path);
    editor_dispatch_key('\r');
    ASSERT(strstr(global_cfg.statusmsg, "Saved Crypt program") != NULL);

    /* Hiew loads only this header, CRLF, and lines without numbers or leading comments. */
    static const char expected[] = "[HiewCrypt 7.40]\r\nxor al, 5a\r\nloop 1\r\n";
    char saved[128] = {0};
    FILE *cry = fopen(cry_path, "rb");
    ASSERT(cry != NULL);
    ASSERT_EQ(fread(saved, 1, sizeof(saved) - 1, cry), sizeof(expected) - 1);
    fclose(cry);
    ASSERT_STR_EQ(saved, expected);

    cryptProgram disk_prog;
    char err[128] = {0};
    ASSERT(crypt_load_file(cry_path, &disk_prog, err, sizeof(err)));
    ASSERT_EQ((size_t)2, disk_prog.count);

    /* Reset Crypt viewer state, reopen Ctrl-F7, load cry_path via F3, and run at cursor. */
    crypt_viewer_reset();
    editor_dispatch_key(CTRL_F7);
    ASSERT(crypt_viewer_is_open());
    editor_dispatch_key(F3_KEY);
    dispatch_text(cry_path);
    editor_dispatch_key('\r');
    ASSERT(strstr(global_cfg.statusmsg, "Loaded 2 Crypt instructions") != NULL);

    /* Without a marked block, F7 transforms prog_width (1) byte at cur_byte (0). */
    global_cfg.cur_byte = 0;
    editor_dispatch_key(F7_KEY);
    ASSERT(!crypt_viewer_is_open());
    ASSERT_EQ((uint8_t)(orig[0] ^ 0x5Au), file_byte(0));
    ASSERT_EQ(orig[1], file_byte(1));
    ASSERT(hex_edit_undo());
    ASSERT_EQ(orig[0], file_byte(0));

    /* Select all 70000 bytes (> 64 KiB), run Alt-F3, and verify 1-step atomic undo! */
    ASSERT(block_select_all());
    editor_dispatch_key(ALT_F3);
    ASSERT(file_read(0, check, total));
    for (size_t i = 0; i < total; ++i) {
        if (check[i] != (uint8_t)(orig[i] ^ 0x5Au)) {
            ASSERT_EQ(check[i], (uint8_t)(orig[i] ^ 0x5Au));
            break;
        }
    }
    ASSERT_EQ((size_t)1, hex_edit_undo_count());
    ASSERT(hex_edit_undo());
    ASSERT(file_read(0, check, total));
    ASSERT(!memcmp(check, orig, total));

    free(orig);
    free(check);
    hex_edit_cancel();
    if (global_cfg.fp)
        fclose(global_cfg.fp);
    free(global_cfg.filename);
    free(global_cfg.disassembler_buffer);
    unlink(cry_path);
    unlink(backup_path);
    unlink(bin_path);
    RESET_GLOBAL_CFG();
}

int main(void) {
    printf("=== test_crypt ===\n");
    RUN_TEST(test_compile_cry_header_comments_and_numbers);
    RUN_TEST(test_immediate_formats);
    RUN_TEST(test_widths_1_2_4_8_and_trailing_bytes);
    RUN_TEST(test_rolling_key_loop_example);
    RUN_TEST(test_all_instructions_and_extended_regs);
    RUN_TEST(test_mul_and_div_with_rdx_remainder);
    RUN_TEST(test_div_by_zero_detected);
    RUN_TEST(test_rol_ror_width_enforcement);
    RUN_TEST(test_registers_keep_what_a_write_leaves_alone);
    RUN_TEST(test_round_trip_encrypt_decrypt);
    RUN_TEST(test_invalid_syntax_rejected);
    RUN_TEST(test_load_file);
    RUN_TEST(test_quick_xor_bytes);
    RUN_TEST(test_apply_and_xor_range_staging);
    RUN_TEST(test_viewer_editor_trace_run_undo_and_alt_f3);
    RUN_TEST(test_viewer_save_load_cry_and_multichunk_undo);
    TEST_REPORT();
}
