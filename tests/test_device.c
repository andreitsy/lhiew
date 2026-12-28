#include "lhiew/types.h"
#include "test_harness.h"
#include "lhiew/append_buffer.h"
#include "lhiew/device.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"
#include "lhiew/input.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static char tmp_file[64];
static char tmp_file2[64];
static char tmp_journal[DEVICE_JOURNAL_PATH_MAX];
static char tmp_dir[64];

static void cleanup_editor_and_files(void) {
    if (global_cfg.editing)
        hex_edit_cancel();
    device_menu_close();
    if (global_cfg.fp) {
        fclose(global_cfg.fp);
        global_cfg.fp = NULL;
    }
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    free(global_cfg.disassembler_buffer);
    global_cfg.disassembler_buffer = NULL;
    if (tmp_file[0]) {
        char bak[128];
        snprintf(bak, sizeof(bak), "%s.backup", tmp_file);
        unlink(bak);
        unlink(tmp_file);
        tmp_file[0] = '\0';
    }
    if (tmp_file2[0]) {
        chmod(tmp_file2, 0600);
        unlink(tmp_file2);
        tmp_file2[0] = '\0';
    }
    if (tmp_journal[0]) {
        unlink(tmp_journal);
        tmp_journal[0] = '\0';
    }
    if (tmp_dir[0]) {
        rmdir(tmp_dir);
        tmp_dir[0] = '\0';
    }
    RESET_GLOBAL_CFG();
}

static int create_temp_file(char *path_buf, size_t buf_size, const void *data, size_t len) {
    if (buf_size < 32)
        return 0;
    snprintf(path_buf, buf_size, "/tmp/lhiew-device-test-XXXXXX");
    int fd = mkstemp(path_buf);
    if (fd < 0) {
        path_buf[0] = '\0';
        return 0;
    }
    int ok = !len || write(fd, data, len) == (ssize_t)len;
    close(fd);
    if (!ok) {
        unlink(path_buf);
        path_buf[0] = '\0';
    }
    return ok;
}

static char *plain_output(const append_buffer *ab) {
    char *plain = malloc(ab->len + 1);
    size_t out = 0;
    for (size_t i = 0; i < ab->len; ++i) {
        if (ab->buffer[i] == '\x1b' && i + 1 < ab->len && ab->buffer[i + 1] == '[') {
            i += 2;
            while (i < ab->len && !(ab->buffer[i] >= '@' && ab->buffer[i] <= '~'))
                ++i;
        } else {
            plain[out++] = ab->buffer[i];
        }
    }
    plain[out] = '\0';
    return plain;
}

static int frame_fits(const append_buffer *ab, size_t rows, size_t cols) {
    size_t row = 0, col = 0;
    for (size_t i = 0; i < ab->len; ++i) {
        unsigned char byte = (unsigned char)ab->buffer[i];
        if (byte == '\x1b') {
            if (++i >= ab->len || ab->buffer[i] != '[')
                return 0;
            size_t start = ++i;
            while (i < ab->len && !(ab->buffer[i] >= '@' && ab->buffer[i] <= '~'))
                ++i;
            if (i == ab->len)
                return 0;
            if (ab->buffer[i] == 'K' && col == cols)
                return 0;
            if (ab->buffer[i] == 'H') {
                char parameters[64] = {0};
                size_t length = i - start;
                if (length >= sizeof(parameters))
                    return 0;
                memcpy(parameters, ab->buffer + start, length);
                size_t terminal_row = 1, terminal_col = 1;
                if (length && sscanf(parameters, "%zu;%zu", &terminal_row, &terminal_col) != 2)
                    return 0;
                if (!terminal_row || !terminal_col || terminal_row > rows || terminal_col > cols)
                    return 0;
                row = terminal_row - 1;
                col = terminal_col - 1;
            }
        } else if (byte == '\r') {
            col = 0;
        } else if (byte == '\n') {
            if (++row >= rows)
                return 0;
        } else {
            if (byte < 32 || byte >= 127 || row >= rows || col >= cols)
                return 0;
            ++col;
        }
    }
    return 1;
}

