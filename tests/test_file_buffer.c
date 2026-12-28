#include "lhiew/types.h"
#include "test_harness.h"
#include "test_bytes.h"
#include "lhiew/append_buffer.h"
#include "lhiew/block_ops.h"
#include "lhiew/executable.h"
#include "lhiew/disassembler.h"
#include "lhiew/text_layout.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

/* As in file_buffer.c: how much is read at a time, and what is read around a fault. */
#define WINDOW ((size_t)64 * 1024)
#define SECTOR ((size_t)4096)

static char test_path[64];
static int test_fd = -1;
static size_t read_calls, bytes_read, bad_offset = SIZE_MAX;
static int interrupt_read, short_reads;

/* Fault-injection entry point compiled into file_buffer_test_backend. */
ssize_t file_test_pread(int fd, void *buffer, size_t size, off_t offset);

/* Like a disk with an unreadable sector: reads end before it or fail in it. */
ssize_t file_test_pread(int fd, void *buffer, size_t size, off_t offset) {
    size_t start = (size_t)offset;
    read_calls++;
    if (interrupt_read) {
        interrupt_read = 0;
        errno = EINTR;
        return -1;
    }
    if (start / SECTOR == bad_offset / SECTOR) {
        errno = EIO;
        return -1;
    }
    size_t bad_start = bad_offset - bad_offset % SECTOR;
    if (start < bad_start && size > bad_start - start)
        size = bad_start - start;
    if (short_reads && size > 1000)
        size = 1000;
    ssize_t count = pread(fd, buffer, size, offset);
    if (count > 0)
        bytes_read += (size_t)count;
    return count;
}

static void cleanup(void) {
    if (global_cfg.fp)
        fclose(global_cfg.fp);
    free(global_cfg.filename);
    if (test_fd >= 0)
        close(test_fd);
    if (test_path[0])
        unlink(test_path);
    test_fd = -1;
    test_path[0] = '\0';
    read_calls = bytes_read = 0;
    bad_offset = SIZE_MAX;
    interrupt_read = short_reads = 0;
    RESET_GLOBAL_CFG();
}

static int open_bytes(const void *data, size_t length, size_t width) {
    cleanup();
    strcpy(test_path, "/tmp/lhiew-file-buffer-XXXXXX");
    test_fd = mkstemp(test_path);
    if (test_fd < 0 || (length && write(test_fd, data, length) != (ssize_t)length))
        return 0;
    global_cfg.cur_screencols = width;
    open_file_to_view(test_path);
    return 1;
}

/* No two windows or sectors of this file are alike. */
static uint8_t pattern_byte(size_t offset) {
    return (uint8_t)(offset * 7 + offset / SECTOR * 13 + offset / WINDOW);
}

static int holds_pattern(const uint8_t *bytes, size_t offset, size_t length) {
    for (size_t i = 0; i < length; ++i)
        if (bytes[i] != pattern_byte(offset + i))
            return 0;
    return 1;
}

static int open_pattern(size_t length) {
    uint8_t *bytes = malloc(length);
    for (size_t i = 0; bytes && i < length; ++i)
        bytes[i] = pattern_byte(i);
    int opened = bytes && open_bytes(bytes, length, 16);
    free(bytes);
    read_calls = bytes_read = 0;
    file_refresh();
    return opened;
}

static void test_open_file(void) {
    const uint8_t bytes[] = {0xde, 0xad, 0xbe, 0xef, 0x41, 0x42, 0x43, 0x44};
    ASSERT(open_bytes(bytes, sizeof(bytes), 80));
    ASSERT_EQ(global_cfg.num_bytes, sizeof(bytes));
    ASSERT(view_holds(bytes, sizeof(bytes)));
    ASSERT_STR_EQ(global_cfg.filename, test_path);
    ASSERT_NE(global_cfg.fp, NULL);
}

static void test_open_file_sets_numrows(void) {
    ASSERT(open_bytes("0123456789", 10, 4));
    ASSERT_EQ(global_cfg.numrows, (size_t)3);
    /* The one-past-EOF viewing cursor occupies a row for exact multiples. */
    ASSERT(open_bytes("01234567", 8, 4));
    ASSERT_EQ(global_cfg.numrows, (size_t)3);
    ASSERT(open_bytes("012", 3, 0));
    ASSERT_EQ(global_cfg.numrows, (size_t)4);
}

