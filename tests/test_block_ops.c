#include "lhiew/types.h"
#include "test_harness.h"
#include "lhiew/append_buffer.h"
#include "lhiew/block.h"
#include "lhiew/block_ops.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *TMP_ACTIVE = "/tmp/lhiew_test_bops_active.bin";
static const char *TMP_BACKUP = "/tmp/lhiew_test_bops_active.bin.backup";
static const char *TMP_OUT    = "/tmp/lhiew_test_bops_out.bin";
static const char *TMP_IN     = "/tmp/lhiew_test_bops_in.bin";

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
    unlink(TMP_BACKUP);
    unlink(TMP_OUT);
    unlink(TMP_IN);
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

int main(void) {
    printf("test_block_ops:\n");
    RUN_TEST(test_nop_bytes_all_architectures);
    RUN_TEST(test_put_create_offset_append_and_xor);
    RUN_TEST(test_get_overwrite_offset_xor_bounds_and_backup);
    RUN_TEST(test_fill_pattern_nop_and_random);
    RUN_TEST(test_interactive_prompts_put_get_fill);
    TEST_REPORT();
}