static int read_sequence_from_pipe(const char *seq, size_t len) {
    int fds[2];
    if (pipe(fds) != 0)
        return -1;
    if (len && write(fds[1], seq, len) != (ssize_t)len) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    close(fds[1]);
    int saved_stdin = dup(STDIN_FILENO);
    if (saved_stdin < 0) {
        close(fds[0]);
        return -1;
    }
    if (dup2(fds[0], STDIN_FILENO) < 0) {
        close(fds[0]);
        close(saved_stdin);
        return -1;
    }
    close(fds[0]);
    int key = editor_read_key();
    (void)dup2(saved_stdin, STDIN_FILENO);
    close(saved_stdin);
    return key;
}

static void test_format_size_units_and_boundaries(void) {
    char buf[DEVICE_SIZE_STR_MAX];

    device_format_size(0, buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "0 B");
    device_format_size(1, buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "1 B");
    device_format_size(512, buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "512 B");
    device_format_size(1023, buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "1023 B");

    device_format_size(1024, buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "1.0 KiB");
    device_format_size(1536, buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "1.5 KiB");
    /* Rounding carry into next unit boundary. */
    device_format_size(1024u * 1024u - 1u, buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "1.0 MiB");
    device_format_size(UINT64_C(524288) * 1024u, buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "512.0 MiB");
    device_format_size(UINT64_C(976762584) * 1024u, buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "931.5 GiB");
    device_format_size(UINT64_C(3907018584) * 1024u, buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "3.6 TiB");
    device_format_size(UINT64_C(1) << 50, buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "1.0 PiB");
    device_format_size(UINT64_C(1) << 60, buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "1.0 EiB");
    device_format_size(UINT64_MAX, buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "16.0 EiB");

    /* Defensive handling of tiny/NULL output buffers. */
    device_format_size(2048, NULL, 0);
    device_format_size(2048, buf, 0);
    char tiny[4];
    device_format_size(2048, tiny, sizeof(tiny));
    ASSERT_EQ(strlen(tiny), (size_t)3);
}

static void test_parse_partitions_valid_and_partition_inference(void) {
    const char *sample =
        "major minor  #blocks  name\r\n"
        "\r\n"
        " 259        0 3907018584 nvme1n1\n"
        " 259        1 3907016704 nvme1n1p1\n"
        "   8        0  976762584 sda\n"
        "   8        1     524288 sda1\n"
        " 179        0   31260672 mmcblk0\n"
        " 179        1   31259648 mmcblk0p1\n"
        "   7        0          0 loop0\n"
        " 252        0  967831551 dm-0\n"
        " 104        0   71687372 cciss/c0d0\n";

    deviceList list = {0};
    ASSERT(device_list_parse_partitions(sample, &list));
    ASSERT_EQ(list.count, (size_t)9);

    ASSERT_EQ(list.items[0].dev_major, 259u);
    ASSERT_EQ(list.items[0].dev_minor, 0u);
    ASSERT_EQ(list.items[0].blocks_1k, UINT64_C(3907018584));
    ASSERT_EQ(list.items[0].size_bytes, UINT64_C(3907018584) * 1024u);
    ASSERT_STR_EQ(list.items[0].name, "nvme1n1");
    ASSERT_STR_EQ(list.items[0].path, "/dev/nvme1n1");
    ASSERT_STR_EQ(list.items[0].size_str, "3.6 TiB");
    ASSERT_EQ(list.items[0].is_partition, 0);

    ASSERT_STR_EQ(list.items[1].name, "nvme1n1p1");
    ASSERT_STR_EQ(list.items[1].path, "/dev/nvme1n1p1");
    ASSERT_EQ(list.items[1].is_partition, 1);

    ASSERT_STR_EQ(list.items[2].name, "sda");
    ASSERT_STR_EQ(list.items[2].size_str, "931.5 GiB");
    ASSERT_EQ(list.items[2].is_partition, 0);

    ASSERT_STR_EQ(list.items[3].name, "sda1");
    ASSERT_STR_EQ(list.items[3].size_str, "512.0 MiB");
    ASSERT_EQ(list.items[3].is_partition, 1);

    ASSERT_STR_EQ(list.items[5].name, "mmcblk0p1");
    ASSERT_EQ(list.items[5].is_partition, 1);

    ASSERT_STR_EQ(list.items[6].name, "loop0");
    ASSERT_EQ(list.items[6].size_bytes, UINT64_C(0));
    ASSERT_STR_EQ(list.items[6].size_str, "0 B");
    ASSERT_EQ(list.items[6].is_partition, 0);

    ASSERT_STR_EQ(list.items[7].name, "dm-0");
    ASSERT_EQ(list.items[7].is_partition, 0);

    ASSERT_STR_EQ(list.items[8].path, "/dev/cciss/c0d0");
    ASSERT_EQ(list.items[8].is_partition, 0);

    device_list_free(&list);
    ASSERT_EQ(list.count, (size_t)0);
    ASSERT_EQ(list.items, NULL);
}