static void test_open_empty_file(void) {
    ASSERT(open_bytes(NULL, 0, 24));
    ASSERT_EQ(global_cfg.num_bytes, (size_t)0);
    ASSERT_EQ(global_cfg.numrows, (size_t)0);
    ASSERT_EQ(file_byte(0), 0);
    ASSERT(!file_report_error());
    ASSERT_NE(global_cfg.fp, NULL);
}

static void test_reload_grows_and_empties_view(void) {
    ASSERT(open_bytes("abc", 3, 24));
    ASSERT_EQ(pwrite(test_fd, "def", 3, 3), 3);
    ASSERT(reload_file_in_editor());
    ASSERT_EQ(global_cfg.num_bytes, (size_t)6);
    ASSERT(view_holds("abcdef", 6));
    ASSERT_EQ(ftruncate(test_fd, 0), 0);
    ASSERT(reload_file_in_editor());
    ASSERT_EQ(global_cfg.num_bytes, (size_t)0);
    ASSERT_EQ(pwrite(test_fd, "x", 1, 0), 1);
    ASSERT(reload_file_in_editor());
    ASSERT_EQ(global_cfg.num_bytes, (size_t)1);
    ASSERT_EQ(file_byte(0), 'x');
}

static void test_failed_reload_preserves_view(void) {
    ASSERT(open_bytes("abc", 3, 24));
    FILE *original = global_cfg.fp;
    global_cfg.fp = NULL;
    ASSERT(!reload_file_in_editor());
    ASSERT_EQ(errno, EBADF);
    ASSERT_EQ(global_cfg.num_bytes, (size_t)3);
    global_cfg.fp = fopen("/dev/null", "rb");
    ASSERT_NE(global_cfg.fp, NULL);
    ASSERT(!reload_file_in_editor());
    ASSERT_EQ(errno, EINVAL);
    ASSERT_EQ(global_cfg.num_bytes, (size_t)3);
    fclose(global_cfg.fp);
    global_cfg.fp = original;
    ASSERT(view_holds("abc", 3));
}

static void test_reopen_owned_filename(void) {
    ASSERT(open_bytes("abc", 3, 24));
    open_file_to_view(global_cfg.filename);
    ASSERT_STR_EQ(global_cfg.filename, test_path);
    ASSERT_EQ(global_cfg.num_bytes, (size_t)3);
    ASSERT(view_holds("abc", 3));
}

static void test_failed_open_keeps_the_current_view(void) {
    ASSERT(open_bytes("abc", 3, 24));
    const FILE *stream = global_cfg.fp;
    ASSERT(!open_file("/tmp/lhiew-missing-directory/file"));
    ASSERT_EQ(errno, ENOENT);
    ASSERT(!open_file("/"));
    ASSERT_EQ(errno, EINVAL);
    /* Nothing writes to this FIFO, so opening it would never return. */
    char fifo[sizeof(test_path) + 5];
    snprintf(fifo, sizeof(fifo), "%s.fifo", test_path);
    ASSERT_EQ(mkfifo(fifo, 0600), 0);
    int opened = open_file(fifo), error = errno;
    unlink(fifo);
    ASSERT(!opened);
    ASSERT_EQ(error, EINVAL);
    ASSERT_EQ(global_cfg.fp, stream);
    ASSERT_STR_EQ(global_cfg.filename, test_path);
    ASSERT(view_holds("abc", 3));
}

static void test_spans_join_across_windows(void) {
    static uint8_t bytes[3 * 64 * 1024];
    size_t size = 4 * WINDOW + 123;
    ASSERT(open_pattern(size));
    const size_t lengths[] = {1, 2, 24, SECTOR, WINDOW - 1, WINDOW, WINDOW + 1, sizeof(bytes)};
    for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); ++i) {
        for (size_t start = WINDOW - 3; start <= WINDOW + 3; ++start) {
            file_refresh();
            ASSERT(file_read(start, bytes, lengths[i]));
            ASSERT(holds_pattern(bytes, start, lengths[i]));
        }
    }
    ASSERT(file_read(size - 200, bytes, 200));
    ASSERT(holds_pattern(bytes, size - 200, 200));
    ASSERT(file_read(size, bytes, 0));
    ASSERT(!file_report_error());
}

