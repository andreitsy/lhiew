#include "lhiew/types.h"
#include "test_harness.h"
#include "lhiew/executable.h"
#include "lhiew/color_markers.h"
#include "lhiew/bookmarks.h"
#include "lhiew/addressing.h"
#include "lhiew/append_buffer.h"
#include "lhiew/block.h"
#include "lhiew/block_ops.h"
#include "lhiew/disassembler.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"
#include "lhiew/input.h"
#include "lhiew/names.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

TEST_PATH(TMP_ACTIVE);
TEST_PATH(TMP_BACKUP);
TEST_PATH(TMP_OUT);
TEST_PATH(TMP_IN);
TEST_PATH(TMP_LINK);
TEST_PATH(TMP_NAMES);
TEST_PATH(TMP_MARKERS);

static void cleanup_files(void) {
    if (global_cfg.editing)
        hex_edit_cancel();
    free(global_cfg.disassembler_buffer);
    global_cfg.disassembler_buffer = NULL;
    if (global_cfg.fp) {
        fclose(global_cfg.fp);
        global_cfg.fp = NULL;
    }
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    unlink(TMP_ACTIVE);
    rmdir(TMP_BACKUP);
    unlink(TMP_BACKUP);
    unlink(TMP_OUT);
    unlink(TMP_IN);
    unlink(TMP_LINK);
    unlink(TMP_NAMES);
    unlink(TMP_MARKERS);
}

static int write_file_bytes(const char *path, const void *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f)
        return 0;
    size_t w = len ? fwrite(data, 1, len, f) : 0;
    return fclose(f) == 0 && w == len;
}

static int read_file_bytes(const char *path, uint8_t **out, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    struct stat st;
    if (fstat(fileno(f), &st) != 0 || st.st_size < 0) {
        fclose(f);
        return 0;
    }
    size_t sz = (size_t)st.st_size;
    uint8_t *buf = malloc(sz ? sz : 1);
    if (!buf) {
        fclose(f);
        return 0;
    }
    size_t r = sz ? fread(buf, 1, sz, f) : 0;
    fclose(f);
    if (r != sz) {
        free(buf);
        return 0;
    }
    *out = buf;
    *out_len = sz;
    return 1;
}

static void open_active(const void *data, size_t len) {
    cleanup_files();
    RESET_GLOBAL_CFG();
    editor_resize(24, 80);
    ASSERT(write_file_bytes(TMP_ACTIVE, data, len));
    ASSERT(open_file(TMP_ACTIVE));
    global_cfg.mode = HEX_MODE;
    switch_mode();
}

static void test_nop_bytes_all_architectures(void) {
    uint8_t buf[BLOCK_OPS_NOP_MAX];

    ASSERT_EQ(block_ops_nop_bytes(ARCH_X86, 0, buf, sizeof(buf)), (size_t)1);
    ASSERT_EQ(buf[0], (uint8_t)0x90);

    ASSERT_EQ(block_ops_nop_bytes(ARCH_AARCH64, 0, buf, sizeof(buf)), (size_t)4);
    ASSERT(memcmp(buf, "\x1f\x20\x03\xd5", 4) == 0);

    ASSERT_EQ(block_ops_nop_bytes(ARCH_ARM, 0, buf, sizeof(buf)), (size_t)4);
    ASSERT(memcmp(buf, "\x00\xf0\x20\xe3", 4) == 0);

    ASSERT_EQ(block_ops_nop_bytes(ARCH_ARM, 1, buf, sizeof(buf)), (size_t)4);
    ASSERT(memcmp(buf, "\xe3\x20\xf0\x00", 4) == 0);

    ASSERT_EQ(block_ops_nop_bytes(ARCH_THUMB, 0, buf, sizeof(buf)), (size_t)2);
    ASSERT(memcmp(buf, "\x00\xbf", 2) == 0);

    ASSERT_EQ(block_ops_nop_bytes(ARCH_THUMB, 1, buf, sizeof(buf)), (size_t)2);
    ASSERT(memcmp(buf, "\xbf\x00", 2) == 0);

    ASSERT_EQ(block_ops_nop_bytes(ARCH_RISCV32, 0, buf, sizeof(buf)), (size_t)4);
    ASSERT(memcmp(buf, "\x13\x00\x00\x00", 4) == 0);

    ASSERT_EQ(block_ops_nop_bytes(ARCH_RISCV64, 0, buf, sizeof(buf)), (size_t)4);
    ASSERT(memcmp(buf, "\x13\x00\x00\x00", 4) == 0);

    ASSERT_EQ(block_ops_nop_bytes(ARCH_PPC64, 1, buf, sizeof(buf)), (size_t)4);
    ASSERT(memcmp(buf, "\x60\x00\x00\x00", 4) == 0);

    ASSERT_EQ(block_ops_nop_bytes(ARCH_PPC64, 0, buf, sizeof(buf)), (size_t)4);
    ASSERT(memcmp(buf, "\x00\x00\x00\x60", 4) == 0);

    ASSERT_EQ(block_ops_nop_bytes(ARCH_MIPS32, 0, buf, sizeof(buf)), (size_t)4);
    ASSERT(memcmp(buf, "\x00\x00\x00\x00", 4) == 0);

    ASSERT_EQ(block_ops_nop_bytes(ARCH_SPARC64, 1, buf, sizeof(buf)), (size_t)4);
    ASSERT(memcmp(buf, "\x01\x00\x00\x00", 4) == 0);

    ASSERT_EQ(block_ops_nop_bytes(ARCH_M68K, 1, buf, sizeof(buf)), (size_t)2);
    ASSERT(memcmp(buf, "\x4e\x71", 2) == 0);

    ASSERT_EQ(block_ops_nop_bytes(ARCH_MOS65XX, 0, buf, sizeof(buf)), (size_t)1);
    ASSERT_EQ(buf[0], (uint8_t)0xea);

    /* Unknown arch and small capacity fail cleanly */
    ASSERT_EQ(block_ops_nop_bytes(ARCH_UNKNOWN, 0, buf, sizeof(buf)), (size_t)0);
    ASSERT_EQ(block_ops_nop_bytes(ARCH_AARCH64, 0, buf, 2), (size_t)0);
    ASSERT_EQ(block_ops_nop_bytes(ARCH_X86, 0, NULL, 4), (size_t)0);
}

static void test_put_create_offset_append_and_xor(void) {
    /* Use > 16 KiB buffer to exercise multi-chunk streaming and XOR phase */
    const size_t total = 20000;
    uint8_t *src = malloc(total);
    ASSERT(src != NULL);
    for (size_t i = 0; i < total; ++i)
        src[i] = (uint8_t)((i * 37 + 11) & 0xff);

    open_active(src, total);
    char err[128] = {0};

    /* 1. Create new file from slice [100, 116) */
    ASSERT(block_ops_put(100, 16, TMP_OUT, 0, 0, NULL, 0, err, sizeof(err)));
    uint8_t *got = NULL;
    size_t got_len = 0;
    ASSERT(read_file_bytes(TMP_OUT, &got, &got_len));
    ASSERT_EQ(got_len, (size_t)16);
    ASSERT(memcmp(got, src + 100, 16) == 0);
    free(got);

    /* 2. Overwrite at destination offset 4 without truncating tail */
    ASSERT(block_ops_put(200, 4, TMP_OUT, 4, 0, NULL, 0, err, sizeof(err)));
    ASSERT(read_file_bytes(TMP_OUT, &got, &got_len));
    ASSERT_EQ(got_len, (size_t)16);
    ASSERT(memcmp(got, src + 100, 4) == 0);
    ASSERT(memcmp(got + 4, src + 200, 4) == 0);
    ASSERT(memcmp(got + 8, src + 108, 8) == 0);
    free(got);

    /* 3. Append 8 bytes */
    ASSERT(block_ops_put(300, 8, TMP_OUT, 0, 1, NULL, 0, err, sizeof(err)));
    ASSERT(read_file_bytes(TMP_OUT, &got, &got_len));
    ASSERT_EQ(got_len, (size_t)24);
    ASSERT(memcmp(got + 16, src + 300, 8) == 0);
    free(got);

    /* 4. Multi-chunk streaming with 3-byte repeating XOR key */
    unlink(TMP_OUT);
    const uint8_t key[3] = {0xaa, 0x55, 0x33};
    ASSERT(block_ops_put(0, total, TMP_OUT, 0, 0, key, sizeof(key), err, sizeof(err)));
    ASSERT(read_file_bytes(TMP_OUT, &got, &got_len));
    ASSERT_EQ(got_len, total);
    for (size_t i = 0; i < total; ++i)
        ASSERT_EQ(got[i], (uint8_t)(src[i] ^ key[i % 3]));
    free(got);

    /* 5. Out-of-bounds fails cleanly */
    ASSERT(!block_ops_put(total - 4, 8, TMP_OUT, 0, 0, NULL, 0, err, sizeof(err)));
    ASSERT(err[0] != '\0');

    free(src);
    cleanup_files();
}