static void test_parse_partitions_malformed_overflow_and_huge_sizes(void) {
    deviceList list = {0};
    ASSERT(!device_list_parse_partitions(NULL, &list));
    ASSERT(!device_list_parse_partitions("", NULL));

    ASSERT(device_list_parse_partitions("", &list));
    ASSERT_EQ(list.count, (size_t)0);
    ASSERT(device_list_parse_partitions("major minor  #blocks  name\n\n", &list));
    ASSERT_EQ(list.count, (size_t)0);

    /* Mix malformed, traversal, overflow, and valid extreme-size lines. */
    const char *tricky =
        "major minor  #blocks  name\n"
        "notanumber 0 100 sda\n"
        "8 -1 100 sda\n"
        "8 0 100\n"
        "8 0 100 sda extra_junk\n"
        "4294967296 0 100 major_overflow\n"
        "8 4294967296 100 minor_overflow\n"
        "8 0 99999999999999999999999 u64_overflow\n"
        "8 0 18014398509481984 mul1024_overflow\n"
        "8 0 100 ../etc/passwd\n"
        "8 0 100 /dev/sda\n"
        "8 0 100 foo//bar\n"
        "8 0 100 foo/./bar\n"
        "8 0 100 bad$name\n"
        "8 0 100 aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n"
        "8 0 18014398509481983 maxdisk\n"
        "8 1 1048576 okpart\n";

    ASSERT(device_list_parse_partitions(tricky, &list));
    ASSERT_EQ(list.count, (size_t)2);

    ASSERT_STR_EQ(list.items[0].name, "maxdisk");
    ASSERT_EQ(list.items[0].blocks_1k, UINT64_MAX / 1024u);
    ASSERT_EQ(list.items[0].size_bytes, (UINT64_MAX / 1024u) * 1024u);
    ASSERT_STR_EQ(list.items[0].size_str, "16.0 EiB");

    ASSERT_STR_EQ(list.items[1].name, "okpart");
    ASSERT_STR_EQ(list.items[1].path, "/dev/okpart");
    ASSERT_STR_EQ(list.items[1].size_str, "1.0 GiB");

    device_list_free(&list);
}

static void test_enumerate_from_file_missing_and_valid(void) {
    deviceList list = {0};
    ASSERT(device_enumerate_from_file("/tmp/lhiew-definitely-missing-partitions", &list));
    ASSERT_EQ(list.count, (size_t)0);

    const char *text = "major minor  #blocks  name\n\n  8  0  2048  vda\n  8  1  1024  vda1\n";
    ASSERT(create_temp_file(tmp_file, sizeof(tmp_file), text, strlen(text)));
    ASSERT(device_enumerate_from_file(tmp_file, &list));
    ASSERT_EQ(list.count, (size_t)2);
    ASSERT_STR_EQ(list.items[0].path, "/dev/vda");
    ASSERT_STR_EQ(list.items[1].path, "/dev/vda1");
    ASSERT_EQ(list.items[1].is_partition, 1);
    device_list_free(&list);

    /* Live /proc/partitions enumeration must succeed without crashing. */
    ASSERT(device_enumerate(&list));
    device_list_free(&list);
    cleanup_editor_and_files();
}