static void test_spans_past_the_end_are_refused(void) {
    uint8_t bytes[4];
    ASSERT(open_pattern(10));
    memset(bytes, 0xff, sizeof(bytes));
    ASSERT(!file_read(8, bytes, sizeof(bytes)));
    ASSERT_EQ(bytes[0] | bytes[1] | bytes[2] | bytes[3], 0);
    ASSERT(!file_read(SIZE_MAX, bytes, 2));
    ASSERT(!file_read(11, bytes, 0));
    ASSERT_EQ(file_byte(10), 0);
    /* The caller asked for too much; the file is fine. */
    ASSERT(!file_report_error());
    byteSource source = file_source();
    ASSERT(!source_read(&source, 8, bytes, sizeof(bytes)));
    ASSERT(!source.failed);
}

static void test_a_large_file_is_read_through_few_windows(void) {
    size_t windows = 100, size = windows * WINDOW;
    ASSERT(open_pattern(size));
    /* Neighbors share a read, even while other parts are read in between. */
    for (size_t i = 0; i < WINDOW; i += 16) {
        ASSERT_EQ(file_byte(i), pattern_byte(i));
        ASSERT_EQ(file_byte(50 * WINDOW + i), pattern_byte(50 * WINDOW + i));
    }
    ASSERT_EQ(read_calls, (size_t)2);
    ASSERT_EQ(bytes_read, 2 * WINDOW);
    /* Old windows give way to new ones, and are read again when needed. */
    for (size_t pass = 0; pass < 2; ++pass)
        for (size_t i = 0; i < size; i += WINDOW / 4)
            ASSERT_EQ(file_byte(i), pattern_byte(i));
    ASSERT_GT(read_calls, 2 * windows - 32);
    ASSERT_GT(2 * windows + 3, read_calls);
    /* One in constant use, such as a section table, outlasts the others. */
    file_refresh();
    read_calls = 0;
    for (size_t i = 1; i < windows; ++i) {
        ASSERT_EQ(file_byte(7), pattern_byte(7));
        ASSERT_EQ(file_byte(i * WINDOW), pattern_byte(i * WINDOW));
    }
    ASSERT_EQ(read_calls, windows);
}

static void test_refresh_shows_external_changes(void) {
    ASSERT(open_bytes("abc", 3, 24));
    ASSERT_EQ(file_byte(1), 'b');
    ASSERT_EQ(pwrite(test_fd, "X", 1, 1), 1);
    file_refresh();
    ASSERT(view_holds("aXc", 3));
}

static void test_unreadable_sector_hides_only_itself(void) {
    static uint8_t bytes[2 * 64 * 1024];
    size_t bad = WINDOW + 5 * SECTOR;
    ASSERT(open_pattern(3 * WINDOW));
    bad_offset = bad + 77;
    /* The sectors around it are in the same window. */
    ASSERT_EQ(file_byte(bad - 1), pattern_byte(bad - 1));
    ASSERT_EQ(file_byte(bad + SECTOR), pattern_byte(bad + SECTOR));
    ASSERT(!file_report_error());
    read_calls = 0;
    for (size_t i = 0; i < SECTOR; ++i)
        ASSERT_EQ(file_byte(bad + i), 0);
    /* Not one slow attempt for every byte. */
    ASSERT_GT(10, read_calls);
    ASSERT(file_report_error());
    ASSERT_STR_EQ(global_cfg.statusmsg, "Cannot read offset 15000: Input/output error");

    memset(bytes, 0xff, sizeof(bytes));
    ASSERT(!file_read(WINDOW, bytes, sizeof(bytes)));
    ASSERT(holds_pattern(bytes, WINDOW, 5 * SECTOR));
    for (size_t i = 5 * SECTOR; i < sizeof(bytes); ++i)
        ASSERT_EQ(bytes[i], 0);
    byteSource source = file_source();
    ASSERT(!source_read(&source, bad, bytes, 1));
    ASSERT(source.failed);

    bad_offset = SIZE_MAX;
    file_refresh();
    ASSERT(!file_report_error());
    ASSERT_EQ(file_byte(bad), pattern_byte(bad));
}

