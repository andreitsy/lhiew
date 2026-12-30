#include "lhiew/types.h"
#include "test_harness.h"
#include "lhiew/xlat.h"
#include "lhiew/help.h"
#include "lhiew/architecture.h"
#include "lhiew/bookmarks.h"
#include "lhiew/config.h"
#include "lhiew/disassembler.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char tmp_bin[128];
static char tmp_ini[128];
static char tmp_sav[128];

static void cleanup_paths(void) {
    if (global_cfg.editing)
        hex_edit_cancel();
    if (global_cfg.fp) {
        fclose(global_cfg.fp);
        global_cfg.fp = NULL;
    }
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    free(global_cfg.disassembler_buffer);
    global_cfg.disassembler_buffer = NULL;
    if (tmp_bin[0]) {
        char backup[160];
        snprintf(backup, sizeof(backup), "%s.backup", tmp_bin);
        unlink(backup);
        unlink(tmp_bin);
        tmp_bin[0] = '\0';
    }
    if (tmp_ini[0]) {
        unlink(tmp_ini);
        tmp_ini[0] = '\0';
    }
    if (tmp_sav[0]) {
        unlink(tmp_sav);
        tmp_sav[0] = '\0';
    }
    disassembler_reset_vmm();
    RESET_GLOBAL_CFG();
}

static int make_temp_file(char *path_buf, size_t buf_size, const char *tmpl,
                          const void *data, size_t len) {
    if (path_buf[0])
        unlink(path_buf);
    snprintf(path_buf, buf_size, "%s", tmpl);
    int fd = mkstemp(path_buf);
    if (fd < 0)
        return 0;
    size_t written = 0;
    const uint8_t *bytes = data;
    while (written < len) {
        ssize_t n = write(fd, bytes + written, len - written);
        if (n <= 0) {
            close(fd);
            unlink(path_buf);
            path_buf[0] = '\0';
            return 0;
        }
        written += (size_t)n;
    }
    close(fd);
    return 1;
}

static uint8_t read_disk_byte(const char *path, size_t offset) {
    int fd = open(path, O_RDONLY);
    uint8_t byte = 0;
    if (fd >= 0) {
        ssize_t n = pread(fd, &byte, 1, (off_t)offset);
        if (n != 1)
            byte = 0;
        close(fd);
    }
    return byte;
}

static void setup_editor_clean(void) {
    cleanup_paths();
    init_editor(24, 80);
}

static void test_ini_parsing_valid_options(void) {
    setup_editor_clean();
    const char *ini =
        "[HiewIni 8.86]\n"
        "StartMode = Hex\n"
        "DefaultCodesize = 64\n"
        "IntelSyntax = On\n"
        "PackNops = On\n"
        "PackInt3 = On\n"
        "MinStringLength = 12\n"
        "SaveEditUndo = On\n";
    ASSERT(make_temp_file(tmp_ini, sizeof(tmp_ini), "/tmp/lhiew-ini-XXXXXX",
                          ini, strlen(ini)));
    ASSERT(config_load_ini(tmp_ini));
    ASSERT_EQ(global_cfg.mode, HEX_MODE);
    ASSERT_EQ(global_cfg.disassembler_mode, MODE_LONG_COMPAT_64);
    ASSERT_EQ(global_cfg.intel_syntax, 1);
    ASSERT_EQ(global_cfg.pack_nops, 1);
    ASSERT_EQ(global_cfg.pack_int3, 1);
    ASSERT_EQ(global_cfg.strings_min_length, 12u);
    ASSERT_EQ(global_cfg.save_edit_undo, 1);

    const char *ini2 =
        "StartMode = Code\n"
        "DefaultCodesize = 16\n"
        "IntelSyntax = Off\n"
        "PackNops = Off\n"
        "PackInt3 = Off\n"
        "SaveEditUndo = Off\n";
    ASSERT(make_temp_file(tmp_ini, sizeof(tmp_ini), "/tmp/lhiew-ini2-XXXXXX",
                          ini2, strlen(ini2)));
    ASSERT(config_load_ini(tmp_ini));
    ASSERT_EQ(global_cfg.mode, DISASSEMBLER_MODE);
    ASSERT_EQ(global_cfg.disassembler_mode, MODE_LONG_COMPAT_16);
    /* Going back to Auto after another CPU keeps the setting. */
    size_t last = architecture_profile_count() - 1;
    ASSERT(architecture_profile(last)->spec.id != ARCH_X86);
    architecture_select(last);
    architecture_select(0);
    ASSERT_EQ(global_cfg.architecture, ARCH_X86);
    ASSERT_EQ(global_cfg.disassembler_mode, MODE_LONG_COMPAT_16);
    ASSERT_EQ(global_cfg.intel_syntax, 0);
    ASSERT_EQ(global_cfg.pack_nops, 0);
    ASSERT_EQ(global_cfg.pack_int3, 0);
    ASSERT_EQ(global_cfg.save_edit_undo, 0);
    cleanup_paths();
}