static void test_get_overwrite_offset_xor_bounds_and_backup(void) {
    const size_t total = 20000;
    uint8_t *orig = malloc(total);
    uint8_t *ext = malloc(total);
    ASSERT(orig != NULL && ext != NULL);
    for (size_t i = 0; i < total; ++i) {
        orig[i] = 0x11;
        ext[i] = (uint8_t)((i * 13 + 5) & 0xff);
    }

    open_active(orig, total);
    ASSERT(write_file_bytes(TMP_IN, ext, total));

    char err[128] = {0};
    size_t staged = 0;

    /* Rejected get must not create a backup or enter editing */
    ASSERT(!block_ops_get("/tmp/lhiew_nonexistent_bops.bin", 0, 0, 0, NULL, 0,
                          &staged, err, sizeof(err)));
    ASSERT(!global_cfg.editing);
    ASSERT(access(TMP_BACKUP, F_OK) != 0);

    ASSERT(!block_ops_get(TMP_IN, 0, 0, total, NULL, 0, &staged, err, sizeof(err)));
    ASSERT(!global_cfg.editing);
    ASSERT(access(TMP_BACKUP, F_OK) != 0);

    /* Multi-chunk GetBlk with src_offset=7, 3-byte XOR, clamped at active EOF */
    const uint8_t key[3] = {0xde, 0xad, 0xbe};
    ASSERT(block_ops_get(TMP_IN, 7, 0, 100, key, sizeof(key), &staged, err, sizeof(err)));
    ASSERT_EQ(staged, total - 100);
    ASSERT(global_cfg.editing);
    ASSERT(access(TMP_BACKUP, F_OK) == 0);

    /* Verify staged bytes via file_read before save */
    uint8_t sample[8];
    ASSERT(file_read(100, sample, sizeof(sample)));
    for (size_t i = 0; i < sizeof(sample); ++i)
        ASSERT_EQ(sample[i], (uint8_t)(ext[7 + i] ^ key[i % 3]));

    /* Save and verify on-disk bytes and backup preservation */
    ASSERT(hex_edit_save());
    uint8_t *disk = NULL, *backup = NULL;
    size_t disk_len = 0, backup_len = 0;
    ASSERT(read_file_bytes(TMP_ACTIVE, &disk, &disk_len));
    ASSERT(read_file_bytes(TMP_BACKUP, &backup, &backup_len));
    ASSERT_EQ(disk_len, total);
    ASSERT_EQ(backup_len, total);
    ASSERT(memcmp(backup, orig, total) == 0);
    for (size_t i = 0; i < 100; ++i)
        ASSERT_EQ(disk[i], (uint8_t)0x11);
    for (size_t i = 0; i < total - 100; ++i)
        ASSERT_EQ(disk[100 + i], (uint8_t)(ext[7 + i] ^ key[i % 3]));
    free(disk);
    free(backup);

    /* Partial GetBlk with explicit max_length */
    ASSERT(block_ops_get(TMP_IN, 2, 5, 10, NULL, 0, &staged, err, sizeof(err)));
    ASSERT_EQ(staged, (size_t)5);
    ASSERT(file_read(10, sample, 5));
    ASSERT(memcmp(sample, ext + 2, 5) == 0);

    free(orig);
    free(ext);
    cleanup_files();
}

static void test_fill_pattern_nop_and_random(void) {
    const size_t total = 18000;
    uint8_t *orig = malloc(total);
    ASSERT(orig != NULL);
    memset(orig, 0x00, total);
    open_active(orig, total);

    char err[128] = {0};

    /* Rejected fills leave no backup */
    ASSERT(!block_ops_fill_pattern(0, 4, NULL, 0, err, sizeof(err)));
    ASSERT(!block_ops_fill_nop(0, 4, ARCH_UNKNOWN, 0, err, sizeof(err)));
    ASSERT(!block_ops_fill_random(total - 2, 4, 1, 42, err, sizeof(err)));
    ASSERT(!global_cfg.editing);
    ASSERT(access(TMP_BACKUP, F_OK) != 0);

    /* Multi-chunk repeating 3-byte pattern */
    const uint8_t pat[3] = {0xaa, 0xbb, 0xcc};
    ASSERT(block_ops_fill_pattern(0, total, pat, sizeof(pat), err, sizeof(err)));
    ASSERT(global_cfg.editing);
    ASSERT(access(TMP_BACKUP, F_OK) == 0);
    ASSERT(hex_edit_save());

    uint8_t *disk = NULL, *backup = NULL;
    size_t disk_len = 0, backup_len = 0;
    ASSERT(read_file_bytes(TMP_ACTIVE, &disk, &disk_len));
    ASSERT(read_file_bytes(TMP_BACKUP, &backup, &backup_len));
    ASSERT_EQ(disk_len, total);
    ASSERT_EQ(backup_len, total);
    ASSERT(memcmp(backup, orig, total) == 0);
    for (size_t i = 0; i < total; ++i)
        ASSERT_EQ(disk[i], pat[i % 3]);
    free(disk);
    free(backup);

    /* Architecture NOP fills: x86, AArch64, Thumb LE, RISC-V64 */
    uint8_t check[8];
    ASSERT(block_ops_fill_nop(0, 4, ARCH_X86, 0, err, sizeof(err)));
    ASSERT(file_read(0, check, 4));
    ASSERT(memcmp(check, "\x90\x90\x90\x90", 4) == 0);

    ASSERT(block_ops_fill_nop(4, 8, ARCH_AARCH64, 0, err, sizeof(err)));
    ASSERT(file_read(4, check, 8));
    ASSERT(memcmp(check, "\x1f\x20\x03\xd5\x1f\x20\x03\xd5", 8) == 0);

    ASSERT(block_ops_fill_nop(12, 4, ARCH_THUMB, 0, err, sizeof(err)));
    ASSERT(file_read(12, check, 4));
    ASSERT(memcmp(check, "\x00\xbf\x00\xbf", 4) == 0);

    ASSERT(block_ops_fill_nop(16, 4, ARCH_RISCV64, 0, err, sizeof(err)));
    ASSERT(file_read(16, check, 4));
    ASSERT(memcmp(check, "\x13\x00\x00\x00", 4) == 0);

    /* Seeded random fill is deterministic and differs across seeds */
    uint8_t r1[32], r2[32], r3[32];
    ASSERT(block_ops_fill_random(32, 32, 1, 0x12345678ULL, err, sizeof(err)));
    ASSERT(file_read(32, r1, sizeof(r1)));
    ASSERT(block_ops_fill_random(64, 32, 1, 0x12345678ULL, err, sizeof(err)));
    ASSERT(file_read(64, r2, sizeof(r2)));
    ASSERT(memcmp(r1, r2, sizeof(r1)) == 0);

    ASSERT(block_ops_fill_random(64, 32, 1, 0x87654321ULL, err, sizeof(err)));
    ASSERT(file_read(64, r3, sizeof(r3)));
    ASSERT(memcmp(r1, r3, sizeof(r1)) != 0);

    /* Unseeded /dev/urandom fill succeeds */
    ASSERT(block_ops_fill_random(128, 64, 0, 0, err, sizeof(err)));

    free(orig);
    cleanup_files();
}