/* Of two reasons not to copy a block, the unreadable bytes matter more. */
static void test_unreadable_block_is_not_just_too_long(void) {
    static uint8_t data[3 * 64 * 1024];
    ASSERT(open_bytes(data, sizeof(data), 16));
    global_cfg.screencols = 80;
    bad_offset = SECTOR;
    ASSERT(!block_ops_copy_formatted(0, sizeof(data) - 1, HEX_MODE));
    ASSERT(strstr(global_cfg.statusmsg, strerror(EIO)) != NULL);
    /* Rows after the limit are not even read. */
    bad_offset = 2 * WINDOW;
    ASSERT(!block_ops_copy_formatted(0, sizeof(data) - 1, HEX_MODE));
    ASSERT(strstr(global_cfg.statusmsg, "too long for the clipboard") != NULL);
}

static void test_interrupted_and_short_reads_continue(void) {
    static uint8_t bytes[2 * 64 * 1024];
    ASSERT(open_pattern(3 * WINDOW));
    interrupt_read = short_reads = 1;
    ASSERT(file_read(10, bytes, 100));
    ASSERT(holds_pattern(bytes, 10, 100));
    interrupt_read = 1;
    ASSERT(file_read(10, bytes, sizeof(bytes)));
    ASSERT(holds_pattern(bytes, 10, sizeof(bytes)));
    ASSERT(!file_report_error());
}

static void test_truncated_file_keeps_readable_bytes(void) {
    ASSERT(open_pattern(2 * WINDOW));
    ASSERT_EQ(ftruncate(test_fd, 100), 0);
    ASSERT_EQ(file_byte(99), pattern_byte(99));
    ASSERT(!file_report_error());
    ASSERT_EQ(file_byte(100), 0);
    ASSERT(file_report_error());
    ASSERT_STR_EQ(global_cfg.statusmsg, "Cannot read offset 64: the file ends before it");
}

/* The largest offset that ext4 allows is lower, so this needs a sparse tmpfs file. */
static void test_file_larger_than_memory_and_address_space(void) {
    if (SIZE_MAX <= UINT32_MAX) {
        printf("  SKIP offsets beyond a 32-bit size\n");
        return;
    }
    const size_t size = ((size_t)INT64_MAX) - SECTOR + 1;
    ASSERT(open_bytes("start", 5, 16));
    int fd = open("/dev/shm", O_RDWR | O_TMPFILE | O_CLOEXEC, 0600);
    if (fd < 0 || ftruncate(fd, (off_t)size) != 0) {
        if (fd >= 0)
            close(fd);
        printf("  SKIP /dev/shm does not hold huge sparse files\n");
        return;
    }
    ASSERT_EQ(pwrite(fd, "end", 3, (off_t)(size - 3)), 3);
    fclose(global_cfg.fp);
    global_cfg.fp = fdopen(fd, "rb");
    ASSERT_NE(global_cfg.fp, NULL);
    ASSERT(reload_file_in_editor());
    ASSERT_EQ(global_cfg.num_bytes, size);
    char bytes[4];
    ASSERT(file_read(size - 4, bytes, 4));
    ASSERT_EQ(memcmp(bytes, "\0end", 4), 0);
    ASSERT(!file_read(size - 3, bytes, 4));
    ASSERT(!file_report_error());
}

static void put32_le(uint8_t *p, uint32_t value) {
    for (size_t i = 0; i < 4; ++i)
        p[i] = (uint8_t)(value >> (8 * i));
}

/* An i386 ELF file with symbol "f" at 0x401000, whose symbol table lies at symbols and
   whose other tables are in the first sector. */