static void test_ini_comments_and_invalid_values(void) {
    setup_editor_clean();
    const char *ini =
        "; Leading semicolon comment\n"
        "# Leading hash comment\n"
        "\n"
        "[HiewIni 8.86]\n"
        "StartMode = InvalidMode ; trailing comment\n"
        "DefaultCodesize = 128\n"
        "IntelSyntax = Maybe\n"
        "MinStringLength = 2 # below minimum 4\n"
        "UnknownKey = SomeValue\n"
        "PackNops = On ; inline comment\n"
        "MinStringLength = 6 # inline comment\n";
    ASSERT(make_temp_file(tmp_ini, sizeof(tmp_ini), "/tmp/lhiew-ini-inv-XXXXXX",
                          ini, strlen(ini)));
    ASSERT(config_load_ini(tmp_ini));
    /* Invalid entries leave defaults untouched. */
    ASSERT_EQ(global_cfg.mode, TEXT_MODE);
    ASSERT_EQ(global_cfg.disassembler_mode, MODE_LONG_COMPAT_32);
    ASSERT_EQ(global_cfg.intel_syntax, 0);
    /* Valid entries with inline comments are applied. */
    ASSERT_EQ(global_cfg.pack_nops, 1);
    ASSERT_EQ(global_cfg.strings_min_length, 6u);
    /* Missing file returns 0 cleanly. */
    ASSERT(!config_load_ini("/tmp/lhiew-does-not-exist-999999.ini"));
    cleanup_paths();
}