static void test_rollback_journal_roundtrip_and_restore(void) {
    uint8_t original[4096];
    for (size_t i = 0; i < sizeof(original); ++i)
        original[i] = (uint8_t)((i * 37u + 11u) & 0xffu);
    ASSERT(create_temp_file(tmp_file, sizeof(tmp_file), original, sizeof(original)));
    snprintf(tmp_journal, sizeof(tmp_journal), "%s.jrn", tmp_file);

    uint8_t rec0_bytes[16];
    uint8_t rec1_bytes[4];
    uint8_t rec2_bytes[6];
    memcpy(rec0_bytes, original + 0, sizeof(rec0_bytes));
    memcpy(rec1_bytes, original + 512, sizeof(rec1_bytes));
    memcpy(rec2_bytes, original + 4090, sizeof(rec2_bytes));

    uint8_t dirty[16];
    memset(dirty, 0xaa, sizeof(dirty));
    deviceRollbackRecord recs[3] = {
        {0, sizeof(rec0_bytes), rec0_bytes, dirty},
        {512, sizeof(rec1_bytes), rec1_bytes, dirty},
        {4090, sizeof(rec2_bytes), rec2_bytes, dirty},
    };
    deviceRollbackJournal j = {
        .device_size = sizeof(original),
        .rdev = UINT64_C(0x0801),
        .records = recs,
        .record_count = 3,
    };
    snprintf(j.device_path, sizeof(j.device_path), "/dev/sda1");

    ASSERT(device_journal_write(tmp_journal, &j));

    deviceRollbackJournal loaded = {0};
    ASSERT(device_journal_read(tmp_journal, &loaded));
    ASSERT_EQ(loaded.device_size, (uint64_t)sizeof(original));
    ASSERT_EQ(loaded.rdev, UINT64_C(0x0801));
    ASSERT_STR_EQ(loaded.device_path, "/dev/sda1");
    ASSERT_EQ(loaded.record_count, (size_t)3);
    ASSERT_EQ(loaded.records[0].offset, UINT64_C(0));
    ASSERT_EQ(loaded.records[0].length, (uint32_t)sizeof(rec0_bytes));
    ASSERT_EQ(memcmp(loaded.records[0].original_bytes, rec0_bytes, sizeof(rec0_bytes)), 0);
    ASSERT_EQ(loaded.records[1].offset, UINT64_C(512));
    ASSERT_EQ(loaded.records[1].length, (uint32_t)sizeof(rec1_bytes));
    ASSERT_EQ(memcmp(loaded.records[1].original_bytes, rec1_bytes, sizeof(rec1_bytes)), 0);
    ASSERT_EQ(loaded.records[2].offset, UINT64_C(4090));
    ASSERT_EQ(loaded.records[2].length, (uint32_t)sizeof(rec2_bytes));
    ASSERT_EQ(memcmp(loaded.records[2].original_bytes, rec2_bytes, sizeof(rec2_bytes)), 0);
    ASSERT_EQ(memcmp(loaded.records[2].written_bytes, dirty, sizeof(rec2_bytes)), 0);

    /* The journal fits a file with the saved bytes, the original ones, or a mix left by
       a save that stopped halfway. It fits no other file. */
    int fd = open(tmp_file, O_RDWR);
    ASSERT(fd >= 0);
    init_editor(24, 80);
    ASSERT(open_file(tmp_file));
    ASSERT(device_journal_matches_file(&loaded));
    ASSERT_EQ(pwrite(fd, dirty, sizeof(rec0_bytes), 0), (ssize_t)sizeof(rec0_bytes));
    ASSERT_EQ(pwrite(fd, dirty, 2, 512), 2);
    file_refresh();
    ASSERT(device_journal_matches_file(&loaded));
    ASSERT_EQ(pwrite(fd, "\x01", 1, 4095), 1);
    file_refresh();
    ASSERT(!device_journal_matches_file(&loaded));
    ASSERT(strstr(global_cfg.statusmsg, "0xfff changed") != NULL);
    loaded.device_size++;
    ASSERT(!device_journal_matches_file(&loaded));
    ASSERT(strstr(global_cfg.statusmsg, "4097 bytes, not 4096") != NULL);
    close(fd);
    device_journal_free(&loaded);
    cleanup_editor_and_files();
}