static void type_string(const char *s) {
    for (size_t i = 0; s[i]; ++i)
        block_ops_keypress((unsigned char)s[i]);
}

static void test_interactive_prompts_put_get_fill(void) {
    const uint8_t data[16] = {
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
        0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
    };
    open_active(data, sizeof(data));

    /* PutBlk without block fails with status message */
    block_ops_open_put();
    ASSERT_EQ(global_cfg.block_ops_prompt, (int)BLOCK_OPS_PROMPT_NONE);
    ASSERT(strstr(global_cfg.statusmsg, "No block") != NULL);

    /* Mark [4, 7] */
    global_cfg.cur_byte = 4;
    ASSERT(block_toggle_mark());
    global_cfg.cur_byte = 7;
    ASSERT(block_toggle_mark());

    /* PutBlk via prompt with xor:5a */
    block_ops_open_put();
    ASSERT_EQ(global_cfg.block_ops_prompt, (int)BLOCK_OPS_PROMPT_PUT);
    append_buffer ab = ABUF_INIT;
    block_ops_draw_prompt(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "PutBlk:") != NULL);
    free_append_buffer(&ab);

    char cmd[128];
    snprintf(cmd, sizeof(cmd), "%s 0 xor:5a", TMP_OUT);
    type_string(cmd);
    block_ops_keypress('\r');
    ASSERT_EQ(global_cfg.block_ops_prompt, (int)BLOCK_OPS_PROMPT_NONE);

    uint8_t *got = NULL;
    size_t got_len = 0;
    ASSERT(read_file_bytes(TMP_OUT, &got, &got_len));
    ASSERT_EQ(got_len, (size_t)4);
    for (size_t i = 0; i < 4; ++i)
        ASSERT_EQ(got[i], (uint8_t)((4 + i) ^ 0x5a));
    free(got);

    /* GetBlk via prompt back into offset 0 with xor:5a -> restores [4..7] */
    global_cfg.cur_byte = 0;
    switch_mode();
    block_ops_open_get();
    ASSERT_EQ(global_cfg.block_ops_prompt, (int)BLOCK_OPS_PROMPT_GET);
    snprintf(cmd, sizeof(cmd), "%s 0 4 xor:5a", TMP_OUT);
    type_string(cmd);
    block_ops_keypress('\r');
    ASSERT_EQ(global_cfg.block_ops_prompt, (int)BLOCK_OPS_PROMPT_NONE);
    uint8_t check[4];
    ASSERT(file_read(0, check, 4));
    ASSERT(memcmp(check, data + 4, 4) == 0);

    /* Fill via prompt: Tab twice to NOP mode, press Enter */
    block_ops_open_fill();
    ASSERT_EQ(global_cfg.block_ops_prompt, (int)BLOCK_OPS_PROMPT_FILL);
    ASSERT_EQ(global_cfg.block_ops_mode, (int)BLOCK_OPS_FILL_HEX);
    block_ops_keypress('\t'); /* TEXT */
    ASSERT_EQ(global_cfg.block_ops_mode, (int)BLOCK_OPS_FILL_TEXT);
    block_ops_keypress('\t'); /* NOP */
    ASSERT_EQ(global_cfg.block_ops_mode, (int)BLOCK_OPS_FILL_NOP);

    block_ops_draw_prompt(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "NOP:") != NULL);
    free_append_buffer(&ab);

    block_ops_keypress('\r');
    ASSERT_EQ(global_cfg.block_ops_prompt, (int)BLOCK_OPS_PROMPT_NONE);
    ASSERT(file_read(4, check, 4));
    ASSERT(memcmp(check, "\x90\x90\x90\x90", 4) == 0);

    cleanup_files();
}

static void test_nop_current_instruction_without_block(void) {
    /* x86-64: mov eax, 0x3c; mov edi, 0x2a; syscall */
    const uint8_t code[12] = {
        0xb8, 0x3c, 0x00, 0x00, 0x00,
        0xbf, 0x2a, 0x00, 0x00, 0x00,
        0x0f, 0x05,
    };
    uint8_t shown[sizeof(code)];

    /* Hex view: nothing says where an instruction starts. */
    open_active(code, sizeof(code));
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_64;
    editor_dispatch_key(ALT_F2);
    ASSERT(!global_cfg.editing);
    ASSERT_STR_EQ(global_cfg.statusmsg, "No block marked");

    /* Code view, with the cursor inside the second instruction. */
    editor_change_mode(DISASSEMBLER_MODE);
    global_cfg.cur_byte = 7;
    switch_mode();
    editor_dispatch_key(ALT_F2);
    ASSERT(global_cfg.editing);
    ASSERT_EQ(global_cfg.block_ops_prompt, (int)BLOCK_OPS_PROMPT_NONE);
    ASSERT_EQ(global_cfg.cur_byte, 7u);
    ASSERT(file_read(0, shown, sizeof(shown)));
    ASSERT(!memcmp(shown, "\xb8\x3c\0\0\0\x90\x90\x90\x90\x90\x0f\x05", sizeof(shown)));

    /* One undo step, and nothing reaches the file before a save. */
    hex_edit_undo();
    ASSERT(file_read(0, shown, sizeof(shown)));
    ASSERT(!memcmp(shown, code, sizeof(shown)));
    ASSERT_EQ(hex_edit_dirty_count(), 0u);
    ASSERT(file_read_saved(5, shown, 1) && shown[0] == 0xbf);

    /* An edit that F3 started from the code view shows bytes. */
    open_active(code, sizeof(code));
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_64;
    editor_change_mode(DISASSEMBLER_MODE);
    global_cfg.cur_byte = 5;
    switch_mode();
    editor_dispatch_key(F3_KEY);
    ASSERT_EQ(global_cfg.mode, HEX_MODE);
    global_cfg.cur_byte = 11;
    switch_mode();
    editor_dispatch_key(ALT_F2);
    ASSERT(file_read(0, shown, sizeof(shown)));
    ASSERT(!memcmp(shown, code, 10) && shown[10] == 0x90 && shown[11] == 0x90);

    /* A marked block still opens the prompt. */
    ASSERT(block_select_all());
    editor_dispatch_key(ALT_F2);
    ASSERT_EQ(global_cfg.block_ops_prompt, (int)BLOCK_OPS_PROMPT_FILL);
    cleanup_files();
}

/* An edit can move the instruction boundaries after it, so the rows shown before the edit no
   longer say where an instruction starts. */