static void test_session_save_and_restore_roundtrip(void) {
    setup_editor_clean();
    uint8_t data[128];
    for (size_t i = 0; i < sizeof(data); ++i)
        data[i] = (uint8_t)i;
    ASSERT(make_temp_file(tmp_bin, sizeof(tmp_bin), "/tmp/lhiew-sav-bin-XXXXXX",
                          data, sizeof(data)));
    ASSERT(make_temp_file(tmp_sav, sizeof(tmp_sav), "/tmp/lhiew-sav-file-XXXXXX",
                          "", 0));
    ASSERT(open_file(tmp_bin));

    /* Set up bookmarks in Text, Hex, and Disassembler modes. */
    global_cfg.mode = TEXT_MODE;
    global_cfg.cur_byte = 0x10;
    global_cfg.rowoff = 1;
    ASSERT_EQ(bookmarks_push(), 1u);

    global_cfg.mode = HEX_MODE;
    global_cfg.cur_byte = 0x20;
    global_cfg.rowoff = 2;
    ASSERT_EQ(bookmarks_push(), 1u);
    global_cfg.cur_byte = 0x40;
    global_cfg.rowoff = 3;
    ASSERT_EQ(bookmarks_push(), 2u);

    global_cfg.mode = DISASSEMBLER_MODE;
    global_cfg.cur_byte = 0x30;
    global_cfg.rowoff = 0;
    ASSERT_EQ(bookmarks_push(), 1u);

    /* Configure active state to persist. */
    size_t aarch64_idx = 0;
    ASSERT(architecture_find("aarch64", &aarch64_idx));
    architecture_select(aarch64_idx);
    global_cfg.mode = HEX_MODE;
    global_cfg.cur_byte = 0x55;
    global_cfg.intel_syntax = 1;
    global_cfg.pack_nops = 1;
    global_cfg.pack_int3 = 1;
    global_cfg.save_edit_undo = 1;
    switch_mode();

    ASSERT(config_save_session(tmp_sav));

    /* Reset editor completely, keeping tmp_bin and tmp_sav on disk. */
    if (global_cfg.fp) {
        fclose(global_cfg.fp);
        global_cfg.fp = NULL;
    }
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    free(global_cfg.disassembler_buffer);
    global_cfg.disassembler_buffer = NULL;
    RESET_GLOBAL_CFG();
    init_editor(24, 80);

    ASSERT(config_load_session(tmp_sav));
    ASSERT(global_cfg.filename != NULL);
    ASSERT_STR_EQ(global_cfg.filename, tmp_bin);
    ASSERT_EQ(global_cfg.cur_byte, 0x55u);
    ASSERT_EQ(global_cfg.mode, HEX_MODE);
    ASSERT_EQ(global_cfg.architecture_manual, 1);
    ASSERT_EQ(global_cfg.architecture, ARCH_AARCH64);
    ASSERT_EQ(global_cfg.intel_syntax, 1);
    ASSERT_EQ(global_cfg.pack_nops, 1);
    ASSERT_EQ(global_cfg.pack_int3, 1);
    ASSERT_EQ(global_cfg.save_edit_undo, 1);

    /* Verify per-mode bookmarks were restored. */
    ASSERT_EQ(global_cfg.bookmarks[TEXT_MODE].active, 1u);
    ASSERT(global_cfg.bookmarks[TEXT_MODE].slots[0].valid);
    ASSERT_EQ(global_cfg.bookmarks[TEXT_MODE].slots[0].cur_byte, 0x10u);
    ASSERT_EQ(global_cfg.bookmarks[TEXT_MODE].slots[0].rowoff, 1u);

    ASSERT_EQ(global_cfg.bookmarks[HEX_MODE].active, 2u);
    ASSERT(global_cfg.bookmarks[HEX_MODE].slots[0].valid);
    ASSERT_EQ(global_cfg.bookmarks[HEX_MODE].slots[0].cur_byte, 0x20u);
    ASSERT(global_cfg.bookmarks[HEX_MODE].slots[1].valid);
    ASSERT_EQ(global_cfg.bookmarks[HEX_MODE].slots[1].cur_byte, 0x40u);

    ASSERT_EQ(global_cfg.bookmarks[DISASSEMBLER_MODE].active, 1u);
    ASSERT(global_cfg.bookmarks[DISASSEMBLER_MODE].slots[0].valid);
    ASSERT_EQ(global_cfg.bookmarks[DISASSEMBLER_MODE].slots[0].cur_byte, 0x30u);

    cleanup_paths();
}

static void test_viewer_startup_flags(void) {
    setup_editor_clean();
    ASSERT(config_is_viewer_flag("--mode"));
    ASSERT(config_is_viewer_flag("--mode=hex"));
    ASSERT(config_is_viewer_flag("--offset"));
    ASSERT(config_is_viewer_flag("--arch=x86-64"));
    ASSERT(config_is_viewer_flag("--ini"));
    ASSERT(config_is_viewer_flag("--sav"));
    ASSERT(config_is_viewer_flag("/Ot=0x10"));
    ASSERT(config_is_viewer_flag("/Oh=0x20"));
    ASSERT(config_is_viewer_flag("/Oc=OEP"));
    ASSERT(config_is_viewer_flag("/Oc"));
    ASSERT(!config_is_viewer_flag("hex"));
    ASSERT(!config_is_viewer_flag("disasm"));
    ASSERT(!config_is_viewer_flag("/tmp/sample.bin"));
    ASSERT(!config_is_viewer_flag("/opt/file"));

    uint8_t data[64];
    for (size_t i = 0; i < sizeof(data); ++i)
        data[i] = (uint8_t)i;
    ASSERT(make_temp_file(tmp_bin, sizeof(tmp_bin), "/tmp/lhiew-flag-bin-XXXXXX",
                          data, sizeof(data)));

    viewerStartupOptions opts;
    char error[128] = {0};
    char arg0[] = "lhiew";
    char arg1[] = "--mode";
    char arg2[] = "hex";
    char arg3[] = "--offset";
    char arg4[] = "0x18";
    char arg5[] = "--arch";
    char arg6[] = "x86-64";
    char *argv1[] = {arg0, arg1, arg2, arg3, arg4, arg5, arg6, tmp_bin, NULL};
    ASSERT(config_parse_viewer_args(8, argv1, &opts, error, sizeof(error)));
    ASSERT(config_apply_startup(&opts, error, sizeof(error)));
    ASSERT_EQ(global_cfg.mode, HEX_MODE);
    ASSERT_EQ(global_cfg.cur_byte, 0x18u);
    ASSERT_EQ(global_cfg.architecture_manual, 1);
    ASSERT_EQ(global_cfg.disassembler_mode, MODE_LONG_COMPAT_64);

    /* Hiew-style /Oc=0x10 flag. */
    char hiew_flag[] = "/Oc=0x10";
    char *argv2[] = {arg0, hiew_flag, tmp_bin, NULL};
    ASSERT(config_parse_viewer_args(3, argv2, &opts, error, sizeof(error)));
    ASSERT(config_apply_startup(&opts, error, sizeof(error)));
    ASSERT_EQ(global_cfg.mode, DISASSEMBLER_MODE);
    ASSERT_EQ(global_cfg.cur_byte, 0x10u);

    /* Invalid mode is rejected. */
    char bad_mode[] = "--mode=bogus";
    char *argv3[] = {arg0, bad_mode, tmp_bin, NULL};
    ASSERT(!config_parse_viewer_args(3, argv3, &opts, error, sizeof(error)));
    ASSERT(error[0] != '\0');

    cleanup_paths();
}

