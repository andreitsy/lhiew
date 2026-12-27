#include "lhiew/types.h"
#include "lhiew/architecture.h"
#include "lhiew/archive.h"
#include "lhiew/binary.h"
#include "lhiew/executable.h"
#include "lhiew/input.h"
#include "test_harness.h"
#include "test_bytes.h"

typedef struct archiveCase {
    const char *name;
    size_t offset;
    const char *header;          /* The bytes at offset that identify the format. */
    size_t length;
    size_t smallest;             /* Shorter files are not recognized. */
} archiveCase;

#define CASE(name, offset, header, smallest) {name, offset, header, sizeof(header) - 1, smallest}

static const archiveCase cases[] = {
    CASE("ZIP archive", 0, "PK\3\4", 4),
    CASE("ZIP archive", 0, "PK\5\6", 4),
    CASE("ZIP archive", 0, "PK\7\10PK\3\4", 4),
    CASE("7z archive", 0, "7z\xbc\xaf\x27\x1c", 6),
    CASE("RAR archive", 0, "Rar!\x1a\7\0", 6),
    CASE("RAR archive", 0, "Rar!\x1a\7\1\0", 6),
    CASE("CAB archive", 0, "MSCF\0\0\0\0", 8),
    CASE("ARJ archive", 0, "\x60\xea\x28\0\x1e\x0b\1\2\x10\0\2", 11),
    CASE("LHA archive", 2, "-lh5-", 21),
    CASE("LHA archive", 2, "-lzs-", 21),
    CASE("tar archive", 257, "ustar\0" "00", 262),
    CASE("tar archive", 257, "ustar  \0", 262),
    CASE("cpio archive", 0, "070701", 6),
    CASE("cpio archive", 0, "070702", 6),
    CASE("cpio archive", 0, "070707", 6),
    CASE("ar archive", 0, "!<arch>\n", 8),
    CASE("RPM package", 0, "\xed\xab\xee\xdb\3", 4),
    CASE("gzip compressed file", 0, "\x1f\x8b\x08\x08", 10),
    CASE("bzip2 compressed file", 0, "BZh91AY&SY", 10),
    CASE("bzip2 compressed file", 0, "BZh1\x17" "rE8P\x90", 10),
    CASE("xz compressed file", 0, "\xfd" "7zXZ\0", 6),
    CASE("Zstandard compressed file", 0, "\x28\xb5\x2f\xfd", 4),
    CASE("LZ4 compressed file", 0, "\x04\x22\x4d\x18", 4),
    CASE("LZ4 compressed file", 0, "\x02\x21\x4c\x18", 4),
    CASE("lzip compressed file", 0, "LZIP\1\x0c", 6),
    CASE("lzop compressed file", 0, "\x89LZO\0\r\n\x1a\n", 9),
    CASE("compress (.Z) file", 0, "\x1f\x9d\x90", 3),
};

#define CASE_COUNT (sizeof(cases) / sizeof(cases[0]))

static void make_archive(const archiveCase *known, uint8_t data[512]) {
    memset(data, 0, 512);
    memcpy(data + known->offset, known->header, known->length);
}

static void test_signatures(void) {
    for (size_t i = 0; i < CASE_COUNT; ++i) {
        uint8_t data[512];
        make_archive(&cases[i], data);
        const char *name = archive_name(memory_source(data, sizeof(data)));
        ASSERT_NE(name, NULL);
        ASSERT_STR_EQ(name, cases[i].name);
    }
}

static void test_truncated_headers_are_not_read_past_the_end(void) {
    for (size_t i = 0; i < CASE_COUNT; ++i) {
        uint8_t data[512];
        make_archive(&cases[i], data);
        for (size_t size = 1; size <= cases[i].smallest; ++size) {
            /* An allocation of the exact size lets the sanitizer see an overread. */
            uint8_t *exact = malloc(size);
            ASSERT_NE(exact, NULL);
            memcpy(exact, data, size);
            int found = archive_name(memory_source(exact, size)) != NULL;
            free(exact);
            ASSERT_EQ(found, size == cases[i].smallest);
        }
    }
    ASSERT_EQ(archive_name(memory_source(NULL, 0)), NULL);
}