static void test_rollback_journal_rejects_corruption_and_bounds(void) {
    uint8_t orig[32];
    memset(orig, 0x55, sizeof(orig));
    ASSERT(create_temp_file(tmp_file, sizeof(tmp_file), orig, sizeof(orig)));
    snprintf(tmp_journal, sizeof(tmp_journal), "%s.jrn", tmp_file);

    uint8_t payload[4] = {0x55, 0x55, 0x55, 0x55};
    deviceRollbackRecord bad_rec = {30, 4, payload, payload};
    deviceRollbackJournal bad = {
        .device_size = 32,
        .records = &bad_rec,
        .record_count = 1,
    };
    snprintf(bad.device_path, sizeof(bad.device_path), "/dev/loop0");
    /* Out-of-bounds span rejected on write. */
    ASSERT(!device_journal_write(tmp_journal, &bad));
    ASSERT_EQ(errno, EINVAL);

    deviceRollbackRecord good_rec = {4, 4, payload, payload};
    deviceRollbackJournal good = {
        .device_size = 32,
        .records = &good_rec,
        .record_count = 1,
    };
    snprintf(good.device_path, sizeof(good.device_path), "/dev/loop0");
    ASSERT(device_journal_write(tmp_journal, &good));

    /* Corrupt one payload byte -> checksum mismatch fails with EBADMSG. */
    int jfd = open(tmp_journal, O_RDWR);
    ASSERT(jfd >= 0);
    struct stat st;
    ASSERT_EQ(fstat(jfd, &st), 0);
    ASSERT(st.st_size > 4);
    uint8_t byte = 0;
    ASSERT_EQ(pread(jfd, &byte, 1, st.st_size - 1), 1);
    byte ^= 0x01;
    ASSERT_EQ(pwrite(jfd, &byte, 1, st.st_size - 1), 1);

    deviceRollbackJournal loaded = {0};
    ASSERT(!device_journal_read(tmp_journal, &loaded));
    ASSERT_EQ(errno, EBADMSG);

    /* Restore bit, then append trailing byte -> rejected with EBADMSG. */
    byte ^= 0x01;
    ASSERT_EQ(pwrite(jfd, &byte, 1, st.st_size - 1), 1);
    ASSERT_EQ(pwrite(jfd, &byte, 1, st.st_size), 1);
    ASSERT(!device_journal_read(tmp_journal, &loaded));
    ASSERT_EQ(errno, EBADMSG);

    /* Truncate -> rejected with EBADMSG. */
    ASSERT_EQ(ftruncate(jfd, 20), 0);
    ASSERT(!device_journal_read(tmp_journal, &loaded));
    ASSERT_EQ(errno, EBADMSG);
    close(jfd);

    cleanup_editor_and_files();
}