static void test_undo_redo_single_byte_edits(void) {
    setup_editor_clean();
    const uint8_t bytes[] = {0x10, 0x20, 0x30, 0x40};
    ASSERT(make_temp_file(tmp_bin, sizeof(tmp_bin), "/tmp/lhiew-undo-XXXXXX",
                          bytes, sizeof(bytes)));
    ASSERT(open_file(tmp_bin));
    ASSERT(hex_edit_begin());

    ASSERT_EQ(hex_edit_undo_count(), 0u);
    ASSERT_EQ(hex_edit_redo_count(), 0u);
    ASSERT(!hex_edit_undo());
    ASSERT(!hex_edit_redo());

    ASSERT(hex_edit_set_byte(0, 0xAA));
    ASSERT(hex_edit_set_byte(0, 0xBB));
    ASSERT(hex_edit_set_byte(2, 0xCC));
    ASSERT_EQ(hex_edit_undo_count(), 3u);
    ASSERT_EQ(file_byte(0), 0xBB);
    ASSERT_EQ(file_byte(2), 0xCC);
    ASSERT_EQ(hex_edit_dirty_count(), 2u);

    /* Undo third edit (offset 2). */
    ASSERT(hex_edit_undo());
    ASSERT_EQ(file_byte(2), 0x30);
    ASSERT_EQ(global_cfg.cur_byte, 2u);
    ASSERT_EQ(hex_edit_dirty_count(), 1u);
    ASSERT_EQ(hex_edit_undo_count(), 2u);
    ASSERT_EQ(hex_edit_redo_count(), 1u);

    /* Undo second edit (offset 0: 0xBB -> 0xAA). */
    ASSERT(hex_edit_undo());
    ASSERT_EQ(file_byte(0), 0xAA);
    ASSERT_EQ(global_cfg.cur_byte, 0u);
    ASSERT_EQ(hex_edit_dirty_count(), 1u);

    /* Undo first edit (offset 0: 0xAA -> 0x10, back to clean). */
    ASSERT(hex_edit_undo());
    ASSERT_EQ(file_byte(0), 0x10);
    ASSERT_EQ(hex_edit_dirty_count(), 0u);
    ASSERT(!hex_edit_undo());

    /* Redo first edit. */
    ASSERT(hex_edit_redo());
    ASSERT_EQ(file_byte(0), 0xAA);
    ASSERT_EQ(hex_edit_dirty_count(), 1u);
    ASSERT_EQ(hex_edit_redo_count(), 2u);

    /* New edit clears the redo stack. */
    ASSERT(hex_edit_set_byte(1, 0xDD));
    ASSERT_EQ(hex_edit_redo_count(), 0u);
    ASSERT(!hex_edit_redo());
    ASSERT_EQ(hex_edit_undo_count(), 2u);
    ASSERT_EQ(file_byte(1), 0xDD);

    cleanup_paths();
}

