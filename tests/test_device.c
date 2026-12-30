#include "lhiew/types.h"
#include "test_harness.h"
#include "lhiew/addressing.h"
#include "lhiew/append_buffer.h"
#include "lhiew/byte_source.h"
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
TEST_PATH(tmp_missing);
static char tmp_journal[DEVICE_JOURNAL_PATH_MAX];
static char tmp_dir[64];

static const uint8_t *mem_src_buf;
static size_t         mem_src_len;

static int mem_src_read(size_t offset, void *bytes, size_t length) {
    if (!mem_src_buf || offset > mem_src_len || length > mem_src_len - offset)
        return 0;
    memcpy(bytes, mem_src_buf + offset, length);
    return 1;
}

static byteSource make_mem_source(const uint8_t *buf, size_t len) {
    mem_src_buf = buf;
    mem_src_len = len;
    return (byteSource){.size = len, .read = mem_src_read, .failed = 0};
}

static void put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void put_le64(uint8_t *p, uint64_t v) {
    put_le32(p, (uint32_t)(v & UINT32_MAX));
    put_le32(p + 4, (uint32_t)(v >> 32));
}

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
    test_path(tmp_missing, "definitely-missing-partitions");
    unlink(tmp_missing);
    ASSERT(device_enumerate_from_file(tmp_missing, &list));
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

    byte ^= 0x01;
    ASSERT_EQ(pwrite(jfd, &byte, 1, st.st_size - 1), 1);
    ASSERT_EQ(pwrite(jfd, &byte, 1, st.st_size), 1);
    ASSERT(!device_journal_read(tmp_journal, &loaded));
    ASSERT_EQ(errno, EBADMSG);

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

    global_cfg.is_block_device = 1;

    ASSERT(!hex_edit_begin());
    ASSERT(!global_cfg.editing);
    ASSERT(strstr(global_cfg.statusmsg, "confirmation") != NULL);

    ASSERT(hex_edit_preview());
    ASSERT(hex_edit_set_byte(0, 0xaa));
    ASSERT(!hex_edit_save());
    hex_edit_cancel();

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

    device_write_prompt_open(0);
    ASSERT(global_cfg.device_write_prompt);
    device_write_prompt_keypress('y');
    ASSERT(!global_cfg.device_write_prompt);
    ASSERT(global_cfg.device_write_confirmed);
    ASSERT(global_cfg.editing);

    char backup_path[128];
    snprintf(backup_path, sizeof(backup_path), "%s.backup", tmp_file);
    ASSERT_NE(access(backup_path, F_OK), 0);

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

    if (geteuid() != 0) {
        ASSERT_EQ(chmod(tmp_file2, 0000), 0);
        snprintf(list.items[0].path, sizeof(list.items[0].path), "%s", tmp_file2);
    }
    snprintf(list.items[5].path, sizeof(list.items[5].path), "/dev/lhiew_nonexistent_dev99");

    device_menu_open_with(&list);
    device_list_free(&list);
    ASSERT(global_cfg.device_menu);
    ASSERT_EQ(global_cfg.device_choice, (size_t)0);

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

    if (geteuid() != 0) {
        device_menu_keypress('\r');
        ASSERT(global_cfg.device_menu);
        ASSERT(strstr(global_cfg.statusmsg, "Permission denied") != NULL);
        ASSERT_STR_EQ(global_cfg.filename, tmp_file);
    }

    device_menu_keypress(END_KEY);
    device_menu_keypress('\r');
    ASSERT(global_cfg.device_menu);
    ASSERT(strstr(global_cfg.statusmsg, "Cannot open") != NULL);
    ASSERT_STR_EQ(global_cfg.filename, tmp_file);

    device_menu_keypress('\x1b');
    ASSERT(!global_cfg.device_menu);
    ASSERT_STR_EQ(global_cfg.filename, tmp_file);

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

/* --- Synthetic Disk / Partition / Filesystem Fixture Builders --- */

static uint8_t test_vfat_checksum(const uint8_t short11[11]) {
    uint8_t sum = 0;
    for (size_t i = 0; i < 11; ++i)
        sum = (uint8_t)(((sum & 1u) ? 0x80u : 0u) + (sum >> 1) + short11[i]);
    return sum;
}

static void write_fat_short_entry(uint8_t *dst, const char short11[11], uint8_t attr,
                                  uint32_t cluster, uint32_t size) {
    memset(dst, 0, 32);
    memcpy(dst, short11, 11);
    dst[11] = attr;
    put_le16(dst + 20, (uint16_t)((cluster >> 16) & 0xFFFFu));
    put_le16(dst + 26, (uint16_t)(cluster & 0xFFFFu));
    put_le32(dst + 28, size);
}