static void test_block_device_confirmation_and_journaled_edit(void) {
    uint8_t original[128];
    for (size_t i = 0; i < sizeof(original); ++i)
        original[i] = (uint8_t)i;
    ASSERT(create_temp_file(tmp_file, sizeof(tmp_file), original, sizeof(original)));
    snprintf(tmp_dir, sizeof(tmp_dir), "/tmp/lhiew-jrn-dir-XXXXXX");
    ASSERT(mkdtemp(tmp_dir) != NULL);

    const char *prev_env = getenv("LHIEW_JOURNAL_DIR");
    char *saved_env = prev_env ? strdup(prev_env) : NULL;
    ASSERT_EQ(setenv("LHIEW_JOURNAL_DIR", tmp_dir, 1), 0);

    init_editor(24, 80);
    ASSERT(open_file(tmp_file));
    ASSERT_EQ(global_cfg.is_block_device, 0);
    ASSERT_EQ(global_cfg.device_write_confirmed, 0);

    /* Simulate block-device editing semantics on the temp image. */
    global_cfg.is_block_device = 1;

    /* Direct hex_edit_begin() is refused until device_write_confirmed is set. */
    ASSERT(!hex_edit_begin());
    ASSERT(!global_cfg.editing);
    ASSERT(strstr(global_cfg.statusmsg, "confirmation") != NULL);

    /* Preview works without confirmation and still refuses save. */
    ASSERT(hex_edit_preview());
    ASSERT(hex_edit_set_byte(0, 0xaa));
    ASSERT(!hex_edit_save());
    hex_edit_cancel();

    /* Pressing F3 opens the interactive confirmation prompt; Esc cancels. */
    global_cfg.is_block_device = 1;
    editor_dispatch_key(F3_KEY);
    ASSERT(global_cfg.device_write_prompt);
    ASSERT(!global_cfg.editing);
    const size_t widths[] = {24, 40, 80};
    for (size_t i = 0; i < sizeof(widths) / sizeof(widths[0]); ++i) {
        editor_resize(6, widths[i]);
        append_buffer ab = ABUF_INIT;
        editor_draw_screen(&ab);
        ASSERT(frame_fits(&ab, 6, widths[i]));
        char *plain = plain_output(&ab);
        ASSERT(strstr(plain, "WARNING") != NULL);
        free(plain);
        free_append_buffer(&ab);
    }
    device_write_prompt_keypress('\x1b');
    ASSERT(!global_cfg.device_write_prompt);
    ASSERT(!global_cfg.device_write_confirmed);
    ASSERT(!global_cfg.editing);

    /* Pressing F3 then 'y' confirms and enters journaled editing with no .backup file. */
    device_write_prompt_open(0);
    ASSERT(global_cfg.device_write_prompt);
    device_write_prompt_keypress('y');
    ASSERT(!global_cfg.device_write_prompt);
    ASSERT(global_cfg.device_write_confirmed);
    ASSERT(global_cfg.editing);

    char backup_path[128];
    snprintf(backup_path, sizeof(backup_path), "%s.backup", tmp_file);
    ASSERT_NE(access(backup_path, F_OK), 0);

    /* Stage contiguous span [0..3] and isolated byte [100], then save. */
    const uint8_t patch_a[4] = {0xde, 0xad, 0xbe, 0xef};
    const uint8_t patch_b[1] = {0x77};
    hexPatch patches[2] = {{0, patch_a, 4}, {100, patch_b, 1}};
    ASSERT(hex_edit_patch(patches, 2));
    ASSERT(hex_edit_save());
    ASSERT_NE(access(backup_path, F_OK), 0);

    const char *jpath = hex_edit_last_journal_path();
    ASSERT(jpath != NULL);
    ASSERT(strncmp(jpath, tmp_dir, strlen(tmp_dir)) == 0);
    snprintf(tmp_journal, sizeof(tmp_journal), "%s", jpath);

    /* Verify journal holds exact coalesced original spans and restores file completely. */
    deviceRollbackJournal loaded = {0};
    ASSERT(device_journal_read(tmp_journal, &loaded));
    ASSERT_EQ(loaded.record_count, (size_t)2);
    ASSERT_EQ(loaded.records[0].offset, UINT64_C(0));
    ASSERT_EQ(loaded.records[0].length, 4u);
    ASSERT_EQ(memcmp(loaded.records[0].original_bytes, original, 4), 0);
    ASSERT_EQ(loaded.records[1].offset, UINT64_C(100));
    ASSERT_EQ(loaded.records[1].length, 1u);
    ASSERT_EQ(loaded.records[1].original_bytes[0], 100);
    ASSERT_EQ(memcmp(loaded.records[0].written_bytes, patch_a, 4), 0);

    hex_edit_cancel();
    ASSERT_EQ(global_cfg.device_write_confirmed, 0);

    int fd = open(tmp_file, O_RDWR);
    ASSERT(fd >= 0);
    uint8_t check[sizeof(original)];
    ASSERT_EQ(pread(fd, check, sizeof(check), 0), (ssize_t)sizeof(check));
    ASSERT_EQ(memcmp(check, patch_a, 4), 0);
    ASSERT_EQ(check[100], 0x77);
    /* Restoring is an edit, so it leaves a journal with which to undo it. */
    ASSERT(device_journal_matches_file(&loaded));
    global_cfg.is_block_device = 1;
    global_cfg.device_write_confirmed = 1;
    ASSERT(hex_edit_begin());
    hexPatch undo[2];
    for (size_t i = 0; i < 2; ++i)
        undo[i] = (hexPatch){(size_t)loaded.records[i].offset, loaded.records[i].original_bytes,
                             loaded.records[i].length};
    ASSERT(hex_edit_patch(undo, 2));
    ASSERT(hex_edit_save());
    ASSERT(strcmp(hex_edit_last_journal_path(), tmp_journal) != 0);
    ASSERT_EQ(unlink(hex_edit_last_journal_path()), 0);
    hex_edit_cancel();
    ASSERT_EQ(pread(fd, check, sizeof(check), 0), (ssize_t)sizeof(check));
    ASSERT_EQ(memcmp(check, original, sizeof(original)), 0);
    close(fd);
    device_journal_free(&loaded);

    /* Restore env var before cleanup. */
    if (saved_env) {
        setenv("LHIEW_JOURNAL_DIR", saved_env, 1);
        free(saved_env);
    } else {
        unsetenv("LHIEW_JOURNAL_DIR");
    }
    cleanup_editor_and_files();
}

static void test_alt_f3_key_decoding(void) {
    RESET_GLOBAL_CFG();
    ASSERT_EQ(read_sequence_from_pipe("\x1b[1;3R", 6), ALT_F3);
    ASSERT_EQ(read_sequence_from_pipe("\x1b[13;3~", 7), ALT_F3);
    ASSERT_EQ(read_sequence_from_pipe("\x1bO3R", 5), ALT_F3);
    ASSERT_EQ(read_sequence_from_pipe("\x1bOR", 3), F3_KEY);
    ASSERT_EQ(read_sequence_from_pipe("\x1b[13~", 5), F3_KEY);
}