static void test_undo_redo_atomic_patch_group(void) {
    setup_editor_clean();
    const uint8_t bytes[] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05};
    ASSERT(make_temp_file(tmp_bin, sizeof(tmp_bin), "/tmp/lhiew-patch-undo-XXXXXX",
                          bytes, sizeof(bytes)));
    ASSERT(open_file(tmp_bin));
    ASSERT(hex_edit_begin());

    const uint8_t span1[] = {0x11, 0x22, 0x33};
    const uint8_t span2[] = {0x44};
    const hexPatch patches[] = {
        {1, span1, sizeof(span1)},
        {2, span2, sizeof(span2)}, /* overlaps offset 2 */
    };
    ASSERT(hex_edit_patch(patches, 2));
    ASSERT_EQ(hex_edit_undo_count(), 1u);
    ASSERT_EQ(file_byte(1), 0x11);
    ASSERT_EQ(file_byte(2), 0x44);
    ASSERT_EQ(file_byte(3), 0x33);
    ASSERT_EQ(hex_edit_dirty_count(), 3u);

    /* One undo restores all bytes from the patch atomically. */
    ASSERT(hex_edit_undo());
    ASSERT_EQ(file_byte(1), 0x01);
    ASSERT_EQ(file_byte(2), 0x02);
    ASSERT_EQ(file_byte(3), 0x03);
    ASSERT_EQ(hex_edit_dirty_count(), 0u);
    ASSERT_EQ(hex_edit_undo_count(), 0u);
    ASSERT_EQ(hex_edit_redo_count(), 1u);

    /* One redo reapplies all bytes in order, including the overlap. */
    ASSERT(hex_edit_redo());
    ASSERT_EQ(file_byte(1), 0x11);
    ASSERT_EQ(file_byte(2), 0x44);
    ASSERT_EQ(file_byte(3), 0x33);
    ASSERT_EQ(hex_edit_dirty_count(), 3u);

    /* Cancel clears undo/redo history. */
    hex_edit_cancel();
    ASSERT_EQ(hex_edit_undo_count(), 0u);
    ASSERT_EQ(hex_edit_redo_count(), 0u);

    cleanup_paths();
}

static void test_undo_redo_save_edit_undo_policy(void) {
    setup_editor_clean();
    const uint8_t bytes[] = {0x10, 0x20, 0x30, 0x40};
    ASSERT(make_temp_file(tmp_bin, sizeof(tmp_bin), "/tmp/lhiew-save-undo-XXXXXX",
                          bytes, sizeof(bytes)));
    ASSERT(open_file(tmp_bin));
    ASSERT(hex_edit_begin());

    /* Default (save_edit_undo == 0): save clears undo history. */
    ASSERT_EQ(global_cfg.save_edit_undo, 0);
    ASSERT(hex_edit_set_byte(0, 0x99));
    ASSERT(hex_edit_save());
    ASSERT_EQ(read_disk_byte(tmp_bin, 0), 0x99);
    ASSERT_EQ(hex_edit_undo_count(), 0u);
    ASSERT(!hex_edit_undo());

    /* With save_edit_undo == 1: undo history survives save. */
    global_cfg.save_edit_undo = 1;
    ASSERT(hex_edit_set_byte(1, 0x77));
    ASSERT(hex_edit_save());
    ASSERT_EQ(read_disk_byte(tmp_bin, 1), 0x77);
    ASSERT_EQ(hex_edit_dirty_count(), 0u);
    ASSERT_EQ(hex_edit_undo_count(), 1u);

    /* Undoing after save stages the original byte as a pending change. */
    ASSERT(hex_edit_undo());
    ASSERT_EQ(file_byte(1), 0x20);
    ASSERT_EQ(hex_edit_dirty_count(), 1u);

    /* Redoing returns to the saved byte and clears dirty state. */
    ASSERT(hex_edit_redo());
    ASSERT_EQ(file_byte(1), 0x77);
    ASSERT_EQ(hex_edit_dirty_count(), 0u);

    /* Undoing and saving again restores the original byte on disk. */
    ASSERT(hex_edit_undo());
    ASSERT(hex_edit_save());
    ASSERT_EQ(read_disk_byte(tmp_bin, 1), 0x20);

    cleanup_paths();
}