static void build_symbol_elf(uint8_t *elf, size_t symbols) {
    memcpy(elf, "\x7f" "ELF\1\1\1", 7);
    elf[16] = 2;                     /* ET_EXEC */
    elf[18] = 3;                     /* EM_386 */
    elf[20] = 1;
    put32_le(elf + 24, 0x401000);
    put32_le(elf + 28, 52);          /* e_phoff */
    put32_le(elf + 32, 0x100);       /* e_shoff */
    elf[40] = 52;
    elf[42] = 32;
    elf[44] = 1;
    elf[46] = 40;
    elf[48] = 3;
    const uint32_t load[] = {1, 0x200, 0x401000, 0x401000, 0x10, 0x10, 5, 1};
    const uint32_t symtab[] = {0, 2, 0, 0, (uint32_t)symbols, 32, 2, 0, 4, 16};
    const uint32_t strtab[] = {0, 3, 0, 0, 0x210, 3, 0, 0, 1, 0};
    for (size_t i = 0; i < 8; ++i)
        put32_le(elf + 52 + 4 * i, load[i]);
    for (size_t i = 0; i < 10; ++i) {
        put32_le(elf + 0x100 + 40 + 4 * i, symtab[i]);
        put32_le(elf + 0x100 + 80 + 4 * i, strtab[i]);
    }
    elf[0x211] = 'f';
    put32_le(elf + symbols + 16, 1);
    put32_le(elf + symbols + 20, 0x401000);
    elf[symbols + 28] = 0x12;        /* GLOBAL FUNC */
    elf[symbols + 30] = 1;
}

static void test_symbols_are_read_when_a_name_is_needed(void) {
    static uint8_t elf[3 * 64 * 1024];
    build_symbol_elf(elf, 2 * WINDOW);
    ASSERT(open_bytes(elf, sizeof(elf), 16));
    size_t opened = bytes_read;
    ASSERT(opened <= WINDOW);
    ASSERT_STR_EQ(executable_symbol_at(0x401000), "f");
    ASSERT(bytes_read > opened);

    /* Only once, also when the windows are dropped for each frame. */
    file_refresh();
    opened = bytes_read;
    ASSERT_STR_EQ(executable_symbol_at(0x401000), "f");
    ASSERT_EQ(bytes_read, opened);
}

static void test_unreadable_symbols_are_no_error_of_the_view(void) {
    static uint8_t elf[3 * 64 * 1024];
    build_symbol_elf(elf, 2 * WINDOW);
    ASSERT(open_bytes(elf, sizeof(elf), 16));
    bad_offset = 2 * WINDOW;
    file_refresh();
    ASSERT(executable_symbol_at(0x401000) == NULL);
    ASSERT(!file_report_error());
    /* But showing the same bytes is one, although the sector is known to be bad. */
    ASSERT_EQ(file_byte(bad_offset + 20), 0);
    ASSERT(file_report_error());
    ASSERT(strstr(global_cfg.statusmsg, "20014") != NULL);
    ASSERT(strstr(global_cfg.statusmsg, strerror(EIO)) != NULL);
}

static int keep_one_row(const disassemblerRow *row, void *ctx) {
    *(disassemblerRow *)ctx = *row;
    return 0;
}

static void test_unreadable_indirect_pointer_is_no_error_of_the_view(void) {
    static uint8_t raw[3 * 64 * 1024];
    memset(raw, 0x90, sizeof(raw));
    /* x86-32 at offset 0: call dword ptr [0x20000] where 0x20000 is in a bad sector. */
    const uint8_t call_insn[] = { 0xff, 0x15, 0x00, 0x00, 0x02, 0x00 };
    memcpy(raw, call_insn, sizeof(call_insn));
    put32_le(raw + 2 * WINDOW, 0x100);
    ASSERT(open_bytes(raw, sizeof(raw), 16));
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_32;
    bad_offset = 2 * WINDOW;
    file_refresh();

    disassemblerRow row = {0};
    disassemble_from(0, keep_one_row, &row);
    ASSERT(row.has_mem_target && row.mem_is_call);
    ASSERT(!row.has_branch_target);
    ASSERT(!row.branch_is_indirect);
    ASSERT(!file_report_error());
}