static void test_chance_matches_stay_raw(void) {
    static const archiveCase others[] = {
        CASE("gzip with reserved flags", 0, "\x1f\x8b\x08\xe0", 0),
        CASE("gzip with another method", 0, "\x1f\x8b\x07", 0),
        CASE("bzip2 without a block", 0, "BZh9 is text", 0),
        CASE("bzip2 without a block size", 0, "BZh01AY&SY", 0),
        CASE("lzip as text", 0, "LZIP files", 0),
        CASE("compress with 8 bits", 0, "\x1f\x9d\x88", 0),
        CASE("compress with 17 bits", 0, "\x1f\x9d\x91", 0),
        CASE("compress with reserved flags", 0, "\x1f\x9d\xf0", 0),
        CASE("ARJ without a header", 0, "\x60\xea\0\0\x1e\x0b\1\2\x10\0\2", 0),
        CASE("ARJ with a long header", 0, "\x60\xea\x29\x0a\x1e\x0b\1\2\x10\0\2", 0),
        CASE("ARJ file header", 0, "\x60\xea\x28\0\x1e\x0b\1\2\x10\0\0", 0),
        CASE("LHA as text", 2, "-long-", 0),
        CASE("tar name elsewhere", 0, "ustar", 0),
        CASE("PK as text", 0, "PK is text", 0),
    };
    for (size_t i = 0; i < sizeof(others) / sizeof(others[0]); ++i) {
        uint8_t data[512];
        binaryInfo info;
        make_archive(&others[i], data);
        ASSERT_EQ(archive_name(memory_source(data, sizeof(data))), NULL);
        binary_detect(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, BINARY_RAW);
        ASSERT_EQ(info.archive, NULL);
    }
}

static void test_detection_and_browser_ask_to_unpack(void) {
    executableInfo browser = {0};
    for (size_t i = 0; i < CASE_COUNT; ++i) {
        uint8_t data[512];
        char message[80];
        binaryInfo info;
        binaryRegion region;
        make_archive(&cases[i], data);
        binary_detect(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, BINARY_ARCHIVE);
        ASSERT_STR_EQ(info.archive, cases[i].name);
        ASSERT_EQ(info.architecture.id, ARCH_UNKNOWN);
        ASSERT(!info.has_entry);
        ASSERT(!binary_region_at(memory_source(data, sizeof(data)), &info, 0, &region));
        /* The status line has as many characters as message, so it must fit. */
        ASSERT((size_t)snprintf(message, sizeof(message), ARCHIVE_NOTICE, cases[i].name) <
               sizeof(global_cfg.statusmsg));
        executable_parse(memory_source(data, sizeof(data)), &browser);
        ASSERT_EQ(browser.status, EXE_UNSUPPORTED);
        ASSERT_STR_EQ(browser.message, message);
        ASSERT_EQ(browser.count, (size_t)0);
    }
    executable_free(&browser);
}

static void test_tar_member_name_is_not_an_executable_header(void) {
    static const char *const names[] = {"MZ.txt", "VZ.txt", "NetWare .txt"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        uint8_t data[512] = {0};
        binaryInfo info;
        memcpy(data, names[i], strlen(names[i]));
        memcpy(data + 257, "ustar", 6);
        binary_detect(memory_source(data, sizeof(data)), &info);
        ASSERT_EQ(info.status, BINARY_ARCHIVE);
        ASSERT_STR_EQ(info.archive, "tar archive");
    }
}

static void test_viewer_reports_until_an_architecture_is_chosen(void) {
    static const char notice[] = "ZIP archive: unpack it to view its contents";
    uint8_t data[512];
    size_t x86;
    make_archive(&cases[0], data);
    RESET_GLOBAL_CFG();
    view_bytes(data, sizeof(data));
    global_cfg.screencols = 80;
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_32;
    architecture_detect_file();
    ASSERT_EQ(global_cfg.architecture, ARCH_UNKNOWN);
    ASSERT_STR_EQ(architecture_detection_label(), "ZIP archive");
    ASSERT_STR_EQ(architecture_selection_label(), "auto");
    ASSERT(architecture_report_archive());
    ASSERT_STR_EQ(global_cfg.statusmsg, notice);

    /* Text and hex show the bytes as they are; only assembly repeats it. */
    global_cfg.statusmsg[0] = '\0';
    editor_change_mode(HEX_MODE);
    ASSERT_STR_EQ(global_cfg.statusmsg, "");
    editor_change_mode(DISASSEMBLER_MODE);
    ASSERT_STR_EQ(global_cfg.statusmsg, notice);

    ASSERT(architecture_find("x86-32", &x86));
    architecture_select(x86);
    global_cfg.statusmsg[0] = '\0';
    editor_change_mode(DISASSEMBLER_MODE);
    ASSERT(!architecture_report_archive());
    ASSERT_STR_EQ(global_cfg.statusmsg, "");

    architecture_select(0);
    ASSERT(architecture_report_archive());
    memset(data, 0x90, sizeof(data));
    view_bytes(data, sizeof(data));
    architecture_select(0);
    ASSERT(!architecture_report_archive());
    ASSERT_EQ(global_cfg.architecture, ARCH_X86);
    RESET_GLOBAL_CFG();
    ASSERT(!architecture_report_archive());
}

int main(void) {
    printf("test_archive:\n");
    RUN_TEST(test_signatures);
    RUN_TEST(test_truncated_headers_are_not_read_past_the_end);
    RUN_TEST(test_chance_matches_stay_raw);
    RUN_TEST(test_detection_and_browser_ask_to_unpack);
    RUN_TEST(test_tar_member_name_is_not_an_executable_header);
    RUN_TEST(test_viewer_reports_until_an_architecture_is_chosen);
    TEST_REPORT();
}