static void test_device_menu_navigation_rendering_and_errors(void) {
    const char *base_data = "ORIGINAL_VIEW";
    ASSERT(create_temp_file(tmp_file, sizeof(tmp_file), base_data, strlen(base_data)));
    const char *unreadable = "SECRET";
    ASSERT(create_temp_file(tmp_file2, sizeof(tmp_file2), unreadable, strlen(unreadable)));

    init_editor(10, 80);
    ASSERT(open_file(tmp_file));

    const char *synthetic =
        "major minor  #blocks  name\n"
        "  8  0  1000000  sda\n"
        "  8  1   500000  sda1\n"
        "  8  2   500000  sda2\n"
        "259  0  2000000  nvme0n1\n"
        "259  1  1000000  nvme0n1p1\n"
        "259  2  1000000  nvme0n1p2\n";
    deviceList list = {0};
    ASSERT(device_list_parse_partitions(synthetic, &list));
    ASSERT_EQ(list.count, (size_t)6);

    /* Point entry 0 at a chmod 0000 file to test permission-denied reporting without root. */
    if (geteuid() != 0) {
        ASSERT_EQ(chmod(tmp_file2, 0000), 0);
        snprintf(list.items[0].path, sizeof(list.items[0].path), "%s", tmp_file2);
    }
    /* Point entry 5 at a nonexistent path to test ENOENT error reporting. */
    snprintf(list.items[5].path, sizeof(list.items[5].path), "/dev/lhiew_nonexistent_dev99");

    device_menu_open_with(&list);
    device_list_free(&list);
    ASSERT(global_cfg.device_menu);
    ASSERT_EQ(global_cfg.device_choice, (size_t)0);

    /* Navigation: down, j, up, k, End, Home, PgDn, PgUp. */
    device_menu_keypress(ARROW_DOWN);
    ASSERT_EQ(global_cfg.device_choice, (size_t)1);
    device_menu_keypress('j');
    ASSERT_EQ(global_cfg.device_choice, (size_t)2);
    device_menu_keypress(ARROW_UP);
    ASSERT_EQ(global_cfg.device_choice, (size_t)1);
    device_menu_keypress('k');
    ASSERT_EQ(global_cfg.device_choice, (size_t)0);
    device_menu_keypress(END_KEY);
    ASSERT_EQ(global_cfg.device_choice, (size_t)5);
    device_menu_keypress(HOME_KEY);
    ASSERT_EQ(global_cfg.device_choice, (size_t)0);
    device_menu_keypress(PAGE_DOWN);
    ASSERT_EQ(global_cfg.device_choice, (size_t)5);
    device_menu_keypress(PAGE_UP);
    ASSERT_EQ(global_cfg.device_choice, (size_t)0);

    /* Rendering fits supported terminal sizes from 24x5 to 120x24. */
    const size_t widths[] = {24, 40, 52, 80, 120};
    const size_t heights[] = {5, 8, 24};
    for (size_t w = 0; w < sizeof(widths) / sizeof(widths[0]); ++w) {
        for (size_t h = 0; h < sizeof(heights) / sizeof(heights[0]); ++h) {
            editor_resize(heights[h], widths[w]);
            append_buffer ab = ABUF_INIT;
            editor_draw_screen(&ab);
            ASSERT(frame_fits(&ab, heights[h], widths[w]));
            char *plain = plain_output(&ab);
            ASSERT(strstr(plain, "Devices 1/6") != NULL);
            ASSERT(strstr(plain, "sda1") != NULL);
            free(plain);
            free_append_buffer(&ab);
        }
    }

    /* Enter on chmod 0000 entry reports permission denied and keeps current view. */
    if (geteuid() != 0) {
        device_menu_keypress('\r');
        ASSERT(global_cfg.device_menu);
        ASSERT(strstr(global_cfg.statusmsg, "Permission denied") != NULL);
        ASSERT_STR_EQ(global_cfg.filename, tmp_file);
    }

    /* Enter on nonexistent device reports error and keeps current view. */
    device_menu_keypress(END_KEY);
    device_menu_keypress('\r');
    ASSERT(global_cfg.device_menu);
    ASSERT(strstr(global_cfg.statusmsg, "Cannot open") != NULL);
    ASSERT_STR_EQ(global_cfg.filename, tmp_file);

    /* Esc cancels cleanly. */
    device_menu_keypress('\x1b');
    ASSERT(!global_cfg.device_menu);
    ASSERT_STR_EQ(global_cfg.filename, tmp_file);

    /* Enter on a readable target opens it, resets cursor to 0, and closes menu. */
    if (geteuid() != 0)
        ASSERT_EQ(chmod(tmp_file2, 0600), 0);
    global_cfg.cur_byte = 5;
    ASSERT(device_list_parse_partitions("major minor #blocks name\n8 0 100 sda\n", &list));
    snprintf(list.items[0].path, sizeof(list.items[0].path), "%s", tmp_file2);
    device_menu_open_with(&list);
    device_list_free(&list);
    device_menu_keypress('\r');
    ASSERT(!global_cfg.device_menu);
    ASSERT_STR_EQ(global_cfg.filename, tmp_file2);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0);
    ASSERT_EQ(global_cfg.num_bytes, strlen(unreadable));
    ASSERT(strstr(global_cfg.statusmsg, "Opened ") != NULL);

    /* Empty device list renders cleanly and survives Enter/Esc. */
    deviceList empty = {0};
    device_menu_open_with(&empty);
    editor_resize(8, 60);
    append_buffer ab = ABUF_INIT;
    editor_draw_screen(&ab);
    ASSERT(frame_fits(&ab, 8, 60));
    char *plain = plain_output(&ab);
    ASSERT(strstr(plain, "No block devices found") != NULL);
    free(plain);
    free_append_buffer(&ab);
    device_menu_keypress('\r');
    device_menu_keypress('\x1b');
    ASSERT(!global_cfg.device_menu);

    cleanup_editor_and_files();
}