static void test_nop_after_an_edit_moved_the_boundaries(void) {
    uint8_t code[0x80], shown[sizeof(code)];
    memset(code, 0x90, sizeof(code));
    open_active(code, sizeof(code));
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_64;
    editor_change_mode(DISASSEMBLER_MODE);
    global_cfg.cur_byte = 0x40;
    switch_mode();
    disassemble_block(global_cfg.cur_byte);
    size_t first = global_cfg.disassembler_buffer[0].start_byte;
    ASSERT(first > 1 && first < 0x40);
    editor_dispatch_key(F3_KEY);
    ASSERT_EQ(global_cfg.mode, HEX_MODE);

    /* mov eax, imm32 right before the first row takes four bytes from the rows. */
    ASSERT(hex_edit_set_byte(first - 1, 0xb8));
    global_cfg.cur_byte = first + 1;
    switch_mode();
    editor_dispatch_key(ALT_F2);
    ASSERT(strstr(global_cfg.statusmsg, "NOP: 5 bytes") != NULL);
    ASSERT(file_read(0, shown, sizeof(shown)));
    ASSERT(!memcmp(shown, code, sizeof(shown)));

    /* Undo brings the instruction back, also as the one at the cursor. */
    hex_edit_undo();
    ASSERT_EQ(file_byte(first - 1), 0xb8);
    editor_dispatch_key(ALT_F2);
    ASSERT(strstr(global_cfg.statusmsg, "NOP: 5 bytes") != NULL);
    cleanup_files();
}

static void test_nop_instruction_lengths(void) {
    /* c.li a0, 1; addi a0, a0, 0; and one byte that is no instruction */
    const uint8_t code[7] = {0x05, 0x45, 0x13, 0x05, 0x05, 0x00, 0xff};
    uint8_t shown[sizeof(code)], nop[BLOCK_OPS_NOP_MAX];
    char err[128] = {0};
    open_active(code, sizeof(code));
    global_cfg.architecture = ARCH_RISCV64;
    ASSERT(block_ops_nop_instruction(0, 2, err, sizeof(err)));
    ASSERT(block_ops_nop_instruction(2, 4, err, sizeof(err)));
    ASSERT(file_read(0, shown, sizeof(shown)));
    ASSERT(!memcmp(shown, "\x01\x00\x13\x00\x00\x00\xff", sizeof(shown)));
    ASSERT(!block_ops_nop_instruction(6, 1, err, sizeof(err)));
    ASSERT_STR_EQ(err, "a NOP takes 4 bytes, but 1 are here");
    ASSERT(!block_ops_nop_instruction(6, 0, err, sizeof(err)));
    ASSERT_STR_EQ(err, "no instruction");
    ASSERT_EQ(block_ops_instruction_nop(0, nop, err, sizeof(err)), (size_t)0);
    global_cfg.architecture = ARCH_UNKNOWN;
    ASSERT(!block_ops_nop_instruction(6, 1, err, sizeof(err)));
    ASSERT_STR_EQ(err, "no NOP encoding for current architecture");
    cleanup_files();
}

static void test_export_formatted_hex_and_disasm_with_names(void) {
    /* x86-64: mov eax, 0x3c; mov edi, 0x2a; syscall */
    const uint8_t code[12] = {
        0xb8, 0x3c, 0x00, 0x00, 0x00,
        0xbf, 0x2a, 0x00, 0x00, 0x00,
        0x0f, 0x05,
    };
    open_active(code, sizeof(code));
    global_cfg.architecture = ARCH_X86;
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_64;
    global_cfg.architecture_manual = 1;

    ASSERT(names_set_symbol(0, "exit_entry"));
    ASSERT(names_set_comment(0, "exit syscall number"));
    ASSERT(names_set_symbol(10, "$do_syscall"));
    ASSERT(names_set_comment(10, "invoke kernel"));

    /* Formatted Hex export */
    ASSERT(block_ops_export_formatted(0, sizeof(code) - 1, HEX_MODE, TMP_OUT));
    uint8_t *raw = NULL;
    size_t raw_len = 0;
    ASSERT(read_file_bytes(TMP_OUT, &raw, &raw_len));
    char *hex_txt = malloc(raw_len + 1);
    ASSERT(hex_txt != NULL);
    memcpy(hex_txt, raw, raw_len);
    hex_txt[raw_len] = '\0';
    free(raw);
    ASSERT(strchr(hex_txt, '\x1b') == NULL);
    ASSERT(strstr(hex_txt, "00000000  b8 3c 00 00 00 bf 2a 00 00 00 0f 05") != NULL);
    free(hex_txt);

    /* Formatted Disasm export with <name>: labels and ; <comment> annotations */
    ASSERT(block_ops_export_formatted(0, sizeof(code) - 1, DISASSEMBLER_MODE, TMP_OUT));
    ASSERT(read_file_bytes(TMP_OUT, &raw, &raw_len));
    char *asm_txt = malloc(raw_len + 1);
    ASSERT(asm_txt != NULL);
    memcpy(asm_txt, raw, raw_len);
    asm_txt[raw_len] = '\0';
    free(raw);
    ASSERT(strchr(asm_txt, '\x1b') == NULL);
    ASSERT(strstr(asm_txt, "exit_entry:\n00000000  ") != NULL);
    ASSERT(strstr(asm_txt, "mov $0x3C, %eax ; exit syscall number\n") != NULL);
    ASSERT(strstr(asm_txt, "mov $0x2A, %edi\n") != NULL);
    ASSERT(strstr(asm_txt, "$do_syscall:\n0000000a  ") != NULL);
    ASSERT(strstr(asm_txt, "syscall ; invoke kernel\n") != NULL);
    free(asm_txt);

    /* Intel syntax export */
    global_cfg.intel_syntax = 1;
    ASSERT(block_ops_export_formatted(0, 4, DISASSEMBLER_MODE, TMP_OUT));
    ASSERT(read_file_bytes(TMP_OUT, &raw, &raw_len));
    asm_txt = malloc(raw_len + 1);
    ASSERT(asm_txt != NULL);
    memcpy(asm_txt, raw, raw_len);
    asm_txt[raw_len] = '\0';
    free(raw);
    ASSERT(strstr(asm_txt, "mov eax, 0x3C ; exit syscall number\n") != NULL);
    free(asm_txt);

    /* Reject invalid ranges, empty path, and overwriting the open file */
    ASSERT(!block_ops_export_formatted(0, 4, HEX_MODE, ""));
    ASSERT(!block_ops_export_formatted(6, 4, HEX_MODE, TMP_OUT));
    ASSERT(!block_ops_export_formatted(0, sizeof(code), HEX_MODE, TMP_OUT));
    ASSERT(!block_ops_export_formatted(0, 4, HEX_MODE, TMP_ACTIVE));

    cleanup_files();
}