static void test_ini_jump_table(void) {
    static const struct { const char *value, *table; } cases[] = {
        {"\"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ\"", "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"},
        {"z12ab ; the first returns", "Z12AB"},
        {"\"0\"", "0"},
        /* Refused: a key twice, a sign, no key, and one key too many. */
        {"\"01231\"", NULL}, {"0aA", NULL}, {"01-", NULL}, {"\"\"", NULL}, {"\"", NULL},
        {"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ0", NULL},
        {"\"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789\"", NULL},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        setup_editor_clean();
        char ini[128];
        snprintf(ini, sizeof(ini), "JumpTable = %s\n", cases[i].value);
        ASSERT(make_temp_file(tmp_ini, sizeof(tmp_ini), "/tmp/lhiew-ini-XXXXXX",
                              ini, strlen(ini)));
        ASSERT(config_load_ini(tmp_ini));
        ASSERT_STR_EQ(global_cfg.jump_table, cases[i].table ? cases[i].table : "");
        ASSERT_EQ(strstr(global_cfg.statusmsg, "JumpTable") != NULL, !cases[i].table);
        cleanup_paths();
    }
}

static void test_ini_text_and_help_settings(void) {
    setup_editor_clean();
    char folder[] = "/tmp/lhiew-ini-dir-XXXXXX", ini[64], xlt[64], hlp[64], text[64];
    ASSERT(mkdtemp(folder) != NULL);
    snprintf(ini, sizeof(ini), "%s/lhiew.ini", folder);
    snprintf(xlt, sizeof(xlt), "%s/my.xlt", folder);
    snprintf(hlp, sizeof(hlp), "%s/my.hlp", folder);
    snprintf(text, sizeof(text), "%s/file.txt", folder);

    uint8_t tables[16 + 784] = "HiewXlat";
    tables[14] = 5;
    tables[15] = 0x40;
    strcpy((char *)tables + 16, "Mine");
    FILE *file = fopen(xlt, "wb");
    ASSERT(file && fwrite(tables, 1, sizeof(tables), file) == sizeof(tables) && !fclose(file));
    file = fopen(hlp, "w");
    ASSERT(file && fputs("[HiewHelp 7.00]\n[My topic]\nhello\n[End]\n", file) >= 0 && !fclose(file));
    file = fopen(text, "w");
    ASSERT(file && fputs("one\ntwo\n", file) >= 0 && !fclose(file));

    /* Paths are relative to the INI file, and the index may come before its tables. */
    file = fopen(ini, "w");
    ASSERT(file && fputs("Wrap = Auto\nTab = Off\nTabSize = 4\nUtf8 = On\nXlatTableIndex = 1\n"
                         "XlatFile = my.xlt\nHelpFile = my.hlp\n", file) >= 0 && !fclose(file));
    char program[] = "lhiew", option[] = "--ini";
    char *arguments[] = {program, option, ini, text};
    viewerStartupOptions options;
    char error[128];
    ASSERT(config_parse_viewer_args(4, arguments, &options, error, sizeof(error)));
    ASSERT(config_apply_startup(&options, error, sizeof(error)));
    ASSERT_EQ(global_cfg.text_rows, TEXT_ROWS_AUTO);
    ASSERT_EQ(global_cfg.text_tabs, TEXT_TABS_OFF);
    ASSERT_EQ(global_cfg.text_tab_size, 4u);
    ASSERT_EQ(global_cfg.text_utf8, 1);
    ASSERT_STR_EQ(xlat_current_name(), "Mine");
    ASSERT(help_find_section("My topic", NULL));
    ASSERT_EQ(global_cfg.cur_screencols, 1u);

    static const struct { const char *value; textLineEnding ending; } endings[] = {
        {"CRLF", TEXT_ENDING_CRLF}, {"cr", TEXT_ENDING_CR}, {"LF ; as in Hiew", TEXT_ENDING_LF},
        {"none", TEXT_ENDING_NONE}, {"vt", TEXT_ENDING_NONE}, {"Auto", TEXT_ENDING_AUTO},
    };
    for (size_t i = 0; i < sizeof(endings) / sizeof(endings[0]); ++i) {
        file = fopen(ini, "w");
        ASSERT(file && fprintf(file, "LineFeed = %s\n", endings[i].value) > 0 && !fclose(file));
        ASSERT(config_load_ini(ini));
        ASSERT_EQ(global_cfg.text_ending, endings[i].ending);
    }

    /* A file that does not load is reported, also after the viewed file is open. */
    file = fopen(ini, "w");
    ASSERT(file && fputs("Wrap = On\nTabSize = 0\nXlatFile = none.xlt\n", file) >= 0 &&
           !fclose(file));
    ASSERT(config_apply_startup(&options, error, sizeof(error)));
    ASSERT_EQ(global_cfg.text_rows, TEXT_ROWS_WRAPPED);
    ASSERT_EQ(global_cfg.text_tab_size, 4u);
    ASSERT_STR_EQ(global_cfg.statusmsg, "Cannot load character tables from 'none.xlt'");
    file = fopen(ini, "w");
    ASSERT(file && fputs("Wrap = Off\nXlatTableIndex = 9\n", file) >= 0 && !fclose(file));
    ASSERT(config_load_ini(ini));
    ASSERT_EQ(global_cfg.text_rows, TEXT_ROWS_LINES);
    ASSERT(strstr(global_cfg.statusmsg, "past the last table, 1") != NULL);

    xlat_reset();
    help_reset_builtin();
    unlink(ini);
    unlink(xlt);
    unlink(hlp);
    unlink(text);
    ASSERT_EQ(rmdir(folder), 0);
    cleanup_paths();
}