static void test_non_regular_files_rejected_and_blk_not_einval(void) {
    const char *data = "HELLO";
    ASSERT(create_temp_file(tmp_file, sizeof(tmp_file), data, strlen(data)));
    init_editor(24, 80);
    ASSERT(open_file(tmp_file));
    ASSERT_EQ(global_cfg.is_block_device, 0);

    /* Char device, directory, and FIFO must remain rejected with EINVAL. */
    ASSERT(!open_file("/dev/null"));
    ASSERT_EQ(errno, EINVAL);
    ASSERT(!open_file("/"));
    ASSERT_EQ(errno, EINVAL);

    char fifo[128];
    snprintf(fifo, sizeof(fifo), "%s.fifo", tmp_file);
    ASSERT_EQ(mkfifo(fifo, 0600), 0);
    int opened = open_file(fifo);
    int err = errno;
    unlink(fifo);
    ASSERT(!opened);
    ASSERT_EQ(err, EINVAL);

    /* If the host lists a real block device in /proc/partitions, opening it
       must NOT fail with EINVAL (it either succeeds or fails with EACCES/ENOENT). */
    deviceList host_devs = {0};
    ASSERT(device_enumerate(&host_devs));
    for (size_t i = 0; i < host_devs.count; ++i) {
        struct stat st;
        if (stat(host_devs.items[i].path, &st) == 0 && S_ISBLK(st.st_mode)) {
            if (!open_file(host_devs.items[i].path))
                ASSERT_NE(errno, EINVAL);
            else
                ASSERT_EQ(global_cfg.is_block_device, 1);
            break;
        }
    }
    device_list_free(&host_devs);

    cleanup_editor_and_files();
}

int main(void) {
    printf("test_device:\n");
    RUN_TEST(test_format_size_units_and_boundaries);
    RUN_TEST(test_parse_partitions_valid_and_partition_inference);
    RUN_TEST(test_parse_partitions_malformed_overflow_and_huge_sizes);
    RUN_TEST(test_enumerate_from_file_missing_and_valid);
    RUN_TEST(test_rollback_journal_roundtrip_and_restore);
    RUN_TEST(test_rollback_journal_rejects_corruption_and_bounds);
    RUN_TEST(test_block_device_confirmation_and_journaled_edit);
    RUN_TEST(test_alt_f3_key_decoding);
    RUN_TEST(test_device_menu_navigation_rendering_and_errors);
    RUN_TEST(test_non_regular_files_rejected_and_blk_not_einval);
    cleanup_editor_and_files();
    TEST_REPORT();
}