static void write_fat_lfn_entry(uint8_t *dst, uint8_t ord, uint8_t checksum,
                                const char *chunk13) {
    static const uint8_t offs[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
    memset(dst, 0xFF, 32);
    dst[0] = ord;
    dst[11] = 0x0F;
    dst[12] = 0x00;
    dst[13] = checksum;
    put_le16(dst + 26, 0);
    size_t len = strlen(chunk13);
    for (size_t i = 0; i < 13; ++i) {
        uint16_t ch = i < len ? (uint16_t)(unsigned char)chunk13[i]
                    : (i == len ? 0x0000u : 0xFFFFu);
        put_le16(dst + offs[i], ch);
    }
}

/* Build a compact FAT16 volume at vol_buf (requires >= 16 KiB allocated; advertises
   5000 total sectors in BPB so cluster_count >= 4085 per Microsoft FAT16 spec).
   Layout (512 B/sector, 1 sector/cluster):
     sector 0      : BPB
     sectors 1..20 : FAT #1 (20 sectors)
     sectors 21..22: fixed root directory (32 entries)
     sector 23     : cluster 2 (file "LongReadme_2026.txt" payload)
     sector 24     : cluster 3 (subdir "DOCS" entries)
     sector 25     : cluster 4 (file "DOCS/NOTES.BIN" payload) */
static void build_fat16_volume(uint8_t *vol) {
    vol[0] = 0xEB;
    vol[1] = 0x3C;
    vol[2] = 0x90;
    memcpy(vol + 3, "MSWIN4.1", 8);
    put_le16(vol + 11, 512);  /* bytes_per_sector */
    vol[13] = 1;              /* sectors_per_cluster */
    put_le16(vol + 14, 1);    /* reserved_sectors */
    vol[16] = 1;              /* num_fats */
    put_le16(vol + 17, 32);   /* root_entry_count (2 sectors) */
    put_le16(vol + 19, 5000); /* tot_sec16 -> 4977 clusters => FAT16 */
    vol[21] = 0xF8;           /* media */
    put_le16(vol + 22, 20);   /* fat_sz16 */
    memcpy(vol + 54, "FAT16   ", 8);
    vol[510] = 0x55;
    vol[511] = 0xAA;

    /* FAT16 entries at sector 1 (offset 512). */
    uint8_t *fat = vol + 512;
    put_le16(fat + 0, 0xFFF8u);
    put_le16(fat + 2, 0xFFFFu);
    put_le16(fat + 4, 0xFFFFu); /* cluster 2: EOF */
    put_le16(fat + 6, 0xFFFFu); /* cluster 3: EOF */
    put_le16(fat + 8, 0xFFFFu); /* cluster 4: EOF */

    /* Fixed root directory at sector 21 (offset 21 * 512 = 0x2A00). */
    uint8_t *root = vol + 21u * 512u;
    /* Slot 0: Volume label (must be skipped). */
    write_fat_short_entry(root + 0, "BOOTVOL    ", 0x08, 0, 0);
    /* Slot 1: Deleted entry 0xE5 (must be skipped). */
    write_fat_short_entry(root + 32, "OLDFILE TXT", 0x20, 2, 10);
    root[32] = 0xE5;
    /* Slots 2..3 + 4: 2-part VFAT LFN for "LongReadme_2026.txt" ("LONGRD~1TXT"). */
    const char short_lfn[11] = {'L','O','N','G','R','D','~','1','T','X','T'};
    uint8_t csum = test_vfat_checksum((const uint8_t *)short_lfn);
    const char *readme_payload = "FAT16_README_PAYLOAD_DATA!";
    write_fat_lfn_entry(root + 64, 0x42, csum, "26.txt");
    write_fat_lfn_entry(root + 96, 0x01, csum, "LongReadme_20");
    write_fat_short_entry(root + 128, short_lfn, 0x20, 2, (uint32_t)strlen(readme_payload));
    /* Slot 5: Subdirectory "DOCS" at cluster 3. */
    write_fat_short_entry(root + 160, "DOCS       ", 0x10, 3, 0);
    /* Slot 6: Empty 0-byte file "EMPTY.DAT" with cluster 0 -> falls back to meta_offset. */
    write_fat_short_entry(root + 192, "EMPTY   DAT", 0x20, 0, 0);

    /* Cluster 2 data at sector 23 (0x2E00). */
    memcpy(vol + 23u * 512u, readme_payload, strlen(readme_payload));

    /* Cluster 3 subdir "DOCS" at sector 24 (0x3000). */
    uint8_t *sub = vol + 24u * 512u;
    write_fat_short_entry(sub + 0, ".          ", 0x10, 3, 0);
    write_fat_short_entry(sub + 32, "..         ", 0x10, 0, 0);
    const char *notes_payload = "SUBDIR_NOTES_SECRET_42";
    write_fat_short_entry(sub + 64, "NOTES   BIN", 0x20, 4, (uint32_t)strlen(notes_payload));

    /* Cluster 4 data at sector 25 (0x3200). */
    memcpy(vol + 25u * 512u, notes_payload, strlen(notes_payload));
}

/* Build a FAT32 volume at vol_buf (>= 16 KiB; advertises 70000 sectors => >= 65525 clusters).
   Layout (512 B/sector, 1 sector/cluster):
     sector 0      : FAT32 BPB (root_cluster = 2)
     sectors 1..16 : FAT #1 (16 sectors)
     sector 17     : cluster 2 (root dir)
     sector 18     : cluster 3 (root dir continuation — tests multi-cluster + cycle protection)
     sector 19     : cluster 4 (file "efi_boot_x64.efi" payload) */
static void build_fat32_volume(uint8_t *vol, int make_cyclic_root) {
    vol[0] = 0xE9;
    vol[1] = 0x58;
    vol[2] = 0x90;
    memcpy(vol + 3, "MKFS.FAT", 8);
    put_le16(vol + 11, 512);
    vol[13] = 1;
    put_le16(vol + 14, 1);
    vol[16] = 1;
    put_le16(vol + 17, 0);     /* root_entry_count == 0 for FAT32 */
    put_le16(vol + 19, 0);     /* tot_sec16 == 0 */
    vol[21] = 0xF8;
    put_le16(vol + 22, 0);     /* fat_sz16 == 0 for FAT32 */
    put_le32(vol + 32, 70000); /* tot_sec32 -> 69983 clusters => FAT32 */
    put_le32(vol + 36, 16);    /* fat_sz32 */
    put_le16(vol + 42, 0);     /* fs_ver == 0 */
    put_le32(vol + 44, 2);     /* root_cluster == 2 */
    memcpy(vol + 82, "FAT32   ", 8);
    vol[510] = 0x55;
    vol[511] = 0xAA;

    uint8_t *fat = vol + 512;
    put_le32(fat + 0, 0x0FFFFFF8u);
    put_le32(fat + 4, 0x0FFFFFFFu);
    /* Cluster 2 -> Cluster 3; Cluster 3 -> cyclic back to 2 (with high reserved bits set!)
       or normal EOF. */
    put_le32(fat + 8, 0xF0000003u);
    put_le32(fat + 12, make_cyclic_root ? 0xA0000002u : 0x0FFFFFFFu);
    put_le32(fat + 16, 0x0FFFFFFFu);

    /* Cluster 2 (sector 17 = 0x2200): fill all 16 slots so parser follows chain to cluster 3! */
    uint8_t *c2 = vol + 17u * 512u;
    for (size_t i = 0; i < 15; ++i) {
        write_fat_short_entry(c2 + i * 32u, "DELSLOT TMP", 0x20, 0, 0);
        c2[i * 32u] = 0xE5; /* deleted */
    }
    const char short_efi[11] = {'E','F','I','B','O','O','~','1','E','F','I'};
    /* Place 1-part LFN in last slot of cluster 2 and short entry in slot 0 of cluster 3
       to test cross-cluster VFAT LFN assembly! */
    uint8_t csum = test_vfat_checksum((const uint8_t *)short_efi);
    write_fat_lfn_entry(c2 + 15u * 32u, 0x41, csum, "efi_boot.efi");

    uint8_t *c3 = vol + 18u * 512u;
    const char *efi_payload = "MZ_EFI_PE32_PLUS_PAYLOAD";
    write_fat_short_entry(c3 + 0, short_efi, 0x20, 4, (uint32_t)strlen(efi_payload));
    if (make_cyclic_root) {
        /* Fill rest of cluster 3 with deleted slots (no 0x00 marker) so only cycle
           detection stops the FAT loop! */
        for (size_t i = 1; i < 16; ++i) {
            write_fat_short_entry(c3 + i * 32u, "FILLER  TMP", 0x20, 0, 0);
            c3[i * 32u] = 0xE5;
        }
    }

    memcpy(vol + 19u * 512u, efi_payload, strlen(efi_payload));
}

static size_t write_ext_dir_entry(uint8_t *blk, size_t off, uint32_t ino,
                                  uint16_t rec_len, uint8_t file_type, const char *name) {
    size_t nlen = strlen(name);
    put_le32(blk + off + 0, ino);
    put_le16(blk + off + 4, rec_len);
    blk[off + 6] = (uint8_t)nlen;
    blk[off + 7] = file_type;
    memcpy(blk + off + 8, name, nlen);
    return off + rec_len;
}

/* Build an ext4 filesystem at vol_buf (32 KiB = 32 x 1024-byte blocks) exercising:
   - Superblock at +1024 (block 1) with 0xEF53, rev 1, 256-byte inodes, 64-bit GDT, EXTENTS
   - 64-byte Group Descriptor at block 2 (inode table at block 3..4)
   - Inode 2 (root '/'): ext4 depth-1 extent tree -> index block 5 -> leaf block 6
   - Inode 3 ('/etc'): ext4 depth-0 leaf extent -> block 7
   - Inode 4 ('/etc/motd.txt'): ext4 depth-0 leaf extent -> block 8 ("Welcome to LHiew ext4!\n")
   - Inode 5 ('/legacy.dat'): classic non-extent indirect block map -> indirect block 9 -> block 10
   - Inode 6 ('/empty.zero'): 0-byte file falling back to inode meta_offset */
static void build_ext4_volume(uint8_t *vol, size_t vol_bytes) {
    memset(vol, 0, vol_bytes);
    const uint32_t blk_sz = 1024u;
    uint8_t *sb = vol + 1024u;
    put_le32(sb + 0, 16);             /* s_inodes_count */
    put_le32(sb + 4, 32);             /* s_blocks_count_lo */
    put_le32(sb + 20, 1);             /* s_first_data_block */
    put_le32(sb + 24, 0);             /* s_log_block_size = 0 (1024 B) */
    put_le32(sb + 32, 32);            /* s_blocks_per_group */
    put_le32(sb + 40, 16);            /* s_inodes_per_group */
    put_le16(sb + 56, 0xEF53u);       /* s_magic */
    put_le32(sb + 76, 1);             /* s_rev_level = 1 */
    put_le16(sb + 88, 256);           /* s_inode_size = 256 */
    put_le32(sb + 92, 0x0004u);       /* HAS_JOURNAL */
    put_le32(sb + 96, 0x00C2u);       /* FILETYPE(0x2) | EXTENTS(0x40) | 64BIT(0x80) */
    put_le32(sb + 100, 0x0008u);      /* HUGE_FILE */
    put_le16(sb + 254, 64);           /* s_desc_size = 64 */

    /* Group descriptor 0 at block 2 (+2048): bg_inode_table_lo = 3. */
    uint8_t *gd = vol + 2u * blk_sz;
    put_le32(gd + 8, 3);
    put_le32(gd + 40, 0); /* bg_inode_table_hi */

    uint8_t *itable = vol + 3u * blk_sz;

    /* Inode 2 (index 1 -> itable + 256): root dir, depth-1 extent tree -> index block 5. */
    uint8_t *ino2 = itable + 1u * 256u;
    put_le16(ino2 + 0, 0x41EDu);       /* S_IFDIR | 0755 */
    put_le32(ino2 + 4, blk_sz);        /* i_size_lo = 1024 */
    put_le32(ino2 + 32, 0x00080000u);  /* EXT4_EXTENTS_FL */
    put_le16(ino2 + 40 + 0, 0xF30Au);  /* eh_magic */
    put_le16(ino2 + 40 + 2, 1);        /* eh_entries = 1 */
    put_le16(ino2 + 40 + 4, 4);        /* eh_max = 4 */
    put_le16(ino2 + 40 + 6, 1);        /* eh_depth = 1 */
    put_le32(ino2 + 40 + 12 + 0, 0);   /* ei_block = 0 */
    put_le32(ino2 + 40 + 12 + 4, 5);   /* ei_leaf_lo = block 5 */
    put_le16(ino2 + 40 + 12 + 8, 0);   /* ei_leaf_hi = 0 */

    /* Block 5: leaf extent node pointing logical block 0 -> physical block 6. */
    uint8_t *ext_node5 = vol + 5u * blk_sz;
    put_le16(ext_node5 + 0, 0xF30Au);
    put_le16(ext_node5 + 2, 1);
    put_le16(ext_node5 + 4, 84);
    put_le16(ext_node5 + 6, 0);        /* eh_depth = 0 */
    put_le32(ext_node5 + 12 + 0, 0);   /* ee_block = 0 */
    put_le16(ext_node5 + 12 + 4, 1);   /* ee_len = 1 */
    put_le16(ext_node5 + 12 + 6, 0);   /* ee_start_hi = 0 */
    put_le32(ext_node5 + 12 + 8, 6);   /* ee_start_lo = block 6 */

    /* Block 6: root directory entries (., .., etc, legacy.dat, empty.zero). */
    uint8_t *dir_root = vol + 6u * blk_sz;
    size_t pos = 0;
    pos = write_ext_dir_entry(dir_root, pos, 2, 12, 2, ".");
    pos = write_ext_dir_entry(dir_root, pos, 2, 12, 2, "..");
    pos = write_ext_dir_entry(dir_root, pos, 3, 12, 2, "etc");
    pos = write_ext_dir_entry(dir_root, pos, 5, 20, 1, "legacy.dat");
    (void)write_ext_dir_entry(dir_root, pos, 6, (uint16_t)(blk_sz - pos), 1, "empty.zero");

    /* Inode 3 (index 2 -> itable + 512): '/etc' subdir, depth-0 extent -> block 7. */
    uint8_t *ino3 = itable + 2u * 256u;
    put_le16(ino3 + 0, 0x41EDu);
    put_le32(ino3 + 4, blk_sz);
    put_le32(ino3 + 32, 0x00080000u);
    put_le16(ino3 + 40 + 0, 0xF30Au);
    put_le16(ino3 + 40 + 2, 1);
    put_le16(ino3 + 40 + 4, 4);
    put_le16(ino3 + 40 + 6, 0);
    put_le32(ino3 + 40 + 12 + 0, 0);
    put_le16(ino3 + 40 + 12 + 4, 1);
    put_le16(ino3 + 40 + 12 + 6, 0);
    put_le32(ino3 + 40 + 12 + 8, 7);

    /* Block 7: '/etc' entries (., .., deleted ino=0 slot, motd.txt -> inode 4). */
    uint8_t *dir_etc = vol + 7u * blk_sz;
    pos = 0;
    pos = write_ext_dir_entry(dir_etc, pos, 3, 12, 2, ".");
    pos = write_ext_dir_entry(dir_etc, pos, 2, 12, 2, "..");
    pos = write_ext_dir_entry(dir_etc, pos, 0, 16, 1, "deleted");
    (void)write_ext_dir_entry(dir_etc, pos, 4, (uint16_t)(blk_sz - pos), 1, "motd.txt");

    /* Inode 4 (index 3 -> itable + 768): '/etc/motd.txt', extent -> block 8. */
    const char *motd = "Welcome to LHiew ext4!\n";
    uint8_t *ino4 = itable + 3u * 256u;
    put_le16(ino4 + 0, 0x81A4u);       /* S_IFREG | 0644 */
    put_le32(ino4 + 4, (uint32_t)strlen(motd));
    put_le32(ino4 + 32, 0x00080000u);
    put_le16(ino4 + 40 + 0, 0xF30Au);
    put_le16(ino4 + 40 + 2, 1);
    put_le16(ino4 + 40 + 4, 4);
    put_le16(ino4 + 40 + 6, 0);
    put_le32(ino4 + 40 + 12 + 0, 0);
    put_le16(ino4 + 40 + 12 + 4, 1);
    put_le16(ino4 + 40 + 12 + 6, 0);
    put_le32(ino4 + 40 + 12 + 8, 8);
    memcpy(vol + 8u * blk_sz, motd, strlen(motd));

    /* Inode 5 (index 4 -> itable + 1024): classic block-mapped file with 13 blocks
       (blocks 0..11 = block 10, single-indirect block = 9 -> block 12 = 11). */
    const char *legacy = "CLASSIC_INDIRECT_EXT2_BLOCK_PAYLOAD";
    uint8_t *ino5 = itable + 4u * 256u;
    put_le16(ino5 + 0, 0x81A4u);
    put_le32(ino5 + 4, 12u * blk_sz + (uint32_t)strlen(legacy));
    put_le32(ino5 + 32, 0);            /* No EXT4_EXTENTS_FL -> classic block pointers */
    for (size_t b = 0; b < 12; ++b)
        put_le32(ino5 + 40 + b * 4u, 10);
    put_le32(ino5 + 40 + 12u * 4u, 9); /* i_block[12] = single-indirect block 9 */
    put_le32(vol + 9u * blk_sz + 0, 11);
    memcpy(vol + 10u * blk_sz, legacy, strlen(legacy));

    /* Inode 6 (index 5 -> itable + 1280): 0-byte regular file. */
    uint8_t *ino6 = itable + 5u * 256u;
    put_le16(ino6 + 0, 0x81A4u);
    put_le32(ino6 + 4, 0);
}

static void write_mbr_entry(uint8_t *ent, uint8_t status, uint8_t type,
                            uint32_t lba_start, uint32_t lba_sectors) {
    memset(ent, 0, 16);
    ent[0] = status;
    ent[4] = type;
    put_le32(ent + 8, lba_start);
    put_le32(ent + 12, lba_sectors);
}

static void test_mbr_ebr_partitions_and_cycle_termination(void) {
    /* Disk layout (128 KiB = 256 sectors):
       LBA 0        : MBR
         slot 0 (#1): primary active 0x06 FAT16 at LBA 4, length 36 sectors
         slot 1 (#2): primary 0x82 Linux swap at LBA 40, length 16 sectors
         slot 2     : extended 0x0F at LBA 60, length 180 sectors
       LBA 60       : EBR 1
         entry 0 (#5): logical 0x83 Linux (ext4) at EBR1 + 4 = LBA 64, length 64 sectors
         entry 1     : next EBR at ext_base + 70 = LBA 130
       LBA 130      : EBR 2
         entry 0 (#6): logical 0x07 NTFS at EBR2 + 2 = LBA 132, length 32 sectors
         entry 1     : end (0) */
    const size_t disk_len = 256u * 512u;
    uint8_t *disk = calloc(1, disk_len);
    ASSERT(disk != NULL);

    write_mbr_entry(disk + 0x1BE, 0x80, 0x06, 4, 36);
    write_mbr_entry(disk + 0x1CE, 0x00, 0x82, 40, 16);
    write_mbr_entry(disk + 0x1DE, 0x00, 0x0F, 60, 180);
    disk[0x1FE] = 0x55;
    disk[0x1FF] = 0xAA;

    build_fat16_volume(disk + 4u * 512u);
    /* Linux swap magic at LBA 40 + 4086. */
    memcpy(disk + 40u * 512u + 4086u, "SWAPSPACE2", 10);

    /* EBR 1 at LBA 60. */
    uint8_t *ebr1 = disk + 60u * 512u;
    write_mbr_entry(ebr1 + 0x1BE, 0x00, 0x83, 4, 64);
    write_mbr_entry(ebr1 + 0x1CE, 0x00, 0x05, 70, 60);
    ebr1[0x1FE] = 0x55;
    ebr1[0x1FF] = 0xAA;
    build_ext4_volume(disk + 64u * 512u, 64u * 512u);

    /* EBR 2 at LBA 130 -> NTFS VBR at LBA 132. */
    uint8_t *ebr2 = disk + 130u * 512u;
    write_mbr_entry(ebr2 + 0x1BE, 0x00, 0x07, 2, 32);
    ebr2[0x1FE] = 0x55;
    ebr2[0x1FF] = 0xAA;
    uint8_t *ntfs = disk + 132u * 512u;
    ntfs[0] = 0xEB;
    memcpy(ntfs + 3, "NTFS    ", 8);
    ntfs[510] = 0x55;
    ntfs[511] = 0xAA;

    byteSource src = make_mem_source(disk, disk_len);
    devicePartitionList parts = {0};
    ASSERT(device_scan_partitions(&src, &parts));
    ASSERT_EQ(parts.scheme, DEVICE_SCHEME_MBR);
    ASSERT_EQ(parts.count, (size_t)4);

    ASSERT_EQ(parts.items[0].index, 1u);
    ASSERT_EQ(parts.items[0].offset, UINT64_C(4) * 512u);
    ASSERT_EQ(parts.items[0].size, UINT64_C(36) * 512u);
    ASSERT_EQ(parts.items[0].meta_offset, UINT64_C(0x1BE));
    ASSERT_EQ(parts.items[0].bootable, 1);
    ASSERT_EQ(parts.items[0].is_logical, 0);
    ASSERT_STR_EQ(parts.items[0].type_str, "FAT16");
    ASSERT_EQ(parts.items[0].fs_kind, DEVICE_FS_FAT16);

    ASSERT_EQ(parts.items[1].index, 2u);
    ASSERT_EQ(parts.items[1].offset, UINT64_C(40) * 512u);
    ASSERT_STR_EQ(parts.items[1].type_str, "Linux swap");
    ASSERT_EQ(parts.items[1].fs_kind, DEVICE_FS_SWAP);

    ASSERT_EQ(parts.items[2].index, 5u);
    ASSERT_EQ(parts.items[2].is_logical, 1);
    ASSERT_EQ(parts.items[2].offset, UINT64_C(64) * 512u);
    ASSERT_EQ(parts.items[2].size, UINT64_C(64) * 512u);
    ASSERT_EQ(parts.items[2].meta_offset, UINT64_C(60) * 512u + 0x1BEu);
    ASSERT_STR_EQ(parts.items[2].type_str, "Linux");
    ASSERT_EQ(parts.items[2].fs_kind, DEVICE_FS_EXT4);

    ASSERT_EQ(parts.items[3].index, 6u);
    ASSERT_EQ(parts.items[3].is_logical, 1);
    ASSERT_EQ(parts.items[3].offset, UINT64_C(132) * 512u);
    ASSERT_STR_EQ(parts.items[3].type_str, "NTFS/exFAT");
    ASSERT_EQ(parts.items[3].fs_kind, DEVICE_FS_NTFS);
    device_partition_list_free(&parts);

    /* Inject a cycle: EBR 2 links back to EBR 1 (rel_lba = 0), Wait: rel_lba == 0 stops,
       so add EBR 0 -> EBR 1 (rel 10) -> EBR 2 (rel 70) -> back to EBR 1 (rel 10)! */
    uint8_t *ebr_mid = disk + 70u * 512u; /* wait: 64..127 is ext4; use LBA 170 (rel 110) */
    ebr_mid = disk + 170u * 512u;
    write_mbr_entry(ebr2 + 0x1CE, 0x00, 0x0F, 110, 20); /* EBR2 (130) -> EBR3 (60+110=170) */
    write_mbr_entry(ebr_mid + 0x1BE, 0x00, 0x83, 2, 10);
    write_mbr_entry(ebr_mid + 0x1CE, 0x00, 0x0F, 70, 20); /* EBR3 (170) -> back to EBR2 (60+70=130)! */
    ebr_mid[0x1FE] = 0x55;
    ebr_mid[0x1FF] = 0xAA;

    src = make_mem_source(disk, disk_len);
    ASSERT(device_scan_partitions(&src, &parts));
    ASSERT_EQ(parts.scheme, DEVICE_SCHEME_MBR);
    /* Terminates immediately upon re-visiting EBR 2 without duplicating #6 or #7! */
    ASSERT_EQ(parts.count, (size_t)5);
    ASSERT_EQ(parts.items[4].index, 7u);
    ASSERT_EQ(parts.items[4].offset, UINT64_C(172) * 512u);
    device_partition_list_free(&parts);

    /* All-zero 0x55AA sector is NOT falsely treated as an MBR. */
    uint8_t zero_boot[512] = {0};
    zero_boot[510] = 0x55;
    zero_boot[511] = 0xAA;
    src = make_mem_source(zero_boot, sizeof(zero_boot));
    ASSERT(device_scan_partitions(&src, &parts));
    ASSERT_EQ(parts.scheme, DEVICE_SCHEME_NONE);
    ASSERT_EQ(parts.count, (size_t)0);

    free(disk);
}

static void write_gpt_guid(uint8_t out[16], uint32_t d1, uint16_t d2, uint16_t d3,
                           const uint8_t d4[8]) {
    put_le32(out + 0, d1);
    put_le16(out + 4, d2);
    put_le16(out + 6, d3);
    memcpy(out + 8, d4, 8);
}

static void write_gpt_utf16_name(uint8_t *dst, const char *ascii) {
    for (size_t i = 0; ascii[i] && i < 35; ++i)
        put_le16(dst + i * 2u, (uint16_t)(unsigned char)ascii[i]);
}

static void test_gpt_partitions_512_and_4k_sectors(void) {
    const size_t disk_len = 160u * 512u; /* 80 KiB */
    uint8_t *disk = calloc(1, disk_len);
    ASSERT(disk != NULL);

    /* Protective MBR at LBA 0 (must be superseded by GPT at LBA 1). */
    write_mbr_entry(disk + 0x1BE, 0x00, 0xEE, 1, 159);
    disk[0x1FE] = 0x55;
    disk[0x1FF] = 0xAA;

    /* GPT Header at LBA 1 (0x200). */
    uint8_t *hdr = disk + 512u;
    memcpy(hdr + 0, "EFI PART", 8);
    put_le32(hdr + 8, 0x00010000u);
    put_le32(hdr + 12, 92);
    put_le64(hdr + 24, 1);
    put_le64(hdr + 72, 2);   /* part_entry_lba = 2 */
    put_le32(hdr + 80, 128); /* num_part_entries (exercises > disk cap clipping safely; let's set 8 so table fits before LBA 8) */
    put_le32(hdr + 80, 8);
    put_le32(hdr + 84, 128);

    uint8_t *entries = disk + 2u * 512u;
    /* Entry 0: EFI System with FAT32 at LBA 8..47 (20 KiB). */
    const uint8_t efi_d4[8] = {0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B};
    write_gpt_guid(entries + 0, 0xC12A7328u, 0xF81Fu, 0x11D2u, efi_d4);
    put_le64(entries + 32, 8);
    put_le64(entries + 40, 47);
    write_gpt_utf16_name(entries + 56, "EFI System Partition");
    build_fat32_volume(disk + 8u * 512u, 0);

    /* Entry 1: empty (all-zero GUID, skipped). */
    /* Entry 2 (#3): Linux filesystem with ext4 at LBA 48..111 (32 KiB) + non-ASCII char in UTF-16LE. */
    uint8_t *e2 = entries + 2u * 128u;
    const uint8_t lin_d4[8] = {0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4};
    write_gpt_guid(e2 + 0, 0x0FC63DAFu, 0x8483u, 0x4772u, lin_d4);
    put_le64(e2 + 32, 48);
    put_le64(e2 + 40, 111);
    put_le64(e2 + 48, 0x4ULL); /* Legacy BIOS bootable */
    write_gpt_utf16_name(e2 + 56, "RootFS_");
    put_le16(e2 + 56 + 7u * 2u, 0x03A9u); /* Omega -> '?' fallback */
    build_ext4_volume(disk + 48u * 512u, 64u * 512u);

    /* Entry 3 (#4): Custom unknown GUID with exFAT at LBA 112..127. */
    uint8_t *e3 = entries + 3u * 128u;
    const uint8_t custom_d4[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    write_gpt_guid(e3 + 0, 0x12345678u, 0x9ABCu, 0xDEF0u, custom_d4);
    put_le64(e3 + 32, 112);
    put_le64(e3 + 40, 127);
    write_gpt_utf16_name(e3 + 56, "VendorData");
    memcpy(disk + 112u * 512u + 3u, "EXFAT   ", 8);
    disk[112u * 512u + 510u] = 0x55;
    disk[112u * 512u + 511u] = 0xAA;

    byteSource src = make_mem_source(disk, disk_len);
    devicePartitionList parts = {0};
    ASSERT(device_scan_partitions(&src, &parts));
    ASSERT_EQ(parts.scheme, DEVICE_SCHEME_GPT);
    ASSERT_EQ(parts.sector_size, 512u);
    ASSERT_EQ(parts.count, (size_t)3);

    ASSERT_EQ(parts.items[0].index, 1u);
    ASSERT_EQ(parts.items[0].offset, UINT64_C(8) * 512u);
    ASSERT_EQ(parts.items[0].size, UINT64_C(40) * 512u);
    ASSERT_STR_EQ(parts.items[0].type_str, "EFI System");
    ASSERT_STR_EQ(parts.items[0].name, "EFI System Partition");
    ASSERT_EQ(parts.items[0].fs_kind, DEVICE_FS_FAT32);

    ASSERT_EQ(parts.items[1].index, 3u);
    ASSERT_EQ(parts.items[1].offset, UINT64_C(48) * 512u);
    ASSERT_EQ(parts.items[1].size, UINT64_C(64) * 512u);
    ASSERT_EQ(parts.items[1].bootable, 1);
    ASSERT_STR_EQ(parts.items[1].type_str, "Linux filesystem");
    ASSERT_STR_EQ(parts.items[1].name, "RootFS_?");
    ASSERT_EQ(parts.items[1].fs_kind, DEVICE_FS_EXT4);

    ASSERT_EQ(parts.items[2].index, 4u);
    ASSERT_STR_EQ(parts.items[2].type_str, "GUID 12345678-9ABC-DEF0");
    ASSERT_STR_EQ(parts.items[2].name, "VendorData");
    ASSERT_EQ(parts.items[2].fs_kind, DEVICE_FS_EXFAT);
    device_partition_list_free(&parts);

    /* Also test 4K-sector GPT at offset 0x1000. */
    memset(disk, 0, disk_len);
    uint8_t *hdr4k = disk + 4096u;
    memcpy(hdr4k + 0, "EFI PART", 8);
    put_le32(hdr4k + 12, 92);
    put_le64(hdr4k + 72, 2); /* LBA 2 * 4096 = 8192 */
    put_le32(hdr4k + 80, 4);
    put_le32(hdr4k + 84, 128);
    uint8_t *e4k = disk + 2u * 4096u;
    const uint8_t ms_d4[8] = {0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7};
    write_gpt_guid(e4k, 0xEBD0A0A2u, 0xB9E5u, 0x4433u, ms_d4);
    put_le64(e4k + 32, 3);
    put_le64(e4k + 40, 6);
    write_gpt_utf16_name(e4k + 56, "Data4K");

    src = make_mem_source(disk, disk_len);
    ASSERT(device_scan_partitions(&src, &parts));
    ASSERT_EQ(parts.scheme, DEVICE_SCHEME_GPT);
    ASSERT_EQ(parts.sector_size, 4096u);
    ASSERT_EQ(parts.count, (size_t)1);
    ASSERT_EQ(parts.items[0].offset, UINT64_C(3) * 4096u);
    ASSERT_EQ(parts.items[0].size, UINT64_C(4) * 4096u);
    ASSERT_STR_EQ(parts.items[0].type_str, "Microsoft Basic Data");
    ASSERT_STR_EQ(parts.items[0].name, "Data4K");
    device_partition_list_free(&parts);

    free(disk);
}

static void test_fat_standalone_lfn_cyclic_and_interactive_browser(void) {
    /* 1. Standalone FAT32 volume at offset 0 with cyclic root cluster chain (2 -> 3 -> 2). */
    const size_t fat32_len = 32u * 512u;
    uint8_t *fat32 = calloc(1, fat32_len);
    ASSERT(fat32 != NULL);
    build_fat32_volume(fat32, 1 /* cyclic root */);

    byteSource src = make_mem_source(fat32, fat32_len);
    /* Standalone FAT boot sector must NOT be misdetected as an MBR! */
    devicePartitionList parts = {0};
    ASSERT(device_scan_partitions(&src, &parts));
    ASSERT_EQ(parts.scheme, DEVICE_SCHEME_NONE);
    ASSERT_EQ(parts.count, (size_t)0);

    ASSERT_EQ(device_fs_detect(&src, 0, fat32_len), DEVICE_FS_FAT32);
    deviceFsDirList dir = {0};
    ASSERT(device_fs_list_dir(&src, 0, fat32_len, 0, &dir));
    /* Cycle terminated after visiting clusters 2 & 3 once each -> exact 1 entry! */
    ASSERT_EQ(dir.count, (size_t)1);
    ASSERT_STR_EQ(dir.items[0].name, "efi_boot.efi");
    ASSERT_EQ(dir.items[0].is_dir, 0);
    ASSERT_EQ(dir.items[0].data_offset, UINT64_C(19) * 512u);
    device_fs_dir_free(&dir);
    free(fat32);

    /* 2. Partitioned MBR disk containing FAT16 partition -> interactive Alt-F3 navigation! */
    const size_t disk_len = 64u * 512u;
    uint8_t *disk = calloc(1, disk_len);
    ASSERT(disk != NULL);
    const uint64_t part_off = 4u * 512u;
    const uint64_t part_sz = 40u * 512u;
    write_mbr_entry(disk + 0x1BE, 0x80, 0x06, 4, 40);
    write_mbr_entry(disk + 0x1CE, 0x00, 0x82, 44, 16); /* Swap partition #2 */
    disk[0x1FE] = 0x55;
    disk[0x1FF] = 0xAA;
    build_fat16_volume(disk + part_off);
    memcpy(disk + 44u * 512u + 4086u, "SWAPSPACE2", 10);

    ASSERT(create_temp_file(tmp_file, sizeof(tmp_file), disk, disk_len));
    free(disk);

    init_editor(12, 80);
    ASSERT(open_file(tmp_file));
    global_cfg.cur_byte = 12;

    /* Alt-F3 opens directly in Partitions view when disk has MBR/GPT, and pressing
       ALT_F3 again closes it cleanly. */
    device_menu_open();
    ASSERT(global_cfg.device_menu);
    device_menu_keypress(ALT_F3);
    ASSERT(!global_cfg.device_menu);
    device_menu_open();
    ASSERT(global_cfg.device_menu);
    ASSERT_EQ(global_cfg.device_choice, (size_t)0);

    /* Verify responsive rendering at narrow and wide sizes in Partition view. */
    const size_t widths[] = {24, 40, 64, 80};
    for (size_t i = 0; i < sizeof(widths) / sizeof(widths[0]); ++i) {
        editor_resize(8, widths[i]);
        append_buffer ab = ABUF_INIT;
        editor_draw_screen(&ab);
        ASSERT(frame_fits(&ab, 8, widths[i]));
        char *plain = plain_output(&ab);
        ASSERT(strstr(plain, "Partitions 1/2 (MBR)") != NULL);
        free(plain);
        free_append_buffer(&ab);
    }
    editor_resize(12, 80);

    /* Tab toggles to /proc/partitions Devices tab and back to Volume Browser. */
    device_menu_keypress('\t');
    {
        append_buffer ab = ABUF_INIT;
        editor_draw_screen(&ab);
        char *plain = plain_output(&ab);
        ASSERT(strstr(plain, "Devices ") != NULL);
        free(plain);
        free_append_buffer(&ab);
    }
    device_menu_keypress('\t');

    /* Enter on Partition #2 (Swap, non-browsable) jumps cur_byte directly to part.offset! */
    device_menu_keypress(ARROW_DOWN);
    ASSERT_EQ(global_cfg.device_choice, (size_t)1);
    device_menu_keypress('\r');
    ASSERT(!global_cfg.device_menu);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)(44u * 512u));
    ASSERT(strstr(global_cfg.statusmsg, "Partition #2") != NULL);
    /* Return stack pops back to 12! */
    ASSERT(addressing_jump_pop());
    ASSERT_EQ(global_cfg.cur_byte, (size_t)12);

    /* Re-open Alt-F3, press Enter on Partition #1 (FAT16) -> drills into root '/'! */
    device_menu_open();
    ASSERT(global_cfg.device_menu);
    device_menu_keypress('\r');
    ASSERT(global_cfg.device_menu);
    {
        append_buffer ab = ABUF_INIT;
        editor_draw_screen(&ab);
        ASSERT(frame_fits(&ab, 12, 80));
        char *plain = plain_output(&ab);
        ASSERT(strstr(plain, "Files 1/3 | #1 FAT16 /") != NULL);
        ASSERT(strstr(plain, "LongReadme_2026.txt") != NULL);
        ASSERT(strstr(plain, "DOCS/") != NULL);
        ASSERT(strstr(plain, "EMPTY.DAT") != NULL);
        free(plain);
        free_append_buffer(&ab);
    }

    /* Navigate to DOCS/ (index 1), Enter -> drills into /DOCS! */
    device_menu_keypress(ARROW_DOWN);
    ASSERT_EQ(global_cfg.device_choice, (size_t)1);
    device_menu_keypress('\r');
    ASSERT(global_cfg.device_menu);
    {
        append_buffer ab = ABUF_INIT;
        editor_draw_screen(&ab);
        char *plain = plain_output(&ab);
        ASSERT(strstr(plain, "/DOCS") != NULL);
        ASSERT(strstr(plain, "NOTES.BIN") != NULL);
        free(plain);
        free_append_buffer(&ab);
    }

    /* Backspace climbs up to '/' (restoring selection on DOCS at index 1),
       and second Backspace climbs back to Partition list! */
    device_menu_keypress(127);
    ASSERT_EQ(global_cfg.device_choice, (size_t)1);
    device_menu_keypress(127);
    ASSERT_EQ(global_cfg.device_choice, (size_t)0);

    /* Drill back: Partition #1 -> DOCS -> NOTES.BIN -> Enter jumps to exact file payload! */
    device_menu_keypress('\r');
    device_menu_keypress(ARROW_DOWN);
    device_menu_keypress('\r');
    device_menu_keypress('\r');
    ASSERT(!global_cfg.device_menu);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)(part_off + 25u * 512u));
    ASSERT(strstr(global_cfg.statusmsg, "File NOTES.BIN") != NULL);
    uint8_t check[22];
    ASSERT(file_read(global_cfg.cur_byte, check, sizeof(check)));
    ASSERT_EQ(memcmp(check, "SUBDIR_NOTES_SECRET_42", 22), 0);

    /* Test Empty 0-byte file EMPTY.DAT falls back to its 32-byte directory entry meta_offset. */
    device_menu_open();
    device_menu_keypress('\r');
    device_menu_keypress(END_KEY);
    ASSERT_EQ(global_cfg.device_choice, (size_t)2);
    device_menu_keypress('\r');
    ASSERT(!global_cfg.device_menu);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)(part_off + 21u * 512u + 192u));

    /* Space / 'g' on a browsable partition jumps directly to part.offset;
       F5 jumps to its MBR partition table entry at 0x1BE in HEX_MODE! */
    device_menu_open();
    ASSERT_EQ(global_cfg.device_choice, (size_t)0);
    device_menu_keypress(' ');
    ASSERT(!global_cfg.device_menu);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)part_off);
    ASSERT(strstr(global_cfg.statusmsg, "Partition #1") != NULL);

    device_menu_open();
    device_menu_keypress(F5_KEY);
    ASSERT(!global_cfg.device_menu);
    ASSERT_EQ(global_cfg.mode, HEX_MODE);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)0x1BEu);

    /* Also verify FAT12 detection & 12-bit odd/even FAT chain (cluster 2 -> 3 -> EOF). */
    {
        uint8_t fat12[16u * 512u];
        memset(fat12, 0, sizeof(fat12));
        fat12[0] = 0xEB;
        fat12[1] = 0x3C;
        fat12[2] = 0x90;
        put_le16(fat12 + 11, 512);
        fat12[13] = 1;
        put_le16(fat12 + 14, 1);
        fat12[16] = 1;
        put_le16(fat12 + 17, 16);  /* 1 sector root dir at sector 2 */
        put_le16(fat12 + 19, 128); /* < 4085 clusters => FAT12 */
        fat12[21] = 0xF0;
        put_le16(fat12 + 22, 1);   /* 1 sector FAT at sector 1 */
        fat12[510] = 0x55;
        fat12[511] = 0xAA;
        /* FAT12 12-bit entries: [0]=FF0, [1]=FFF, [2]=003, [3]=FFF.
           Byte packing:
             pair(0,1): F0 FF FF at +0..2
             pair(2,3): 03 F0 FF at +3..5 (clus2 = 0x003, clus3 = 0xFFF) */
        uint8_t *f = fat12 + 512u;
        f[0] = 0xF0; f[1] = 0xFF; f[2] = 0xFF;
        f[3] = 0x03; f[4] = 0xF0; f[5] = 0xFF;
        /* Root at sector 2: subdir "SUB12" starting at cluster 2. */
        write_fat_short_entry(fat12 + 2u * 512u, "SUB12      ", 0x10, 2, 0);
        /* Cluster 2 (sector 3): fill 16 deleted entries so chain walks to odd cluster 3! */
        for (size_t k = 0; k < 16; ++k) {
            write_fat_short_entry(fat12 + 3u * 512u + k * 32u, "DEL     TMP", 0x20, 0, 0);
            fat12[3u * 512u + k * 32u] = 0xE5;
        }
        /* Cluster 3 (sector 4): file "A.TXT" at cluster 4 (sector 5). */
        write_fat_short_entry(fat12 + 4u * 512u, "A       TXT", 0x20, 4, 5);
        byteSource f12_src = make_mem_source(fat12, sizeof(fat12));
        ASSERT_EQ(device_fs_detect(&f12_src, 0, sizeof(fat12)), DEVICE_FS_FAT12);
        deviceFsDirList sub12 = {0};
        ASSERT(device_fs_list_dir(&f12_src, 0, sizeof(fat12), 2, &sub12));
        ASSERT_EQ(sub12.count, (size_t)1);
        ASSERT_STR_EQ(sub12.items[0].name, "A.TXT");
        ASSERT_EQ(sub12.items[0].data_offset, UINT64_C(5) * 512u);
        device_fs_dir_free(&sub12);
    }

    (void)part_sz;
    cleanup_editor_and_files();
}