static void test_insert_zeros_and_delete_truncate(void) {
    const uint8_t orig[8] = {'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H'};
    open_active(orig, sizeof(orig));
    ASSERT_EQ(chmod(TMP_ACTIVE, 0755), 0);

    /* Rejected calls create no backup */
    ASSERT(!block_ops_insert_zeros(0, 0));
    ASSERT(!block_ops_insert_zeros(9, 2));
    ASSERT(!block_ops_delete_range(5, 3));
    ASSERT(!block_ops_delete_range(0, 8));
    ASSERT(access(TMP_BACKUP, F_OK) != 0);

    /* Insert 4 NULs in the middle at offset 3 */
    ASSERT(block_ops_insert_zeros(3, 4));
    ASSERT_EQ(global_cfg.num_bytes, (size_t)12);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)3);
    struct stat st;
    ASSERT_EQ(stat(TMP_ACTIVE, &st), 0);
    ASSERT_EQ((st.st_mode & 0777), (mode_t)0755);

    uint8_t buf[16];
    ASSERT(file_read(0, buf, 12));
    const uint8_t expected1[12] = {'A', 'B', 'C', 0, 0, 0, 0, 'D', 'E', 'F', 'G', 'H'};
    ASSERT(memcmp(buf, expected1, 12) == 0);

    /* Insert 2 NULs at EOF */
    ASSERT(block_ops_insert_zeros(12, 2));
    ASSERT_EQ(global_cfg.num_bytes, (size_t)14);
    ASSERT(file_read(0, buf, 14));
    ASSERT_EQ(buf[12], (uint8_t)0);
    ASSERT_EQ(buf[13], (uint8_t)0);

    /* Delete [3, 6] (the 4 inserted NULs) and trailing 2 NULs */
    ASSERT(block_ops_delete_range(3, 6));
    ASSERT_EQ(global_cfg.num_bytes, (size_t)10);
    ASSERT(block_ops_delete_range(8, 9));
    ASSERT_EQ(global_cfg.num_bytes, (size_t)8);
    ASSERT(file_read(0, buf, 8));
    ASSERT(memcmp(buf, orig, 8) == 0);

    /* Delete entire file -> truncates cleanly to 0 bytes */
    ASSERT(block_ops_delete_range(0, 7));
    ASSERT_EQ(global_cfg.num_bytes, (size_t)0);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);

    /* Insert into empty 0-byte file */
    ASSERT(block_ops_insert_zeros(0, 5));
    ASSERT_EQ(global_cfg.num_bytes, (size_t)5);
    ASSERT(file_read(0, buf, 5));
    for (size_t i = 0; i < 5; ++i)
        ASSERT_EQ(buf[i], (uint8_t)0);

    /* Original .backup was preserved untouched across all operations */
    uint8_t *backup = NULL;
    size_t backup_len = 0;
    ASSERT(read_file_bytes(TMP_BACKUP, &backup, &backup_len));
    ASSERT_EQ(backup_len, sizeof(orig));
    ASSERT(memcmp(backup, orig, sizeof(orig)) == 0);
    free(backup);

    /* Multi-chunk (> 64 KiB) insert and delete */
    const size_t big = 150000;
    uint8_t *big_orig = malloc(big);
    ASSERT(big_orig != NULL);
    for (size_t i = 0; i < big; ++i)
        big_orig[i] = (uint8_t)((i * 29 + 7) & 0xff);
    open_active(big_orig, big);

    const size_t ins_off = 70000;
    const size_t ins_cnt = 70000;
    ASSERT(block_ops_insert_zeros(ins_off, ins_cnt));
    ASSERT_EQ(global_cfg.num_bytes, big + ins_cnt);

    uint8_t *disk = NULL;
    size_t disk_len = 0;
    ASSERT(read_file_bytes(TMP_ACTIVE, &disk, &disk_len));
    ASSERT_EQ(disk_len, big + ins_cnt);
    ASSERT(memcmp(disk, big_orig, ins_off) == 0);
    for (size_t i = 0; i < ins_cnt; ++i)
        ASSERT_EQ(disk[ins_off + i], (uint8_t)0);
    ASSERT(memcmp(disk + ins_off + ins_cnt, big_orig + ins_off, big - ins_off) == 0);
    free(disk);

    ASSERT(block_ops_delete_range(ins_off, ins_off + ins_cnt - 1));
    ASSERT_EQ(global_cfg.num_bytes, big);
    ASSERT(read_file_bytes(TMP_ACTIVE, &disk, &disk_len));
    ASSERT_EQ(disk_len, big);
    ASSERT(memcmp(disk, big_orig, big) == 0);
    free(disk);
    free(big_orig);

    cleanup_files();
}

static void test_copy_range_overwrite_and_insert_overlapping(void) {
    /* 1. Overlapping forward overwrite: "ABCDEFGH", copy [1..4] ("BCDE") to dest 3 */
    open_active("ABCDEFGH", 8);
    ASSERT(block_ops_copy_range(1, 4, 3, 0));
    ASSERT_EQ(global_cfg.num_bytes, (size_t)8);
    uint8_t out[16];
    ASSERT(file_read(0, out, 8));
    ASSERT(memcmp(out, "ABCBCDEH", 8) == 0);

    /* 2. Overlapping backward overwrite: "ABCDEFGH", copy [3..6] ("DEFG") to dest 1 */
    open_active("ABCDEFGH", 8);
    ASSERT(block_ops_copy_range(3, 6, 1, 0));
    ASSERT_EQ(global_cfg.num_bytes, (size_t)8);
    ASSERT(file_read(0, out, 8));
    ASSERT(memcmp(out, "ADEFGFGH", 8) == 0);

    /* 3. Overwrite past EOF fails cleanly without creating backup */
    open_active("ABCDEFGH", 8);
    ASSERT(!block_ops_copy_range(0, 3, 6, 0));
    ASSERT(access(TMP_BACKUP, F_OK) != 0);

    /* 4. Overlapping insert: "ABCDEFGH", copy [1..4] ("BCDE") to dest 2 with insert=1 */
    ASSERT(block_ops_copy_range(1, 4, 2, 1));
    ASSERT_EQ(global_cfg.num_bytes, (size_t)12);
    ASSERT(file_read(0, out, 12));
    ASSERT(memcmp(out, "ABBCDECDEFGH", 12) == 0);

    /* 5. Insert copy at EOF */
    ASSERT(block_ops_copy_range(0, 1, 12, 1));
    ASSERT_EQ(global_cfg.num_bytes, (size_t)14);
    ASSERT(file_read(0, out, 14));
    ASSERT(memcmp(out, "ABBCDECDEFGHAB", 14) == 0);

    /* Backup still holds original "ABCDEFGH" */
    uint8_t *backup = NULL;
    size_t backup_len = 0;
    ASSERT(read_file_bytes(TMP_BACKUP, &backup, &backup_len));
    ASSERT_EQ(backup_len, (size_t)8);
    ASSERT(memcmp(backup, "ABCDEFGH", 8) == 0);
    free(backup);

    /* 6. Multi-chunk (> 64 KiB) overlapping overwrite copy */
    const size_t big = 140000;
    uint8_t *src = malloc(big);
    uint8_t *expected = malloc(big);
    ASSERT(src != NULL && expected != NULL);
    for (size_t i = 0; i < big; ++i)
        src[i] = (uint8_t)((i * 41 + 3) & 0xff);
    memcpy(expected, src, big);
    memmove(expected + 50000, expected + 10000, 80000);

    open_active(src, big);
    ASSERT(block_ops_copy_range(10000, 89999, 50000, 0));
    ASSERT_EQ(global_cfg.num_bytes, big);
    uint8_t *disk = NULL;
    size_t disk_len = 0;
    ASSERT(read_file_bytes(TMP_ACTIVE, &disk, &disk_len));
    ASSERT_EQ(disk_len, big);
    ASSERT(memcmp(disk, expected, big) == 0);
    free(disk);
    free(expected);
    free(src);

    cleanup_files();
}