static void put16_le_cfg(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32_le_cfg(uint8_t *p, uint32_t v) {
    for (size_t i = 0; i < 4; ++i)
        p[i] = (uint8_t)(v >> (8 * i));
}

static void test_ini_vmm_file_and_autoload(void) {
    setup_editor_clean();
    char folder[] = "/tmp/lhiew-vmm-dir-XXXXXX";
    ASSERT(mkdtemp(folder) != NULL);
    char ini[96], custom_vmm[96], auto_vmm[96], bad_vmm[96], le_path[96];
    snprintf(ini, sizeof(ini), "%s/lhiew.ini", folder);
    snprintf(custom_vmm, sizeof(custom_vmm), "%s/custom.vmm", folder);
    snprintf(auto_vmm, sizeof(auto_vmm), "%s/hiew.vmm", folder);
    snprintf(bad_vmm, sizeof(bad_vmm), "%s/bad.vmm", folder);
    snprintf(le_path, sizeof(le_path), "%s/sample.vxd", folder);

    /* Minimal LE binary with one custom VxD call (0456h.0001h) at datapage 0x200. */
    uint8_t le[0x300];
    memset(le, 0, sizeof(le));
    memcpy(le, "MZ", 2);
    put16_le_cfg(le + 2, 0x80);
    put16_le_cfg(le + 4, 1);
    put16_le_cfg(le + 8, 4);
    put32_le_cfg(le + 60, 0x80);
    uint8_t *h = le + 0x80;
    memcpy(h, "LE", 2);
    put16_le_cfg(h + 8, 2);
    put32_le_cfg(h + 0x14, 1);
    put32_le_cfg(h + 0x18, 1);
    put32_le_cfg(h + 0x28, 4096);
    put32_le_cfg(h + 0x2c, 0x100);
    put32_le_cfg(h + 0x40, 0xb0);
    put32_le_cfg(h + 0x44, 1);
    put32_le_cfg(h + 0x48, 0xc8);
    put32_le_cfg(h + 0x80, 0x200);
    put32_le_cfg(h + 0xb0, 0x100);
    put32_le_cfg(h + 0xb4, 0x10000);
    put32_le_cfg(h + 0xb8, 0x2005);
    put32_le_cfg(h + 0xbc, 1);
    put32_le_cfg(h + 0xc0, 1);
    h[0xca] = 1;
    const uint8_t call_bytes[] = {0xCD, 0x20, 0x01, 0x00, 0x56, 0x04};
    memcpy(le + 0x200, call_bytes, sizeof(call_bytes));

    FILE *fp = fopen(le_path, "wb");
    ASSERT(fp && fwrite(le, 1, sizeof(le), fp) == sizeof(le) && !fclose(fp));

    fp = fopen(custom_vmm, "w");
    ASSERT(fp && fputs("[0456 CustomDrv]\n0001 Custom_Svc\n", fp) >= 0 && !fclose(fp));

    fp = fopen(auto_vmm, "w");
    ASSERT(fp && fputs("[0456 AutoDrv]\n0001 Auto_Svc\n", fp) >= 0 && !fclose(fp));

    fp = fopen(bad_vmm, "w");
    ASSERT(fp && fputs("[unclosed\n", fp) >= 0 && !fclose(fp));

    /* Explicit VmmFile = custom.vmm resolves relative to INI dir and beats hiew.vmm. */
    fp = fopen(ini, "w");
    ASSERT(fp && fputs("VmmFile = custom.vmm\n", fp) >= 0 && !fclose(fp));

    char prog[] = "lhiew", opt_ini[] = "--ini";
    char *argv[] = {prog, opt_ini, ini, le_path};
    viewerStartupOptions opts;
    char error[128];
    ASSERT(config_parse_viewer_args(4, argv, &opts, error, sizeof(error)));
    ASSERT(config_apply_startup(&opts, error, sizeof(error)));
    ASSERT_EQ(disassemble_block(0x200), EXIT_SUCCESS);
    ASSERT_STR_EQ(global_cfg.disassembler_buffer[0].diss_str, "VxDcall CustomDrv.Custom_Svc");

    /* Missing or malformed explicit VmmFile reports an error and keeps prior names intact. */
    fp = fopen(ini, "w");
    ASSERT(fp && fputs("VmmFile = missing.vmm\n", fp) >= 0 && !fclose(fp));
    ASSERT(config_apply_startup(&opts, error, sizeof(error)));
    ASSERT_STR_EQ(global_cfg.statusmsg, "Cannot load VxD service names from 'missing.vmm'");
    ASSERT_EQ(disassemble_block(0x200), EXIT_SUCCESS);
    ASSERT_STR_EQ(global_cfg.disassembler_buffer[0].diss_str, "VxDcall CustomDrv.Custom_Svc");

    fp = fopen(ini, "w");
    ASSERT(fp && fputs("VmmFile = bad.vmm\n", fp) >= 0 && !fclose(fp));
    ASSERT(config_load_ini(ini));
    ASSERT_STR_EQ(global_cfg.statusmsg, "Cannot load VxD service names from 'bad.vmm'");
    ASSERT_EQ(disassemble_block(0x200), EXIT_SUCCESS);
    ASSERT_STR_EQ(global_cfg.disassembler_buffer[0].diss_str, "VxDcall CustomDrv.Custom_Svc");

    /* Omitting VmmFile auto-loads hiew.vmm beside lhiew.ini when present. */
    fp = fopen(ini, "w");
    ASSERT(fp && fputs("StartMode = Code\n", fp) >= 0 && !fclose(fp));
    ASSERT(config_load_ini(ini));
    ASSERT_EQ(disassemble_block(0x200), EXIT_SUCCESS);
    ASSERT_STR_EQ(global_cfg.disassembler_buffer[0].diss_str, "VxDcall AutoDrv.Auto_Svc");

    /* Malformed auto-loaded hiew.vmm reports error and keeps prior state. */
    fp = fopen(auto_vmm, "w");
    ASSERT(fp && fputs("0000 InvalidZero\n", fp) >= 0 && !fclose(fp));
    ASSERT(config_load_ini(ini));
    ASSERT_STR_EQ(global_cfg.statusmsg, "Cannot load VxD service names from 'hiew.vmm'");
    ASSERT_EQ(disassemble_block(0x200), EXIT_SUCCESS);
    ASSERT_STR_EQ(global_cfg.disassembler_buffer[0].diss_str, "VxDcall AutoDrv.Auto_Svc");

    unlink(ini);
    unlink(custom_vmm);
    unlink(auto_vmm);
    unlink(bad_vmm);
    unlink(le_path);
    ASSERT_EQ(rmdir(folder), 0);
    cleanup_paths();
}

int main(void) {
    RUN_TEST(test_ini_parsing_valid_options);
    RUN_TEST(test_ini_comments_and_invalid_values);
    RUN_TEST(test_session_save_and_restore_roundtrip);
    RUN_TEST(test_viewer_startup_flags);
    RUN_TEST(test_undo_redo_single_byte_edits);
    RUN_TEST(test_undo_redo_atomic_patch_group);
    RUN_TEST(test_undo_redo_save_edit_undo_policy);
    RUN_TEST(test_ini_jump_table);
    RUN_TEST(test_ini_text_and_help_settings);
    RUN_TEST(test_ini_vmm_file_and_autoload);
    TEST_REPORT();
}