static void test_ext4_extents_indirect_and_interactive_metadata_jump(void) {
    const size_t ext_len = 32u * 1024u;
    uint8_t *ext = calloc(1, ext_len);
    ASSERT(ext != NULL);
    build_ext4_volume(ext, ext_len);

    /* Pure byteSource unit checks on ext4 root & subdir & indirect blocks. */
    byteSource src = make_mem_source(ext, ext_len);
    ASSERT_EQ(device_fs_detect(&src, 0, ext_len), DEVICE_FS_EXT4);

    /* Also verify ext2 / ext3 superblock feature classification & single-indirect dir block 12. */
    {
        uint8_t *ext2 = calloc(1, ext_len);
        ASSERT(ext2 != NULL);
        memcpy(ext2, ext, ext_len);
        uint8_t *sb2 = ext2 + 1024u;
        put_le32(sb2 + 92, 0);       /* no journal */
        put_le32(sb2 + 96, 0x0002u); /* FILETYPE only */
        put_le32(sb2 + 100, 0);      /* no ext4 ro_compat */
        put_le16(sb2 + 254, 32);     /* 32-byte GDT */
        /* Turn inode 5 into a classic ext2 directory whose lblock 0..11 are sparse (0)
           and lblock 12 via single-indirect block 9 points to block 11! */
        uint8_t *ino5 = ext2 + 3u * 1024u + 4u * 256u;
        memset(ino5, 0, 256);
        put_le16(ino5 + 0, 0x41EDu); /* S_IFDIR */
        put_le32(ino5 + 4, 13u * 1024u);
        put_le32(ino5 + 40 + 12u * 4u, 9);
        put_le32(ext2 + 9u * 1024u + 0, 11);
        (void)write_ext_dir_entry(ext2 + 11u * 1024u, 0, 4, 1024, 1, "from_indirect.txt");

        byteSource s2 = make_mem_source(ext2, ext_len);
        ASSERT_EQ(device_fs_detect(&s2, 0, ext_len), DEVICE_FS_EXT2);
        deviceFsDirList ind_dir = {0};
        ASSERT(device_fs_list_dir(&s2, 0, ext_len, 5, &ind_dir));
        ASSERT_EQ(ind_dir.count, (size_t)1);
        ASSERT_STR_EQ(ind_dir.items[0].name, "from_indirect.txt");
        ASSERT_EQ(ind_dir.items[0].data_offset, UINT64_C(8) * 1024u);
        device_fs_dir_free(&ind_dir);

        /* Add HAS_JOURNAL -> classified as ext3! */
        put_le32(sb2 + 92, 0x0004u);
        s2 = make_mem_source(ext2, ext_len);
        ASSERT_EQ(device_fs_detect(&s2, 0, ext_len), DEVICE_FS_EXT3);
        free(ext2);
    }

    src = make_mem_source(ext, ext_len);

    deviceFsDirList root = {0};
    ASSERT(device_fs_list_dir(&src, 0, ext_len, 0, &root));
    ASSERT_EQ(root.fs_kind, DEVICE_FS_EXT4);
    ASSERT_EQ(root.count, (size_t)3);
    ASSERT_STR_EQ(root.items[0].name, "etc");
    ASSERT_EQ(root.items[0].is_dir, 1);
    ASSERT_EQ(root.items[0].dir_id, UINT64_C(3));

    ASSERT_STR_EQ(root.items[1].name, "legacy.dat");
    ASSERT_EQ(root.items[1].is_dir, 0);
    ASSERT_EQ(root.items[1].data_offset, UINT64_C(10) * 1024u);
    ASSERT_EQ(root.items[1].meta_offset, UINT64_C(3) * 1024u + 4u * 256u);

    ASSERT_STR_EQ(root.items[2].name, "empty.zero");
    ASSERT_EQ(root.items[2].size_bytes, UINT64_C(0));
    /* 0-byte file data_offset falls back to inode table meta_offset! */
    ASSERT_EQ(root.items[2].meta_offset, UINT64_C(3) * 1024u + 5u * 256u);
    ASSERT_EQ(root.items[2].data_offset, root.items[2].meta_offset);
    device_fs_dir_free(&root);

    /* Interactive test on standalone ext4 image at offset 0. */
    ASSERT(create_temp_file(tmp_file, sizeof(tmp_file), ext, ext_len));
    free(ext);

    init_editor(14, 80);
    ASSERT(open_file(tmp_file));
    ASSERT_EQ(global_cfg.mode, TEXT_MODE);

    /* Standalone ext4 opens directly in root '/' directory! */
    device_menu_open();
    ASSERT(global_cfg.device_menu);
    {
        const size_t widths[] = {24, 48, 80};
        for (size_t i = 0; i < sizeof(widths) / sizeof(widths[0]); ++i) {
            editor_resize(8, widths[i]);
            append_buffer ab = ABUF_INIT;
            editor_draw_screen(&ab);
            ASSERT(frame_fits(&ab, 8, widths[i]));
            free_append_buffer(&ab);
        }
        editor_resize(14, 80);
    }

    /* Enter on 'etc' (index 0) -> drills into '/etc' -> Enter on 'motd.txt' -> jumps to payload! */
    device_menu_keypress('\r');
    ASSERT(global_cfg.device_menu);
    device_menu_keypress('\r');
    ASSERT(!global_cfg.device_menu);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)(8u * 1024u));
    ASSERT(strstr(global_cfg.statusmsg, "File motd.txt") != NULL);
    uint8_t motd_buf[23];
    ASSERT(file_read(global_cfg.cur_byte, motd_buf, sizeof(motd_buf)));
    ASSERT_EQ(memcmp(motd_buf, "Welcome to LHiew ext4!\n", 23), 0);

    /* Re-open, drill into '/etc', press 'g' on 'motd.txt' -> jumps to inode 4 metadata in HEX_MODE! */
    device_menu_open();
    device_menu_keypress('\r');
    device_menu_keypress('g');
    ASSERT(!global_cfg.device_menu);
    ASSERT_EQ(global_cfg.mode, HEX_MODE);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)(3u * 1024u + 3u * 256u));
    /* First two bytes at inode 4 are i_mode = 0x81A4 (LE: A4 81). */
    ASSERT_EQ(file_byte(global_cfg.cur_byte), 0xA4u);
    ASSERT_EQ(file_byte(global_cfg.cur_byte + 1), 0x81u);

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
    RUN_TEST(test_mbr_ebr_partitions_and_cycle_termination);
    RUN_TEST(test_gpt_partitions_512_and_4k_sectors);
    RUN_TEST(test_fat_standalone_lfn_cyclic_and_interactive_browser);
    RUN_TEST(test_ext4_extents_indirect_and_interactive_metadata_jump);
    cleanup_editor_and_files();
    TEST_REPORT();
}