static void test_move_range_forward_backward_and_overlapping(void) {
    /* Non-overlapping forward and backward inverse */
    open_active("0123456789AB", 12);
    ASSERT(block_ops_move_range(0, 3, 10, 1));
    ASSERT_EQ(global_cfg.num_bytes, (size_t)12);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)6);
    uint8_t out[16];
    ASSERT(file_read(0, out, 12));
    ASSERT(memcmp(out, "4567890123AB", 12) == 0);

    ASSERT(block_ops_move_range(6, 9, 0, 1));
    ASSERT_EQ(global_cfg.num_bytes, (size_t)12);
    ASSERT(file_read(0, out, 12));
    ASSERT(memcmp(out, "0123456789AB", 12) == 0);

    /* Forward by one byte, and back: [2..4] ("234") goes before the 6 on "0123456789" */
    open_active("0123456789", 10);
    ASSERT(block_ops_move_range(2, 4, 6, 1));
    ASSERT_EQ(global_cfg.num_bytes, (size_t)10);
    ASSERT(file_read(0, out, 10));
    ASSERT(memcmp(out, "0152346789", 10) == 0);
    ASSERT(block_ops_move_range(3, 5, 2, 1));
    ASSERT_EQ(global_cfg.num_bytes, (size_t)10);
    ASSERT(file_read(0, out, 10));
    ASSERT(memcmp(out, "0123456789", 10) == 0);

    /* Before itself, within itself and right behind itself is where the block already is. */
    for (size_t dest = 2; dest <= 5; ++dest) {
        ASSERT(block_ops_move_range(2, 4, dest, 1));
        ASSERT_EQ(global_cfg.cur_byte, (size_t)2);
        ASSERT(file_read(0, out, 10));
        ASSERT(memcmp(out, "0123456789", 10) == 0);
    }
    ASSERT(block_ops_move_range(2, 4, 2, 0));
    ASSERT(file_read(0, out, 10));
    ASSERT(memcmp(out, "0123456789", 10) == 0);

    /* To the end of the file, but no further */
    ASSERT(!block_ops_move_range(2, 4, 11, 1));
    ASSERT(!block_ops_move_range(5, 2, 0, 1));
    ASSERT(block_ops_move_range(2, 4, 10, 1));
    ASSERT(file_read(0, out, 10));
    ASSERT(memcmp(out, "0156789234", 10) == 0);

    /* Multi-chunk (> 64 KiB) overlapping forward & backward move round-trip */
    const size_t big = 140000;
    uint8_t *src = malloc(big);
    ASSERT(src != NULL);
    for (size_t i = 0; i < big; ++i)
        src[i] = (uint8_t)((i * 19 + 1) & 0xff);
    open_active(src, big);

    ASSERT(block_ops_move_range(10000, 89999, 125000, 1));
    ASSERT_EQ(global_cfg.num_bytes, big);
    uint8_t *disk = NULL;
    size_t disk_len = 0;
    ASSERT(read_file_bytes(TMP_ACTIVE, &disk, &disk_len));
    ASSERT_EQ(disk_len, big);
    ASSERT(memcmp(disk, src, 10000) == 0);
    ASSERT(memcmp(disk + 10000, src + 90000, 35000) == 0);
    ASSERT(memcmp(disk + 45000, src + 10000, 80000) == 0);
    ASSERT(memcmp(disk + 125000, src + 125000, 15000) == 0);
    free(disk);

    ASSERT(block_ops_move_range(45000, 124999, 10000, 1));
    ASSERT(read_file_bytes(TMP_ACTIVE, &disk, &disk_len));
    ASSERT_EQ(disk_len, big);
    ASSERT(memcmp(disk, src, big) == 0);
    free(disk);
    free(src);

    cleanup_files();
}

/* Hiew 8.71 does the same: the block covers the bytes at dest, and what is left of the
   source goes away. */
static void test_move_overwrites_and_leaves_out_the_source(void) {
    static const struct {
        size_t start, end, dest, landing;
        const char *expected;
    } cases[] = {
        {2, 4, 8, 5, "01567234B"},
        {5, 7, 1, 1, "0567489AB"},
        {2, 5, 3, 2, "012345789AB"},    /* Overlaps. */
        {3, 6, 2, 2, "013456789AB"},
        {2, 4, 5, 2, "0123489AB"},      /* Right behind the block and right before it. */
        {5, 7, 2, 2, "0156789AB"},
        {2, 4, 9, 6, "015678234"},      /* Up to the end of the file. */
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        open_active("0123456789AB", 12);
        ASSERT(block_ops_move_range(cases[i].start, cases[i].end, cases[i].dest, 0));
        size_t size = strlen(cases[i].expected);
        uint8_t out[16];
        ASSERT_EQ(global_cfg.num_bytes, size);
        ASSERT(file_read(0, out, size));
        ASSERT(memcmp(out, cases[i].expected, size) == 0);
        ASSERT_EQ(global_cfg.cur_byte, cases[i].landing);
        ASSERT_EQ(block_ops_move_landing(cases[i].start, cases[i].end, cases[i].dest),
                  cases[i].landing);
    }
    open_active("0123456789AB", 12);
    ASSERT(!block_ops_move_range(2, 4, 10, 0));
    ASSERT(strstr(global_cfg.statusmsg, "use Insert") != NULL);
    ASSERT_EQ(global_cfg.num_bytes, (size_t)12);
    cleanup_files();
}

static void test_structural_ops_safety_dirty_edits_backup_and_readonly(void) {
    const uint8_t orig[8] = {'1', '2', '3', '4', '5', '6', '7', '8'};
    open_active(orig, sizeof(orig));

    /* Pending unsaved in-place hex edit causes ALL structural ops to refuse */
    ASSERT(hex_edit_begin());
    ASSERT(hex_edit_set_byte(0, 'X'));
    ASSERT_EQ(hex_edit_dirty_count(), (size_t)1);

    ASSERT(!block_ops_delete_range(1, 2));
    ASSERT(strstr(global_cfg.statusmsg, "save") != NULL ||
           strstr(global_cfg.statusmsg, "discard") != NULL);
    ASSERT(!block_ops_insert_zeros(2, 4));
    ASSERT(!block_ops_copy_range(0, 2, 4, 0));
    ASSERT(!block_ops_copy_range(0, 2, 4, 1));
    ASSERT(!block_ops_move_range(0, 2, 4, 1));
    ASSERT_EQ(hex_edit_dirty_count(), (size_t)1);
    ASSERT_EQ(global_cfg.num_bytes, sizeof(orig));

    /* Saving the hex edit clears dirty count; structural op then succeeds and preserves original backup */
    ASSERT(hex_edit_save());
    ASSERT_EQ(hex_edit_dirty_count(), (size_t)0);
    ASSERT(block_ops_insert_zeros(1, 2));
    ASSERT(!global_cfg.editing);
    ASSERT_EQ(global_cfg.num_bytes, (size_t)10);
    uint8_t got[10];
    ASSERT(file_read(0, got, 10));
    ASSERT(memcmp(got, "X\0\0" "2345678", 10) == 0);

    uint8_t *backup = NULL;
    size_t backup_len = 0;
    ASSERT(read_file_bytes(TMP_BACKUP, &backup, &backup_len));
    ASSERT_EQ(backup_len, sizeof(orig));
    ASSERT(memcmp(backup, orig, sizeof(orig)) == 0);
    free(backup);

    /* Unsafe .backup directory refuses all structural operations */
    open_active(orig, sizeof(orig));
    ASSERT_EQ(mkdir(TMP_BACKUP, 0700), 0);
    ASSERT(!block_ops_delete_range(0, 1));
    ASSERT(strstr(global_cfg.statusmsg, ".backup") != NULL);
    ASSERT(!block_ops_insert_zeros(0, 2));
    ASSERT(!block_ops_copy_range(0, 1, 2, 0));
    ASSERT(!block_ops_move_range(0, 1, 2, 0));
    ASSERT(!block_ops_move_range(0, 1, 4, 1));
    ASSERT_EQ(global_cfg.num_bytes, sizeof(orig));
    rmdir(TMP_BACKUP);

    /* Read-only file refuses all structural operations and creates no backup */
    open_active(orig, sizeof(orig));
    ASSERT_EQ(chmod(TMP_ACTIVE, 0444), 0);
    ASSERT(!block_ops_delete_range(0, 1));
    ASSERT(strstr(global_cfg.statusmsg, "read-only") != NULL);
    ASSERT(!block_ops_insert_zeros(0, 2));
    ASSERT(!block_ops_copy_range(0, 1, 2, 0));
    ASSERT(!block_ops_move_range(0, 1, 2, 0));
    ASSERT(!block_ops_move_range(0, 1, 4, 1));
    ASSERT(access(TMP_BACKUP, F_OK) != 0);
    ASSERT_EQ(chmod(TMP_ACTIVE, 0644), 0);

    cleanup_files();
}