static void test_scans_do_not_read_pointers(void) {
    static uint8_t raw[3 * 64 * 1024];
    memset(raw, 0x90, sizeof(raw));
    const uint8_t call_insn[] = { 0xff, 0x15, 0x00, 0x00, 0x02, 0x00 };
    memcpy(raw, call_insn, sizeof(call_insn));
    put32_le(raw + 2 * WINDOW, 0x100);
    ASSERT(open_bytes(raw, sizeof(raw), 16));
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_32;

    disassemblerRow row = {0};
    disassemble_scan(0, keep_one_row, &row);
    size_t calls = read_calls;
    disassemble_scan(0, keep_one_row, &row);
    ASSERT(row.has_mem_target && row.mem_is_call);
    ASSERT_EQ(row.mem_target_offset, (size_t)(2 * WINDOW));
    ASSERT(!row.has_branch_target && !row.branch_is_indirect);
    ASSERT_EQ(read_calls, calls);
    /* A listing does read it, from a part of the file that no scan has needed. */
    disassemble_from(0, keep_one_row, &row);
    ASSERT(row.has_branch_target && row.branch_is_indirect);
    ASSERT_EQ(row.branch_target, (size_t)0x100);
    ASSERT(read_calls > calls);
}

/* Listing the text next to an unreadable sector, on either side, does not read it. */
static void test_text_rows_are_read_up_to_their_limit(void) {
    static char text[3 * 64 * 1024];
    memset(text, 'x', sizeof(text));
    text[10] = '\n';
    ASSERT(open_bytes(text, sizeof(text), 80));
    global_cfg.screencols = 80;
    size_t bad = 2 * SECTOR, after = bad + SECTOR;
    static const textLineEnding endings[] = {TEXT_ENDING_AUTO, TEXT_ENDING_CRLF, TEXT_ENDING_LF};
    for (size_t i = 0; i < 2 * sizeof(endings) / sizeof(endings[0]); ++i) {
        global_cfg.text_rows = i % 2 ? TEXT_ROWS_WRAPPED : TEXT_ROWS_LINES;
        global_cfg.text_ending = endings[i / 2];
        bad_offset = bad;
        file_refresh();
        append_buffer ab = ABUF_INIT;
        ASSERT_EQ(text_row_end(bad - 20, bad), bad);
        text_draw(&ab, bad - 20, 20);
        ASSERT_EQ(text_row_end(after, after + 20), after + 20);
        text_draw(&ab, after, 20);
        ASSERT_EQ(ab.len, (size_t)40);
        free_append_buffer(&ab);
        ASSERT(!file_report_error());
        /* The whole row goes on in that sector. */
        size_t next;
        text_next_row(bad - 20, &next);
        ASSERT(next > bad);
        ASSERT(file_report_error());
    }
}

int main(void) {
    printf("test_file_buffer:\n");
    RUN_TEST(test_open_file);
    RUN_TEST(test_open_file_sets_numrows);
    RUN_TEST(test_open_empty_file);
    RUN_TEST(test_reload_grows_and_empties_view);
    RUN_TEST(test_failed_reload_preserves_view);
    RUN_TEST(test_reopen_owned_filename);
    RUN_TEST(test_failed_open_keeps_the_current_view);
    RUN_TEST(test_spans_join_across_windows);
    RUN_TEST(test_spans_past_the_end_are_refused);
    RUN_TEST(test_a_large_file_is_read_through_few_windows);
    RUN_TEST(test_refresh_shows_external_changes);
    RUN_TEST(test_unreadable_sector_hides_only_itself);
    RUN_TEST(test_unreadable_block_is_not_just_too_long);
    RUN_TEST(test_symbols_are_read_when_a_name_is_needed);
    RUN_TEST(test_unreadable_symbols_are_no_error_of_the_view);
    RUN_TEST(test_unreadable_indirect_pointer_is_no_error_of_the_view);
    RUN_TEST(test_scans_do_not_read_pointers);
    RUN_TEST(test_text_rows_are_read_up_to_their_limit);
    RUN_TEST(test_interrupted_and_short_reads_continue);
    RUN_TEST(test_truncated_file_keeps_readable_bytes);
    RUN_TEST(test_file_larger_than_memory_and_address_space);
    cleanup();
    TEST_REPORT();
}