static void test_interactive_resize_print_prompts_and_ins_key(void) {
    open_active("ABCDEFGH", 8);

    /* Ins toggles insert_mode and shows INS in status bar */
    ASSERT_EQ(global_cfg.insert_mode, 0);
    append_buffer ab = ABUF_INIT;
    editor_draw_status_bar(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, " INS") == NULL);
    free_append_buffer(&ab);

    editor_dispatch_key(INS_KEY);
    ASSERT_EQ(global_cfg.insert_mode, 1);
    editor_draw_status_bar(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, " INS") != NULL);
    free_append_buffer(&ab);

    /* Mark [0, 3] ("ABCD") */
    global_cfg.cur_byte = 0;
    ASSERT(block_toggle_mark());
    global_cfg.cur_byte = 3;
    ASSERT(block_toggle_mark());

    /* Shift-F4 formatted block export prompt */
    editor_dispatch_key(SHIFT_F4);
    ASSERT_EQ(global_cfg.block_ops_prompt, (int)BLOCK_OPS_PROMPT_PRINT);
    ASSERT_EQ(global_cfg.block_ops_mode, (int)HEX_MODE);
    block_ops_draw_prompt(&ab);
    append_to_buffer(&ab, "", 1);
    ASSERT(strstr(ab.buffer, "Print block [HEX]") != NULL);
    free_append_buffer(&ab);
    type_string(TMP_OUT);
    block_ops_keypress('\r');
    ASSERT_EQ(global_cfg.block_ops_prompt, (int)BLOCK_OPS_PROMPT_NONE);
    uint8_t *printed = NULL;
    size_t printed_len = 0;
    ASSERT(read_file_bytes(TMP_OUT, &printed, &printed_len));
    ASSERT(printed_len > 0);
    ASSERT(memmem(printed, printed_len, "41 42 43 44", 11) != NULL);
    free(printed);

    /* Shift-F5 copy prompt inherits insert_mode = 1 */
    global_cfg.cur_byte = 4;
    switch_mode();
    editor_dispatch_key(SHIFT_F5);
    ASSERT_EQ(global_cfg.block_ops_prompt, (int)BLOCK_OPS_PROMPT_COPY);
    ASSERT_EQ(global_cfg.block_ops_mode, 1);
    ASSERT_STR_EQ(global_cfg.block_ops_input, "0x4");
    block_ops_keypress('\r');
    ASSERT_EQ(global_cfg.block_ops_prompt, (int)BLOCK_OPS_PROMPT_NONE);
    ASSERT_EQ(global_cfg.num_bytes, (size_t)12);
    uint8_t check[16];
    ASSERT(file_read(0, check, 12));
    ASSERT(memcmp(check, "ABCDABCDEFGH", 12) == 0);

    /* Shift-F3 insert NULs prompt */
    global_cfg.cur_byte = 0;
    switch_mode();
    editor_dispatch_key(SHIFT_F3);
    ASSERT_EQ(global_cfg.block_ops_prompt, (int)BLOCK_OPS_PROMPT_INSERT);
    type_string("2");
    block_ops_keypress('\r');
    ASSERT_EQ(global_cfg.block_ops_prompt, (int)BLOCK_OPS_PROMPT_NONE);
    ASSERT_EQ(global_cfg.num_bytes, (size_t)14);
    ASSERT(file_read(0, check, 4));
    ASSERT(memcmp(check, "\0\0AB", 4) == 0);

    /* Mark [0, 1] and Shift-F2 delete confirmation prompt */
    global_cfg.cur_byte = 0;
    ASSERT(block_toggle_mark());
    global_cfg.cur_byte = 1;
    ASSERT(block_toggle_mark());
    editor_dispatch_key(SHIFT_F2);
    ASSERT_EQ(global_cfg.block_ops_prompt, (int)BLOCK_OPS_PROMPT_DELETE);
    /* Non-'y' input keeps prompt open and does not delete */
    type_string("n");
    block_ops_keypress('\r');
    ASSERT_EQ(global_cfg.block_ops_prompt, (int)BLOCK_OPS_PROMPT_DELETE);
    ASSERT_EQ(global_cfg.num_bytes, (size_t)14);
    block_ops_keypress(CTRL_KEY('u'));
    type_string("y");
    block_ops_keypress('\r');
    ASSERT_EQ(global_cfg.block_ops_prompt, (int)BLOCK_OPS_PROMPT_NONE);
    ASSERT_EQ(global_cfg.num_bytes, (size_t)12);

    /* Mark [0, 3] ("ABCD"): Shift-F6 takes the mode from Ins, and Tab switches it. */
    int saved_insert_mode = global_cfg.insert_mode;
    global_cfg.insert_mode = 1;
    global_cfg.cur_byte = 0;
    ASSERT(block_toggle_mark());
    global_cfg.cur_byte = 3;
    ASSERT(block_toggle_mark());
    global_cfg.cur_byte = 10;
    switch_mode();
    editor_dispatch_key(SHIFT_F6);
    ASSERT_EQ(global_cfg.block_ops_prompt, (int)BLOCK_OPS_PROMPT_MOVE);
    ASSERT_STR_EQ(global_cfg.block_ops_input, "0xa");
    ASSERT_EQ(global_cfg.block_ops_mode, 1);
    block_ops_keypress('\r');
    ASSERT_EQ(global_cfg.block_ops_prompt, (int)BLOCK_OPS_PROMPT_NONE);
    ASSERT_EQ(global_cfg.num_bytes, (size_t)12);
    ASSERT(file_read(0, check, 12));
    ASSERT(memcmp(check, "ABCDEFABCDGH", 12) == 0);

    global_cfg.cur_byte = 0;
    ASSERT(block_toggle_mark());
    global_cfg.cur_byte = 1;
    ASSERT(block_toggle_mark());
    global_cfg.cur_byte = 4;
    switch_mode();
    editor_dispatch_key(SHIFT_F6);
    block_ops_keypress('\t');
    ASSERT_EQ(global_cfg.block_ops_mode, 0);
    block_ops_keypress('\r');
    ASSERT_EQ(global_cfg.num_bytes, (size_t)10);
    ASSERT(file_read(0, check, 10));
    ASSERT(memcmp(check, "CDABABCDGH", 10) == 0);
    global_cfg.insert_mode = saved_insert_mode;

    cleanup_files();
}

static int file_holds(const char *path, const void *bytes, size_t length) {
    uint8_t *disk = NULL;
    size_t size = 0;
    int same = read_file_bytes(path, &disk, &size) && size == length &&
               !memcmp(disk, bytes, length);
    free(disk);
    return same;
}

static void test_exports_refuse_the_open_file(void) {
    const char data[] = "0123456789";
    char error[160] = "";
    open_active(data, 10);
    ASSERT_EQ(symlink(TMP_ACTIVE, TMP_LINK), 0);
    const char *const paths[] = {TMP_ACTIVE, TMP_LINK};
    for (size_t i = 0; i < 2; ++i) {
        ASSERT(!block_ops_put(2, 5, paths[i], 0, 0, NULL, 0, error, sizeof(error)));
        ASSERT(strstr(error, "is the open file") != NULL);
        byteSource source = file_source();
        ASSERT(!executable_extract_resource_from(&source, 2, 4, paths[i], error, sizeof(error)));
        ASSERT(strstr(error, "is the open file") != NULL);
        ASSERT(file_holds(TMP_ACTIVE, data, 10));
    }
}

static void test_resize_follows_symbolic_links_and_refuses_hard_links(void) {
    open_active("0123456789", 10);
    ASSERT_EQ(chmod(TMP_ACTIVE, 0751), 0);
    ASSERT_EQ(symlink(TMP_ACTIVE, TMP_LINK), 0);
    ASSERT(open_file(TMP_LINK));
    ASSERT(block_ops_delete_range(2, 4));
    struct stat st;
    ASSERT_EQ(lstat(TMP_LINK, &st), 0);
    ASSERT(S_ISLNK(st.st_mode));
    ASSERT(file_holds(TMP_ACTIVE, "0156789", 7));
    ASSERT_EQ(stat(TMP_ACTIVE, &st), 0);
    ASSERT_EQ(st.st_mode & 07777, 0751u);
    char backup[128];
    snprintf(backup, sizeof(backup), "%s.backup", TMP_LINK);
    ASSERT_EQ(unlink(backup), 0);

    ASSERT(open_file(TMP_ACTIVE));
    ASSERT_EQ(link(TMP_ACTIVE, TMP_OUT), 0);
    ASSERT(!block_ops_delete_range(0, 1));
    ASSERT(strstr(global_cfg.statusmsg, "2 hard links") != NULL);
    ASSERT(file_holds(TMP_ACTIVE, "0156789", 7));
}

static void mark_offsets(void) {
    ASSERT(names_set_symbol(1, "before"));
    ASSERT(names_set_symbol(4, "inside"));
    ASSERT(names_set_comment(8, "after"));
    ASSERT(color_markers_add(3, 6, 0x0C));
    global_cfg.cur_byte = 8;
    ASSERT_EQ(bookmarks_push(), 1u);
    global_cfg.cur_byte = 4;
    ASSERT_EQ(bookmarks_push(), 2u);
    addressing_jump_push(8);
}

static void test_resize_moves_everything_that_refers_to_an_offset(void) {
    open_active("0123456789", 10);
    mark_offsets();
    ASSERT(block_ops_delete_range(4, 5));       /* 01236789 */
    ASSERT_STR_EQ(names_get_symbol(1), "before");
    ASSERT(names_get_symbol(4) == NULL);
    ASSERT_STR_EQ(names_get_comment(6), "after");
    ASSERT_EQ(color_markers_count(), 1u);
    ASSERT_EQ(color_markers_get(0)->offset, 3u);
    ASSERT_EQ(color_markers_get(0)->length, 4u);
    ASSERT_EQ(global_cfg.jump_stack[0], 6u);
    ASSERT(!bookmarks_restore(2));
    ASSERT(bookmarks_restore(1));
    ASSERT_EQ(global_cfg.cur_byte, 6u);

    ASSERT(block_ops_insert_zeros(5, 3));       /* 01236000789 */
    ASSERT_STR_EQ(names_get_comment(9), "after");
    ASSERT_EQ(color_markers_count(), 2u);
    ASSERT_EQ(color_markers_color_at(5), 0u);
    ASSERT_EQ(color_markers_color_at(9), 0x0Cu);
    /* The sidecar files follow, so opening the file again shows the same. */
    ASSERT(open_file(TMP_ACTIVE));
    ASSERT_STR_EQ(names_get_symbol(1), "before");
    ASSERT_STR_EQ(names_get_comment(9), "after");
    ASSERT_EQ(color_markers_count(), 2u);

    open_active("0123456789", 10);
    mark_offsets();
    ASSERT(block_ops_move_range(8, 9, 0, 1));      /* 8901234567 */
    ASSERT_STR_EQ(names_get_comment(0), "after");
    ASSERT_STR_EQ(names_get_symbol(3), "before");
    ASSERT_STR_EQ(names_get_symbol(6), "inside");
    ASSERT_EQ(color_markers_color_at(0), 0x0Cu);
    ASSERT_EQ(color_markers_color_at(1), 0u);
    ASSERT_EQ(color_markers_color_at(9), 0x0Cu);

    /* An overwriting move drops the marks of the bytes it covers. */
    open_active("0123456789", 10);
    mark_offsets();
    ASSERT(block_ops_move_range(4, 5, 8, 0));   /* 01236745 */
    ASSERT_STR_EQ(names_get_symbol(1), "before");
    ASSERT_STR_EQ(names_get_symbol(6), "inside");
    ASSERT(names_get_comment(6) == NULL && names_get_comment(8) == NULL);

    /* An overwriting copy moves nothing; an inserted one leaves marks on the original. */
    open_active("0123456789", 10);
    mark_offsets();
    ASSERT(block_ops_copy_range(0, 1, 4, 0));
    ASSERT_STR_EQ(names_get_symbol(4), "inside");
    ASSERT(block_ops_copy_range(4, 5, 0, 1));
    ASSERT(names_get_symbol(0) == NULL);
    ASSERT_STR_EQ(names_get_symbol(6), "inside");
}

static void test_large_fill_is_one_undo_step(void) {
    enum { SIZE = 100000 };
    char error[160] = "";
    uint8_t *data = calloc(1, SIZE);
    ASSERT(data != NULL);
    open_active(data, SIZE);
    ASSERT(hex_edit_begin());
    const uint8_t pattern[] = {1, 2, 3};
    ASSERT(block_ops_fill_pattern(0, SIZE, pattern, sizeof(pattern), error, sizeof(error)));
    ASSERT_EQ(hex_edit_dirty_count(), (size_t)SIZE);
    ASSERT(hex_edit_undo());
    ASSERT_EQ(hex_edit_dirty_count(), 0u);
    ASSERT(!hex_edit_undo());
    ASSERT(hex_edit_redo());
    ASSERT_EQ(hex_edit_dirty_count(), (size_t)SIZE);
    free(data);
    cleanup_files();
}

int main(void) {
    test_path(TMP_ACTIVE, "bops.bin");
    test_path(TMP_BACKUP, "bops.bin.backup");
    test_path(TMP_OUT, "bops-out.bin");
    test_path(TMP_LINK, "bops.bin.link");
    test_path(TMP_NAMES, "bops.bin.names");
    test_path(TMP_MARKERS, "bops.bin.cmarkers");
    test_path(TMP_IN, "bops-in.bin");
    printf("test_block_ops:\n");
    RUN_TEST(test_nop_bytes_all_architectures);
    RUN_TEST(test_put_create_offset_append_and_xor);
    RUN_TEST(test_get_overwrite_offset_xor_bounds_and_backup);
    RUN_TEST(test_fill_pattern_nop_and_random);
    RUN_TEST(test_interactive_prompts_put_get_fill);
    RUN_TEST(test_nop_current_instruction_without_block);
    RUN_TEST(test_nop_after_an_edit_moved_the_boundaries);
    RUN_TEST(test_nop_instruction_lengths);
    RUN_TEST(test_export_formatted_hex_and_disasm_with_names);
    RUN_TEST(test_insert_zeros_and_delete_truncate);
    RUN_TEST(test_copy_range_overwrite_and_insert_overlapping);
    RUN_TEST(test_move_range_forward_backward_and_overlapping);
    RUN_TEST(test_move_overwrites_and_leaves_out_the_source);
    RUN_TEST(test_structural_ops_safety_dirty_edits_backup_and_readonly);
    RUN_TEST(test_interactive_resize_print_prompts_and_ins_key);
    RUN_TEST(test_exports_refuse_the_open_file);
    RUN_TEST(test_resize_follows_symbolic_links_and_refuses_hard_links);
    RUN_TEST(test_resize_moves_everything_that_refers_to_an_offset);
    RUN_TEST(test_large_fill_is_one_undo_step);
    TEST_REPORT();
}
